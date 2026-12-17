package io.github.redtreerat.ctrnf;

import java.util.ArrayList;
import java.util.List;

/** What this phone offers against what the renderer needs (device_check.c). */
final class DeviceCheck {
    final List<String> missing = new ArrayList<>(), notes = new ArrayList<>(), present = new ArrayList<>();

    private static native String nativeRun();

    static DeviceCheck run() {
        final DeviceCheck check = new DeviceCheck();
        String report;
        try {
            System.loadLibrary("ctrcheck");
            report = nativeRun();
        } catch (UnsatisfiedLinkError error) {
            report = "missing\tA 64-bit ARM processor";
        }
        for (String line : (report == null ? "missing\tDevice information" : report).split("\n")) {
            final int tab = line.indexOf('\t');
            if (tab < 0) {
                continue;
            }
            final String text = line.substring(tab + 1);
            switch (line.substring(0, tab)) {
                case "missing": check.missing.add(text); break;
                case "note": check.notes.add(text); break;
                default: check.present.add(text); break;
            }
        }
        return check;
    }
}
