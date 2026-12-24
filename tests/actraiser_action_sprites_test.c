/* Exercise the production action scan/emitter with synthetic object records,
 * composition data and a runner metadata sink; no ROM or GPU is required. */
#include "actraiser/actraiser_rtl.h"
#include "actraiser/actraiser_ar2_master.h"
#include "actraiser/actraiser_action_visibility.h"
#include "actraiser/actraiser_sprite_ownership.h"
#include "actraiser/actraiser_death_heim_eyes.h"
#include "actraiser/regional/actraiser_actor_art.h"
#include "actraiser_game.h"
#include "app/settings.h"
#include "byte_order.h"
#include "present/display_geometry.h"
#include "sim/sim_render_metadata.h"
#include "snesrecomp/game/cpu.h"
#include "support/test_assert.h"
#include <stdio.h>
#include <string.h>

uint8 g_ram[kActRaiserWramSize];
Settings g_settings;
static SrPpuStateSnapshot s_ppu;
static SrPpuObjPositionUpdate s_positions[128];
static unsigned s_position_count, s_composition_reads, s_query_count;
static int s_runner;
static bool s_sim_test, s_regional_art;
static bool s_eye_override;
static ActRaiserDeathHeimEyesDraw s_eye_draw;
static SrPpuObjPart s_sim_parts[4];
static unsigned s_sim_part_count, s_sim_native_count, s_sim_clipped_count;
static ActionApronGeometry s_apron;
extern RecompReturn ActRaiser_ObjectVisibilityScanWide(CpuState *cpu);
extern RecompReturn ActRaiser_BuildObjectSprites(CpuState *cpu);
extern RecompReturn ActRaiser_UpdateSimCamera(CpuState *cpu);
extern RecompReturn ActRaiser_SimProjectileVisible(CpuState *cpu);
extern RecompReturn ActRaiser_BuildSimSprites(CpuState *cpu);
extern RecompReturn ActRaiser_BuildSimSpritesAlt(CpuState *cpu);

static uint16_t Read(unsigned at) { return ByteOrder_ReadLe16(g_ram + at); }
static void Write(unsigned at, uint16_t v) { ByteOrder_WriteLe16(g_ram + at, v); }
uint8 cpu_read8(CpuState *cpu, uint8 bank, uint16 at) {
  (void)cpu;
  if (bank == 0x7f) return g_ram[0x10000 + at];
  assert(bank == 0 || bank == 0x7e || (bank == 1 && at < 0x2000));
  if (at >= 0x4000) ++s_composition_reads;
  return g_ram[at];
}
uint16 cpu_read16(CpuState *cpu, uint8 bank, uint16 at) {
  return cpu_read8(cpu, bank, at) | (uint16)cpu_read8(cpu, bank, at + 1) << 8;
}
void cpu_write8(CpuState *cpu, uint8 bank, uint16 at, uint8 v) {
  (void)cpu;
  assert(bank == 0 || bank == 0x7e || bank == 0x7f);
  g_ram[(bank == 0x7f ? 0x10000 : 0) + at] = v;
}
void cpu_write16(CpuState *cpu, uint8 bank, uint16 at, uint16 v) {
  cpu_write8(cpu, bank, at, v);
  cpu_write8(cpu, bank, at + 1, v >> 8);
}
static SrResult Query(SrRunnerHandle *runner, SrPpuStateSnapshot *out) {
  (void)runner;
  ++s_query_count;
  *out = s_ppu;
  return SR_RESULT_OK;
}
static SrResult Metadata(SrRunnerHandle *runner, const SrPpuObjMetadataRequest *req) {
  (void)runner;
  if (req->flags & SR_PPU_OBJ_METADATA_CLEAR_POSITIONS) s_position_count = 0;
  assert(s_position_count + req->update_count <= 128);
  for (unsigned i = 0; i < req->update_count; ++i)
    s_positions[s_position_count++] = req->updates[i];
  return SR_RESULT_OK;
}
const SnesRunnerApi *sr_runner_get_api(uint32_t version) {
  assert(version == SR_RUNNER_ABI_VERSION);
  static const SnesRunnerApi api = {
      .struct_size = sizeof(SnesRunnerApi),
      .capabilities = SR_RUNNER_CAP_PPU_STATE | SR_RUNNER_CAP_PPU_OBJ_METADATA,
      .query_ppu_state = Query,
      .update_ppu_obj_metadata = Metadata,
  };
  return &api;
}
ActionApronGeometry ActRaiser_ObjApronGeometry(void) { return s_apron; }
RecompReturn bank_00_923A_M0X0(CpuState *cpu) {
  /* No HUD parts in these pressure fixtures. */
  cpu->Y = 0;
  cpu->S += 2;
  return RECOMP_RETURN_NORMAL;
}
void ActRaiserAr2Master_UpdatePresentation(const CpuState *cpu) { (void)cpu; }
bool ActRaiserAr2Master_DrawObject(const CpuState *cpu, uint16_t object,
                                   ActRaiserAr2MasterDraw *out) {
  (void)cpu;
  (void)object;
  if (out) out->count = 0;
  return false;
}
bool ActRaiserActorArt_Active(void) { return s_regional_art; }
bool ActRaiserDeathHeimEyes_Draw(CpuState *cpu, uint16_t owner,
    bool flip_x, bool flip_y, int16_t left, int16_t top,
    ActRaiserDeathHeimEyesDraw *out) {
  (void)cpu;
  (void)owner;
  (void)flip_x;
  (void)flip_y;
  (void)left;
  (void)top;
  if (s_eye_override) *out = s_eye_draw;
  return s_eye_override;
}
int ActRaiserDeathHeimEyes_FlareOffset(CpuState *cpu, uint16_t owner) {
  (void)cpu;
  (void)owner;
  return 0;
}
bool ActRaiserActorArt_Draw(uint16_t base, uint16_t composition, unsigned visual,
                            ActRaiserActorArtDraw *out) {
  (void)base;
  (void)composition;
  (void)visual;
  (void)out;
  assert(false);
  return false;
}
void ActRaiserActorArt_ResolvePart(const ActRaiserActorArtDraw *draw, unsigned index, bool flip_x,
                                   bool flip_y, int16_t left, int16_t top,
                                   ActRaiserActorArtPart *part) {
  (void)draw;
  (void)index;
  (void)flip_x;
  (void)flip_y;
  (void)left;
  (void)top;
  (void)part;
  assert(false);
}
/* Metadata sink for SIM edge fixtures. Action fixtures must never invoke it. */
bool SimRenderMetadata_BeginRecord(uint16_t record, bool world, bool alternate,
                                   uint16_t composition, uint16_t x, uint16_t y, uint16_t type,
                                   uint16_t state, uint16_t status, uint16_t oam) {
  (void)record;
  (void)world;
  (void)alternate;
  (void)composition;
  (void)x;
  (void)y;
  (void)type;
  (void)state;
  (void)status;
  (void)oam;
  assert(s_sim_test);
  return true;
}
SimObjectClassification Sim3D_ClassifyObject(uint8_t tier, uint16_t type, uint16_t state,
                                            uint16_t record, uint16_t composition) {
  (void)type;
  (void)state;
  assert(s_sim_test && tier == kSimRecordTier_World);
  assert(record == kActRaiserWram_SimWorldRecords);
  assert(composition == 0xD32B || composition == 0xD4FA);
  return (SimObjectClassification){.traits = composition == 0xD32B
      ? kSimObjectTrait_StructureOverlay : 0};
}
void SimRenderMetadata_RecordWord06(uint16_t v) {
  (void)v;
  assert(s_sim_test);
}
void SimRenderMetadata_RecordAnchor(int16_t x, int16_t y) {
  (void)x;
  (void)y;
  assert(s_sim_test);
}
void SimRenderMetadata_RecordPart(uint16_t oam, uint16_t attr) {
  (void)attr;
  assert(s_sim_test && oam == s_sim_native_count * 4);
  ++s_sim_native_count;
}
void SimRenderMetadata_RecordExactOamPart(const SrPpuObjPart *p) {
  assert(s_sim_test && s_sim_part_count < 4);
  s_sim_parts[s_sim_part_count++] = *p;
}
void SimRenderMetadata_RecordSyntheticPart(uint16_t oam, const SrPpuObjPart *p) {
  assert(s_sim_test && oam == s_sim_native_count * 4 && s_sim_part_count < 4);
  s_sim_parts[s_sim_part_count++] = *p;
}
void SimRenderMetadata_RecordClippedPart(uint8_t reason) {
  (void)reason;
  assert(s_sim_test);
  ++s_sim_clipped_count;
}
void SimRenderMetadata_EndRecord(uint16_t oam) {
  assert(s_sim_test && oam == s_sim_native_count * 4);
}
void SimRenderMetadata_RecordFlightPlan(SimEruptionFlightPlan plan) {
  (void)plan;
  assert(false);
}
SimEruptionFlightPlan SimEruptionScript_ResolveFlight(SimEruptionScriptFetch fetch, void *context,
                                                      uint16_t base, uint16_t cursor, int wait) {
  (void)fetch;
  (void)context;
  (void)base;
  (void)cursor;
  (void)wait;
  assert(false);
  return (SimEruptionFlightPlan){0};
}

static void Reset(unsigned extend) {
  DisplayGeometry_SetHorizontal(0, 0);
  DisplayGeometry_SetAutoVerticalBudget(0);
  s_apron = (ActionApronGeometry){0};
  s_sim_test = false;
  s_regional_art = false;
  s_eye_override = false;
  s_eye_draw = (ActRaiserDeathHeimEyesDraw){0};
  s_sim_part_count = s_sim_native_count = s_sim_clipped_count = 0;
  memset(g_ram, 0, sizeof(g_ram));
  s_composition_reads = s_query_count = 0;
  s_ppu = (SrPpuStateSnapshot){
      .struct_size = sizeof(s_ppu),
      .lifetime_generation = 1,
      .margin_top = extend,
      .margin_bottom = extend,
      .object_small_size_pixels = 8,
      .object_large_size_pixels = 16,
  };
  g_settings =
      (Settings){.ws_sprites = true, .ws_margin_objects = true, .ws_margin_activation = true};
  g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Fillmore;
  g_ram[kActRaiserWram_CurrentMap] = 1;
  Write(kActRaiserWram_Bg1CameraY, 128);
  Write(kActRaiserWram_Bg1Width, 1024);
  ActRaiser_WidescreenSpritesBindRunner((SrRunnerHandle *)&s_runner);
  ActRaiserSpriteOwnership_Reset();
}
static unsigned Object(unsigned index, int screen_y, unsigned count, uint16_t tile) {
  const unsigned obj = kActRaiserWram_ActionObjectTable + index * kActRaiserActionObjectStride;
  const unsigned def = 0x4000 + index * 0x800;
  Write(obj, 0);
  Write(obj + kActRaiserActionObject_WorldX, 100);
  Write(obj + kActRaiserActionObject_WorldY, 128 + screen_y);
  Write(obj + kActRaiserActionObject_RightExtent, 8);
  Write(obj + kActRaiserActionObject_BottomExtent, 8);
  Write(obj + kActRaiserActionObject_Composition, def);
  g_ram[obj + kActRaiserActionObject_AnimationBank] = 0x7e;
  Write(obj + kActRaiserActionObject_FlipAttributes, 0x100);
  g_ram[def + 4] = count;
  for (unsigned i = 0; i < count; ++i)
    Write(def + 5 + i * 7 + 5, tile);
  Write(obj + kActRaiserActionObjectStride, kActRaiserObjectStatus_End);
  return obj;
}
static void Scan(void) {
  CpuState cpu = {.S = 0x1ff, .ram = g_ram};
  assert(ActRaiser_ObjectVisibilityScanWide(&cpu) == RECOMP_RETURN_NORMAL);
  assert(cpu.S == 0x201);
}

static void TestWaveRetentionWindow(void) {
  Reset(64);
  s_ppu.margin_left = s_ppu.margin_right = 120;
  s_apron.apron = 32;
  Write(kActRaiserWram_Bg1CameraX, 512);
  CpuState cpu = {.S = 0x1ff, .ram = g_ram};
  /* Match object drawing at each edge, including an origin just outside the
   * window whose extent is still inside. OAM/activation must remain untouched. */
  static const struct { int x, y; bool visible; } cases[] = {
      {0, 0, true}, {-160, 0, true}, {-161, 0, false},
      {407, 0, true}, {408, 0, false}, {0, -72, true},
      {0, -73, false}, {0, 287, true}, {0, 288, false},
  };
  enum { kCases = sizeof(cases) / sizeof(cases[0]) };
  uint16_t objects[kCases], expected[kCases];
  unsigned expected_count = 0;
  for (unsigned i = 0; i < kCases; ++i) {
    const unsigned obj = Object(i, cases[i].y, 1, 1);
    objects[i] = (uint16_t)obj;
    Write(obj + kActRaiserActionObject_WorldX, 512 + cases[i].x);
    Write(obj, 0x0400); /* visibility must not use the native activation bit */
    if (cases[i].visible) expected[expected_count++] = (uint16_t)obj;
  }
  const CpuState before = cpu;
  assert(ActRaiser_FilterVisibleWaveObjects(&cpu, objects, kCases) == expected_count);
  assert(!memcmp(objects, expected, expected_count * sizeof(objects[0])));
  assert(!memcmp(&before, &cpu, sizeof(cpu)));
  for (unsigned i = 0; i < kCases; ++i)
    assert(Read(kActRaiserWram_ActionObjectTable + i * kActRaiserActionObjectStride) == 0x0400);
  assert(s_query_count == 1 && !s_position_count && !s_composition_reads);
  /* Empty/disabled batches do not query the renderer. Auto still enables
   * extended drawing independently of the retained manual preference. */
  assert(!ActRaiser_FilterVisibleWaveObjects(&cpu, NULL, 0));
  g_settings.ws_margin_objects = false;
  assert(!ActRaiser_FilterVisibleWaveObjects(&cpu, objects, expected_count));
  assert(s_query_count == 1);
  g_settings.extended_aspect = kScreenAspect_Auto;
  assert(ActRaiser_FilterVisibleWaveObjects(&cpu, objects, expected_count) == expected_count);
  assert(s_query_count == 2);
}

static void TestPharaohPlaceholder(void) {
  const uint16_t rooms[] = {0x0603, 0x0407};
  const uint16_t handlers[] = {0xC1AE, 0xC1B1, 0xC1CF, 0xF706};
  for (unsigned room = 0; room < 2; ++room) {
    for (unsigned handler = 0; handler < 4; ++handler) {
      if (!room && handler == 3) continue;
      for (unsigned coverage = 0; coverage < 3; ++coverage) {
        Reset(64);
        Write(kActRaiserWram_MapGroup, rooms[room]);
        const unsigned obj = Object(0, coverage ? 40 : -40, 2, 0x0078);
        if (coverage == 2) {
          s_ppu.margin_left = s_ppu.margin_right = 120;
          s_apron = (ActionApronGeometry){120, 64};
          Write(obj + kActRaiserActionObject_WorldX, 400);
        }
        Write(obj + kActRaiserActionObject_AnimationAddress, 0x5000);
        Write(obj + kActRaiserActionObject_SourceDescriptor, room ? 0xF6FA : 0xC1A2);
        Write(obj + kActRaiserActionObject_Handler, handlers[handler]);
        Write(obj + kActRaiserActionObject_Flags,
              coverage == 1 ? 0 : kActRaiserObjectFlag_OutsideActivation);
        uint8_t before[kActRaiserActionObjectStride];
        memcpy(before, g_ram + obj, sizeof(before));
        /* Regional artwork must not turn the hidden native placeholder into
         * a donor sprite. No picture/CHR read is necessary for either path. */
        s_regional_art = true;
        Scan();
        assert(s_position_count == 0 && ActionApron_Count() == 0);
        assert(Read(kActRaiserOamShadow) == 0xe080);
        assert(s_composition_reads == 0);
        assert(!memcmp(before, g_ram + obj, sizeof(before)));

        s_regional_art = false;
        /* The native trigger installs the entrance animation. The same slot
         * must become drawable immediately, including in the extra rows. */
        Write(obj + kActRaiserActionObject_Handler, 0x8661);
        Write(obj + kActRaiserActionObject_AnimationState, 7);
        Write(obj + kActRaiserActionObject_Visual, 14);
        Scan();
        assert(s_position_count == (coverage == 2 ? 0u : 2u));
        assert(ActionApron_Count() == (coverage == 2 ? 2 : 0));

        /* Pharaoh's arrows share its source and picture 0, but have their
         * own handler. Never hide a real attack as a startup placeholder. */
        Write(obj + kActRaiserActionObject_Handler, 0xC2D5);
        Write(obj + kActRaiserActionObject_AnimationState, 0);
        Write(obj + kActRaiserActionObject_Visual, 0);
        Scan();
        assert(s_position_count == (coverage == 2 ? 0u : 2u));
        assert(ActionApron_Count() == (coverage == 2 ? 2 : 0));
      }
    }
  }
}

static void TestReceiverOwnership(void) {
  /* The real emitter must retain non-attacking enemies/props in both native
   * OAM and the extended apron. These are flags observed in Kassandora. */
  const uint16_t flags[] = {0, 0x10, 0x30, 0x400, 0x410, 0x430};
  for (unsigned i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i) {
    Reset(64);
    s_ppu.margin_left = s_ppu.margin_right = 120;
    s_apron = (ActionApronGeometry){120, 64};
    Object(8, 40, 2, 1); /* Player. */
    const unsigned obj = Object(9, 40, 2, 2);
    Write(obj + kActRaiserActionObject_WorldX, 370);
    Write(obj + kActRaiserActionObject_Flags, flags[i]);
    Scan();
    ActRaiserSpriteOwnership_Upload(1, 1, g_ram + kActRaiserOamShadow);
    const ActRaiserSpriteOwnership owner = ActRaiserSpriteOwnership_Presented(1, 1);
    assert(owner.valid);
    unsigned player = 0, objects = 0;
    for (unsigned slot = 0; slot < kActRaiserSpriteSlots; ++slot) {
      if (owner.slots[slot] == kActRaiserSprite_Player) ++player;
      if (owner.slots[slot] != kActRaiserSprite_Enemy) continue;
      ++objects;
      assert(owner.world_x[slot] == 370 && owner.world_y[slot] == 168);
    }
    assert(player == 2 && objects == 2);
    assert(ActionApron_Count() == 2);
    const ActionApronReceiver *apron = ActionApron_Receivers();
    for (int part = 0; part < ActionApron_Count(); ++part)
      assert(apron[part].role == kActRaiserSprite_Enemy && apron[part].owner == obj &&
          apron[part].x == 370 && apron[part].y == 168);
  }
}
static void TestVoxelCompositionOrigin(void) {
  Reset(64);
  g_ram[kActRaiserWram_MapGroup] = 5;
  g_ram[kActRaiserWram_CurrentMap] = 4;
  Write(kActRaiserWram_Bg1CameraX,256);
  const unsigned obj=Object(9,40,2,0x230c);
  memcpy(g_ram+0x49f4,g_ram+0x8800,19);
  Write(obj+kActRaiserActionObject_Composition,0x49f4);
  Write(obj+kActRaiserActionObject_AnimationAddress,0x4000);
  Write(obj+kActRaiserActionObject_SourceDescriptor,0xe42a);
  Write(obj+kActRaiserActionObject_WorldX,400);
  Write(obj+kActRaiserActionObject_LeftExtent,96);
  Write(obj+kActRaiserActionObject_TopExtent,16);
  g_ram[0x49f4+5+7+1]=16; /* Second component, no horizontal flip. */
  Scan();
  ActRaiserSpriteOwnership_Upload(5,4,g_ram+kActRaiserOamShadow);
  const ActRaiserSpriteOwnership o=ActRaiserSpriteOwnership_Presented(5,4);
  assert(o.valid && s_position_count==2);
  for(unsigned i=0;i<2;++i) {
    assert(o.prop_owner[i]==obj && o.prop_shape[i]==kActRaiserSpriteProp_TempleBridge);
    /* Compare with actual native emission, including its draw bias and Y
     * subtraction carry. A synthetic ownership-only test cannot prove this. */
    assert(o.prop_origin_x[i]==48 && o.prop_origin_y[i]==23);
    assert(s_positions[i].x==o.prop_origin_x[i]+(int)i*16);
    assert(g_ram[kActRaiserOamShadow+i*4+1]==o.prop_origin_y[i]);
  }
}
static void TestWallTorchGuardOwnership(void) {
  const int positions[]={-160,-124,100};
  for(unsigned scene=0;scene<2;++scene)for(unsigned i=0;i<3;++i) {
    Reset(64);
    g_ram[kActRaiserWram_MapGroup] = 2;
    g_ram[kActRaiserWram_CurrentMap] = 3;
    s_ppu.margin_left = s_ppu.margin_right = 120;
    s_apron = (ActionApronGeometry){120, 64};
    const unsigned obj=Object(9,40,1,0x230c);
    Write(obj+kActRaiserActionObject_WorldX,(uint16_t)positions[i]);
    Write(obj+kActRaiserActionObject_AnimationAddress,0x4000);
    Write(obj+kActRaiserActionObject_SourceDescriptor,scene?0xba12:0xba01);
    g_ram[0x8805]=1; /* Native16x16 flame picture. */
    Scan();
    ActRaiserSpriteOwnership_Upload(2, 3, g_ram + kActRaiserOamShadow);
    const ActRaiserSpriteOwnership o=ActRaiserSpriteOwnership_Presented(2,3);
    assert(o.valid && s_position_count==(i?1u:0u));
    assert(ActionApron_Count()==(i<2?1:0));
    assert(o.wall_torch_part_count==(!scene && i<2?1:0));
    if(!scene && i<2) {
      const ActRaiserWallTorchPart *p=&o.wall_torch_parts[0];
      assert(p->owner==obj && p->x==positions[i] && p->y==39 && p->size==16);
      assert(p->world_x==positions[i] && p->world_y==168 && p->tile_attr==0x230c);
      assert(p->owner_tag==(i?1:128));
    }
    if(!i)assert(Read(kActRaiserOamShadow)==0xe080); /* Guard never allocates OAM. */
  }
}
static void TestCaptureGuardParts(void) {
  /* Includes Aitos' X=370 large bamboo tile straddling the 376px scanout
   * edge, wholly outside parts, left-edge straddlers and finite guard limits. */
  const int positions[] = {
      -200,-199,-192,-184,-144,-136,-124,-104,100,360,362,370,376,384,432,440};
  for (unsigned large = 0; large < 2; ++large)
    for (unsigned i = 0; i < sizeof(positions) / sizeof(*positions); ++i) {
      Reset(64);
      s_ppu.margin_left = s_ppu.margin_right = 120;
      s_apron = (ActionApronGeometry){120, 64};
      const int x = positions[i], size = large ? 16 : 8;
      const unsigned obj = Object(0, 40, 1, 0x230c);
      Write(obj + kActRaiserActionObject_WorldX, (uint16_t)x);
      Write(obj + kActRaiserActionObject_RightExtent, (uint16_t)size);
      g_ram[0x4005] = large;
      Scan();
      const bool emitted = x >= -136 && x < 376;
      const bool guard = (x < -120 && x + size > -184) || (x < 440 && x + size > 376);
      assert(s_position_count == (unsigned)emitted);
      assert(ActionApron_Count() == (int)guard);
      if (guard) {
        const SrPpuObjPart *part = ActionApron_Parts();
        assert(part[0].x == x && part[0].y == 39 && part[0].size == size);
        assert(part[0].tile_attr == 0x230c);
      }
      if (emitted)
        assert(s_positions[0].x == x && Read(kActRaiserOamShadow + 2) == 0x230c);
      else
        assert(Read(kActRaiserOamShadow) == 0xe080);
    }
  /* Completing the last real OAM slot must still record its outer pixels. */
  Reset(0);
  s_ppu.margin_left = s_ppu.margin_right = 120;
  s_apron = (ActionApronGeometry){120,64};
  Object(8,40,127,1); /* Player fills the preceding slots. */
  const unsigned last = Object(9,40,1,2);
  Write(last+kActRaiserActionObject_WorldX,370);
  g_ram[0x8805] = 1;
  Scan();
  assert(s_position_count == 128 && ActionApron_Count() == 1);
  assert(ActionApron_Parts()[0].x == 370 && ActionApron_Parts()[0].tile_attr == 2);
  ActRaiserSpriteOwnership_Upload(1, 1, g_ram + kActRaiserOamShadow);
  const ActRaiserSpriteOwnership owner = ActRaiserSpriteOwnership_Presented(1, 1);
  assert(owner.valid && owner.slots[126] == kActRaiserSprite_Player);
  assert(owner.slots[127] == kActRaiserSprite_Enemy);
  const ActionApronReceiver receiver = ActionApron_Receivers()[0];
  assert(receiver.role == kActRaiserSprite_Enemy && receiver.owner == last &&
      receiver.x == 370 && receiver.y == 168);
}
static void TestGuardReceiverOverflow(void) {
  /* Guard-only parts have their own finite ownership channel. Overflow must
   * neither wrap into a previous actor's lighting nor consume native OAM. */
  Reset(64);
  s_ppu.margin_left = s_ppu.margin_right = 120;
  s_apron = (ActionApronGeometry){120,64};
  const unsigned player = Object(8,40,kActionApronMaxParts-1,1);
  const unsigned enemy = Object(9,80,2,2);
  Write(player+kActRaiserActionObject_WorldX,384);
  Write(enemy+kActRaiserActionObject_WorldX,400);
  const int overflow = ActionApron_Overflow();
  Scan();
  assert(s_position_count == 0 && ActionApron_Count() == kActionApronMaxParts);
  assert(ActionApron_Overflow() == overflow+1);
  const SrPpuObjPart *parts = ActionApron_Parts();
  const ActionApronReceiver *receivers = ActionApron_Receivers();
  for (unsigned i = 0; i < kActionApronMaxParts; ++i) {
    const bool is_enemy = i == kActionApronMaxParts-1;
    assert(parts[i].tile_attr == (is_enemy ? 2 : 1));
    assert(receivers[i].role == (is_enemy ? kActRaiserSprite_Enemy : kActRaiserSprite_Player));
    assert(receivers[i].x == (is_enemy ? 400 : 384));
    assert(receivers[i].y == (is_enemy ? 208 : 168));
  }
}
static void TestFullPoolStillUpdatesActivation(void) {
  for (unsigned extend = 0; extend <= 64; extend += 64) {
    Reset(extend);
    unsigned filling = Object(0, 40, 128, 1);
    unsigned outside = Object(1, -40, 1, 2);
    unsigned inside = Object(2, 80, 1, 3);
    Write(filling + kActRaiserActionObject_Flags, kActRaiserObjectFlag_OutsideActivation);
    Write(inside + kActRaiserActionObject_Flags, kActRaiserObjectFlag_OutsideActivation);
    Scan();
    assert(
        !(Read(filling + kActRaiserActionObject_Flags) & kActRaiserObjectFlag_OutsideActivation));
    assert(Read(outside + kActRaiserActionObject_Flags) & kActRaiserObjectFlag_OutsideActivation);
    assert(!(Read(inside + kActRaiserActionObject_Flags) & kActRaiserObjectFlag_OutsideActivation));
  }
}
static void TestFittedCameraPreservesAuthenticActivation(void) {
  /* Bloodpool 02:06 fits the wide view inside the room before the player
   * reaches its right-hand door. $0400 kills the player before the door can
   * trigger if activation follows only that displaced presentation window.
   * Exercise both edges, other actors, and the independent fidelity switch. */
  for (unsigned right = 0; right < 2; ++right)
  for (int display_extra = 0; display_extra <= 120; display_extra += 120)
  for (unsigned wide = 0; wide < 2; ++wide) {
    Reset(64);
    g_settings.ws_margin_activation = wide;
    g_settings.display_mode = kDisplayMode_WideFull;
    DisplayGeometry_SetHorizontal(120, display_extra);
    g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Bloodpool;
    g_ram[kActRaiserWram_CurrentMap] = 6;
    s_ppu.margin_left = s_ppu.margin_right = 120;
    Write(kActRaiserWram_Bg1Width, 768);
    Write(kActRaiserWram_Bg1CameraX, right ? 354 : 158);
    const unsigned player = Object(8, 40, 1, 1);
    const unsigned native = Object(9, 40, 1, 2);
    const unsigned margin = Object(10, 40, 1, 3);
    const unsigned outside = Object(11, 40, 1, 4);
    const unsigned above = Object(12, -40, 1, 5);
    Write(kActRaiserWram_ActionCameraSubject, player);
    Write(kActRaiserWram_PlayerHandler, 0x9832);
    Write(player + kActRaiserActionObject_WorldX, right ? 746 : 22);
    Write(native + kActRaiserActionObject_WorldX, right ? 748 : 20);
    Write(margin + kActRaiserActionObject_WorldX, right ? 250 : 500);
    Write(outside + kActRaiserActionObject_WorldX, right ? 900 : (uint16_t)-132);
    Write(above + kActRaiserActionObject_WorldX, right ? 746 : 22);
    const unsigned objects[] = {player, native, margin, outside, above};
    for (unsigned i = 0; i < 5; ++i)
      Write(objects[i] + kActRaiserActionObject_Flags,
          0x20 | kActRaiserObjectFlag_OutsideActivation);
    Scan();
    for (unsigned i = 0; i < 5; ++i) {
      const bool active = i < 2 || (i == 2 && wide && display_extra > 0);
      assert(Read(objects[i] + kActRaiserActionObject_Flags) ==
          (0x20 | (active ? 0 : kActRaiserObjectFlag_OutsideActivation)));
    }
    /* Gameplay activation must not expand the drawing/OAM window. */
    assert(s_position_count == 1 && Read(kActRaiserOamShadow + 2) == 3);
  }
}
static void CheckActivationEdges(int expected_left, int expected_right) {
  const int camera_x = 160;
  Write(kActRaiserWram_Bg1CameraX, camera_x);
  const int positions[] = {
      -8 - expected_left, -9 - expected_left,
      263 + expected_right, 264 + expected_right,
  };
  unsigned actors[sizeof(positions) / sizeof(positions[0])];
  for (unsigned j = 0; j < sizeof(actors) / sizeof(actors[0]); ++j) {
    actors[j] = Object(j, 40, 1, j + 1);
    Write(actors[j] + kActRaiserActionObject_WorldX, camera_x + positions[j]);
    Write(actors[j] + kActRaiserActionObject_LeftExtent, 8);
    Write(actors[j] + kActRaiserActionObject_Flags,
          j % 2 == 0 ? kActRaiserObjectFlag_OutsideActivation : 0);
  }
  Scan();
  for (unsigned j = 0; j < sizeof(actors) / sizeof(actors[0]); ++j) {
    const bool outside = Read(actors[j] + kActRaiserActionObject_Flags) &
        kActRaiserObjectFlag_OutsideActivation;
    assert(outside == (j % 2 != 0));
  }
  /* The wider capture can supply sprite data for an inactive object. */
  if (s_ppu.margin_right > expected_right) {
    bool captured = false;
    for (unsigned j = 0; j < s_position_count; ++j)
      captured |= s_positions[j].x == positions[3] - 8;
    assert(captured);
  }
}

static void TestActivationUsesDisplayedMargins(void) {
  const int modes[] = {kAction3D_Off, kAction3D_Diorama, kAction3D_Voxel};
  for (unsigned i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i) {
    for (int crt = 0; crt <= 1; ++crt) {
      const int par = crt ? kPixelAspect_Crt43 : kPixelAspect_Square;
      const int wide_extra = crt ? 43 : 72;
      const int taller_extra = crt ? 26 : 52;
      const int max_extra = kActRaiserWidescreenExtraMax;
      const struct {
        int aspect, requested_extra, expected_left, expected_right;
        bool authentic_profile, portrait_split;
      } cases[] = {
        {kScreenAspect_43, 0, 0, 0},
        {kScreenAspect_1610, taller_extra, 12, taller_extra},
        {kScreenAspect_169, wide_extra, wide_extra, wide_extra},
        {kScreenAspect_169, wide_extra, 0, 0, .authentic_profile = true},
        {kScreenAspect_Auto, max_extra, wide_extra, wide_extra},
        {kScreenAspect_Stretch, wide_extra, wide_extra, wide_extra},
        {kScreenAspect_Stretch, max_extra, wide_extra, wide_extra, .portrait_split = true},
      };
      for (unsigned j = 0; j < sizeof(cases) / sizeof(cases[0]); ++j) {
        Reset(0);
        g_settings.extended_aspect = cases[j].aspect;
        g_settings.display_mode =
            cases[j].authentic_profile ? kDisplayMode_43 : kDisplayMode_WideFull;
        g_settings.pixel_aspect = par;
        g_settings.diorama_mode = modes[i];
        DisplayGeometry_SetOutputSize(3840, 1440, cases[j].portrait_split);
        const int capture = modes[i] == kAction3D_Off ? cases[j].requested_extra : max_extra;
        DisplayGeometry_SetHorizontal(capture, cases[j].requested_extra);
        /* Model a room edge truncating only the left side in the 16:10 case. */
        s_ppu.margin_left = cases[j].aspect == kScreenAspect_1610 ? 12 : capture;
        s_ppu.margin_right = capture;
        CheckActivationEdges(cases[j].expected_left, cases[j].expected_right);
      }
    }
  }
}
static void TestVerticalStatueActivationException(void) {
  Reset(64);
  g_settings.display_mode = kDisplayMode_WideFull;
  g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_Aitos;
  g_ram[kActRaiserWram_CurrentMap] = 6;
  const unsigned statue = Object(0, -40, 1, 1);
  const unsigned other = Object(1, -40, 1, 2);
  Write(statue + kActRaiserActionObject_SourceDescriptor, 0xD5B1);
  Write(statue + kActRaiserActionObject_AnimationAddress, 0x4000);
  Scan();
  assert(!(Read(statue + kActRaiserActionObject_Flags) & kActRaiserObjectFlag_OutsideActivation));
  assert(Read(other + kActRaiserActionObject_Flags) & kActRaiserObjectFlag_OutsideActivation);
  g_settings.ws_margin_activation = false;
  Scan();
  assert(Read(statue + kActRaiserActionObject_Flags) & kActRaiserObjectFlag_OutsideActivation);
}
static void TestVerticalPartsCannotDisplaceNativeParts(void) {
  const int margin_y[] = {-40, 260};
  for (unsigned side = 0; side < 2; ++side) {
    Reset(64);
    Object(0, margin_y[side], 128, 1);
    Object(1, 40, 1, 2);
    Scan();
    assert(s_position_count == 128);
    assert(s_positions[0].y == 39);
    assert(s_positions[1].y == margin_y[side] - 1);
    assert(Read(kActRaiserOamShadow + 2) == 2);
  }
  /* A tall actor spans both windows. Its extra components must also wait
   * until the next actor's native components have been allocated. */
  Reset(64);
  unsigned tall = Object(0, -40, 128, 1);
  Write(tall + kActRaiserActionObject_BottomExtent, 88);
  g_ram[0x4000 + 5 + 3] = 80;
  Object(1, 90, 1, 2);
  Scan();
  assert(s_position_count == 128);
  assert(s_positions[0].y == 39 && s_positions[1].y == 89);
  assert(Read(kActRaiserOamShadow + 6) == 2);

  /* Exact signed coordinates, size bits and partial high-table flush survive
   * the pass boundary, including a bottom Y that cannot fit in OAM's byte. */
  Reset(64);
  Object(0, 260, 2, 1);
  Object(1, 40, 3, 2);
  for (unsigned i = 0; i < 2; ++i)
    g_ram[0x4005 + i * 7] = 1;
  for (unsigned i = 0; i < 3; ++i)
    g_ram[0x4805 + i * 7] = 1;
  Scan();
  assert(s_position_count == 5);
  assert(s_positions[2].y == 39 && s_positions[3].y == 259);
  assert(g_ram[kActRaiserOamHighTable] == 0xaa);
  assert(g_ram[kActRaiserOamHighTable + 1] == 2);
}
static void TestEmptyCompositionIsEmpty(void) {
  Reset(64);
  Object(0, 40, 0, 1);
  Scan();
  assert(s_position_count == 0);
  assert(s_composition_reads <= 2);

  Reset(64);
  unsigned empty = Object(0, -40, 1, 1);
  Write(empty + kActRaiserActionObject_Composition, 0);
  g_ram[4] = 128; /* Scratch bytes are not a pending object's picture. */
  Object(1, 40, 1, 2);
  Scan();
  assert(s_position_count == 1 && s_positions[0].y == 39);
  assert(Read(kActRaiserOamShadow + 2) == 2);

  Reset(64);
  unsigned obj = Object(0, 40, 1, 1);
  memset(g_ram + kActRaiserOamHighTable, 0xa5, 32);
  CpuState cpu = {.X = obj, .Y = kActRaiserOamLowTableBytes, .S = 0x1ff};
  assert(ActRaiser_BuildObjectSprites(&cpu) == RECOMP_RETURN_NORMAL);
  assert(cpu._flag_C && cpu.Y == kActRaiserOamLowTableBytes);
  for (unsigned i = 0; i < 32; ++i)
    assert(g_ram[kActRaiserOamHighTable + i] == 0xa5);
}
static void TestDeathHeimProjectionUsesSharedEmission(void) {
  for (unsigned wide = 0; wide <= 1; ++wide) {
    Reset(wide ? 64 : 0);
    g_settings.ws_sprites = wide != 0;
    g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_DeathHeim;
    const unsigned obj = Object(0, 40, 3, 99);
    Write(obj + kActRaiserActionObject_SourceDescriptor, 0xf408);
    Write(obj + kActRaiserActionObject_LeftExtent, 8);
    s_eye_override = true;
    s_eye_draw.count = 1;
    s_eye_draw.parts[0] = (ActRaiserActorArtPart){.x=16,.y=0,.attributes=2};
    Scan();
    assert(s_position_count == 1);
    assert(s_positions[0].x == 108 && s_positions[0].y == 39);
    assert(Read(kActRaiserOamShadow + 2) == 2);
    /* A native three-part definition must stay empty when both acts are done. */
    s_eye_draw.count = 0;
    Scan();
    assert(s_position_count == 0);
  }
}
static void CheckTownCamera(int target, int shake, int expected) {
  Write(kActRaiserWram_SimCameraTargetX, target);
  Write(kActRaiserWram_SimCameraTargetY, 212);
  Write(0x19f65, (uint16_t)shake);
  Write(0x19f67, 3);
  CpuState cpu = {.S = 0x1ff, .ram = g_ram};
  assert(ActRaiser_UpdateSimCamera(&cpu) == RECOMP_RETURN_NORMAL);
  assert(Read(kActRaiserWram_Bg1CameraX) == expected);
  assert(Read(kActRaiserWram_Bg1CameraY) == 103);
  assert(!Read(0x19f65) && !Read(0x19f67) && cpu.S == 0x202);
}

static bool ArrowVisible(int anchor_x, int y) {
  CpuState cpu = {.X = kActRaiserWram_SimAngelArrowRecord, .S = 0x1ff, .ram = g_ram};
  Write(cpu.X + 0x0a, (uint16_t)(anchor_x - 4));
  Write(cpu.X + 0x0c, y);
  assert(ActRaiser_SimProjectileVisible(&cpu) == RECOMP_RETURN_NORMAL);
  return !cpu._flag_C;
}

static void CheckTownCameraY(int target, int shake, int expected) {
  Write(kActRaiserWram_SimCameraTargetX, 256);
  Write(kActRaiserWram_SimCameraTargetY, target);
  Write(0x19f67, (uint16_t)shake);
  CpuState cpu = {.S = 0x1ff, .ram = g_ram};
  assert(ActRaiser_UpdateSimCamera(&cpu) == RECOMP_RETURN_NORMAL);
  assert(Read(kActRaiserWram_Bg1CameraY) == expected);
  assert(!Read(0x19f67));
}

static void TestPortraitTown(void) {
  Reset(64);
  g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_NonAction;
  DisplayGeometry_SetOutputSize(600, 1040, false);
  DisplayGeometry_SetAutoVerticalBudget(64);
  g_settings.extended_aspect = kScreenAspect_Stretch;
  for (int town = kActRaiserSimulationTown_First; town <= kActRaiserSimulationTown_Last; ++town) {
    g_ram[kActRaiserWram_CurrentMap] = town;
    CheckTownCameraY(8, -1, 64);
    CheckTownCameraY(504, 1, kActRaiserTownCameraMaximumY - 64);
    CheckTownCameraY(240, 2, 130);
    assert(ArrowVisible(200, 66) && !ArrowVisible(200, 65));
    assert(ArrowVisible(200, 417) && !ArrowVisible(200, 418));
  }
  /* Both parts would wrap into the native viewport with only an 8-bit Y.
   * Exercise each emitter with a world position above or below it. */
  s_sim_test = true;
  const unsigned record = kActRaiserWram_SimWorldRecords;
  const unsigned composition = 0xD4FA;
  Write(record + 8, composition);
  Write(record + 0x0a, 120);
  Write(0x96, 130);
  g_ram[composition] = 1;
  g_ram[composition + 1] = 1;
  Write(composition + 4, 0x2001);
  const int sprite_y[] = {-41, 270};
  for (unsigned i = 0; i < 2; ++i) {
    Write(record + 0x0c, 130 + sprite_y[i] + 17);
    Write(0x98, 0);
    Write(0x9a, kActRaiserOamHighTable);
    Write(0x9c, 1);
    s_sim_part_count = s_sim_native_count = 0;
    CpuState cpu = {.X = record, .S = 0x1ff};
    assert((i ? ActRaiser_BuildSimSpritesAlt(&cpu) : ActRaiser_BuildSimSprites(&cpu))
           == RECOMP_RETURN_NORMAL);
    assert(s_position_count == 1 && s_positions[0].y == sprite_y[i]);
  }
  g_settings.sim3d_mode = true;
  CheckTownCameraY(8, 0, 0);
  CheckTownCameraY(504, 0, kActRaiserTownCameraMaximumY);
  g_settings.sim3d_mode = false;
  g_settings.extended_aspect = kScreenAspect_Auto;
  CheckTownCameraY(8, 0, 64);
  DisplayGeometry_SetAutoVerticalBudget(0);
}

static void TestClassicTownCamera(void) {
  Reset(0);
  g_ram[kActRaiserWram_MapGroup] = kActRaiserMapGroup_NonAction;
  g_settings.display_mode = kDisplayMode_WideFull;
  g_settings.extended_aspect = kScreenAspect_169;
  g_settings.ws_sim = g_settings.ws_sim_sprites = true;
  /* Action diorama can reserve 120 columns even when fewer are displayed. */
  DisplayGeometry_SetHorizontal(120, 71);
  for (int town = kActRaiserSimulationTown_First; town <= kActRaiserSimulationTown_Last; ++town) {
    g_ram[kActRaiserWram_CurrentMap] = town;
    CheckTownCamera(8, -1, 71);
    CheckTownCamera(504, 1, 185);
    CheckTownCamera(256, 2, 130);
  }
  CheckTownCamera(8, 0, 71);
  int l, r, t, b;
  ActRaiser_SimSpriteMargins(&l, &r, &t, &b);
  assert(l == 71 && r == 71 && t == 0 && b == 0);
  assert(ArrowVisible(0, 120) && ArrowVisible(397, 120));
  assert(!ArrowVisible(398, 120) && !ArrowVisible(70, 102));
  CheckTownCamera(504, 0, 185);
  assert(ArrowVisible(511, 120) && !ArrowVisible(512, 120));

  /* With native sprite clipping, camera follow must keep the angel in
   * the central 256 pixels all the way to either map edge. */
  g_settings.display_mode = kDisplayMode_Custom;
  g_settings.ws_sim_sprites = false;
  assert(!ArrowVisible(511, 120));
  CheckTownCamera(8, 0, 0);
  CheckTownCamera(504, 0, 256);
  g_settings.ws_sim_sprites = true;
  CheckTownCamera(504, 0, 185);
  g_settings.display_mode = kDisplayMode_WideFull;
  g_settings.sim3d_mode = true;
  CheckTownCamera(8, 0, 0);
  CheckTownCamera(504, 0, 256);
  /* 3D keeps the full capture budget for sprites and the independent
   * gameplay range for arrows, even when the displayed width is smaller. */
  CheckTownCamera(256, 0, 128);
  ActRaiser_SimSpriteMargins(&l, &r, &t, &b);
  assert(l == 120 && r == 120 && t == 0 && b == 0);
  assert(!ArrowVisible(127, 120));
  g_settings.sim_view_range = 32;
  assert(ArrowVisible(96, 120) && !ArrowVisible(95, 120));
  assert(ArrowVisible(128, 71) && !ArrowVisible(128, 70));
  g_settings.sim3d_mode = false;
  CheckTownCamera(8, 0, 71);
  assert(!ArrowVisible(71, 102));
  g_settings.ws_sim = false;
  CheckTownCamera(8, 0, 0);
  g_settings.ws_sim = true;
  g_settings.display_mode = kDisplayMode_WideRaw;
  CheckTownCamera(504, 0, 256);
  g_settings.display_mode = kDisplayMode_43;
  CheckTownCamera(8, 0, 0);
  g_settings.extended_aspect = kScreenAspect_Auto;
  g_settings.ws_sim = g_settings.ws_sim_sprites = false;
  DisplayGeometry_SetHorizontal(120, 120);
  CheckTownCamera(8, 0, 120);
  CheckTownCamera(504, 0, 136);
  assert(ArrowVisible(511, 120));
  DisplayGeometry_SetHorizontal(120, 0);
  CheckTownCamera(8, 0, 0);
  DisplayGeometry_SetHorizontal(120, 120);
  g_ram[kActRaiserWram_CurrentMap] = kActRaiserNonActionMap_Temple;
  CheckTownCamera(8, 0, 0);
  DisplayGeometry_SetHorizontal(0, 0);
}

static void TestCompleteBubblesAtWindowEdges(void) {
  /* The bottom part crosses the flat emitter's edge while the projected
   * bubble can still be visible above its roof. Check both emitters, every
   * edge, and the two-pixel bounce through each boundary. */
  const int edges[][2] = {{128,15}, {128,239}, {-8,128}, {264,128}};
  for (unsigned alternate = 0; alternate < 2; ++alternate)
    for (unsigned bubble = 0; bubble < 2; ++bubble)
      for (unsigned edge = 0; edge < 4; ++edge)
        for (int bounce = -3; bounce <= 3; ++bounce) {
          Reset(0);
          s_sim_test = true;
          const unsigned record = kActRaiserWram_SimWorldRecords;
          const unsigned composition = bubble ? 0xD32B : 0xD4FA;
          const int x = edges[edge][0] + (edge >= 2 ? bounce : 0);
          const int y = edges[edge][1] + (edge < 2 ? bounce : 0);
          Write(record + 8, composition);
          Write(record + 0x0a, (uint16_t)x);
          Write(record + 0x0c, (uint16_t)y);
          Write(0x9a, kActRaiserOamHighTable);
          Write(0x9c, 1);
          g_ram[composition] = 2;
          unsigned expected_native = 0;
          for (unsigned part = 0; part < 2; ++part) {
            const unsigned at = composition + 1 + part * 5;
            g_ram[at] = 1;  /* 16px part */
            g_ram[at + 1] = 8;
            g_ram[at + 2] = part ? 1 : 0xf1;
            Write(at + 3, 0x2001 + part);
            const int biased_y = y + (part ? 1 : -15);
            expected_native += (uint16_t)(x + 8) < kSimSpriteWindowBiasedWidth &&
                (uint16_t)biased_y < kSimSpriteWindowBiasedHeight;
          }
          CpuState cpu = {.X = record, .S = 0x1ff};
          assert((alternate ? ActRaiser_BuildSimSpritesAlt(&cpu)
                            : ActRaiser_BuildSimSprites(&cpu)) == RECOMP_RETURN_NORMAL);
          assert(s_sim_native_count == expected_native);
          assert(Read(0x98) == expected_native * 4);
          assert(s_position_count == expected_native);
          assert(s_sim_part_count == (bubble ? 2 : expected_native));
          assert(s_sim_clipped_count == (bubble ? 0 : 2 - expected_native));
          if (bubble)
            for (unsigned part = 0; part < 2; ++part) {
              assert(s_sim_parts[part].x == x - 8);
              assert(s_sim_parts[part].y == y - 32 + (int)part * 16);
              assert(s_sim_parts[part].size == 16);
              assert(s_sim_parts[part].tile_attr ==
                     (alternate ? 0x2601 + part : 0x2001 + part));
            }
        }
}

static void TestAutoDrawIgnoresManualProfile(void) {
  /* Square and wide drawables, flat and Diorama, retain the saved 4:3 flags.
   * Exercise both the object scan and component emitter, not a gate proxy. */
  for (unsigned diorama = 0; diorama < 2; ++diorama) {
    for (unsigned vertical = 0; vertical < 2; ++vertical) {
      Reset(vertical ? 37 : 0);
      g_settings = (Settings){.extended_aspect = kScreenAspect_Auto,
          .display_mode = kDisplayMode_43, .diorama_mode = diorama};
      s_ppu.margin_left = s_ppu.margin_right = vertical ? 0 : 43;
      const unsigned obj = Object(0, vertical ? -40 : 40, 1, 7);
      if (!vertical) Write(obj + kActRaiserActionObject_WorldX, 280);
      const uint16_t camera_x = Read(kActRaiserWram_Bg1CameraX);
      const uint16_t camera_y = Read(kActRaiserWram_Bg1CameraY);
      Scan();
      assert(s_position_count == 1);
      assert(s_positions[0].x == (vertical ? 100 : 280));
      assert(s_positions[0].y == (vertical ? -41 : 39));
      assert(Read(kActRaiserOamShadow + 2) == 7);
      assert(Read(obj + kActRaiserActionObject_Flags) &
          kActRaiserObjectFlag_OutsideActivation);
      assert(Read(kActRaiserWram_Bg1CameraX) == camera_x);
      assert(Read(kActRaiserWram_Bg1CameraY) == camera_y);
      assert(!g_settings.ws_sprites && !g_settings.ws_margin_objects &&
          !g_settings.ws_margin_activation);

      /* The same retained manual profile still culls margin-only actors. */
      g_settings.extended_aspect = kScreenAspect_169;
      Scan();
      assert(s_position_count == 0);
    }
  }
}

int main(int argc, char **argv) {
  if (argc == 2 && !strcmp(argv[1], "sim-camera")) {
    TestClassicTownCamera();
    TestPortraitTown();
    puts("classic SIM camera edge regression passed");
    return 0;
  }
  TestWaveRetentionWindow();
  TestPharaohPlaceholder();
  TestFittedCameraPreservesAuthenticActivation();
  TestActivationUsesDisplayedMargins();
  TestVerticalStatueActivationException();
  TestReceiverOwnership();
  TestVoxelCompositionOrigin();
  TestDeathHeimProjectionUsesSharedEmission();
  TestWallTorchGuardOwnership();
  TestAutoDrawIgnoresManualProfile();
  TestCaptureGuardParts();
  TestGuardReceiverOverflow();
  if (argc == 2 && !strcmp(argv[1], "sim-bubbles")) {
    TestCompleteBubblesAtWindowEdges();
    puts("SIM bubble edge regression passed");
    return 0;
  }
  if (argc == 2 && !strcmp(argv[1], "priority"))
    TestVerticalPartsCannotDisplaceNativeParts();
  else if (argc == 2 && !strcmp(argv[1], "empty"))
    TestEmptyCompositionIsEmpty();
  else
    TestFullPoolStillUpdatesActivation();
  puts("action sprite pool regression passed");
  return 0;
}
