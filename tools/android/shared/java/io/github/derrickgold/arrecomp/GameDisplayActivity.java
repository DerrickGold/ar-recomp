package io.github.derrickgold.arrecomp;

import android.hardware.display.DisplayManager;
import android.view.Display;
import android.view.WindowManager;
import java.util.TreeSet;

/** Keeps the player's Vsync rate in sync with the Android display hosting SDL. */
public class GameDisplayActivity extends GameAudioActivity
        implements DisplayManager.DisplayListener {
    private DisplayManager displayManager;
    private int displayEvent;
    private int preferredHz;

    private static native void nativeDisplayRefreshChanged(int eventType);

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
