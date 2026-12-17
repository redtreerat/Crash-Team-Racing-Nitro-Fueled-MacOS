package io.github.redtreerat.ctrnf;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.io.IOException;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** The launcher: checks the phone, finds the game dump, holds the settings and starts the game. */
public class MainActivity extends Activity {
    private static final int PICK_FOLDER = 1;

    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private Launch launch;
    private SharedPreferences saved;
    private DeviceCheck device;
    private boolean busy;

    private TextView phoneText, gameText, status;
    private Button phoneMore, gameButton, play;
    private LinearLayout settingsList;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        launch = new Launch(this);
        saved = getSharedPreferences("launcher", MODE_PRIVATE);
        buildScreen();
        worker.execute(() -> {
            final DeviceCheck result = DeviceCheck.run();
            runOnUiThread(() -> {
                device = result;
                refresh();
            });
        });
    }

    @Override
    protected void onDestroy() {
        worker.shutdown();
        super.onDestroy();
    }

    @Override
    protected void onResume() {
        super.onResume();
        refresh();
        if (busy) {
            return;
        }
        if (launch.restartRequest().delete()) {
            launch.running().delete();
            start(); // the in-game menu asked for it
        } else if (launch.running().delete()) {
            showStopped();
        }
    }

    // ---- screen ----

    private int dp(float v) {
        return Math.round(v * getResources().getDisplayMetrics().density);
    }

    private TextView label(String text, float size, int color, boolean bold) {
        final TextView view = new TextView(this);
        view.setText(text);
        view.setTextSize(size);
        view.setTextColor(getColor(color));
        if (bold) {
            view.setTypeface(Typeface.DEFAULT_BOLD);
        }
        return view;
    }

    private Button button(String text, boolean primary, Runnable action) {
        final Button view = new Button(this);
        view.setText(text);
        view.setAllCaps(false);
        view.setTextSize(primary ? 20 : 15);
        view.setTypeface(Typeface.DEFAULT_BOLD);
        view.setTextColor(getColor(primary ? R.color.asphalt : R.color.paint));
        final GradientDrawable shape = new GradientDrawable();
        shape.setCornerRadius(dp(primary ? 14 : 10));
        if (primary) {
            shape.setColor(getColor(R.color.line));
        } else {
            shape.setStroke(dp(1.5f), getColor(R.color.kerb));
        }
        view.setBackground(new android.graphics.drawable.RippleDrawable(
                android.content.res.ColorStateList.valueOf(0x40ffffff), shape, shape));
        view.setStateListAnimator(null);
        view.setMinHeight(dp(primary ? 60 : 48));
        view.setPadding(dp(18), 0, dp(18), 0);
        view.setOnClickListener(v -> action.run());
        return view;
    }

    private static LinearLayout.LayoutParams wide(int top) {
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        p.topMargin = top;
        return p;
    }

    private LinearLayout column() {
        final LinearLayout view = new LinearLayout(this);
        view.setOrientation(LinearLayout.VERTICAL);
        return view;
    }

    private LinearLayout section(LinearLayout parent, String title) {
        final View rule = new View(this);
        rule.setBackgroundColor(getColor(R.color.kerb));
        final LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(1));
        p.topMargin = dp(28);
        parent.addView(rule, p);
        parent.addView(label(title, 18, R.color.paint, true), wide(dp(18)));
        final LinearLayout body = column();
        parent.addView(body, wide(dp(6)));
        return body;
    }

    private void buildScreen() {
        final LinearLayout page = column();
        page.addView(label(getString(R.string.app_name), 28, R.color.paint, true), wide(0));
        page.addView(label("Unofficial Android port. You bring your own game dump.", 15, R.color.dust, false), wide(dp(4)));

        play = button("Play", true, this::start);
        page.addView(play, wide(dp(24)));
        status = label("", 14, R.color.dust, false);
        status.setGravity(Gravity.CENTER_HORIZONTAL);
        page.addView(status, wide(dp(10)));

        final LinearLayout phone = section(page, "This phone");
        phoneText = label("Checking…", 15, R.color.dust, false);
        phoneText.setLineSpacing(0, 1.15f);
        phone.addView(phoneText, wide(0));
        phoneMore = button("See every check", false, this::showDevice);
        phone.addView(phoneMore, wide(dp(12)));

        final LinearLayout game = section(page, "Your game");
        gameText = label("", 15, R.color.dust, false);
        gameText.setLineSpacing(0, 1.15f);
        game.addView(gameText, wide(0));
        gameButton = button("Choose the game folder", false, this::chooseGame);
        game.addView(gameButton, wide(dp(12)));

        settingsList = section(page, "Settings");
        fillSettings();

        final LinearLayout help = section(page, "If something goes wrong");
        help.addView(button("Read the last log", false, () -> showLog("Last log")), wide(dp(6)));
        help.addView(button("Clear the shader cache", false, this::clearCache), wide(dp(10)));

        final int side = dp(22);
        page.setPadding(side, dp(24), side, dp(40));
        final ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        final LinearLayout centre = new LinearLayout(this);
        centre.setGravity(Gravity.CENTER_HORIZONTAL);
        final int width = Math.min(getResources().getDisplayMetrics().widthPixels, dp(620));
        centre.addView(page, new LinearLayout.LayoutParams(width, ViewGroup.LayoutParams.WRAP_CONTENT));
        scroll.addView(centre);
        scroll.setBackgroundColor(getColor(R.color.asphalt));
        scroll.setOnApplyWindowInsetsListener((view, insets) -> {
            final android.graphics.Insets bars = insets.getInsets(
                    WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            view.setPadding(bars.left, bars.top, bars.right, bars.bottom);
            return insets;
        });
        scroll.setClipToPadding(false);
        setContentView(scroll);
    }

    private void fillSettings() {
        settingsList.removeAllViews();
        final Settings settings = new Settings(launch.config());
        for (Settings.Option option : Settings.OPTIONS) {
            final LinearLayout row = column();
            row.setPadding(0, dp(12), 0, dp(12));
            final LinearLayout top = new LinearLayout(this);
            final TextView name = label(option.title, 16, R.color.paint, false);
            top.addView(name, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
            final TextView value = label("", 16, R.color.line, true);
            top.addView(value);
            row.addView(top);
            row.addView(label(option.help, 13, R.color.dust, false), wide(dp(2)));
            int current = 0;
            for (int i = 0; i < option.values.length; ++i) {
                if (option.values[i].equals(settings.get(option))) {
                    current = i;
                }
            }
            value.setText(option.labels[current]);
            final int checked = current;
            row.setBackgroundResource(resolve(android.R.attr.selectableItemBackground));
            row.setContentDescription(option.title + ", " + option.labels[current] + ". " + option.help);
            row.setOnClickListener(v -> new AlertDialog.Builder(this)
                    .setTitle(option.title)
                    .setSingleChoiceItems(option.labels, checked, (dialog, which) -> {
                        dialog.dismiss();
                        final Settings fresh = new Settings(launch.config());
                        fresh.set(option.key, option.values[which]);
                        try {
                            fresh.save();
                        } catch (IOException error) {
                            Toast.makeText(this, "Could not save: " + error.getMessage(), Toast.LENGTH_LONG).show();
                        }
                        fillSettings();
                    })
                    .show());
            settingsList.addView(row, wide(0));
        }
    }

    private int resolve(int attribute) {
        final android.util.TypedValue value = new android.util.TypedValue();
        getTheme().resolveAttribute(attribute, value, true);
        return value.resourceId;
    }

    private void refresh() {
        if (device != null) {
            final String gpu = device.notes.isEmpty() ? "" : device.notes.get(0) + "\n";
            phoneText.setText(gpu + (device.missing.isEmpty()
                    ? "Everything the game needs is here."
                    : device.missing.size() == 1
                        ? "Missing: " + device.missing.get(0) + ". The game will probably not start."
                        : device.missing.size() + " things the game needs are missing. It will probably not start."));
        }
        phoneMore.setEnabled(device != null);
        final String game = saved.getString("game", "");
        if (!Environment.isExternalStorageManager()) {
            gameText.setText("Your dump stays where you put it, so the app needs permission to read "
                    + "your files.");
            gameButton.setText("Allow file access");
        } else if (game.isEmpty()) {
            gameText.setText("Copy your decrypted dump (CUSA13795 or CUSA14876, version 01.21) to this phone or a "
                    + "memory card, then choose its folder.");
            gameButton.setText("Choose the game folder");
        } else {
            gameText.setText(saved.getString("title", "") + "\n" + game);
            gameButton.setText("Choose another folder");
        }
        play.setEnabled(!busy && !game.isEmpty() && Environment.isExternalStorageManager());
        play.setAlpha(play.isEnabled() ? 1 : 0.45f);
        gameButton.setEnabled(!busy);
        if (!busy) {
            status.setText(game.isEmpty() ? "Choose your game folder first." : "");
        }
    }

    // ---- the game folder ----

    private void chooseGame() {
        if (!Environment.isExternalStorageManager()) {
            startActivity(new Intent(android.provider.Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                    Uri.parse("package:" + getPackageName())));
            return;
        }
        startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), PICK_FOLDER);
    }

    /** The engine opens files by path; the picker answers with a document id: "primary:Games/CTR". */
    private static String pathOf(Uri tree) {
        if (!"com.android.externalstorage.documents".equals(tree.getAuthority())) {
            return null;
        }
        final String id = DocumentsContract.getTreeDocumentId(tree);
        final int at = id.indexOf(':');
        if (at < 0) {
            return null;
        }
        final String volume = id.substring(0, at), rest = id.substring(at + 1);
        final File root = volume.equals("primary") ? Environment.getExternalStorageDirectory() : new File("/storage", volume);
        return new File(root, rest).getPath();
    }

    @Override
    protected void onActivityResult(int request, int result, Intent answer) {
        if (request != PICK_FOLDER || result != RESULT_OK || answer == null || answer.getData() == null) {
            return;
        }
        final String folder = pathOf(answer.getData());
        if (folder == null) {
            alert("Choose another place", "The game must be in this phone's storage or on a memory card, not in a cloud "
                    + "app.");
            return;
        }
        work("Looking at the folder", () -> {
            final String game = launch.findGame(folder);
            if (game.isEmpty()) {
                throw new Launch.Failure("There is no eboot.bin in " + folder + ". Choose the folder that holds eboot.bin, "
                        + "sce_sys and sce_module.");
            }
            final String title = launch.describe(game);
            runOnUiThread(() -> saved.edit().putString("game", game)
                    .putString("title", title.isEmpty() ? "Unknown game" : title).apply());
        });
    }

    // ---- running ----

    private interface Task {
        void run() throws Launch.Failure;
    }

    private void work(String text, Task task) {
        busy = true;
        refresh();
        status.setText(text + "…");
        worker.execute(() -> {
            String failure = null;
            try {
                task.run();
            } catch (Launch.Failure error) {
                failure = error.getMessage();
            } catch (RuntimeException error) {
                failure = String.valueOf(error);
            }
            final String message = failure;
            runOnUiThread(() -> {
                busy = false;
                refresh();
                if (message != null) {
                    alert("That did not work", message);
                }
            });
        });
    }

    private void start() {
        final String game = saved.getString("game", "");
        if (busy || game.isEmpty()) {
            return;
        }
        if (device != null && !device.missing.isEmpty() && !saved.getBoolean("anyway", false)) {
            new AlertDialog.Builder(this)
                    .setTitle("This phone is missing something")
                    .setMessage(String.join("\n", device.missing) + "\n\nThe game will probably stop at the start.")
                    .setPositiveButton("Try anyway", (dialog, which) -> {
                        saved.edit().putBoolean("anyway", true).apply();
                        start();
                    })
                    .setNegativeButton("Cancel", null)
                    .show();
            return;
        }
        work("Starting", () -> {
            final Intent intent = launch.prepare(game, text -> runOnUiThread(() -> status.setText(text + "…")));
            runOnUiThread(() -> startActivity(intent));
        });
    }

    private void clearCache() {
        work("Clearing the shader cache", () -> {
            delete(new File(launch.data, "user/cache"));
            runOnUiThread(() -> Toast.makeText(this, "Shader cache cleared", Toast.LENGTH_SHORT).show());
        });
    }

    private static void delete(File file) {
        final File[] children = file.listFiles();
        if (children != null) {
            for (File child : children) {
                delete(child);
            }
        }
        file.delete();
    }

    // ---- messages ----

    private void alert(String title, String message) {
        new AlertDialog.Builder(this).setTitle(title).setMessage(message).setPositiveButton("OK", null).show();
    }

    private void showDevice() {
        final StringBuilder text = new StringBuilder();
        for (String s : device.missing) text.append("Missing: ").append(s).append('\n');
        for (String s : device.notes) text.append(s).append('\n');
        for (String s : device.present) text.append("OK: ").append(s).append('\n');
        alert("This phone", text.toString().trim());
    }

    private void showStopped() {
        String reason = "";
        for (String line : launch.logTail(16384).split("\n")) {
            if (line.startsWith("STOP") || line.contains("Assertion Failed") || line.contains("fault (signal")
                    || line.contains("Required Vulkan") || line.startsWith("GPU initialization failed")) {
                reason = line;
            }
        }
        new AlertDialog.Builder(this)
                .setTitle("The game stopped")
                .setMessage(reason.isEmpty() ? "It ended without saying why. Android may have closed it to free memory."
                        : reason)
                .setPositiveButton("OK", null)
                .setNeutralButton("Read the log", (dialog, which) -> showLog("Last log"))
                .show();
    }

    private void showLog(String title) {
        final String log = launch.logTail(24000);
        final TextView view = label(log.isEmpty() ? "There is no log yet. Play once first." : log, 11, R.color.paint, false);
        view.setTypeface(Typeface.MONOSPACE);
        view.setTextIsSelectable(true);
        view.setPadding(dp(16), dp(12), dp(16), dp(12));
        final ScrollView scroll = new ScrollView(this);
        scroll.addView(view);
        final AlertDialog.Builder dialog = new AlertDialog.Builder(this).setTitle(title).setView(scroll)
                .setPositiveButton("Close", null);
        if (!log.isEmpty()) {
            dialog.setNeutralButton("Copy", (d, which) -> getSystemService(ClipboardManager.class)
                    .setPrimaryClip(ClipData.newPlainText("CTR log", log)));
        }
        dialog.show();
        scroll.post(() -> scroll.fullScroll(View.FOCUS_DOWN));
    }
}
