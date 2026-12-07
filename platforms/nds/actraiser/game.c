// ActRaiser on snes-ds: the game's descriptor (snesds.h) and the host setup the desktop's
// game_session.c does: power-on fills, the battery save, the regional campaign, plus the
// test hooks that replay desktop input recordings and warp to a level.
#include <nds.h>
#if ARDS_FAT_SAVES
#include <errno.h>
#include <fat.h>
#include <sys/stat.h>
void ActRaiserDs_BindFatSave(void);
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "actraiser/actraiser_rtl.h"
#include "actraiser/regional/actraiser_regional_runtime.h"
#include "actraiser_game.h"
#include "constants.h"
#include "host/host_ppu_output.h"
#include "save/save_system.h"
#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game/runtime.h"
#include "snesds.h"

void ActRaiser_DsSpcPortWrite(Apu *apu, uint8_t port, uint8_t value);  // spc_policy.c
const uint8_t *ActRaiser_DsSoftwareFrame(size_t *pitch);              // ppu_output.c

// An optional desktop input recording packed as nitro:/replay.rec (the legacy .rec format:
// 8-byte records {game frame, pad bits}, keyed by the game's frame counter at $88), played
// with its matching save to reach a scene deterministically, e.g. saves/legacy/fillmore-act.
static uint32_t *s_replay;
static unsigned s_replay_last;
typedef struct ReplayFrame { uint32_t frame, pad; } ReplayFrame;
static struct {
    FILE *file;
    ReplayFrame next;
    ReplayFrame current;
    bool next_valid;
    bool current_valid;
} s_replay_stream;

static bool ReadReplayFrame(FILE *file, ReplayFrame *record)
{
    while (fread(record, sizeof *record, 1, file) == 1) {
        if (record->frame <= s_replay_last) return true;
    }
    return false;
}

static void LoadReplay(void)
{
    FILE *f = fopen("nitro:/replay.rec", "rb");
    if (!f) return;
    ReplayFrame record;
    unsigned n = 0;
    while (fread(&record, sizeof record, 1, f) == 1) {
        if (record.frame < 65536u) {
            s_replay_last = record.frame;
            ++n;
        }
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return;
    }
    unsigned previous = 0;
    bool ordered = true;
    while (ReadReplayFrame(f, &record)) {
        if (record.frame < previous) { ordered = false; break; }
        previous = record.frame;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return;
    }
    if (ordered) {
        s_replay_stream.file = f;
        s_replay_stream.next_valid = ReadReplayFrame(f, &s_replay_stream.next);
    } else {
        /* Legacy recordings can revisit a frame. Preserve the last record
         * for each key even when the keys are out of order. */
        s_replay = calloc(s_replay_last + 1u, sizeof *s_replay);
        while (s_replay && ReadReplayFrame(f, &record)) s_replay[record.frame] = record.pad;
        fclose(f);
    }
    printf("replay.rec: %u records, last gf %u\n", n, s_replay_last);
}

static uint32_t ReplayPad(unsigned frame)
{
    if (s_replay) return s_replay[frame];
    if (s_replay_stream.current_valid && s_replay_stream.current.frame == frame)
        return s_replay_stream.current.pad;
    if (s_replay_stream.current_valid && s_replay_stream.current.frame > frame) {
        s_replay_stream.next_valid = fseek(s_replay_stream.file, 0, SEEK_SET) == 0 &&
            ReadReplayFrame(s_replay_stream.file, &s_replay_stream.next);
    }
    uint32_t pad = 0;
    while (s_replay_stream.next_valid && s_replay_stream.next.frame <= frame) {
        if (s_replay_stream.next.frame == frame) pad = s_replay_stream.next.pad;
        s_replay_stream.next_valid = ReadReplayFrame(s_replay_stream.file, &s_replay_stream.next);
    }
    s_replay_stream.current = (ReplayFrame){frame, pad};
    s_replay_stream.current_valid = true;
    return pad;
}

#ifdef ARDS_WARP
static uint16_t *s_post;  // nitro:/post.rec, see Pad
static unsigned s_post_len;
#ifdef ARDS_RECORD
uint16_t g_ards_record[32768];  // ~9 minutes
uint32_t g_ards_record_len;
#endif
static void LoadPost(void)
{
    FILE *f = fopen("nitro:/post.rec", "rb");
    if (!f) return;
    const long bytes = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (bytes > 0 && fseek(f, 0, SEEK_SET) == 0) {
        const size_t frames = (size_t)bytes / sizeof *s_post;
        const size_t limit = frames < 32768u ? frames : 32768u;
        s_post = malloc(limit * sizeof *s_post);
        s_post_len = s_post ? (unsigned)fread(s_post, sizeof *s_post, limit, f) : 0;
    }
    fclose(f);
    printf("post-warp replay: %u frames\n", s_post_len);
}
#endif

// Regional campaign identity (a version-4 UUID per new game). The desktop reads
// /dev/urandom; here a fixed-seed xorshift keeps runs reproducible for parity checks.
// TODO(saves): seed from the RTC once saves exist, so two campaigns can't share an ID.
static bool CampaignIdentity(void *unused, uint8_t id[16])
{
    static uint32_t s = 0xA4DA5EEDu;
    (void)unused;
    for (int i = 0; i < 16; i++) {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        id[i] = (uint8_t)(s >> 24);
    }
    id[6] = (uint8_t)((id[6] & 0x0f) | 0x40);
    id[8] = (uint8_t)((id[8] & 0x3f) | 0x80);
    return true;
}

// Same order as the desktop's game_session.c after SnesInit: reset, bind the PPU output,
// power-on WRAM/SRAM fills (snes9x patterns; ActRaiser reads all-zero SRAM as a corrupt
// save), then the regional campaign (SaveSlotHost_InitializeRegionalCampaign; slot 0, no
// save slots).
#if ARDS_FAT_SAVES
static bool s_battery_save;

static bool MountBatterySave(void)
{
    static const char directory[] = "fat:/actraiser";
    if (!fatInit(2, false)) return false;
    if (mkdir(directory, 0777) == 0) return true;
    struct stat info;
    return errno == EEXIST && stat(directory, &info) == 0 && S_ISDIR(info.st_mode);
}
#endif

static bool Boot(void)
{
    RtlReset(1);
    HostPpuOutput_Rebind();
    memset(g_ram, kActRaiserPowerOnWramFill, kActRaiserWramSize);
    if (g_sram && g_sram_size > 0) memset(g_sram, 0x60, (size_t)g_sram_size);
    // Packed fixtures have priority so replay tests cannot overwrite a live save.
    SaveError save_error = {{0}};
    FILE *packed_save = fopen("nitro:/save.srm", "rb");
    if (packed_save) fclose(packed_save);
    const char *native_path = packed_save ? "nitro:/save.srm" : "sd:/actraiser/save.srm";
    const char *ini_path = packed_save ? "nitro:/save.ini" : "sd:/actraiser/save.ini";
    bool load_save = packed_save != NULL;
#if ARDS_FAT_SAVES
    s_battery_save = !packed_save && MountBatterySave();
    if (s_battery_save) {
        native_path = "fat:/actraiser/save.srm";
        ini_path = "fat:/actraiser/save.ini";
        load_save = true;
    }
#endif
    if (!SaveSystem_Attach(g_sram, (size_t)g_sram_size, kSaveBackend_NativeSrm,
                           native_path, ini_path, &save_error)) {
        printf("Save attach failed: %s\n", save_error.message);
        return false;
    }
#if ARDS_FAT_SAVES
    if (s_battery_save) ActRaiserDs_BindFatSave();
#endif
    if (load_save && !SaveSystem_LoadActive(&save_error)) {
        printf("Save attach failed: %s\n", save_error.message);
        return false;
    }
    if (load_save) printf("Battery save path: %s\n", native_path);
    LoadReplay();
    if (!ActRaiserRegional_InitializeSlot(0, CampaignIdentity, NULL)) {
        printf("Regional init refused: use the US ROM\n");
        return false;
    }
#ifdef ARDS_WARP
    LoadPost();
#endif
    return true;
}

static uint32_t Pad(uint32_t pad, uint32_t frame)
{
#ifdef ARDS_WARP  // test builds: -DARDS_WARP=0xRRMM -DARDS_WARP_AT=frame: drop the replay, warp
    if (frame == ARDS_WARP_AT) {
        free(s_replay);
        s_replay = NULL;
        if (s_replay_stream.file) {
            fclose(s_replay_stream.file);
            s_replay_stream.file = NULL;
        }
        ActRaiser_Warp((ARDS_WARP) >> 8, (ARDS_WARP) & 0xff);
    }
#endif
    if (s_replay || s_replay_stream.file) {
        const unsigned gf = g_ram[kActRaiserWram_GameFrame] | g_ram[kActRaiserWram_GameFrame + 1] << 8;
        if (gf <= s_replay_last) return ReplayPad(gf);
    }
#ifdef ARDS_WARP
    // After the warp: play nitro:/post.rec if packed (u16 pad per SNES frame from the warp),
    // and with ARDS_RECORD log the live pad the same way for --dump (g_ards_record).
    if (frame >= ARDS_WARP_AT) {
        const unsigned i = frame - ARDS_WARP_AT;
        if (s_post && i < s_post_len) pad = s_post[i];
#ifdef ARDS_RECORD
        if (i < sizeof g_ards_record / sizeof g_ards_record[0]) {
            g_ards_record[i] = (uint16_t)pad;
            g_ards_record_len = i + 1;
        }
#endif
    }
#endif
    return pad;
}

static void FrameEnd(void)
{
#if ARDS_FAT_SAVES
    if (s_battery_save && !s_replay && !s_replay_stream.file &&
        (snes_frame_counter & 31u) == 0) {
        static bool reported_error;
        SaveError error = {{0}};
        const bool saved = SaveSystem_AutoPersistIfChanged(&error);
        if (!saved && !reported_error)
            fprintf(stderr, "Battery save: %s\n", error.message);
        reported_error = !saved;
    }
#endif
    ActRaiser_SpcUploaderCompleteTick();
}

static const SnesDsGame kGame = {
    .title = "ActRaiser DS",
    .module = &kActRaiserGameModule,
    .boot = Boot,
    .sw_frame = ActRaiser_DsSoftwareFrame,
    .crop_top = 16,
    .spc_port_write = ActRaiser_DsSpcPortWrite,
    .pad = Pad,
    .frame_end = FrameEnd,
};

int main(void) { return SnesDs_Run(&kGame); }
