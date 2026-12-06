#include "platform/android/android_platform.h"

#ifdef __ANDROID__

#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <SDL3/SDL.h>

#if defined(__aarch64__)
/* Zig's compiler runtime can supply scalar memory routines alongside its
 * arithmetic builtins. Bind these private forwards to Bionic's versioned
 * entry points so the game uses Android's optimized ARM64 implementations. */
extern void *ar_bionic_memset(void *dst, int value, size_t size);
extern void *ar_bionic_memcpy(void *dst, const void *src, size_t size);
extern int ar_bionic_memcmp(const void *left, const void *right, size_t size);
__asm__(".symver ar_bionic_memset,memset@LIBC");
__asm__(".symver ar_bionic_memcpy,memcpy@LIBC");
__asm__(".symver ar_bionic_memcmp,memcmp@LIBC");

__attribute__((visibility("hidden")))
void *memset(void *dst, int value, size_t size) {
  return ar_bionic_memset(dst, value, size);
}

__attribute__((visibility("hidden")))
void *memcpy(void *dst, const void *src, size_t size) {
  return ar_bionic_memcpy(dst, src, size);
}

__attribute__((visibility("hidden")))
int memcmp(const void *left, const void *right, size_t size) {
  return ar_bionic_memcmp(left, right, size);
}
#endif

static const char kLogTag[] = "ActRaiser";
static const char kAssetList[] = "android-assets.txt";
static const char kStampFile[] = ".android-assets-stamp";
static SDL_AtomicInt s_audio_focus_muted;
static bool s_audio_focus_wanted;

JNIEXPORT void JNICALL
Java_io_github_derrickgold_arrecomp_GameAudioActivity_nativeSetAudioFocusAllowed(
    JNIEnv *env, jclass activity_class, jboolean allowed) {
  (void)env;
  (void)activity_class;
  const int muted = allowed ? 0 : 1;
  if (SDL_SetAtomicInt(&s_audio_focus_muted, muted) != muted) {
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "[audio-focus] output %s",
                        allowed ? "allowed" : "muted");
  }
}

void AndroidPlatform_SetAudioFocusWanted(bool wanted) {
  if (s_audio_focus_wanted == wanted) return;
  JNIEnv *env = SDL_GetAndroidJNIEnv();
  if (!env) return;
  jobject activity = SDL_GetAndroidActivity();
  if (!activity) return;
  jclass type = (*env)->GetObjectClass(env, activity);
  jmethodID set_active = type
      ? (*env)->GetMethodID(env, type, "setGameAudioActive", "(Z)V") : NULL;
  if (set_active) {
    /* Keep the stream silent while Android processes the request. */
    SDL_SetAtomicInt(&s_audio_focus_muted, 1);
    (*env)->CallVoidMethod(env, activity, set_active, wanted ? JNI_TRUE : JNI_FALSE);
  }
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    /* Older Builder versions may not expose this method. */
    if (!set_active) SDL_SetAtomicInt(&s_audio_focus_muted, 0);
  } else if (set_active) {
    s_audio_focus_wanted = wanted;
  }
  if (type) (*env)->DeleteLocalRef(env, type);
  (*env)->DeleteLocalRef(env, activity);
}

bool AndroidPlatform_AudioFocusAllowsOutput(void) {
  return SDL_GetAtomicInt(&s_audio_focus_muted) == 0;
}

static Uint32 s_display_refresh_event;

JNIEXPORT void JNICALL
Java_io_github_derrickgold_arrecomp_GameDisplayActivity_nativeDisplayRefreshChanged(
    JNIEnv *env, jclass activity_class, jint event_type) {
  (void)env;
  (void)activity_class;
  SDL_Event event = {.type = (Uint32)event_type};
  SDL_PushEvent(&event);
}

bool AndroidPlatform_IsDisplayRefreshEvent(unsigned event_type) {
  return s_display_refresh_event != 0 && event_type == s_display_refresh_event;
}

void AndroidPlatform_SetDisplayRefreshRate(int hz) {
  JNIEnv *env = SDL_GetAndroidJNIEnv();
  if (!env || (*env)->PushLocalFrame(env, 4) < 0) return;
  jobject activity = SDL_GetAndroidActivity();
  jclass type = activity ? (*env)->GetObjectClass(env, activity) : NULL;
  jmethodID set_rate = type ? (*env)->GetMethodID(
      env, type, "setGameDisplayRefreshRate", "(II)V") : NULL;
  if (set_rate) {
    if (!s_display_refresh_event) s_display_refresh_event = SDL_RegisterEvents(1);
    if (s_display_refresh_event)
      (*env)->CallVoidMethod(env, activity, set_rate,
                            (jint)hz, (jint)s_display_refresh_event);
  }
  /* A game built with an older Builder may have no display bridge. */
  if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
  (*env)->PopLocalFrame(env, NULL);
}

int AndroidPlatform_GetDisplayRefreshRates(int *rates, size_t capacity,
                                           size_t *count) {
  *count = 0;
  JNIEnv *env = SDL_GetAndroidJNIEnv();
  if (!env || (*env)->PushLocalFrame(env, 4) < 0) return 0;
  jobject activity = SDL_GetAndroidActivity();
  jclass type = activity ? (*env)->GetObjectClass(env, activity) : NULL;
  jmethodID get_rates = type ? (*env)->GetMethodID(
      env, type, "getGameDisplayRefreshRates", "()[I") : NULL;
  jintArray array = get_rates
      ? (*env)->CallObjectMethod(env, activity, get_rates) : NULL;
  int active = 0;
  if (array && !(*env)->ExceptionCheck(env)) {
    const jsize length = (*env)->GetArrayLength(env, array);
    if (length > 0) {
      jint millihz = 0;
      (*env)->GetIntArrayRegion(env, array, 0, 1, &millihz);
      size_t available = (size_t)length - 1;
      if (available > capacity) available = capacity;
      if (available > 0)
        (*env)->GetIntArrayRegion(env, array, 1, (jsize)available, rates);
      if (!(*env)->ExceptionCheck(env)) {
        active = millihz;
        *count = available;
      }
    }
  }
  if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
  (*env)->PopLocalFrame(env, NULL);
  return active;
}

static int ReadPreferredAudioSampleRate(JNIEnv *env) {
  jobject activity = SDL_GetAndroidActivity();
  if (!activity) return 0;
  jclass activity_class = (*env)->GetObjectClass(env, activity);
  if (!activity_class) return 0;
  jmethodID get_service = (*env)->GetMethodID(
      env, activity_class, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
  if (!get_service) return 0;
  jstring service_name = (*env)->NewStringUTF(env, "audio");
  if (!service_name) return 0;
  jobject manager = (*env)->CallObjectMethod(env, activity, get_service, service_name);
  if ((*env)->ExceptionCheck(env) || !manager) return 0;

  jclass manager_class = (*env)->GetObjectClass(env, manager);
  if (!manager_class) return 0;
  jmethodID get_property = (*env)->GetMethodID(
      env, manager_class, "getProperty", "(Ljava/lang/String;)Ljava/lang/String;");
  if (!get_property) return 0;
  jstring key = (*env)->NewStringUTF(env, "android.media.property.OUTPUT_SAMPLE_RATE");
  if (!key) return 0;
  jstring value = (*env)->CallObjectMethod(env, manager, get_property, key);
  if ((*env)->ExceptionCheck(env) || !value) return 0;
  const char *text = (*env)->GetStringUTFChars(env, value, NULL);
  if (!text) return 0;
  char *end = NULL;
  const long rate = strtol(text, &end, 10);
  const int result = end != text && *end == '\0' && rate > 0 && rate <= INT_MAX
      ? (int)rate : 0;
  (*env)->ReleaseStringUTFChars(env, value, text);
  return result;
}

int AndroidPlatform_PreferredAudioSampleRate(void) {
  JNIEnv *env = SDL_GetAndroidJNIEnv();
  if (!env || (*env)->ExceptionCheck(env)) return 0;
  int rate = 0;
  const bool local_frame = (*env)->PushLocalFrame(env, 8) == 0;
  if (local_frame) rate = ReadPreferredAudioSampleRate(env);
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    rate = 0;
  }
  if (local_frame) (*env)->PopLocalFrame(env, NULL);
  return rate;
}

/* Player-owned files are seeded once and never overwritten by a newer APK. */
static bool IsPlayerOwned(const char *path) {
  return !strcmp(path, "config.ini") || !strcmp(path, "settings.ini");
}

static bool MakeParents(const char *path) {
  char buffer[1024];
  if (snprintf(buffer, sizeof buffer, "%s", path) >= (int)sizeof buffer) return false;
  for (char *p = buffer + 1; *p; p++) {
    if (*p != '/') continue;
    *p = 0;
    if (mkdir(buffer, 0755) != 0 && errno != EEXIST) return false;
    *p = '/';
  }
  return true;
}

static bool CopyAsset(const char *relative, const char *destination) {
  size_t size = 0;
  /* A relative SDL path on Android reads the APK's assets/. */
  void *data = SDL_LoadFile(relative, &size);
  if (!data) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "missing APK asset %s: %s",
                        relative, SDL_GetError());
    return false;
  }
  bool ok = MakeParents(destination);
  char temporary[1100];
  snprintf(temporary, sizeof temporary, "%s.part", destination);
  FILE *file = ok ? fopen(temporary, "wb") : NULL;
  ok = file && fwrite(data, 1, size, file) == size;
  if (file) ok = (fclose(file) == 0) && ok;
  ok = ok && rename(temporary, destination) == 0;
  if (!ok) unlink(temporary);
  SDL_free(data);
  return ok;
}

static char *ReadSmallFile(const char *path) {
  FILE *file = fopen(path, "rb");
  if (!file) return NULL;
  char *text = calloc(1, 256);
  if (text) fread(text, 1, 255, file);
  fclose(file);
  return text;
}

static void StartConsoleLogcat(void);

bool AndroidPlatform_PrepareStorage(char *rom_path, size_t rom_path_size) {
  /* Touches drive the on-screen controls; do not also synthesize mouse
   * clicks, which the desktop path uses for camera drags. */
  SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
  /* Follow the phone's rotation, honouring the system rotation lock. Upright
   * play splits the screen between the game and the touch controls. */
  SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight Portrait");
  /* Back opens the in-game menu (host_input.c); never let it end the game. */
  SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
  StartConsoleLogcat();

  /* The Android Builder app builds the game on the phone and loads it from
   * its own data folder, which already holds the ROM and seed data. It names
   * that folder before loading the game; there are no APK assets to copy. */
  const char *builder_root = SDL_getenv_unsafe("AR_ANDROID_DATA_ROOT");
  if (builder_root && *builder_root) {
    if (chdir(builder_root) != 0) {
      __android_log_print(ANDROID_LOG_ERROR, kLogTag, "cannot use data root %s: %s",
                          builder_root, strerror(errno));
      return false;
    }
    __android_log_print(ANDROID_LOG_INFO, kLogTag, "data root %s (Builder)", builder_root);
    if (SDL_setenv_unsafe("AR_USER_DATA_DIR", builder_root, 1) != 0) return false;
    const char *rom = SDL_getenv_unsafe("AR_ANDROID_ROM");
    if (rom && *rom) return snprintf(rom_path, rom_path_size, "%s", rom) < (int)rom_path_size;
    return snprintf(rom_path, rom_path_size, "%s/user-rom.sfc", builder_root) <
           (int)rom_path_size;
  }

  const char *base = SDL_GetAndroidExternalStoragePath();
  if (!base || !*base) base = SDL_GetAndroidInternalStoragePath();
  if (!base || !*base) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "no app storage path: %s",
                        SDL_GetError());
    return false;
  }
  char root[1024];
  snprintf(root, sizeof root, "%s/game", base);
  if (mkdir(root, 0755) != 0 && errno != EEXIST) return false;
  if (chdir(root) != 0) return false;

  size_t list_size = 0;
  char *list = SDL_LoadFile(kAssetList, &list_size);
  if (!list) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag, "APK has no %s", kAssetList);
    return false;
  }
  /* First line: "stamp <id>". The rest: one asset path per line. */
  char *save = NULL;
  char *line = strtok_r(list, "\r\n", &save);
  const char *stamp = line && !strncmp(line, "stamp ", 6) ? line + 6 : "";
  char *installed = ReadSmallFile(kStampFile);
  const bool refresh = !installed || strcmp(installed, stamp) != 0;
  free(installed);
  int copied = 0, failed = 0;
  if (refresh) {
    while ((line = strtok_r(NULL, "\r\n", &save)) != NULL) {
      if (!*line || strstr(line, "..")) continue;
      if (IsPlayerOwned(line) && access(line, F_OK) == 0) continue;
      if (CopyAsset(line, line)) copied++;
      else failed++;
    }
    if (!failed) {
      FILE *file = fopen(kStampFile, "wb");
      if (file) { fputs(stamp, file); fclose(file); }
    }
  }
  __android_log_print(ANDROID_LOG_INFO, kLogTag,
                      "data root %s; assets %s (copied %d, failed %d)", root,
                      refresh ? "refreshed" : "current", copied, failed);
  SDL_free(list);
  if (failed) return false;

  if (SDL_setenv_unsafe("AR_USER_DATA_DIR", root, 1) != 0) return false;
  return snprintf(rom_path, rom_path_size, "%s/user-rom.sfc", root) <
         (int)rom_path_size;
}

enum { kDesktopMainStackBytes = 8 * 1024 * 1024 };

typedef struct StackedEntry {
  int (*entry)(int, char **);
  int argc;
  char **argv;
  int result;
} StackedEntry;

void AndroidPlatform_TouchFeedback(void) {
  static jmethodID s_feedback;
  static bool s_unavailable;
  if (s_unavailable) return;
  JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
  jobject activity = (jobject)SDL_GetAndroidActivity();
  if (env && activity) {
    if (!s_feedback) {
      jclass type = (*env)->GetObjectClass(env, activity);
      s_feedback = (*env)->GetMethodID(env, type, "touchFeedback", "()V");
      (*env)->DeleteLocalRef(env, type);
      if (!s_feedback) {
        (*env)->ExceptionClear(env);
        s_unavailable = true;
      }
    }
    if (s_feedback) {
      (*env)->CallVoidMethod(env, activity, s_feedback);
      if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    }
  }
  if (env && activity) (*env)->DeleteLocalRef(env, activity);
}

static void *RunStackedEntry(void *argument) {
  StackedEntry *call = argument;
  call->result = call->entry(call->argc, call->argv);
  return NULL;
}

int AndroidPlatform_RunWithDesktopStack(int (*entry)(int, char **), int argc,
                                        char **argv) {
  StackedEntry call = {entry, argc, argv, 1};
  pthread_attr_t attributes;
  pthread_t thread;
  if (pthread_attr_init(&attributes) != 0 ||
      pthread_attr_setstacksize(&attributes, kDesktopMainStackBytes) != 0 ||
      pthread_create(&thread, &attributes, RunStackedEntry, &call) != 0) {
    __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                        "could not start the game thread; running on SDLThread");
    return entry(argc, argv);
  }
  pthread_attr_destroy(&attributes);
  pthread_join(thread, NULL);
  return call.result;
}

static void *ConsoleLogcatThread(void *argument) {
  const int fd = (int)(intptr_t)argument;
  char buffer[2048];
  size_t used = 0;
  for (;;) {
    const ssize_t n = read(fd, buffer + used, sizeof(buffer) - 1 - used);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    used += (size_t)n;
    buffer[used] = 0;
    char *start = buffer;
    char *newline;
    while ((newline = strchr(start, '\n')) != NULL) {
      *newline = 0;
      __android_log_write(ANDROID_LOG_INFO, kLogTag, start);
      start = newline + 1;
    }
    used = strlen(start);
    if (used == sizeof(buffer) - 1) {
      __android_log_write(ANDROID_LOG_INFO, kLogTag, start);
      used = 0;
    } else {
      memmove(buffer, start, used + 1);
    }
  }
  if (used) __android_log_write(ANDROID_LOG_INFO, kLogTag, buffer);
  close(fd);
  return NULL;
}

static void StartConsoleLogcat(void) {
  static bool started;
  if (started) return;
  int fds[2];
  if (pipe(fds) != 0) return;
  pthread_t thread;
  if (fcntl(fds[1], F_SETFL, O_NONBLOCK) < 0 ||
      pthread_create(&thread, NULL, ConsoleLogcatThread, (void *)(intptr_t)fds[0]) != 0) {
    close(fds[0]);
    close(fds[1]);
    return;
  }
  pthread_detach(thread);
  started = true;
  dup2(fds[1], STDOUT_FILENO);
  dup2(fds[1], STDERR_FILENO);
  close(fds[1]);
}

#endif /* __ANDROID__ */
