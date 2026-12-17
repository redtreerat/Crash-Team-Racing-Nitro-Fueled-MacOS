package io.github.redtreerat.ctrnf;

import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;

final class BuildInfo {
    private BuildInfo() {}

    private static PackageInfo info(Context context) {
        try {
            return context.getPackageManager().getPackageInfo(context.getPackageName(), 0);
        } catch (PackageManager.NameNotFoundException impossible) {
            throw new IllegalStateException(impossible);
        }
    }

    static String version(Context context) {
        return info(context).versionName;
    }

    /** Changes with every install, also of the same version. */
    static long installed(Context context) {
        return info(context).lastUpdateTime;
    }
}
