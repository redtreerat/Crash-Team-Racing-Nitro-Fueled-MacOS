package io.github.redtreerat.ctrnf;

import android.content.Context;
import android.content.Intent;
import android.content.res.AssetManager;
import com.chaquo.python.PyException;
import com.chaquo.python.PyObject;
import com.chaquo.python.Python;
import com.chaquo.python.android.AndroidPlatform;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Iterator;
import org.json.JSONException;
import org.json.JSONObject;

/** The app's folders, the engine scripts and the hand-over to the game process. */
final class Launch {
    interface Progress {
        void say(String text);
    }

    /** A message for the player. */
    static final class Failure extends Exception {
        Failure(String message) {
            super(message);
        }
    }

    final Context context;
    /** Saves, settings, mods, DLC and the log: visible from a computer over USB. */
    final File data;
    /** The linked game and the unpacked scripts. */
    final File work, engine;

    Launch(Context context) {
        this.context = context.getApplicationContext();
        final File external = this.context.getExternalFilesDir(null);
        data = external != null ? external : this.context.getFilesDir();
        work = new File(this.context.getFilesDir(), "out");
        engine = new File(this.context.getFilesDir(), "engine");
        for (String name : new String[] {"user", "mods", "dlc"}) {
            new File(data, name).mkdirs();
        }
        work.mkdirs();
    }

    File config() { return new File(data, "bbport.ini"); }
    File log() { return new File(data, "last_run.log"); }
    /** Written by the game when its menu asks for a restart. */
    File restartRequest() { return new File(work, "restart"); }
    /** Exists while the game runs; left behind when it crashed. */
    File running() { return new File(work, "running"); }

    private synchronized PyObject python() throws Failure {
        try {
            unpack();
        } catch (IOException error) {
            throw new Failure("The app could not unpack its files: " + error.getMessage());
        }
        if (!Python.isStarted()) {
            Python.start(new AndroidPlatform(context));
        }
        return Python.getInstance().getModule("ctr_prepare");
    }

    String findGame(String folder) throws Failure {
        return python().callAttr("find_game", folder).toString();
    }

    String describe(String folder) throws Failure {
        return python().callAttr("describe", engine.getPath(), folder).toString();
    }

    private static Failure explain(PyException error) {
        String text = String.valueOf(error.getMessage());
        final int name = text.indexOf("PrepareError: ");
        return new Failure(name >= 0 ? text.substring(name + 14) : text);
    }

    /** Links the game when needed and returns the intent that starts it. Slow: not on the UI thread. */
    Intent prepare(String game, Progress progress) throws Failure {
        try {
            final PyObject module = python();
            module.callAttr("prepare", engine.getPath(), data.getPath(), work.getPath(), game, new Reporter(progress));
            progress.say("Applying your settings");
            final String json = module.callAttr("launch_environment", engine.getPath(), data.getPath(),
                    work.getPath(), game, BuildInfo.version(context)).toString();
            final JSONObject result = new JSONObject(json);
            Files.write(log().toPath(), result.getString("log").getBytes(StandardCharsets.UTF_8));
            final JSONObject env = result.getJSONObject("env");
            env.put("BB_LOG_FILE", log().getPath());
            env.put("BB_RESTART_FILE", restartRequest().getPath());
            final ArrayList<String> names = new ArrayList<>();
            for (Iterator<String> keys = env.keys(); keys.hasNext(); ) {
                final String key = keys.next();
                names.add(key + "=" + env.getString(key));
            }
            final ArrayList<String> args = new ArrayList<>();
            for (int i = 0; i < result.getJSONArray("args").length(); ++i) {
                args.add(result.getJSONArray("args").getString(i));
            }
            restartRequest().delete();
            Files.write(running().toPath(), new byte[0]);
            return new Intent(context, GameActivity.class)
                    .putStringArrayListExtra(GameActivity.ENVIRONMENT, names)
                    .putStringArrayListExtra(GameActivity.ARGUMENTS, args)
                    .putExtra(GameActivity.CONTROLS, touchMode());
        } catch (PyException error) {
            throw explain(error);
        } catch (JSONException | IOException error) {
            throw new Failure("The game could not be started: " + error.getMessage());
        }
    }

    private String touchMode() {
        final Settings settings = new Settings(config());
        for (Settings.Option option : Settings.OPTIONS) {
            if (option.key.equals("touch_controls")) {
                return settings.get(option);
            }
        }
        return "auto";
    }

    /** Called from Python as a plain function. */
    public static final class Reporter {
        private final Progress progress;

        Reporter(Progress progress) {
            this.progress = progress;
        }

        public void say(String text) {
            progress.say(text);
        }
    }

    /** The end of the last run's log. */
    String logTail(int bytes) {
        try (RandomAccessFile file = new RandomAccessFile(log(), "r")) {
            final long start = Math.max(0, file.length() - bytes);
            final byte[] text = new byte[(int) (file.length() - start)];
            file.seek(start);
            file.readFully(text);
            return new String(text, StandardCharsets.UTF_8);
        } catch (IOException error) {
            return "";
        }
    }

    private void unpack() throws IOException {
        final String version = BuildInfo.version(context) + " " + BuildInfo.installed(context);
        final File mark = new File(engine, ".version");
        if (mark.isFile() && version.equals(new String(Files.readAllBytes(mark.toPath()), StandardCharsets.UTF_8))) {
            return;
        }
        copy(context.getAssets(), "engine", engine);
        Files.write(mark.toPath(), version.getBytes(StandardCharsets.UTF_8));
    }

    private static void copy(AssetManager assets, String path, File target) throws IOException {
        final String[] children = assets.list(path);
        if (children == null || children.length == 0) {
            try (InputStream in = assets.open(path)) {
                Files.copy(in, target.toPath(), StandardCopyOption.REPLACE_EXISTING);
            }
            return;
        }
        target.mkdirs();
        for (String child : children) {
            copy(assets, path + "/" + child, new File(target, child));
        }
    }
}
