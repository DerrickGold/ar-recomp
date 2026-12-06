package io.github.derrickgold.arrecomp;

import android.hardware.display.DisplayManager;
import android.view.Display;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.WindowManager;
import java.util.TreeSet;

/** Keeps the player's Vsync rate in sync with the Android display hosting SDL. */
public class GameDisplayActivity extends GameAudioActivity
        implements DisplayManager.DisplayListener {
    private DisplayManager displayManager;
    private int displayEvent;
    private int preferredHz;

    private static native void nativeDisplayRefreshChanged(int eventType);

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (mBrokenLibraries) return super.dispatchKeyEvent(event);
        int key = event.getKeyCode();
        InputDevice device = event.getDevice();
        int sources = device == null ? event.getSource() : device.getSources();
        boolean gamepad = (sources & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (sources & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
        boolean remote = !gamepad && (isAndroidTV()
                || event.isFromSource(InputDevice.SOURCE_DPAD));

        // SDL also accepts D-pad remotes as joysticks. Route their navigation
        // keys to its keyboard path so a remote can work without a pad mapping.
        if (key == KeyEvent.KEYCODE_BACK || (remote && key == KeyEvent.KEYCODE_MENU)) {
            key = KeyEvent.KEYCODE_BACK;
        } else if (!remote || (key != KeyEvent.KEYCODE_DPAD_UP && key != KeyEvent.KEYCODE_DPAD_DOWN
                && key != KeyEvent.KEYCODE_DPAD_LEFT && key != KeyEvent.KEYCODE_DPAD_RIGHT
                && key != KeyEvent.KEYCODE_DPAD_CENTER)) {
            return super.dispatchKeyEvent(event);
        }
        if (event.getAction() == KeyEvent.ACTION_DOWN) onNativeKeyDown(key);
        else if (event.getAction() == KeyEvent.ACTION_UP) onNativeKeyUp(key);
        return true;
    }

    @SuppressWarnings("deprecation")
    private Display gameDisplay() {
        return getWindowManager().getDefaultDisplay();
    }

    private static boolean sameResolution(Display.Mode a, Display.Mode b) {
        return a.getPhysicalWidth() == b.getPhysicalWidth()
                && a.getPhysicalHeight() == b.getPhysicalHeight();
    }

    /** The first entry is the actual rate in millihertz, followed by menu choices in Hz. */
    public int[] getGameDisplayRefreshRates() {
        Display display = gameDisplay();
        if (display == null) return new int[0];
        Display.Mode current = display.getMode();
        TreeSet<Integer> rates = new TreeSet<>();
        for (Display.Mode mode : display.getSupportedModes()) {
            if (sameResolution(mode, current)) rates.add(Math.round(mode.getRefreshRate()));
        }
        int[] result = new int[rates.size() + 1];
        result[0] = Math.round(display.getRefreshRate() * 1000);
        int i = 1;
        for (int rate : rates) result[i++] = rate;
        return result;
    }

    /** Called after SDL has registered the event used by the native game thread. */
    public void setGameDisplayRefreshRate(int hz, int eventType) {
        runOnUiThread(() -> {
            if (isDestroyed()) return;
            preferredHz = hz;
            displayEvent = eventType;
            if (displayManager == null) {
                displayManager = getSystemService(DisplayManager.class);
                if (displayManager != null) displayManager.registerDisplayListener(this, null);
            }
            applyRefreshRate();
        });
    }

    private void applyRefreshRate() {
        Display display = gameDisplay();
        if (display == null) return;
        int modeId = 0;
        if (preferredHz > 0) {
            Display.Mode current = display.getMode();
            float bestDifference = Float.MAX_VALUE;
            for (Display.Mode mode : display.getSupportedModes()) {
                if (!sameResolution(mode, current) || Math.round(mode.getRefreshRate()) != preferredHz)
                    continue;
                float difference = Math.abs(mode.getRefreshRate() - preferredHz);
                if (difference < bestDifference) {
                    modeId = mode.getModeId();
                    bestDifference = difference;
                }
            }
        }
        WindowManager.LayoutParams params = getWindow().getAttributes();
        if (params.preferredDisplayModeId != modeId) {
            params.preferredDisplayModeId = modeId;
            getWindow().setAttributes(params);
        }
    }

    @Override
    public void onDisplayChanged(int displayId) {
        Display display = gameDisplay();
        if (displayEvent != 0 && display != null && display.getDisplayId() == displayId) {
            applyRefreshRate();
            nativeDisplayRefreshChanged(displayEvent);
        }
    }

    @Override public void onDisplayAdded(int displayId) {}
    @Override public void onDisplayRemoved(int displayId) {}

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus && displayEvent != 0) {
            applyRefreshRate();
            nativeDisplayRefreshChanged(displayEvent);
        }
    }

    @Override
    protected void onDestroy() {
        if (displayManager != null) displayManager.unregisterDisplayListener(this);
        super.onDestroy();
    }
}
