package io.github.derrickgold.arrecomp.builder;

import android.content.Intent;
import android.os.Bundle;
import android.system.ErrnoException;
import android.system.Os;
import android.view.HapticFeedbackConstants;
import java.io.File;
import java.io.IOException;
import io.github.derrickgold.arrecomp.GameDisplayActivity;

/**
 * Plays the game the Builder built on this phone. The game is a libmain.so in
 * the app's private game folder, published read-only, so it is loaded by path
 * rather than from the APK. Runs in its own process (see the manifest), which
 * ends with the game so the next launch loads a rebuilt library afresh.
 */
public class GameActivity extends GameDisplayActivity {
    static final String EXTRA_LIBRARY = "library";
    static final String EXTRA_DATA_ROOT = "dataRoot";
    static final String EXTRA_ROM = "rom";
    static final String EXTRA_MOD_RECOVERY = "modRecovery";

    private String library;

    /** Only the Builder's own published game is ever loaded. */
    static boolean trusted(File gameFolder, String library) {
        if (library == null) return false;
        try {
            File file = new File(library).getCanonicalFile();
            return file.getParentFile() != null
                    && file.getParentFile().equals(gameFolder.getCanonicalFile())
                    && file.getName().equals("libmain.so") && file.isFile() && !file.canWrite();
        } catch (IOException e) {
            return false;
        }
    }

    @Override
    protected void onCreate(Bundle state) {
        Intent intent = getIntent();
        library = intent.getStringExtra(EXTRA_LIBRARY);
        if (!trusted(new File(getFilesDir(), "game"), library)) {
            library = null;
        }
        super.onCreate(state);
    }

    @Override
    protected String[] getLibraries() {
        return new String[] {"SDL3", "SDL3_ttf"};
    }

    @Override
    public void loadLibraries() {
        if (library == null) throw new UnsatisfiedLinkError("The built game is missing; build it again.");
        Intent intent = getIntent();
        try {
            // android_platform.c reads these before any file IO.
            Os.setenv("AR_ANDROID_DATA_ROOT", intent.getStringExtra(EXTRA_DATA_ROOT), true);
            String rom = intent.getStringExtra(EXTRA_ROM);
            if (rom != null) Os.setenv("AR_ANDROID_ROM", rom, true);
            String recovery = intent.getStringExtra(EXTRA_MOD_RECOVERY);
            if (recovery != null && !recovery.isEmpty()) Os.setenv("AR_SESSION_MOD_RECOVERY", recovery, true);
        } catch (ErrnoException e) {
            throw new UnsatisfiedLinkError("could not prepare the game: " + e.getMessage());
        }
        super.loadLibraries();
        System.load(library);
    }

    @Override
    protected String getMainSharedObject() {
        return library;
    }

    /** Called by the game for each on-screen button press. Android's own
     *  keypress feedback, so the phone's touch feedback setting governs it. */
    public void touchFeedback() {
        runOnUiThread(() -> getWindow().getDecorView()
                .performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY));
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        if (isFinishing()) {
            // A library cannot be unloaded; end the process with the game.
            android.os.Process.killProcess(android.os.Process.myPid());
        }
    }
}
