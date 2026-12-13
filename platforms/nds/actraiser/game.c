// ActRaiser on snes-ds: the game's descriptor (snesds.h) and the host setup the desktop's
// game_session.c does: power-on fills, the battery save, the regional campaign, plus the
// test hooks that replay desktop input recordings and warp to a level.
#include <nds.h>
#if ARDS_FAT_SAVES
#include "fat_save.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "actraiser/actraiser_rtl.h"
#include "actraiser/regional/actraiser_regional_runtime.h"
#include "actraiser_game.h"
#if !ARDS_FIXED_VIEWPORT
#include "action/action_camera_bounds.h"
#endif
#include "constants.h"
#include "host/host_ppu_output.h"
#include "save/save_system.h"
#include "snesrecomp/game/bootstrap.h"
#include "snesrecomp/game/runtime.h"
#include "snesds.h"
#include "snesds_replay.h"

void ActRaiser_DsSpcPortWrite(Apu *apu, uint8_t port, uint8_t value);  // spc_policy.c
const uint8_t *ActRaiser_DsSoftwareFrame(size_t *pitch);              // ppu_output.c

/* ActRaiser recordings use the guest frame counter in WRAM. */
static SnesDsReplay s_replay;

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
// Replacing .nds with .srm or .ini preserves the launch path length.
_Static_assert(kSnesDsLaunchPathCapacity <= kHostPathCapacity,
               "save paths must fit every supported cartridge path");
static bool s_battery_save;
static const char *s_launch_path;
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
    char fat_native[kHostPathCapacity], fat_ini[kHostPathCapacity];
    s_battery_save = !packed_save && ActRaiserDs_MountFatSave(s_launch_path, fat_native, fat_ini);
    if (s_battery_save) {
        native_path = fat_native;
        ini_path = fat_ini;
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
    SnesDs_ReplayOpen(&s_replay, "nitro:/replay.rec", SNESDS_REPLAY_GUEST_FRAME);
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
        SnesDs_ReplayClose(&s_replay);
        ActRaiser_Warp((ARDS_WARP) >> 8, (ARDS_WARP) & 0xff);
    }
#endif
    const unsigned gf = g_ram[kActRaiserWram_GameFrame] | g_ram[kActRaiserWram_GameFrame + 1] << 8;
    if (SnesDs_ReplayActive(&s_replay))
        pad = SnesDs_ReplayPad(&s_replay, gf, pad);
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
    if (s_battery_save && !SnesDs_ReplayActive(&s_replay) &&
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

enum { kDefaultCropTop = 16 };
#if !ARDS_FIXED_VIEWPORT
enum { kDsViewportHeight = 192, kHudTop = 8, kFixedHudTop = 4, kFixedHudRows = 24 };
static bool s_town_view;
static int s_hud_sprite_top;

static bool IsHudSprite(uint16_t position, uint16_t attributes)
{
    const unsigned x = position & 255u, y = position >> 8;
    const bool left = x == kActRaiserSimulationHourglassLeftX;
    if ((!left && x != kActRaiserSimulationHourglassRightX) ||
        (y != kActRaiserHudObjUpperY && y != kActRaiserHudObjLowerY))
        return false;
    const unsigned attr = attributes >> 8;
    const unsigned tile = (attributes & 255u) -
        (y == kActRaiserHudObjLowerY ? kActRaiserSimulationHourglassLowerTileOffset : 0u);
    if (attr == (left ? kActRaiserSimulationHourglassLeftAttr : kActRaiserSimulationHourglassRightAttr))
        return tile >= kActRaiserMagicHudFirstTile &&
               tile < kActRaiserSimulationHourglassFirstUpperTile + kActRaiserSimulationHourglassFrameCount;
    // The palace's selected magic uses its own palette and may be one 16px object.
    return attr == (left ? kActRaiserSkyPalaceMagicLeftAttr : kActRaiserSkyPalaceMagicRightAttr);
}

static int SpriteCrop(uint16_t position, uint16_t attributes)
{
    if (IsHudSprite(position, attributes)) return s_hud_sprite_top;
    // The town's fixed menu icons use name table 1, palettes 4–7 and OBJ priority 3.
    // The world sprites and the HUD hourglass have separate attributes.
    if (s_town_view && ((attributes >> 8) & 0x39u) == 0x39u)
        return kDefaultCropTop;
    return -1;
}

static SnesDsViewport Viewport(void)
{
    const uint8_t group = g_ram[kActRaiserWram_MapGroup];
    const uint8_t map = g_ram[kActRaiserWram_CurrentMap];
    const bool town = ActRaiser_IsSimulationTown(group, map);
    const bool fixed_scene = group == kActRaiserMapGroup_NonAction &&
        (map == kActRaiserNonActionMap_SkyPalace || map == kActRaiserNonActionMap_Temple);
    s_town_view = town;
    s_hud_sprite_top = fixed_scene ? kFixedHudTop : kHudTop;
    if (fixed_scene) {
        return (SnesDsViewport){
            .world_top = kDefaultCropTop,
            .bg3_top = kDefaultCropTop,
            // A 12-pixel drop clears the top edge of the heading box.
            .bg3_hud_rows = kFixedHudRows,
            .bg3_hud_top = kFixedHudTop,
        };
    }
    // The native map picker stays in the town's top-down view. Keep the town
    // crop and HUD anchors in force as its cursor takes over the native camera.
    if (!town && !ActRaiser_IsActionMap(group, map))
        return (SnesDsViewport){.world_top = kDefaultCropTop, .bg3_top = kDefaultCropTop};

    const uint16_t world_height = town ? kActRaiserTownCameraMaximumY + kActRaiserActionCameraViewportHeight
        : ActRaiser_ReadWram16(kActRaiserWram_Bg1Height);
    ActionCameraAxisBounds native, fitted;
    unsigned crop_top = kDefaultCropTop;
    if (ActionCameraAxisBounds_Resolve(world_height, kActRaiserActionCameraViewportHeight,
                                       0, 0, &native) && native.maximum &&
        ActionCameraAxisBounds_Resolve(world_height, kDsViewportHeight + 1, 0, 0, &fitted)) {
        // Map the native camera's travel onto the shorter viewport's travel.
        // The extra rows are exposed as the camera approaches each world edge.
        const uint16_t origin = ActionCameraAxisBounds_Clamp(
            &native, (int16_t)ActRaiser_ReadWram16(kActRaiserWram_Bg1CameraY));
        const unsigned extra_travel = fitted.maximum - native.maximum;
        crop_top = ((unsigned)origin * extra_travel + native.maximum / 2u) / native.maximum;
    }
    // Action BG3 is the HUD. Towns share BG3 between their HUD and dialogue;
    // keep the dialogue at its established position below the HUD strip.
    return (SnesDsViewport){
        .world_top = (uint8_t)crop_top,
        .bg3_top = town ? kDefaultCropTop : kHudTop,
        .bg3_hud_rows = (town ? kActRaiserSimulationHudHeight : kActRaiserActionHudHeight) - kHudTop,
        .bg3_hud_top = kHudTop,
        .bg2_fixed = town,
    };
}

#endif

static const SnesDsGame kGame = {
    .title = "ActRaiser DS",
    .external_rom = "fat:/actraiser.sfc",
    .external_rom_sha256 = "b8055844825653210d252d29a2229f9a3e7e512004e83940620173c57d8723f0",
    .module = &kActRaiserGameModule,
    .boot = Boot,
    .sw_frame = ActRaiser_DsSoftwareFrame,
    .crop_top = kDefaultCropTop,
#if !ARDS_FIXED_VIEWPORT
    .viewport = Viewport,
    .sprite_crop = SpriteCrop,
#endif
    .spc_port_write = ActRaiser_DsSpcPortWrite,
    .pad = Pad,
    .frame_end = FrameEnd,
};

int main(int argc, char **argv)
{
    static char launch_path[kSnesDsLaunchPathCapacity];
    SnesDsGame game = kGame;
    if (argc > 0 && SnesDs_ResolveLaunchPath(argv[0], launch_path, sizeof(launch_path)))
        game.launch_path = launch_path;
#if ARDS_FAT_SAVES
    s_launch_path = game.launch_path;
#endif
    return SnesDs_Run(&game);
}
