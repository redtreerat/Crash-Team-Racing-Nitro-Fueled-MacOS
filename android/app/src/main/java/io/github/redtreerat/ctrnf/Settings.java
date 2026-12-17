package io.github.redtreerat.ctrnf;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

/** bbport.ini: the same settings file the desktop ports and the in-game menu use. */
final class Settings {
    /** A choice in the launcher: one ini key, or several set together. */
    static final class Option {
        final String title, help;
        final String[] labels, values;
        final String key, fallback;

        Option(String title, String help, String key, String fallback, String... labelsAndValues) {
            this.title = title;
            this.help = help;
            this.key = key;
            this.fallback = fallback;
            labels = new String[labelsAndValues.length / 2];
            values = new String[labels.length];
            for (int i = 0; i < labels.length; ++i) {
                labels[i] = labelsAndValues[2 * i];
                values[i] = labelsAndValues[2 * i + 1];
            }
        }
    }

    static final Option[] OPTIONS = {
        new Option("Internal resolution", "The size the race is drawn at. Lower runs faster.",
                "render_res", "720", "480p, fastest", "480", "720p", "720", "1080p", "1080"),
        new Option("Frame rate", "60 needs a very fast phone. 30 is the console's own pace.",
                "frame_rate", "30", "30 FPS", "30", "60 FPS", "60"),
        new Option("Upscaling", "FSR 1 sharpens a smaller picture for almost no cost.",
                "temporal", "fsr1", "Off", "off", "FSR 1", "fsr1", "FSR 3, slower", "fsr3"),
        new Option("Ambient occlusion", "Soft contact shadows.",
                "effect_ssao", "0", "Off", "0", "On", "1"),
        new Option("Shadows from moving lights", "Extra shadows from lights on the track.",
                "effect_dynamic_shadows", "0", "Off", "0", "On", "1"),
        new Option("Motion blur", "Speed blur during races.",
                "effect_motion_blur", "0", "Off", "0", "On", "1"),
        new Option("Frame counter", "Shows the frame rate in a corner.",
                "show_fps", "0", "Off", "0", "On", "1"),
        new Option("Skip intro videos", "Goes straight to the title screen.",
                "skip_intro", "0", "Off", "0", "On", "1"),
        new Option("On-screen controls", "Automatic hides them while a controller is connected.",
                "touch_controls", "auto", "Automatic", "auto", "Always", "on", "Never", "off"),
    };

    private final File file;
    private final List<String> lines = new ArrayList<>();

    Settings(File file) {
        this.file = file;
        try {
            if (file.isFile()) {
                lines.addAll(Files.readAllLines(file.toPath(), StandardCharsets.UTF_8));
            }
        } catch (IOException ignored) {
            // Unreadable: the defaults are written again below.
        }
        for (Option option : OPTIONS) {
            if (find(option.key) == null) {
                set(option.key, option.fallback);
            }
        }
        if (find("aspect_ratio") == null) {
            put("aspect_ratio", "16:9");
        }
    }

    private static String key(String line) {
        final int at = line.indexOf('=');
        return at < 0 || line.trim().startsWith("#") ? "" : line.substring(0, at).trim();
    }

    private String find(String key) {
        for (String line : lines) {
            if (key(line).equals(key)) {
                return line.substring(line.indexOf('=') + 1).trim();
            }
        }
        return null;
    }

    String get(Option option) {
        final String value = find(option.key);
        return value == null ? option.fallback : value;
    }

    private void put(String key, String value) {
        for (int i = 0; i < lines.size(); ++i) {
            if (key(lines.get(i)).equals(key)) {
                lines.set(i, key + "=" + value);
                return;
            }
        }
        lines.add(key + "=" + value);
    }

    void set(String key, String value) {
        put(key, value);
        if (key.equals("frame_rate")) {
            // The engine's limiter and the game patch go together.
            put("fps_limit", value);
            put("patch_60fps", value.equals("60") ? "1" : "0");
        } else if (key.equals("effect_motion_blur")) {
            put("patch_no_motion_blur", value.equals("0") ? "1" : "0");
        }
    }

    void save() throws IOException {
        Files.write(file.toPath(), lines, StandardCharsets.UTF_8);
    }
}
