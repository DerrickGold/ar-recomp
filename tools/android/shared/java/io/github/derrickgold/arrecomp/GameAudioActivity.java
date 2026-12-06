package io.github.derrickgold.arrecomp;

import android.content.Context;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import org.libsdl.app.SDLActivity;

/** Manages Android audio focus for both the packaged game and the Builder. */
public class GameAudioActivity extends SDLActivity {
    private AudioManager audioManager;
    private AudioFocusRequest focusRequest;
    private int requestGeneration;
    private boolean resumed;
    private boolean audioWanted;

    private static native void nativeSetAudioFocusAllowed(boolean allowed);

    /** Called from the game thread when the player's output setting changes. */
    public void setGameAudioActive(boolean active) {
        runOnUiThread(() -> {
            if (isDestroyed()) return;
            audioWanted = active;
            if (active) requestGameAudioFocus();
            else abandonGameAudioFocus();
        });
    }

    @Override
    protected void onResume() {
        super.onResume();
        resumed = true;
        requestGameAudioFocus();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) requestGameAudioFocus();
    }

    @Override
    protected void onPause() {
        resumed = false;
        abandonGameAudioFocus();
        super.onPause();
    }

    private void requestGameAudioFocus() {
        if (!resumed || !audioWanted || focusRequest != null) return;
        audioManager = (AudioManager) getSystemService(Context.AUDIO_SERVICE);
        if (audioManager == null) return;

        int generation = ++requestGeneration;
        focusRequest = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                .setAudioAttributes(new AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_GAME)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                        .build())
                .setAcceptsDelayedFocusGain(true)
                .setOnAudioFocusChangeListener(change -> onGameAudioFocusChanged(generation, change))
                .build();
        int result = audioManager.requestAudioFocus(focusRequest);
        nativeSetAudioFocusAllowed(result == AudioManager.AUDIOFOCUS_REQUEST_GRANTED);
        if (result == AudioManager.AUDIOFOCUS_REQUEST_FAILED) {
            focusRequest = null;
            ++requestGeneration;
        }
    }

    private void onGameAudioFocusChanged(int generation, int change) {
        if (generation != requestGeneration || focusRequest == null) return;
        if (change == AudioManager.AUDIOFOCUS_LOSS) {
            abandonGameAudioFocus();
        } else {
            nativeSetAudioFocusAllowed(change == AudioManager.AUDIOFOCUS_GAIN);
        }
    }

    private void abandonGameAudioFocus() {
        if (focusRequest == null) return;
        ++requestGeneration;
        AudioFocusRequest request = focusRequest;
        focusRequest = null;
        nativeSetAudioFocusAllowed(false);
        audioManager.abandonAudioFocusRequest(request);
    }
}
