/* FAT persistence for the experimental NDS host. */
#if ARDS_FAT_SAVES
#include <errno.h>
#include <fat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "fat_save.h"

#include "host/atomic_replace.h"
#include "save/save_system.h"
#include "snesrecomp/support/utf8_fs.h"

static const char kLegacyDirectory[] = "fat:/actraiser";
static const char kLegacySave[] = "fat:/actraiser/save.srm";

static bool Fail(SaveError *error, const char *message) {
  if (error) snprintf(error->message, sizeof(error->message), "%s", message);
  return false;
}

static void NativeSidecar(char *out, size_t out_size, const char *path,
                          const char *extension) {
  const char *dot = strrchr(path, '.');
  const int stem = dot ? (int)(dot - path) : (int)strlen(path);
  snprintf(out, out_size, "%.*s.%s", stem, path, extension);
}

bool ActRaiserDs_MountFatSave(const char *launch_path,
                             char native[kHostPathCapacity], char ini[kHostPathCapacity]) {
  if (!fatInit(2, false)) return false;
  if (launch_path && strlen(launch_path) < kHostPathCapacity) {
    NativeSidecar(native, kHostPathCapacity, launch_path, "srm");
    NativeSidecar(ini, kHostPathCapacity, launch_path, "ini");
    return true;
  }
  if (mkdir(kLegacyDirectory, 0777) != 0) {
    struct stat info;
    if (errno != EEXIST || stat(kLegacyDirectory, &info) != 0 || !S_ISDIR(info.st_mode))
      return false;
  }
  snprintf(native, kHostPathCapacity, "%s", kLegacySave);
  NativeSidecar(ini, kHostPathCapacity, native, "ini");
  return true;
}

static bool WriteNative(void *context, const char *path, const uint8_t *image,
                        bool has_previous_save, SaveError *error) {
  (void)context;
  char candidate[kHostPathCapacity], backup[kHostPathCapacity];
  NativeSidecar(candidate, sizeof(candidate), path, "new");
  NativeSidecar(backup, sizeof(backup), path, "bak");
  FILE *file = sr_fopen(candidate, "wb");
  if (!file) return Fail(error, "cannot open the battery save candidate");
  bool synced = fwrite(image, 1, kActRaiserSramSize, file) == kActRaiserSramSize &&
      fflush(file) == 0 && fsync(fileno(file)) == 0;
  if (fclose(file) != 0) synced = false;
  if (!synced) return Fail(error, "cannot sync the battery save candidate");
  {
    uint8_t check[kActRaiserSramSize];
    if (!Save_LoadFile(kSaveFileFormat_NativeSrm, candidate, check, error)) return false;
    if (memcmp(check, image, sizeof(check)))
      return Fail(error, "battery save candidate verification failed");
  }

  bool rotated = false;
  if (has_previous_save) {
    if ((sr_remove(backup) && errno != ENOENT) || !AtomicReplaceFile(path, backup)) {
      sr_remove(candidate);
      return Fail(error, "cannot preserve the previous battery save");
    }
    rotated = true;
    AtomicReplace_SyncContainingDirectory(path);
  }
  if (!AtomicReplaceFile(candidate, path)) {
    if (rotated) (void)AtomicReplaceFile(backup, path);
    sr_remove(candidate);
    return Fail(error, "cannot publish the battery save");
  }
  AtomicReplace_SyncContainingDirectory(path);
  return true;
}

static bool RecoverNative(void *context, const char *path, SaveError *error) {
  (void)context;
  char backup[kHostPathCapacity];
  NativeSidecar(backup, sizeof(backup), path, "bak");
  const char *source = backup;
  FILE *probe = sr_fopen(source, "rb");
  if (!probe) {
    if (errno != ENOENT) return Fail(error, "cannot inspect the battery save backup");
    if (strncmp(path, "fat:/", 5) != 0) return true;
    source = kLegacySave;
    probe = sr_fopen(source, "rb");
    if (!probe) return errno == ENOENT || Fail(error, "cannot inspect the previous battery save");
  }
  fclose(probe);

  uint8_t *image = malloc(kActRaiserSramSize);
  if (!image) return Fail(error, "cannot allocate battery save recovery buffer");
  const bool valid = Save_LoadFile(kSaveFileFormat_NativeSrm, source, image, error);
  // Copy an old save into the launch directory using the normal verified writer.
  // Keep the original at its old location for older cartridges.
  if (source == kLegacySave) {
    const bool copied = valid && WriteNative(context, path, image, false, error);
    free(image);
    return copied;
  }
  free(image);
  if (!valid) return false;
  if (!AtomicReplaceFile(backup, path)) return Fail(error, "cannot recover the battery save");
  AtomicReplace_SyncContainingDirectory(path);
  return true;
}

void ActRaiserDs_BindFatSave(void) {
  const SaveStorageHooks hooks = {
      .write_native = WriteNative,
      .recover_native = RecoverNative,
  };
  SaveSystem_SetStorageHooks(&hooks);
}
#endif
