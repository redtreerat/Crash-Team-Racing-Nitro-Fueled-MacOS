package io.github.redtreerat.ctrnf;

import android.app.AlertDialog;
import android.content.Context;
import android.hardware.input.InputManager;
import android.os.Bundle;
import android.os.Process;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import java.io.File;
import java.util.ArrayList;
import org.libsdl.app.SDLActivity;

/** The game, in its own process (":game"): it ends with the process and cannot take the launcher down. */
public class GameActivity extends SDLActivity implements InputManager.InputDeviceListener {
    static final String ENVIRONMENT = "environment", ARGUMENTS = "arguments", CONTROLS = "controls";
    private static final String TAG = "CTR-NF";

    private TouchControls controls;
    private String controlsMode = "auto";
    private AlertDialog pause;

    static native void nativeTouch(int buttons, int lx, int ly, int rx, int ry);
    static native void nativeToggleMenu();
    static native boolean nativeMenuOpen();

    @Override
    protected String[] getLibraries() {
        return new String[] {"SDL3", "main"};
    }

    @Override
    protected String[] getArguments() {
        final ArrayList<String> args = getIntent().getStringArrayListExtra(ARGUMENTS);
        return args == null ? new String[0] : args.toArray(new String[0]);
    }

    @Override
    protected void onCreate(Bundle state) {
        // Before the libraries load: the engine reads some of these when it is initialised.
        final ArrayList<String> env = getIntent().getStringArrayListExtra(ENVIRONMENT);
        if (env == null) {
            super.onCreate(state);
            finish();
            return;
        }
        for (String entry : env) {
            final int at = entry.indexOf('=');
            try {
                Os.setenv(entry.substring(0, at), entry.substring(at + 1), true);
            } catch (ErrnoException error) {
                Log.w(TAG, "setenv " + entry, error);
            }
        }
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        getWindow().getAttributes().layoutInDisplayCutoutMode =
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        final String mode = getIntent().getStringExtra(CONTROLS);
        controlsMode = mode == null ? "auto" : mode;
        if (mLayout == null) { // a library did not load: SDL shows the reason
            return;
        }
        controls = new TouchControls(this, this::showPause);
        mLayout.addView(controls, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        final InputManager input = (InputManager) getSystemService(Context.INPUT_SERVICE);
        input.registerInputDeviceListener(this, null);
        updateControls();
    }

    private static boolean controllerConnected() {
        for (int id : InputDevice.getDeviceIds()) {
            final InputDevice device = InputDevice.getDevice(id);
            if (device != null && !device.isVirtual() && device.supportsSource(InputDevice.SOURCE_GAMEPAD)
                    && device.supportsSource(InputDevice.SOURCE_JOYSTICK)) {
                return true;
            }
        }
        return false;
    }

    private void updateControls() {
        if (controls != null) {
            final boolean show = controlsMode.equals("on") || (controlsMode.equals("auto") && !controllerConnected());
            controls.releaseAll();
            controls.setVisibility(show ? View.VISIBLE : View.GONE);
        }
    }

    @Override public void onInputDeviceAdded(int id) { updateControls(); }
    @Override public void onInputDeviceRemoved(int id) { updateControls(); }
    @Override public void onInputDeviceChanged(int id) { updateControls(); }

    /** The Back gesture opens a small menu. A controller's buttons stay with the game. */
    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (event.getKeyCode() == KeyEvent.KEYCODE_BACK
                && (event.getSource() & InputDevice.SOURCE_GAMEPAD) != InputDevice.SOURCE_GAMEPAD) {
            if (event.getAction() == KeyEvent.ACTION_UP) {
                showPause();
            }
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    private void showPause() {
        if (pause != null && pause.isShowing() || isFinishing()) {
            return;
        }
        if (controls != null) {
            controls.releaseAll();
        }
        pause = new AlertDialog.Builder(this)
                .setTitle(R.string.app_name)
                .setItems(new String[] {"Keep playing", "Graphics and controls", "Quit the game"}, (dialog, which) -> {
                    if (which == 1) {
                        nativeToggleMenu();
                    } else if (which == 2) {
                        quit();
                    }
                })
                .show();
    }

    private void quit() {
        for (String entry : getIntent().getStringArrayListExtra(ENVIRONMENT)) {
            if (entry.startsWith("BB_RESTART_FILE=")) {
                new File(new File(entry.substring(16)).getParentFile(), "running").delete();
            }
        }
        finish();
        Process.killProcess(Process.myPid());
    }
}
