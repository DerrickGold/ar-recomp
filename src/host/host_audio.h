#ifndef AR_HOST_AUDIO_H
#define AR_HOST_AUDIO_H
/* HostAudio: the SDL audio stream that carries the authentic SPC output and
 * replacement music. Opens it at the requested rate and buffer size, and mutes
 * or pauses the final output without desynchronizing playback cursors.
 * Phase: host (main thread; SDL runs the stream on its audio thread).
 * Tests: tests/host_audio_pause_test.c */

#include <stdbool.h>

enum {
  /* SDL may report unusual native rates, but the replacement mixer and device
   * buffer policy require at least CD-quality output. This is also the safe
   * fallback before SDL has published its actual stream rate. */
  kHostAudioMinimumOutputFrequencyHz = 44100,
};

/* Initialize host-audio synchronization and open the SDL stream. `enabled`
 * controls whether the completed mix is audible; rendering continues silently
 * while disabled so authentic and host-streamed audio timelines stay aligned.
 * The requested frequency and buffer size are restart-class settings and
 * remain fixed until HostAudio_Shutdown. False means the selected audio
 * contract could not be created; callers must stop the session rather than
 * continue with missing or desynchronised sound. */
bool HostAudio_Init(int requested_frequency_hz, int requested_buffer_frames,
                    int master_volume_percent, bool enabled);

void HostAudio_Shutdown(void);
/* Mute/unmute the final mixed output without pausing any playback cursor. */
bool HostAudio_SetEnabled(bool enabled);
/* Host-owned pause (P, inspector pause, or settings overlay). This gates the
 * SDL stream device itself, so authentic SPC music, SFX, replacement music,
 * and their playback cursors all stop together. It is independent of the
 * user's output-mute setting; rendering resumes when the host pause clears,
 * either audibly or silently according to that setting. */
bool HostAudio_SetHostPaused(bool paused);
void HostAudio_SetMasterVolumePercent(int master_volume_percent);

/* Atomically drain the number of callback chunks rejected by SDL since the
 * previous call. Reporting stays on the main thread to avoid audio underruns. */
int HostAudio_TakeRejectedChunkCount(void);

/* Report callback timing on the game thread when AR_AUDIO_CALLBACK_PROFILE=1.
 * The request duration is a budget estimate, separate from device underruns. */
void HostAudio_ReportCallbackTiming(void);

/* Runtime APU synchronization seam used by the recompiled game and audio-side
 * replacement systems. These remain no-ops until HostAudio_Init succeeds. */
void RtlApuLock(void);
void RtlApuUnlock(void);

#endif /* AR_HOST_AUDIO_H */
