#include "host_audio.h"
#include "app/runtime_log.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "snesrecomp/game/runtime.h"
#ifdef __ANDROID__
#include "platform/android/android_platform.h"
#endif

enum {
  kAudioChannelCount = 2,
  kAudioBytesPerSample = sizeof(int16_t),
  kAudioBytesPerFrame = kAudioChannelCount * kAudioBytesPerSample,
  kAudioCallbackChunkFrameCapacity = 2048,
  kDefaultConfiguredBufferFrames = 2048,
  kMinimumReportedFrequencyHz = 8000,
  kMaximumReportedFrequencyHz = 384000,
  kFullVolumePercent = 100,
  kBufferFramesHintCapacity = 16,
  kCallbackReportIntervalMs = 5000,
};

static SDL_Mutex *s_audio_mutex;
static SDL_AtomicInt s_output_enabled;
static SDL_AtomicInt s_master_volume_percent;
static SDL_AtomicInt s_rejected_chunk_count;
static SDL_AtomicInt s_callback_count;
static SDL_AtomicInt s_callback_over_budget;
static SDL_AtomicInt s_callback_peak_us;
static SDL_AudioStream *s_audio_stream;
static SDL_ThreadID s_game_thread_id;
static int s_requested_frequency_hz;
static int s_requested_buffer_frames;
static bool s_audio_open;
static bool s_host_paused;
static bool s_callback_profile_enabled;
static uint64_t s_next_callback_report_ms;
static int s_stream_frequency_hz;

static int ClampVolumePercent(int volume_percent) {
  if (volume_percent < 0) return 0;
  if (volume_percent > kFullVolumePercent) return kFullVolumePercent;
  return volume_percent;
}

void RtlApuLock(void) {
  if (!s_audio_mutex) return;
  if (RtlApuProfileIsEnabled()) {
    if (SDL_TryLockMutex(s_audio_mutex)) return;
    const uint64_t wait_start_ns = SDL_GetTicksNS();
    SDL_LockMutex(s_audio_mutex);
    const uint64_t wait_duration_ns =
        SDL_GetTicksNS() - wait_start_ns;
    if (s_game_thread_id != 0 &&
        SDL_GetCurrentThreadID() == s_game_thread_id) {
      RtlApuProfileRecordHostWait(wait_duration_ns, true);
    } else {
      RtlApuProfileRecordHostWait(wait_duration_ns, false);
    }
    return;
  }
  SDL_LockMutex(s_audio_mutex);
}

void RtlApuUnlock(void) {
  if (s_audio_mutex) SDL_UnlockMutex(s_audio_mutex);
}

static void RecordCallbackDuration(uint64_t start_ns, int requested_bytes) {
  const uint64_t elapsed_ns = SDL_GetTicksNS() - start_ns;
  const uint64_t frames = (uint64_t)requested_bytes / kAudioBytesPerFrame;
  const uint64_t budget_ns = frames * SDL_NS_PER_SECOND / s_stream_frequency_hz;
  const int elapsed_us = (int)SDL_min(elapsed_ns / 1000u, (uint64_t)SDL_MAX_SINT32);
  int peak_us = SDL_GetAtomicInt(&s_callback_peak_us);
  while (elapsed_us > peak_us &&
         !SDL_CompareAndSwapAtomicInt(&s_callback_peak_us, peak_us, elapsed_us)) {
    peak_us = SDL_GetAtomicInt(&s_callback_peak_us);
  }
  if (budget_ns != 0 && elapsed_ns > budget_ns)
    SDL_AddAtomicInt(&s_callback_over_budget, 1);
  SDL_AddAtomicInt(&s_callback_count, 1);
}

/* SDL asks for bytes in the stream's input format: signed 16-bit stereo. */
static void SDLCALL AudioCallback(void *userdata, SDL_AudioStream *stream,
                                  int additional_bytes, int total_bytes) {
  (void)userdata;
  if (additional_bytes <= 0 || !s_audio_mutex) return;
  const uint64_t start_ns = s_callback_profile_enabled ? SDL_GetTicksNS() : 0;

  int16_t audio_chunk[kAudioCallbackChunkFrameCapacity * kAudioChannelCount];

  const int volume_percent =
      SDL_GetAtomicInt(&s_master_volume_percent);
  bool output_enabled = SDL_GetAtomicInt(&s_output_enabled) != 0;
#ifdef __ANDROID__
  output_enabled = output_enabled && AndroidPlatform_AudioFocusAllowsOutput();
#endif
  int remaining_bytes = additional_bytes;
  while (remaining_bytes > 0) {
    const int chunk_bytes =
        remaining_bytes < (int)sizeof(audio_chunk)
            ? remaining_bytes
            : (int)sizeof(audio_chunk);
    RtlRenderAudio(audio_chunk, chunk_bytes / kAudioBytesPerFrame,
                   kAudioChannelCount);
    /* "Enable audio" is an output mute, not a transport pause. Keep rendering
     * while muted so authentic SPC, replacement OGG, and MSU cursors all
     * advance together; silence only the completed mix sent to SDL. */
    if (!output_enabled) {
      memset(audio_chunk, 0, (size_t)chunk_bytes);
    } else if (volume_percent != kFullVolumePercent) {
      const int sample_count = chunk_bytes / kAudioBytesPerSample;
      for (int sample_index = 0; sample_index < sample_count; sample_index++) {
        audio_chunk[sample_index] =
            (int16_t)(((int32_t)audio_chunk[sample_index] * volume_percent) /
                      kFullVolumePercent);
      }
    }
    if (!SDL_PutAudioStreamData(stream, audio_chunk, chunk_bytes))
      SDL_AddAtomicInt(&s_rejected_chunk_count, 1);
    remaining_bytes -= chunk_bytes;
  }
  if (s_callback_profile_enabled) RecordCallbackDuration(start_ns, total_bytes);
}

static void SetAudioBufferHint(int preferred_frequency_hz) {
  if (s_requested_buffer_frames <= 0) return;
  int frames = s_requested_buffer_frames;
  /* The default represents roughly 46 ms at 44.1 kHz. Scale it to retain its
   * latency meaning at higher device rates. Other frame counts stay exact. */
  if (frames == kDefaultConfiguredBufferFrames && preferred_frequency_hz > 0) {
    frames = (int)((int64_t)frames * preferred_frequency_hz /
                   kHostAudioMinimumOutputFrequencyHz);
  }
  char hint[kBufferFramesHintCapacity];
  snprintf(hint, sizeof(hint), "%d", frames);
  SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, hint);
}

static bool OpenAudioStream(void) {
  if (s_audio_open) return true;

  SDL_AudioSpec requested_spec = {0};
  int sdl_preferred_frequency_hz = 0;
  SDL_AudioSpec preferred_spec = {0};
  if (SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
                               &preferred_spec, NULL) &&
      preferred_spec.freq >= kMinimumReportedFrequencyHz &&
      preferred_spec.freq <= kMaximumReportedFrequencyHz) {
    sdl_preferred_frequency_hz = preferred_spec.freq;
  }

  requested_spec.freq =
      s_requested_frequency_hz > 0
          ? s_requested_frequency_hz
          : sdl_preferred_frequency_hz > 0
                ? sdl_preferred_frequency_hz
                : kHostAudioMinimumOutputFrequencyHz;
  if (requested_spec.freq < kHostAudioMinimumOutputFrequencyHz) {
    RuntimeLog_Printf("[audio] requested %d Hz is below SDL's %d device minimum; "
            "using %d (the setting cannot lower it)\n",
            requested_spec.freq, kHostAudioMinimumOutputFrequencyHz,
            kHostAudioMinimumOutputFrequencyHz);
    requested_spec.freq = kHostAudioMinimumOutputFrequencyHz;
  }
  requested_spec.format = SDL_AUDIO_S16;
  requested_spec.channels = kAudioChannelCount;

  int buffer_frequency_hz = sdl_preferred_frequency_hz;
#ifdef __ANDROID__
  SDL_SetHintWithPriority(SDL_HINT_AUDIO_DEVICE_STREAM_ROLE, "Game", SDL_HINT_DEFAULT);
  const int fallback_frequency_hz = requested_spec.freq;
  if (s_requested_frequency_hz <= 0) {
    /* SDL's unopened Android device can still advertise its generic default.
     * AudioManager reports the rate to prefer for the platform output. */
    const int android_rate = AndroidPlatform_PreferredAudioSampleRate();
    if (android_rate >= kHostAudioMinimumOutputFrequencyHz &&
        android_rate <= kMaximumReportedFrequencyHz) {
      requested_spec.freq = android_rate;
      buffer_frequency_hz = android_rate;
    }
  }
#endif

  SetAudioBufferHint(buffer_frequency_hz);
  s_audio_stream = SDL_OpenAudioDeviceStream(
      SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &requested_spec, AudioCallback, NULL);
#ifdef __ANDROID__
  if (!s_audio_stream && requested_spec.freq != fallback_frequency_hz) {
    RuntimeLog_Printf("[audio] Android preferred rate %d Hz unavailable: %s\n",
                      requested_spec.freq, SDL_GetError());
    requested_spec.freq = fallback_frequency_hz;
    SetAudioBufferHint(sdl_preferred_frequency_hz);
    s_audio_stream = SDL_OpenAudioDeviceStream(
        SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &requested_spec, AudioCallback, NULL);
  }
#endif
  if (!s_audio_stream) {
    RuntimeLog_Printf("SDL_OpenAudioDeviceStream failed: %s\n", SDL_GetError());
    return false;
  }

  /* The callback produces the stream input rate. SDL owns any subsequent
   * conversion to the physical device's native rate. */
  RtlSetAudioOutputRate(requested_spec.freq);
  s_stream_frequency_hz = requested_spec.freq;

  SDL_AudioSpec device_spec = requested_spec;
  int actual_device_buffer_frames = 0;
  if (!SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(s_audio_stream),
                                &device_spec,
                                &actual_device_buffer_frames)) {
    RuntimeLog_Printf("[audio] SDL_GetAudioDeviceFormat failed: %s "
            "(device rate/buffer diagnostic unavailable)\n",
            SDL_GetError());
  }
  RuntimeLog_Printf("[audio] stream input %d Hz, device %d Hz %d-frame buffer "
          "(requested %d frames)\n",
          requested_spec.freq, device_spec.freq, actual_device_buffer_frames,
          s_requested_buffer_frames);
  s_audio_open = true;
  return true;
}

bool HostAudio_Init(int requested_frequency_hz, int requested_buffer_frames,
                    int master_volume_percent, bool enabled) {
  s_requested_frequency_hz = requested_frequency_hz;
  s_requested_buffer_frames = requested_buffer_frames;
  SDL_SetAtomicInt(&s_output_enabled, 0);
  s_host_paused = false;
  const char *profile = SDL_getenv("AR_AUDIO_CALLBACK_PROFILE");
  s_callback_profile_enabled = profile && SDL_strcmp(profile, "1") == 0;
  s_next_callback_report_ms = SDL_GetTicks() + kCallbackReportIntervalMs;
  SDL_SetAtomicInt(&s_callback_count, 0);
  SDL_SetAtomicInt(&s_callback_over_budget, 0);
  SDL_SetAtomicInt(&s_callback_peak_us, 0);
  HostAudio_SetMasterVolumePercent(master_volume_percent);

  s_audio_mutex = SDL_CreateMutex();
  if (!s_audio_mutex) {
    RuntimeLog_Printf("[audio] SDL_CreateMutex failed: %s\n", SDL_GetError());
    return false;
  }
  s_game_thread_id = SDL_GetCurrentThreadID();
  return HostAudio_SetEnabled(enabled);
}

static bool ApplyHostPauseState(void) {
  if (!s_audio_mutex) return false;
  if (!s_host_paused) {
    if (!OpenAudioStream()) return false;
#ifdef __ANDROID__
    AndroidPlatform_SetAudioFocusWanted(SDL_GetAtomicInt(&s_output_enabled) != 0);
#endif
    if (!SDL_ResumeAudioStreamDevice(s_audio_stream)) {
#ifdef __ANDROID__
      AndroidPlatform_SetAudioFocusWanted(false);
#endif
      RuntimeLog_Printf("[audio] resume failed: %s\n", SDL_GetError());
      return false;
    }
  } else if (s_audio_open &&
             !SDL_PauseAudioStreamDevice(s_audio_stream)) {
    RuntimeLog_Printf("[audio] pause failed: %s\n", SDL_GetError());
    return false;
  }
  return true;
}

bool HostAudio_SetEnabled(bool enabled) {
  SDL_SetAtomicInt(&s_output_enabled, enabled ? 1 : 0);
  if (!s_audio_open) return ApplyHostPauseState();
#ifdef __ANDROID__
  if (!enabled || !s_host_paused) AndroidPlatform_SetAudioFocusWanted(enabled);
#endif
  return true;
}

bool HostAudio_SetHostPaused(bool paused) {
  if (s_host_paused == paused) return true;
  s_host_paused = paused;
  return ApplyHostPauseState();
}

void HostAudio_SetMasterVolumePercent(int master_volume_percent) {
  SDL_SetAtomicInt(&s_master_volume_percent,
                   ClampVolumePercent(master_volume_percent));
}

int HostAudio_TakeRejectedChunkCount(void) {
  return SDL_SetAtomicInt(&s_rejected_chunk_count, 0);
}

void HostAudio_ReportCallbackTiming(void) {
  if (!s_callback_profile_enabled) return;
  const uint64_t now_ms = SDL_GetTicks();
  if (now_ms < s_next_callback_report_ms) return;
  s_next_callback_report_ms = now_ms + kCallbackReportIntervalMs;

  const int count = SDL_SetAtomicInt(&s_callback_count, 0);
  const int over_budget = SDL_SetAtomicInt(&s_callback_over_budget, 0);
  const int peak_us = SDL_SetAtomicInt(&s_callback_peak_us, 0);
  if (count != 0 || over_budget != 0 || peak_us != 0) {
    RuntimeLog_Printf("[audio-callback] callbacks=%d over-request-duration=%d peak-us=%d\n",
                      count, over_budget, peak_us);
  }
}

void HostAudio_Shutdown(void) {
#ifdef __ANDROID__
  AndroidPlatform_SetAudioFocusWanted(false);
#endif
  if (s_audio_stream) SDL_DestroyAudioStream(s_audio_stream);
  if (s_audio_mutex) SDL_DestroyMutex(s_audio_mutex);
  s_audio_stream = NULL;
  s_audio_mutex = NULL;
  s_game_thread_id = 0;
  s_audio_open = false;
  SDL_SetAtomicInt(&s_output_enabled, 0);
  s_host_paused = false;
  s_callback_profile_enabled = false;
}
