#ifndef AR_ANDROID_PLATFORM_H
#define AR_ANDROID_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>

/* Android has no desktop launcher to choose the data root or pass the ROM.
 * The APK carries the player's ROM and seed data under assets/, listed in
 * android-assets.txt. This selects the app's external files directory
 * (visible over USB, no storage permission needed), copies the listed assets
 * there when the APK's stamp changes, publishes AR_USER_DATA_DIR and returns
 * the absolute ROM path. Must run before SDL_Init and any file IO.
 *
 * A game built on the phone by the Android Builder app is loaded with
 * AR_ANDROID_DATA_ROOT (and optionally AR_ANDROID_ROM) in the environment;
 * that folder is used as is and no APK assets are copied. */
bool AndroidPlatform_PrepareStorage(char *rom_path, size_t rom_path_size);

/* SDLActivity calls SDL_main on a Java thread with ART's default ~1 MB stack.
 * Desktop main threads get 8 MB, and the game's deepest paths (the world-map
 * terrain prior alone reserves ~146 KB) are sized against that. Runs `entry`
 * on a native thread with a desktop-sized stack and returns its result. SDL
 * treats the thread that initializes video as its main thread off Apple
 * platforms, and attaches new threads to the JVM on first use. */
int AndroidPlatform_RunWithDesktopStack(int (*entry)(int, char **), int argc,
                                        char **argv);

/* A short system tap for an on-screen button press. The activity's
 * touchFeedback() uses Android's own keypress feedback, so the phone's touch
 * feedback setting turns it off. Called from the input thread; a no-op when
 * the activity has no such method. */
void AndroidPlatform_TouchFeedback(void);

/* Android's preferred low-latency output sample rate, or zero if unavailable. */
int AndroidPlatform_PreferredAudioSampleRate(void);

/* Request focus on the Android UI thread. The audio thread only reads the
 * resulting output gate, so an interruption leaves the audio clocks running. */
void AndroidPlatform_SetAudioFocusWanted(bool wanted);
bool AndroidPlatform_AudioFocusAllowsOutput(void);

/* The Android display mode preference is independent of the renderer's Vsync.
 * A zero preference lets Android pick. The query returns the active millihertz
 * and lists the whole-Hz choices at the current display resolution. */
void AndroidPlatform_SetDisplayRefreshRate(int hz);
int AndroidPlatform_GetDisplayRefreshRates(int *rates, size_t capacity,
                                           size_t *count);
bool AndroidPlatform_IsDisplayRefreshEvent(unsigned event_type);

#endif /* AR_ANDROID_PLATFORM_H */
