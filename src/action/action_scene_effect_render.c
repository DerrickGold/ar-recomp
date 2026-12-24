#include "render/cloud_mesh.h"
#include "action/action_effect_receivers.h"
#include "action/action_exposure.h"
#include "action/action_light_kinds.h"
/* ActionSceneEffectRender: geometry for the effects placed in action scenes
 * (lava pits and reservoirs, molten rock, water splashes, waterfalls and their
 * mist, wall torches, statue fire, fireballs, the flaming wheel, projectiles),
 * each as particles plus lighting, and the dispatch from a scene effect to its
 * family. Lightning lives in action_scene_lightning_render.c.
 * Phase: pure.
 * Tests: tests/action_effect_render_test.c */
#include "action/action_effect_render_internal.h"

/* These families include light scattered through air. Keep that volume at
 * its authored depth as well as illuminating the artwork it passes across.
 * Soft lights opt into a diffuse volume; their default remains material-only. */
static bool HasLightVolume(const ActionEffectInstance *effect) {
  switch (effect->kind) {
    case kActionEffect_AuthoredLight: return effect->field_style.scatter>0;
    case kActionEffect_AuthoredStorm:
    case kActionEffect_AuthoredFan:
    case kActionEffect_AuthoredCanopy:
    case kActionEffect_ForestCanopyLight:
    case kActionEffect_TowerWindowLight:
    case kActionEffect_BloodpoolMoonlight:
    case kActionEffect_CastleLight:
    case kActionEffect_CastleSky:
      return true;
    default: return false;
  }
}

static bool IncludeSurfaceLighting(const ActionEffectInstance *effect, unsigned layer,
    ActionEffectProjectPointFn project, void *userdata, const ActionSceneEffectFrame *frame) {
  const unsigned mask = ActionEffectReceivers_FamilyMask(effect, &frame->members);
  const ActionEffectProjectionContext *context = project == ActionEffectSource_ProjectPoint
      ? &((ActionEffectSourceBatch *)userdata)->context
      : project == ActionEffectProjection_ProjectPoint ? userdata : NULL;
  const unsigned receiver = frame->light_receiver ? frame->light_receiver
                            : context             ? context->light_receiver
                                                  : 0;
  if (receiver)
    return ActionEffectReceivers_IsLight(effect->kind) &&
        (mask & receiver) && ActionEffectReceivers_Layer(effect) == layer;
  ActionEffectInstance routed = *effect;
  routed.tuning.light_receivers_set |= mask != ActionEffectReceivers_Mask(effect);
  routed.tuning.light_receivers = mask;
  effect = &routed;
  const bool material = context && context->scenery_lighting_only;
  const bool volume = HasLightVolume(effect);
  /* Scattering stays at the authored depth even when no foreground material
   * receives it. Receiver sampling has already selected the relevant lights. */
  if (ActionEffectReceivers_IsLight(effect->kind) &&
      !(ActionEffectReceivers_Mask(effect) & kActionReceiver_Scenery) &&
      (material || !volume)) return false;
  if (material) {
    const bool voxel = context->diorama_projection ? context->diorama_projection->voxel_scenery
                                                   : context->staged_voxel_scenery;
    if (voxel && layer == kActionEffectRenderLayer_Bg1Plane &&
        ActionEffectReceivers_VoxelCombatLight(effect)) return true;
    return ActionEffectReceivers_SurfaceLayer(effect) == layer;
  }
  if (ActionEffectReceivers_Layer(effect) != layer) return false;
  if (!context) return true;
  const bool surface = ActionEffectReceivers_SurfaceLight(effect);
  /* ForegroundLight/Bg1Light use a multiplicative blend, not visible airborne
   * scattering. Once in the material map they must not brighten the final
   * scene a second time. Rear additive ray volumes still draw normally. */
  return !(context->scenery_lighting_in_material && surface &&
           (!volume || layer == kActionEffectRenderLayer_ForegroundLight ||
            layer == kActionEffectRenderLayer_Bg1Light));
}

/* Calibrate incoming light independently of the visible volume/particles.
 * This scales the retained geometry for the existing material/receiver pass;
 * it adds no draw, texture, GPU synchronization or per-pixel operation. */
static bool ApplyIllumination(ActionEffectGeometryWriter *writer,
    const ActionEffectInstance *effect, int begin,
    ActionEffectProjectPointFn project, void *userdata) {
  if (!ActionLightKind_Supported(effect->kind)) return true;
  const ActionEffectProjectionContext *context = project == ActionEffectSource_ProjectPoint
      ? &((ActionEffectSourceBatch *)userdata)->context
      : project == ActionEffectProjection_ProjectPoint ? userdata : NULL;
  if (project != ActionEffectReceivers_ProjectPoint &&
      (!context || !context->scenery_lighting_only)) return true;
  const float gain = effect->tuning.illumination_set ? effect->tuning.illumination
      : ActionLightKind_Illumination(effect->kind);
  if (!isfinite(gain) || gain < 0 || gain > kActionLightIntensityMax) return false;
  if (gain != 1) {
    const ActionNativeMember tint = {.color=0xffffff,.intensity=gain};
    TintEffectMember(writer,&tint,begin,writer->vertex_count,true);
  }
  return true;
}

static float SurfacePulse(const ActionEffectInstance *effect,const ActionSurfaceField *f){
  const unsigned ticks=(unsigned)f->Clock[0]*effect->phase_ticks;
  const unsigned seed=(unsigned)effect->visual*(unsigned)f->Clock[1];
  return f->Pulse[0]+f->Pulse[1]*TriangleWave(ticks+seed,(unsigned)f->Clock[2])+
    f->Pulse[2]*TriangleWave(ticks+seed*(unsigned)f->Clock[4],(unsigned)f->Clock[3]);
}
static ActionEffectGlowStyle SurfaceStyle(const ActionSurfaceField *f, unsigned index, float width,
                                          float height, unsigned seed) {
  ActionEffectGlowStyle style = f->styles[index];
  const float *v = index ? f->Body : f->Spill;
  style.radius_x = fmaxf(v[0], width * v[2] + v[4]);
  style.radius_y = fmaxf(v[1], height * v[3] + v[5]);
  style.seed = seed;
  return style;
}

/* One source-alpha cloud puff. Unlike AppendGlow this is not a light and is
 * never submitted additively: its opaque-ish core actually conceals the hard
 * BG2/skybox seam, while two soft rings feather it into neighbouring puffs.
 * Per-puff radius, tint and opacity let four overlapping tiers imply volume
 * without a backend-specific 3D-noise shader. */
bool AppendSceneSoftCloud(
    ActionEffectGeometryWriter *writer,
    const ActionEffectInstance *effect,
    float local_x, float local_y, float local_radius_x, float local_radius_y,
    ArRenderColorF tint, float opacity, unsigned seed,
    ActionEffectProjectPointFn project_point, void *userdata) {
  _Static_assert(kActionSceneEffectWaterfallMistCloudVertices==kCloudPuffVertices&&
      kActionEffectGlowRings==kCloudPuffRings,"cloud puff batch capacity");
  float corners[kCloudPuffVertices][4];
  ArRenderColorF colors[4];
  const unsigned ticks=EffectVisualTicks(effect,(unsigned)effect->pulse_ticks)/4u;
  CloudMesh_Puff(corners,colors,&kCloudSoftPuff,kCircle32,tint,opacity,seed,ticks);
  return AppendBillboard(writer,effect,local_x,local_y,local_radius_x,local_radius_y,
      4,3,kCloudPuffSegments,corners,colors,project_point,userdata);
}

static bool AppendWaterfallMistCloudVolume(
    ActionEffectGeometryWriter *writer,
    const ActionEffectInstance *effect, const ActionSurfaceField *f, float pulse,
    ActionEffectProjectPointFn project_point, void *userdata) {
  if(!((unsigned)f->Components[0]&1))return true;
  const unsigned kColumns=(unsigned)f->CloudCounts[0],kTiers=(unsigned)f->CloudCounts[1];
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const float span = rect->x1 - rect->x0;
  const unsigned ticks = (unsigned)f->Clock[0] * (unsigned)effect->pulse_ticks;
  const float sx=effect->tuning.source_width_scale>0?effect->tuning.source_width_scale:1;
  const float sy=effect->tuning.source_height_scale>0?effect->tuning.source_height_scale:1;

  /* Back to front: broad cool banks establish depth, rising mid-tier puffs
   * break their upper silhouette, and the compact bright tier reads as fresh
   * foam boiling where the waterfall meets the cloud. */
  for (unsigned cloud = 0;
       cloud < kColumns*kTiers; cloud++) {
    const unsigned tier = cloud / kColumns;
    const unsigned column = cloud % kColumns;
    const unsigned seed = DeterministicHash_Mix32(
        (uint32_t)effect->pulse_generation ^
        ((uint32_t)cloud + 1u) * 0x9E3779B9u);
    const unsigned x_period = (unsigned)f->CloudPeriods[0] + tier * (unsigned)f->CloudPeriods[1] +
                              (seed & (unsigned)f->CloudPeriods[2]);
    const unsigned y_period = (unsigned)f->CloudPeriods[3] + tier * (unsigned)f->CloudPeriods[4] +
                              ((seed >> 4) & (unsigned)f->CloudPeriods[5]);
    float x_wave = TriangleWave(ticks + seed % x_period, x_period) * 2.0f - 1.0f;
    float y_wave = TriangleWave(
        ticks + (seed >> 8) % y_period, y_period);
    if (cloud & 1u) x_wave = -x_wave;
    const float lane = ((float)column + 0.5f) / (float)kColumns;
    const float jitter_x = (HashUnit(seed ^ 0x53u) - 0.5f) * f->CloudJitter[0];
    const float jitter_y = (HashUnit(seed ^ 0xB5u) - 0.5f) *
        (tier == 3u ? f->CloudJitter[2] : f->CloudJitter[1]);
    float x = rect->x0 + span * lane + sx*(f->tiers[tier][4] +
        jitter_x + x_wave * (f->CloudJitter[3] + f->CloudJitter[4] * (float)tier));
    float y = f->tiers[tier][0] + jitter_y -
        y_wave * (f->CloudJitter[5] + f->CloudJitter[6] * (float)tier);
    /* A fixed first anchor gives the production projection regression one
     * stable point while the other 23 puffs drift independently around it. */
    if (cloud == 0u && f->CloudPeriods[7]) {
      x = rect->x0 + span * lane;
      y = f->tiers[tier][0];
    }
    y *= sy;
    const float size_jitter = f->CloudShape[0] + f->CloudShape[1] * HashUnit(seed ^ 0x71u);
    const float breathe = f->CloudShape[2] + f->CloudShape[3] * TriangleWave(
        ticks + (seed >> 16) % (unsigned)f->CloudPeriods[6], (unsigned)f->CloudPeriods[6]);
    const float opacity = f->tiers[tier][3] *
        (f->CloudShape[4] + f->CloudShape[5] * pulse) *
        (f->CloudShape[6] + f->CloudShape[7] * HashUnit(seed ^ 0xA7u));
    if (!AppendSceneSoftCloud(writer, effect, x, y, sx * f->tiers[tier][1] * size_jitter * breathe,
                              sy * f->tiers[tier][2] * size_jitter / breathe,
                              ((ArRenderColorF){f->tiers[tier][5], f->tiers[tier][6],
                                                f->tiers[tier][7], f->tiers[tier][8]}),
                              opacity, seed, project_point, userdata))
      return false;
  }
  return true;
}

/* ── Independent scene lights ─────────────────────────────────────────────
 *
 * Scene effects intentionally reuse the same ring-gradient geometry and SDL
 * additive submission as spells. No renderer shader or backend-specific
 * uniform path is involved: GLSL/SPIR-V/MSL support therefore does not gate
 * these accents, and SDL's software/D3D renderers receive the same batch.
 * Unlike a spell cast, each scene record remains an independent light centre. */

bool SceneActorHeading(const ActionEffectInstance *effect,
                              float *x, float *y) {
  if (!effect || !x || !y) return false;
  const float vx = (float)effect->velocity_x;
  const float vy = (float)effect->velocity_y;
  const float speed = hypotf(vx, vy);
  if (speed < 0.001f) return false;
  *x = vx / speed;
  *y = vy / speed;
  return true;
}

static void SceneFireballHeading(const ActionEffectInstance *effect, const ActionProjectileField *f,
                                 float *x, float *y) {
  if(SceneActorHeading(effect,x,y))return;
  const float *rest = effect->kind == kActionEffect_MarahnaFireball &&
                              effect->phase == kActionEffectPhase_MarahnaFireballOrb
                          ? f->OrbHeading
                          : f->RestHeading;
  *x=rest[0];*y=rest[1];
}

/* Centres of the twelve 16x16 fireball parts in the wheel's four measured
 * full-ring compositions ($5276/$5398/$54BA/$55DC). The compositions rotate
 * tile art and flip selection, but this symmetric set of authored centres is
 * invariant. Keeping the literal OAM-local anchors prevents a procedural
 * circle from drifting away from the authentic square-round silhouette. */
static const float
kFlamingWheelFireballAnchors[kActionSceneEffectFlamingWheelFireballs][2] = {
  {-24.0f, -24.0f}, {-8.0f, -24.0f}, {8.0f, -24.0f}, {24.0f, -24.0f},
  {-24.0f,  -8.0f}, {24.0f,  -8.0f},
  {-24.0f,   8.0f}, {24.0f,   8.0f},
  {-24.0f,  24.0f}, {-8.0f,  24.0f}, {8.0f,  24.0f}, {24.0f,  24.0f},
};

static bool FlamingWheelHasAuthoredFireballRing(
    const ActionEffectInstance *effect) {
  if (!effect || effect->kind != kActionEffect_FlamingWheel) return false;
  return effect->composition == 0x5276 || effect->composition == 0x5398 ||
      effect->composition == 0x54BA || effect->composition == 0x55DC;
}

static bool AppendFlamingWheelFireballLighting(
    ActionEffectGeometryWriter *writer,
    const ActionEffectInstance *effect, float pulse,
    ActionEffectProjectPointFn project_point, void *userdata) {
  if (!FlamingWheelHasAuthoredFireballRing(effect)) return true;
  for (unsigned i = 0; i < kActionSceneEffectFlamingWheelFireballs; i++) {
    const ActionEffectGlowStyle flame = {
      .radius_x = 10.5f, .radius_y = 12.5f,
      .ring_scale = {0.20f, 0.60f, 1.0f},
      .centre = {1.00f, 1.00f, 0.78f, 0.72f},
      .ring = {{1.00f, 0.70f, 0.16f, 0.42f},
               {1.00f, 0.22f, 0.01f, 0.15f},
               {0.72f, 0.04f, 0.00f, 0.00f}},
      .flare = 0.34f, .rise = 0.38f,
      .axis_x = 1.0f, .lift_y = -1.0f,
      .seed = (unsigned)effect->pulse_generation + i * 0x45D9u,
    };
    if (!AppendGlow(writer, effect, &flame, pulse,
                    kFlamingWheelFireballAnchors[i][0],
                    kFlamingWheelFireballAnchors[i][1],
                    project_point, userdata))
      return false;
  }
  return true;
}

static unsigned LavaReservoirGlowSegmentCount(
    const ActionEffectInstance *effect,const ActionSurfaceField *f) {
  if (!effect || effect->kind != kActionEffect_AitosLavaReservoir ||
      effect->geometry.kind != kActionEffectGeometry_Rect)
    return 0;
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const float width = rect->x1 - rect->x0;
  if (!isfinite(width) || width <= 0.0f) return 0;
  if (width > (float)(kActionSceneEffectMaxLavaGlowSegments *
                      f->Segments[0]))
    return kActionSceneEffectMaxLavaGlowSegments + 1u;
  return (unsigned)ceilf(
      width / (float)f->Segments[0]);
}

typedef struct MoltenBubble {
  unsigned seed;
  float x,y,radius,age;
} MoltenBubble;

/* The same analytic event drives the dome, droplets and illumination. Its
 * identity depends on the captured source, never camera position or playback
 * history. Small lakes use fewer sites than long crossings. */
static unsigned MoltenBubbleCount(const ActionEffectInstance *e,const ActionSurfaceField *f) {
  unsigned count=(unsigned)f->MoltenBursts[0];
  if(e->kind==kActionEffect_AitosLavaReservoir) {
    const float width=e->geometry.data.rect.x1-e->geometry.data.rect.x0;
    const unsigned sites=(unsigned)ceilf(width/96);
    if(count>sites)count=sites;
  }
  return count;
}
static bool MoltenBubbleAt(const ActionEffectInstance *e,const ActionSurfaceField *f,
    unsigned index,MoltenBubble *out) {
  const ActionEffectLocalRect *r=&e->geometry.data.rect;
  const float *m=f->MoltenSurface,*b=f->MoltenBursts;
  const float width=r->x1-r->x0,height=r->y1-r->y0;
  const unsigned identity=e->pulse_generation^(index+17)*0x85ebca6bu;
  const unsigned period=(unsigned)b[1]+identity%((unsigned)b[1]/3+1);
  const unsigned clock=e->pulse_ticks+identity%period,cycle=clock/period;
  const float age=(clock%period)/(period*b[2]);
  if(age>=1)return false;
  const unsigned seed=identity^(cycle+1)*0xc2b2ae35u;
  const float radius=fminf(b[4]*(.7f+.3f*HashUnit(seed^101)),width*.1f);
  const float inset=radius*2.5f;
  const float x=r->x0+inset+HashUnit(seed^47)*fmaxf(0,width-2*inset);
  const float surface=(r->y0+r->y1)*.5f-height*m[5];
  const float y=surface+(HashUnit(seed^11)-.5f)*fminf(m[3],height*.3f);
  *out=(MoltenBubble){seed,x,y,radius,age};
  return true;
}
static float MoltenBubbleFlash(float age) {
  if(age<=.20f||age>=.58f)return 0;
  const float pulse=sinf((age-.20f)/.38f*3.14159265f);
  return pulse*pulse;
}
static float NativeBubbleFlash(const ActionNativeBubbleEvent *bubble) {
  if(!bubble->cadence||bubble->cadence>16)return 0;
  const float phase=bubble->age/(float)bubble->cadence;
  if(phase<=1.5f||phase>=3.75f)return 0;
  const float t=(phase-1.5f)/2.25f;
  const float pulse=sinf(t*3.14159265f);
  return pulse*pulse;
}

enum {
  kLavaBurstMax = 4 + kActionNativeBubbleMax
}; /* Validated procedural sites plus captured mounds. */
typedef struct LavaBurst {
  float x,y,reach,height,lift,flash; /* lift is a fraction of reach. */
  const ActionNativeBubbleEvent *native;
} LavaBurst;

/* One description owns the flash envelope and footprint used by both mesh
 * lighting and mist. Keep native world anchors for exact sample arithmetic;
 * x/y are local coordinates for the geometry and shadow builders. */
static unsigned PrepareLavaBursts(const ActionEffectInstance *e,const ActionSurfaceField *f,
    const ActionSceneEffectFrame *frame,LavaBurst bursts[kLavaBurstMax]) {
  unsigned count=0;
  const unsigned sites=f->BurstLight[0]>0?MoltenBubbleCount(e,f):0;
  for(unsigned i=0;i<sites&&count<kLavaBurstMax;++i) {
    MoltenBubble bubble;
    if (!MoltenBubbleAt(e, f, i, &bubble)) continue;
    const float flash=MoltenBubbleFlash(bubble.age)*f->BurstLight[0],reach=f->BurstLight[1];
    if(flash<=0)continue;
    bursts[count++]=(LavaBurst){.x=bubble.x,.y=bubble.y,.reach=reach,
        .height=reach*.55f,.lift=.45f,.flash=flash};
  }
  if (frame && f->NativeReaction[0] > 0)
    for (unsigned i = 0; i < frame->native_bubble_count && count < kLavaBurstMax; ++i) {
      const ActionNativeBubbleEvent *b = &frame->native_bubbles[i];
      if (b->owner != e->generation) continue;
      const float flash = NativeBubbleFlash(b) * f->NativeReaction[0], reach = f->NativeReaction[1];
      if (flash <= 0) continue;
      bursts[count++] = (LavaBurst){.x = b->x - e->world_x,
                                    .y = b->y - e->world_y,
                                    .reach = reach,
                                    .height = reach * .65f,
                                    .lift = .35f,
                                    .flash = flash,
                                    .native = b};
    }
  return count;
}
static float LavaLightMotion(const ActionEffectInstance *e,const ActionSurfaceField *f,
    float phase,float seed,float x,float y) {
  if(f->UpMotion[0]<=0)return 1;
  const float position=(e->world_x+x+y*.28f)*6.2831853f/f->UpMotion[1];
  const float warp=sinf(position*.47f+phase+seed)*.65f;
  return 1+f->UpMotion[0]*(.65f*sinf(position-phase+warp+seed)+
      .35f*sinf(position*1.61f+phase*2-seed));
}
void ActionLavaActivity_Sample(const ActionSceneEffectFrame *frame,
    const ArRenderPointF *points,unsigned count,float *light) {
  for(unsigned i=0;i<count;++i)light[i]=0;
  if (!count || !frame || frame->decoration_count > kActionSceneDecorationMaxInstances ||
      frame->native_bubble_count > kActionNativeBubbleMax)
    return;
  const ActionSurfaceField *f =
      (frame->surface_fields_valid & 2) ? &frame->surface_fields[1] : ActionSurfaceField_Bundled(1);
  if(!f||(!f->BurstLight[0]&&!f->NativeReaction[0])||!((unsigned)f->Components[0]&1))return;
  for(unsigned i=0;i<frame->decoration_count;++i) {
    const ActionEffectInstance *e=&frame->decorations[i];
    if(e->kind!=kActionEffect_AitosLavaReservoir||!(e->flags&kActionEffectFlag_Visible)||
        (e->flags&kActionEffectFlag_LightingOff)||e->geometry.kind!=kActionEffectGeometry_Rect||
        !(ActionEffectReceivers_Mask(e)&kActionReceiver_Scenery))continue;
    const ActionEffectLocalRect *r=&e->geometry.data.rect;
    const float reach=fmaxf(f->BurstLight[1],f->NativeReaction[1]);
    const ActionEffectLocalRect bounds={e->world_x+r->x0-reach,e->world_y-reach*2,
        e->world_x+r->x1+reach,e->world_y+reach};
    LavaBurst bursts[kLavaBurstMax];
    unsigned burst_count = 0;
    bool prepared = false;
    const float intensity=e->tuning.active?e->tuning.intensity:1;
    for(unsigned p=0;p<count;++p) {
      const float x=points[p].x,y=points[p].y;
      if(x<bounds.x0||x>bounds.x1||y<bounds.y0||y>bounds.y1)continue;
      if(!prepared){burst_count=PrepareLavaBursts(e,f,frame,bursts);prepared=true;}
      for(unsigned j=0;j<burst_count;++j) {
        const LavaBurst *b=&bursts[j];
        const float dx=(b->native?x-b->native->x:x-e->world_x-b->x)/b->reach;
        const float dy=((b->native?y-b->native->y:y-e->world_y-b->y)+b->reach*b->lift)/b->height;
        const float falloff=fmaxf(0,1-dx*dx-dy*dy);
        light[p]+=b->flash*falloff*falloff*intensity;
      }
    }
  }
  for(unsigned i=0;i<count;++i)light[i]=fminf(1,light[i]);
}
float ActionLavaActivity_Light(const ActionSceneEffectFrame *frame,float x,float y) {
  const ArRenderPointF point={x,y};float light;
  ActionLavaActivity_Sample(frame,&point,1,&light);
  return light;
}
static bool AppendLavaBurstLighting(ActionEffectGeometryWriter *,const ActionEffectInstance *,
    const ActionSurfaceField *,ActionEffectProjectPointFn,void *);

/* The lake is an extended source. Every point across its lip has the same
 * upward falloff, with feathered banks and no brighter overlap between point
 * lights. Each strip samples shadows from its nearest part of the surface.
 * The existing geometry/material paths serve CPU, WASM and resident GPU. */
static bool AppendLavaUpLight(ActionEffectGeometryWriter *writer,
    const ActionEffectInstance *effect,const ActionSurfaceField *f,unsigned segments,
    ActionEffectProjectPointFn project,ActionEffectClipBoundsFn clip_fn,void *context) {
  const ActionEffectLocalRect *r=&effect->geometry.data.rect;
  const float reach=f->UpLight[1],feather=f->UpLight[2];
  ActionEffectInstance mesh=*effect;
  mesh.flags|=kActionEffectFlag_ClippedMesh;
  mesh.geometry.data.rect=(ActionEffectLocalRect){r->x0-feather,-reach,r->x1+feather,16};
  ActionEffectLocalRect clip=mesh.geometry.data.rect;
  if(clip_fn&&!clip_fn(context,&mesh,&clip))return true;
  const unsigned columns=segments*2;
  const unsigned ticks=effect->pulse_ticks+(effect->pulse_generation&65535u);
  const float pulse=f->Pulse[0]+f->Pulse[1]*TriangleWave(ticks,(unsigned)f->Clock[2])+
      f->Pulse[2]*TriangleWave(ticks,(unsigned)f->Clock[3]);
  const float phase = f->UpMotion[0] > 0 ? (effect->pulse_ticks % (unsigned)f->UpMotion[2]) *
                                               6.2831853f / f->UpMotion[2]
                                         : 0;
  const float seed=f->UpMotion[0]>0?HashUnit(effect->pulse_generation^0x92u)*6.2831853f:0;
  const float rows[]={-reach,-reach*.75f,-reach*.5f,-reach*.25f,0,16};
  float alpha[2][6];
  for(unsigned col=0;col<columns+2;++col) {
    const float x0=col? r->x0+(r->x1-r->x0)*(col-1)/columns:r->x0-feather;
    const float x1=col<=columns?r->x0+(r->x1-r->x0)*col/columns:r->x1+feather;
    const float source_x=fmaxf(r->x0,fminf(r->x1,(x0+x1)*.5f));
    /* Adjacent quads share light samples. Keep their original vertex order,
     * clipping and per-strip shadow source, but evaluate each corner once. */
    if(col)memcpy(alpha[0],alpha[1],sizeof(alpha[0]));
    for(unsigned edge=col?1:0;edge<2;++edge) {
      const float x=edge?x1:x0;
      const float side=fmaxf(0,fminf(1,fminf(x-(r->x0-feather),(r->x1+feather)-x)/feather));
      for(unsigned row=0;row<6;++row) {
        const float y=rows[row],height=y>0?1-y/16:1+y/reach;
        alpha[edge][row]=f->UpLight[0]*pulse*side*height*height*
            LavaLightMotion(effect,f,phase,seed,x,y);
      }
    }
    for(unsigned row=0;row<5;++row) {
      const int begin=writer->vertex_count;
      ArRenderVertex2D vertices[4]={0};
      const float xy[4][2]={{x0,rows[row]},{x1,rows[row]},{x1,rows[row+1]},{x0,rows[row+1]}};
      const float opacity[]={alpha[0][row],alpha[1][row],alpha[1][row+1],alpha[0][row+1]};
      for(unsigned i=0;i<4;++i) {
        vertices[i]=(ArRenderVertex2D){.position={xy[i][0],xy[i][1]},
          .color={f->UpColor[0],f->UpColor[1],f->UpColor[2],opacity[i]}};
      }
      if(!AppendSceneClippedQuad(writer,&mesh,vertices,&clip,project,context))return false;
      if (f->UpLight[3] > 0)
        ActionSceneryShadow_Apply(writer, begin, &mesh, source_x, -12, false, f->UpLight[3],
                                  project, context);
    }
  }
  return true;
}

/* Long Act-2 lakes cannot use one reservoir-wide radial gradient: its outer
 * ring is intentionally transparent, so the ends look unlit until the camera
 * approaches the lake centre. Overlapping bounded emitters keep every part of
 * the lip locally hot and also follow Diorama perspective more faithfully. */
static bool AppendLavaReservoirLighting(ActionEffectGeometryWriter *writer,
                                        const ActionEffectInstance *effect,
                                        const ActionSurfaceField *f, float pulse,
                                        ActionEffectProjectPointFn project_point,
                                        ActionEffectClipBoundsFn clip_bounds, void *userdata) {
  if(!((unsigned)f->Components[0]&1))return true;
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const unsigned segments = LavaReservoirGlowSegmentCount(effect,f);
  if (!segments || segments > kActionSceneEffectMaxLavaGlowSegments)
    return false;
  if (f->UpLight[0] > 0 &&
      !AppendLavaUpLight(writer, effect, f, segments, project_point, clip_bounds, userdata))
    return false;
  const float segment_width = (rect->x1 - rect->x0) / (float)segments;
  for (unsigned i = 0; i < segments; i++) {
    const float centre_x = rect->x0 + ((float)i + 0.5f) * segment_width;
    const ActionEffectGlowStyle spill =
        SurfaceStyle(f, 0, segment_width, 0, (unsigned)effect->generation + i * 0x5BD1u);
    const ActionEffectGlowStyle body =
        SurfaceStyle(f, 1, segment_width, 0, (unsigned)effect->pulse_generation + i * 0x7A4Du);
    if ((!f->UpLight[0] &&
         !AppendGlowAtTicks(writer, effect, &spill, pulse, centre_x + f->Spill[31], f->Spill[32],
                            project_point, userdata,
                            (unsigned)f->Clock[0] * effect->pulse_ticks)) ||
        !AppendGlowAtTicks(writer, effect, &body, pulse, centre_x + f->Body[31], f->Body[32],
                           project_point, userdata, (unsigned)f->Clock[0] * effect->pulse_ticks))
      return false;
  }
  return AppendLavaBurstLighting(writer,effect,f,project_point,userdata);
}

const ActionEffectProjectionContext *
SceneVoxelVolumeContext(const ActionEffectGeometryWriter *writer,
                        const ActionEffectInstance *effect, ActionEffectProjectPointFn project,
                        void *userdata) {
  const ActionEffectProjectionContext *context=writer->source?&writer->source->context:
      project==ActionEffectProjection_ProjectPoint?userdata:NULL;
  const bool voxel=context && (context->diorama_projection?
      context->diorama_projection->voxel_scenery:context->staged_voxel_scenery);
  return voxel && effect->projection_plane==kActionEffectProjectionPlane_Bg1?context:NULL;
}

bool AppendSceneVolumeParticle(ActionEffectGeometryWriter *writer,
                               const ActionEffectInstance *effect, float x, float y,
                               float previous_x, float previous_y, float width, float reach,
                               float depth, ArRenderColorF color,
                               ActionEffectProjectPointFn project, void *userdata) {
  const ActionEffectProjectionContext *context =
      SceneVoxelVolumeContext(writer, effect, project, userdata);
  if(!context)
    return AppendSceneParticle(writer, effect, x, y, previous_x, previous_y, width, reach, color,
                               project, userdata);
  if(writer->source) {
    const bool ok = ActionEffectSource_VolumeParticle(writer->source, effect, x, y, previous_x,
                                                      previous_y, width, reach, depth, color);
    writer->vertex_count = (int)writer->source->count;
    return ok;
  }
  ActionEffectProjectionContext volume;
  DioramaProjection projection;
  if(!ActionEffectProjection_VolumeContext(context,depth,&volume,&projection))return true;
  return AppendSceneParticle(writer, effect, x, y, previous_x, previous_y, width, reach, color,
                             project, &volume);
}

bool AppendSceneParticle(ActionEffectGeometryWriter *writer,
                                const ActionEffectInstance *effect,
                                float x, float y, float previous_x,
                                float previous_y, float width, float reach,
                                ArRenderColorF color,
                                ActionEffectProjectPointFn project_point,
                                void *userdata) {
  const ActionEffectProjectionContext *context=writer->source?&writer->source->context:
      project_point==ActionEffectProjection_ProjectPoint?userdata:NULL;
  if (effect->render_layer==kActionEffectRenderLayer_Bg2SourceAlpha &&
      context && context->diorama_projection) {
    /* These particles are part of the wall's source artwork. Construct the
     * complete diamond in native texels, then clip/project its triangles.
     * A screen-sized particle would acquire a different width when an
     * anisotropic sky mapping is inverted into the source texture. */
    float dx=x-previous_x,dy=y-previous_y;
    const float length=hypotf(dx,dy);
    if (length<.001f) { dx=0;dy=-1; }
    else { dx/=length;dy/=length; }
    const ArRenderVertex2D vertices[4]={
      {.position={x+dx*reach,y+dy*reach},.color=color},
      {.position={x-dy*width,y+dx*width},.color=color},
      {.position={x-dx*reach,y-dy*reach},.color=color},
      {.position={x+dy*width,y-dx*width},.color=color}};
    ActionEffectLocalRect clip={-1e9f,-1e9f,1e9f,1e9f};
    if (!writer->source && !ActionEffectProjection_ViewBounds(context,effect,&clip)) return true;
    if (effect->flags&kActionEffectFlag_ClipToRect) {
      clip.x0 = fmaxf(clip.x0, effect->clip_rect.x0);
      clip.y0 = fmaxf(clip.y0, effect->clip_rect.y0);
      clip.x1 = fminf(clip.x1, effect->clip_rect.x1);
      clip.y1 = fminf(clip.y1, effect->clip_rect.y1);
    }
    if (clip.x0>=clip.x1 || clip.y0>=clip.y1) return true;
    ActionEffectInstance mesh=*effect;
    mesh.flags|=kActionEffectFlag_ClippedMesh;
    return AppendSceneClippedQuad(writer,&mesh,vertices,&clip,project_point,userdata);
  }
  if (writer->source) {
    const bool ok = ActionEffectSource_Particle(writer->source, effect, x, y,
        previous_x, previous_y, width, reach, color);
    writer->vertex_count = (int)writer->source->count;
    return ok;
  }
  ArRenderPointF position, previous;
  float scale_x, scale_y;
  if (!ProjectWithScale(effect, project_point, userdata, x, y, &position,
                        &scale_x, &scale_y) ||
      !project_point(userdata, effect, previous_x, previous_y, &previous))
    return true;
  const float output_scale = fmaxf(0.5f, (scale_x + scale_y) * 0.5f);
  float dx = position.x - previous.x;
  float dy = position.y - previous.y;
  const float length = hypotf(dx, dy);
  if (length < 0.001f) {
    dx = 0.0f;
    dy = -1.0f;
  } else {
    dx /= length;
    dy /= length;
  }
  width *= output_scale;
  reach *= output_scale;
  if (!Reserve(writer, 4, 6)) return false;
  const int base = writer->vertex_count;
  writer->vertices[writer->vertex_count++] = (ArRenderVertex2D){
    {position.x + dx * reach, position.y + dy * reach}, color, {0.0f, 0.0f}};
  writer->vertices[writer->vertex_count++] = (ArRenderVertex2D){
    {position.x - dy * width, position.y + dx * width}, color, {0.0f, 0.0f}};
  writer->vertices[writer->vertex_count++] = (ArRenderVertex2D){
    {position.x - dx * reach, position.y - dy * reach}, color, {0.0f, 0.0f}};
  writer->vertices[writer->vertex_count++] = (ArRenderVertex2D){
    {position.x + dy * width, position.y - dx * width}, color, {0.0f, 0.0f}};
  static const int kQuad[6] = {0, 1, 2, 0, 2, 3};
  for (int i = 0; i < 6; i++)
    writer->indices[writer->index_count++] = base + kQuad[i];
  return true;
}

SceneParticleClock
SceneParticleClockAt(const ActionEffectInstance *effect, unsigned visual_ticks,
                     unsigned index, SceneParticleLifetime timing) {
  const uint32_t seed = DeterministicHash_Mix32(
      effect->pulse_generation * 0x9E3779B9u ^
      (uint32_t)effect->record_address * 0x85EBCA6Bu ^ index * 0xC2B2AE35u);
  const unsigned lifetime =
      timing.minimum + ((seed >> timing.seed_shift) & timing.seed_mask);
  const unsigned birth_phase = seed % lifetime;
  const unsigned age = (visual_ticks + birth_phase) % lifetime;
  const float t = (float)age / (float)(lifetime - 1u);
  return (SceneParticleClock){seed, t, fmaxf(0.0f, t - 0.14f)};
}

ArRenderColorF SceneParticleColor(ArRenderColorF hot,
                                         ArRenderColorF cool,
                                         SceneParticleClock clock) {
  ArRenderColorF color = MixColor(hot, cool, clock.t);
  const float birth_fade = fminf(1.0f, clock.t * 8.0f);
  const float retirement_fade = 1.0f - clock.t;
  color.a *= birth_fade * retirement_fade *
             (0.82f + 0.18f * HashUnit(clock.seed ^ 0xA7u));
  return color;
}

/* Molten detail stays attached to the captured pit, never to the viewport.
 * Eight-sided, feathered rings expose the original animated lava between hot
 * seams. No particle simulation, textures, or additional render pass. */
static bool AppendMoltenRing(ActionEffectGeometryWriter *writer,
    const ActionEffectInstance *effect,float x,float y,float rx,float ry,
    ArRenderColorF color,float fill,bool crust,unsigned seed,unsigned ticks,
    ActionEffectProjectPointFn project,void *context) {
  enum {kSegments=8};
  float corners[1+3*kSegments][4]={{0}};
  const float radii[]={.48f,.76f,1};
  ArRenderColorF colors[]={color,color,color,color};
  colors[0].a *= fill;
  colors[1].a *= .4f;
  colors[3].a = 0;
  /* Complete definitions require alpha placement for molten detail. Older
   * fields retain their glow/embers and draw layer through the codec upgrade. */
  if(crust&&effect->render_layer==kActionEffectRenderLayer_WorldDust) {
    colors[0]=(ArRenderColorF){.12f,.028f,.009f,color.a*.9f};
    colors[1]=(ArRenderColorF){.23f,.046f,.012f,color.a*.8f};
  }
  for (unsigned s = 0; s < kSegments; ++s) {
    /* All three rings share one silhouette; only their radii differ. */
    const float shape = 1 + .12f * FlameSilhouette(seed, ticks, (int)s * 4);
    for (unsigned r = 0; r < 3; ++r) {
      const unsigned at = 1 + r * kSegments + s;
      const float radius = radii[r] * shape;
      corners[at][0] = kCircle32[s * 4][0] * radius;
      corners[at][3] = kCircle32[s * 4][1] * radius;
    }
  }
  return AppendBillboard(writer,effect,x,y,rx,ry,0,0,kSegments,corners,colors,project,context);
}

static bool AppendLavaBurstLighting(ActionEffectGeometryWriter *w,const ActionEffectInstance *e,
    const ActionSurfaceField *f,ActionEffectProjectPointFn project,void *context) {
  /* Smooth spills above the lip; a molten seam's bright outer ring would
   * expose a polygon below the lava instead of lighting nearby scenery. */
  static const ActionEffectGlowStyle styles[]={
    {.ring_scale={.18f,.65f,1},.centre={1,.52f,.12f,.75f},
     .ring={{1,.46f,.08f,.5f},{1,.36f,.04f,.1f},{1,.3f,.02f,0}},.axis_x=1},
    {.ring_scale={.18f,.65f,1},.centre={1,.57f,.14f,.65f},
     .ring={{1,.44f,.07f,.4f},{1,.3f,.025f,.1f},{1,.2f,.01f,0}},.axis_x=1}
  };
  LavaBurst bursts[kLavaBurstMax];
  const unsigned count=PrepareLavaBursts(e,f,w->frame,bursts);
  for(unsigned i=0;i<count;++i) {
    const LavaBurst *b=&bursts[i];
    ActionEffectGlowStyle spill=styles[b->native!=NULL];
    spill.radius_x = b->reach;
    spill.radius_y = b->height;
    const int begin=w->vertex_count;
    if (!AppendGlowAtTicks(w, e, &spill, b->flash, b->x, b->y - b->reach * b->lift, project,
                           context, 0))
      return false;
    if(f->UpLight[3]>0)ActionSceneryShadow_Apply(w,begin,e,b->x,b->native?b->y-2:-12,
        false,f->UpLight[3],project,context);
  }
  return true;
}

static bool AppendMoltenSurface(ActionEffectGeometryWriter *w,
    const ActionEffectInstance *e,const ActionSurfaceField *f,
    ActionEffectProjectPointFn project,void *context) {
  const ActionEffectLocalRect *r=&e->geometry.data.rect;
  const float *m=f->MoltenSurface,*b=f->MoltenBursts;
  const float width=r->x1-r->x0,height=r->y1-r->y0;
  const float surface=(r->y0+r->y1)*.5f-height*m[5];
  const bool lake=e->kind==kActionEffect_AitosLavaReservoir;
  const unsigned cells=lake?(unsigned)fminf(m[1],ceilf(width/20)):(unsigned)m[1];
  const unsigned ticks=e->pulse_ticks;
  const ArRenderColorF molten = {f->MoltenColor[0], f->MoltenColor[1], f->MoltenColor[2],
                                 f->MoltenColor[3]};
  if(m[0]>0)for(unsigned i=0;i<cells;++i) {
    const unsigned seed=e->pulse_generation^(i+1)*0x9e3779b9u;
    const unsigned period=(unsigned)m[2]+(unsigned)(HashUnit(seed^71)*m[2]*.43f);
    const float t=((ticks+seed%period)%period)/(float)period;
    const float phase=t*6.2831853f;
    const float wave=sinf(phase);
    const float lane=width/cells;
    const float rx=fminf(width*.12f,3+4*HashUnit(seed^53))*(.78f+.22f*wave);
    const float margin=rx*1.15f;
    const float drift=sinf(phase+HashUnit(seed^197)*6.2831853f)*fminf(m[4],lane*.4f);
    const float x=fmaxf(r->x0+margin,fminf(r->x1-margin,r->x0+lane*(i+.5f)+drift));
    const float depth=fminf(m[3],height*.3f);
    float y=surface+(HashUnit(seed^163)-.5f)*depth;
    float ry=.8f+HashUnit(seed^257)*1.5f;
    if(lake) {
      ry=fminf(ry,height*.3f);
      y=fmaxf(r->y0+ry*1.15f,fminf(r->y1-ry*1.15f,y));
    }
    ArRenderColorF tint=molten;
    tint.a*=m[0]*(.5f+.5f*wave*wave);
    tint.g+=(1-tint.g)*.2f*TriangleWave(ticks+seed,period);
    /* Shape deformation follows the editable flow period too; slowing the
     * drift must not leave a fast, independently writhing luminous edge. */
    const unsigned flow_ticks=ticks*64u/period;
    if(!AppendMoltenRing(w,e,x,y,rx,ry,tint,.08f,true,seed,flow_ticks,project,context))return false;
  }
  for(unsigned i=0;i<MoltenBubbleCount(e,f);++i) {
    MoltenBubble bubble;
    if (!MoltenBubbleAt(e, f, i, &bubble)) continue;
    const unsigned seed=bubble.seed;
    const float age=bubble.age,radius=bubble.radius,x=bubble.x,y=bubble.y;
    if(age<.34f) {
      const float swell=sinf(age/.34f*3.14159265f);
      ArRenderColorF tint = molten;
      tint.a *= swell;
      if(!AppendMoltenRing(w,e,x,y-radius*.3f*swell,radius*(.5f+swell*.5f),
          radius*(.25f+.65f*swell),tint,.25f,false,seed,ticks/5,project,context))return false;
    }
    if(age>=.24f) {
      const float t=(age-.24f)/.76f;
      /* Every droplet falls back inside the pit. The launch and landing
       * envelopes keep cycle/seed changes invisible when seeking or scrolling. */
      for(unsigned drop=0;drop<5;++drop) {
        const unsigned s=seed^(drop+1)*97;
        const float reach=b[3]*(.45f+.55f*HashUnit(s^23));
        const float spread=(HashUnit(s^17)*2-1)*fminf(radius*2,fmaxf(0,fminf(x-r->x0,r->x1-x)-3));
        const float px=x+spread*t,py=y-4*reach*t*(1-t);
        const float previous=fmaxf(0,t-.025f);
        ArRenderColorF tint=MixColor((ArRenderColorF){1,.72f,.18f,.95f},molten,t);
        tint.a*=fminf(1,t*18)*fminf(1,(1-t)*6);
        const float size=fminf(width*.05f,.55f+.65f*HashUnit(s^41))*(1-.4f*t);
        if(!AppendSceneParticle(w,e,px,py,x+spread*previous,y-4*reach*previous*(1-previous),
            size,size*1.8f,tint,project,context))return false;
      }
      ArRenderColorF tint = molten;
      tint.a *= sinf(t * 3.14159265f) * .65f;
      if (!AppendMoltenRing(w, e, x, y, radius * (1 + t), .5f + t, tint, 0, false, seed, ticks / 5,
                            project, context))
        return false;
    }
  }
  return true;
}

static bool AppendLavaEmbers(ActionEffectGeometryWriter *writer,
    const ActionEffectInstance *effect, const ActionSurfaceField *f,
    ActionEffectProjectPointFn project_point, void *userdata) {
  const unsigned count=(unsigned)f->Particles[0];
  const ArRenderColorF hot={f->Hot[0],f->Hot[1],f->Hot[2],f->Hot[3]};
  const ArRenderColorF cool={f->Cool[0],f->Cool[1],f->Cool[2],f->Cool[3]};
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const SceneParticleLifetime lifetime = {(unsigned)f->Particles[1], (unsigned)f->Particles[2],
                                          (unsigned)f->Particles[3]};
  const float half_width = (rect->x1 - rect->x0) * 0.5f;
  /* A side-view lake emits at its lip; a pit's apparent surface sits above
   * the centre of its captured volume. All subsequent ember motion is shared. */
  const float source_surface_y = effect->kind==kActionEffect_AitosLavaReservoir
      ? rect->y0 + f->Motion[2]
      : (rect->y0 + rect->y1) * 0.5f - (rect->y1 - rect->y0) * f->Motion[2];
  const unsigned visual_ticks =
      (unsigned)f->Clock[0] * (unsigned)effect->pulse_ticks;
  for (unsigned i = 0; i < count; ++i) {
    const SceneParticleClock clock = SceneParticleClockAt(effect, visual_ticks, i, lifetime);
    const uint32_t seed = clock.seed;
    const float t = clock.t, previous_t = clock.previous_t;
    const float birth =
        (HashUnit(seed ^ 0x71u) * 2.0f - 1.0f) * fmaxf(1.0f, half_width - f->Motion[0]);
    const float drift = (HashUnit(seed ^ 0x37u) - 0.5f) * f->Motion[1];
    const float source_y =
        source_surface_y + (HashUnit(seed ^ 0xB5u) - 0.5f) * f->Motion[3];
    const float x = birth + drift * t * t;
    const float y = source_y - f->Motion[4] * t - f->Motion[5] * t * t;
    const float previous_x = birth + drift * previous_t * previous_t;
    const float previous_y =
        source_y - f->Motion[4] * previous_t - f->Motion[5] * previous_t * previous_t;
    const float width = f->Shape[0] + f->Shape[1] * (1.0f - t);
    const float reach = f->Shape[2] + f->Shape[3] * t;
    const ArRenderColorF color = SceneParticleColor(hot, cool, clock);
    if (!AppendSceneParticle(writer, effect, x, y, previous_x, previous_y,
                             width, reach, color, project_point, userdata))
      return false;
  }
  return true;
}

static bool AppendLavaPitParticles(ActionEffectGeometryWriter *writer,
    const ActionEffectInstance *effect, const ActionSurfaceField *f,
    ActionEffectProjectPointFn project_point, void *userdata) {
  if(!((unsigned)f->Components[0]&2))return true;
  return AppendMoltenSurface(writer,effect,f,project_point,userdata)&&
      AppendLavaEmbers(writer,effect,f,project_point,userdata);
}

static bool AppendLavaPitLighting(ActionEffectGeometryWriter *writer,
                                  const ActionEffectInstance *effect, const ActionSurfaceField *f,
                                  ActionEffectProjectPointFn project_point,
                                  void *userdata) {
  if(!((unsigned)f->Components[0]&1))return true;
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const float mid_x = (rect->x0 + rect->x1) * 0.5f;
  const float pulse = SurfacePulse(effect,f);
  const float half_width=(rect->x1-rect->x0)*0.5f,half_height=(rect->y1-rect->y0)*0.5f;
  ActionEffectGlowStyle spill=SurfaceStyle(f,0,half_width,half_height,effect->generation);
  ActionEffectGlowStyle body=SurfaceStyle(f,1,half_width,half_height,effect->pulse_generation);
  const float spill_x=mid_x+f->Spill[31],body_x=mid_x+f->Body[31];
  const float spill_y=half_height*f->Spill[32],body_y=f->Body[32];
  if (!AppendGlowAtTicks(writer, effect, &spill, pulse, spill_x, spill_y,
                  project_point, userdata,(unsigned)f->Clock[0]*effect->pulse_ticks))
    return false;
  if (!AppendGlowAtTicks(writer, effect, &body, pulse, body_x, body_y, project_point,
                  userdata, (unsigned)f->Clock[0] * effect->pulse_ticks))
    return false;
  return true;
}

static bool AppendLavaReservoirParticles(ActionEffectGeometryWriter *writer,
                                         const ActionEffectInstance *effect,
                                         const ActionSurfaceField *f,
                                         ActionEffectProjectPointFn project_point, void *userdata) {
  if(!((unsigned)f->Components[0]&2))return true;
  if (writer->frame && f->NativeReaction[2] > 0)
    for (unsigned n = 0; n < writer->frame->native_bubble_count; ++n) {
      const ActionNativeBubbleEvent *b = &writer->frame->native_bubbles[n];
      if (b->owner != effect->generation || !b->cadence || b->age < 2 * b->cadence ||
          b->age >= 4 * b->cadence)
        continue;
      const float t = (b->age - 2 * b->cadence) / (2.f * b->cadence);
      for (unsigned i = 0; i < (unsigned)f->NativeReaction[2]; ++i) {
        const unsigned seed = b->seed ^ i * 0x9e3779b9u;
        const float drift = (HashUnit(seed ^ 71) - .5f) * 12;
        const float x = b->x - effect->world_x + drift * t,
                    y = b->y - effect->world_y - f->NativeReaction[3] * 4 * t * (1 - t);
        const float size = .4f + .35f * HashUnit(seed ^ 29);
        const ArRenderColorF color = {1, .65f - .4f * t, .14f * (1 - t), .8f * (1 - t)};
        if (!AppendSceneParticle(writer, effect, x, y, x - drift * .05f, y + (1 - 2 * t), size,
                                 size * 1.6f, color, project_point, userdata))
          return false;
      }
    }
  return AppendLavaEmbers(writer,effect,f,project_point,userdata);
}

static bool AppendMoltenRockParticles(ActionEffectGeometryWriter *writer,
                                      const ActionEffectInstance *effect,
                                      ActionEffectProjectPointFn project_point,
                                      void *userdata) {
  const unsigned count = kActionSceneEffectParticlesPerInstance;
  const ArRenderColorF hot = {1.00f, 0.92f, 0.48f, 0.86f};
  const ArRenderColorF cool = {0.94f, 0.12f, 0.00f, 0.00f};
  const unsigned visual_ticks =
      EffectVisualTicks(effect, (unsigned)effect->pulse_ticks);
  float heading_x = 1.0f, heading_y = 0.0f;
  SceneActorHeading(effect, &heading_x, &heading_y);
  for (unsigned i = 0; i < count; ++i) {
    const SceneParticleClock clock =
        SceneParticleClockAt(effect, visual_ticks, i, kSceneEmberLifetime);
    const uint32_t seed = clock.seed;
    const float t = clock.t, previous_t = clock.previous_t;
    float x = 0.0f, y = 0.0f, previous_x = 0.0f, previous_y = 0.0f;
    float width = 0.55f, reach = 1.8f + 2.2f * t;
    /* Close sparks tumble off a hot solid surface. They do not align into a
     * directional flame wake, which is what distinguishes molten rock from
     * the actual `$CF9E` lava fireballs. */
    const float *direction =
        kCircle32[(i * 11u + (seed >> 10)) & kActionEffectGlowSegmentMask];
    const float distance = 6.0f + 10.0f * t;
    const float old_distance = 6.0f + 10.0f * previous_t;
    x = direction[0] * distance + heading_x * 2.0f * t;
    y = direction[1] * distance + 10.0f * t * t;
    previous_x = direction[0] * old_distance + heading_x * 2.0f * previous_t;
    previous_y = direction[1] * old_distance + 10.0f * previous_t * previous_t;
    width = 0.44f + 0.34f * (1.0f - t);
    reach = 1.5f + 2.2f * (1.0f - t);

    const ArRenderColorF color = SceneParticleColor(hot, cool, clock);
    if (!AppendSceneParticle(writer, effect, x, y, previous_x, previous_y,
                             width, reach, color, project_point, userdata))
      return false;
  }
  return true;
}

static bool AppendMoltenRockLighting(ActionEffectGeometryWriter *writer,
                                     const ActionEffectInstance *effect,
                                     ActionEffectProjectPointFn project_point,
                                     void *userdata) {
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const float mid_x = (rect->x0 + rect->x1) * 0.5f;
  const float mid_y = (rect->y0 + rect->y1) * 0.5f;
  const float pulse = DeterministicPulse(effect);
  ActionEffectGlowStyle spill = {0}, body = {0};
  float spill_x = mid_x, spill_y = mid_y;
  float body_x = mid_x, body_y = mid_y;
  static const ActionEffectGlowStyle kSpill = {
      .radius_x = 25.0f,
      .radius_y = 23.0f,
      .ring_scale = {0.24f, 0.66f, 1.0f},
      .centre = {1.00f, 0.44f, 0.05f, 0.18f},
      .ring = {{1.00f, 0.28f, 0.02f, 0.13f},
               {0.78f, 0.08f, 0.00f, 0.05f},
               {0.42f, 0.01f, 0.00f, 0.00f}},
      .flare = 0.035f,
      .rise = 0.03f,
      .axis_x = 1.0f,
      .lift_y = 1.0f};
  spill = kSpill;
  spill.seed = (unsigned)effect->record_address;
  static const ActionEffectGlowStyle kBody = {
      .radius_x = 10.5f,
      .radius_y = 10.5f,
      .ring_scale = {0.18f, 0.62f, 1.0f},
      .centre = {1.00f, 1.00f, 0.70f, 0.86f},
      .ring = {{1.00f, 0.67f, 0.12f, 0.52f},
               {1.00f, 0.20f, 0.01f, 0.18f},
               {0.72f, 0.03f, 0.00f, 0.00f}},
      .flare = 0.025f,
      .rise = 0.02f,
      .axis_x = 1.0f,
      .lift_y = 1.0f};
  body = kBody;
  body.seed = (unsigned)effect->pulse_generation;
  if (!AppendGlow(writer, effect, &spill, pulse, spill_x, spill_y,
                  project_point, userdata))
    return false;
  if (!AppendGlow(writer, effect, &body, pulse, body_x, body_y, project_point,
                  userdata))
    return false;
  return true;
}

static bool AppendWaterSplashParticles(ActionEffectGeometryWriter *writer,
                                       const ActionEffectInstance *effect,
                                       const ActionSurfaceField *f,
                                       ActionEffectProjectPointFn project_point, void *userdata) {
  if(!((unsigned)f->Components[0]&2))return true;
  const unsigned count=(unsigned)f->Particles[0];
  const ArRenderColorF hot={f->Hot[0],f->Hot[1],f->Hot[2],f->Hot[3]};
  const ArRenderColorF cool={f->Cool[0],f->Cool[1],f->Cool[2],f->Cool[3]};
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const unsigned visual_ticks =
      (unsigned)f->Clock[0] * (unsigned)effect->pulse_ticks;
  for (unsigned i = 0; i < count; ++i) {
    const SceneParticleClock clock = SceneParticleClockAt(
        effect, visual_ticks, i,
        (SceneParticleLifetime){(unsigned)f->Particles[1], (unsigned)f->Particles[2],
                                (unsigned)f->Particles[3]});
    const uint32_t seed = clock.seed;
    const float t = clock.t, previous_t = clock.previous_t;
    float x = 0.0f, y = 0.0f, previous_x = 0.0f, previous_y = 0.0f;
    float width, reach = f->Shape[2] + f->Shape[3] * t;
    const float half_width = (rect->x1 - rect->x0) * 0.5f;
    const float birth_x =
        (HashUnit(seed ^ 0x71u) * 2.0f - 1.0f) * fmaxf(1.0f, half_width - f->Motion[0]);
    const bool drip = (i & 1u) != 0;
    const float drift = (HashUnit(seed ^ 0x37u) - 0.5f) * f->Motion[1];
    x = birth_x + drift * t;
    previous_x = birth_x + drift * previous_t;
    if (drip) {
      y = f->Motion[2] + f->Motion[3] * t + f->Motion[4] * t * t;
      previous_y =
          f->Motion[2] + f->Motion[3] * previous_t + f->Motion[4] * previous_t * previous_t;
    } else {
      y = f->Motion[5] - f->Motion[6] * t + f->Motion[7] * t * t;
      previous_y =
          f->Motion[5] - f->Motion[6] * previous_t + f->Motion[7] * previous_t * previous_t;
    }
    width = f->Shape[0] + f->Shape[1] * (1.0f - t);
    reach = f->Shape[2] + f->Shape[3] * t;

    const ArRenderColorF color = SceneParticleColor(hot, cool, clock);
    if (!AppendSceneParticle(writer, effect, x, y, previous_x, previous_y,
                             width, reach, color, project_point, userdata))
      return false;
  }
  return true;
}

static bool AppendWaterSplashLighting(ActionEffectGeometryWriter *writer,
                                      const ActionEffectInstance *effect,
                                      const ActionSurfaceField *f,
                                      ActionEffectProjectPointFn project_point, void *userdata) {
  if(!((unsigned)f->Components[0]&1))return true;
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const float mid_x = (rect->x0 + rect->x1) * 0.5f;
  const float pulse = SurfacePulse(effect,f);
  const float half_width=(rect->x1-rect->x0)*0.5f,half_height=(rect->y1-rect->y0)*0.5f;
  ActionEffectGlowStyle spill=SurfaceStyle(f,0,half_width,half_height,effect->generation);
  ActionEffectGlowStyle body=SurfaceStyle(f,1,half_width,half_height,effect->pulse_generation);
  const float spill_x=mid_x+f->Spill[31],body_x=mid_x+f->Body[31];
  const float spill_y=f->Spill[32],body_y=f->Body[32];
  if (!AppendGlowAtTicks(writer, effect, &spill, pulse, spill_x, spill_y,
                  project_point, userdata,(unsigned)f->Clock[0]*effect->pulse_ticks))
    return false;
  if (!AppendGlowAtTicks(writer, effect, &body, pulse, body_x, body_y, project_point,
                  userdata, (unsigned)f->Clock[0] * effect->pulse_ticks))
    return false;
  return true;
}

static bool AppendWaterfallParticles(ActionEffectGeometryWriter *writer,
                                     const ActionEffectInstance *effect,
                                     const ActionSurfaceField *f,
                                     ActionEffectProjectPointFn project_point, void *userdata) {
  if(!((unsigned)f->Components[0]&2))return true;
  const unsigned count=(unsigned)f->Particles[0];
  const ArRenderColorF hot={f->Hot[0],f->Hot[1],f->Hot[2],f->Hot[3]};
  const ArRenderColorF cool={f->Cool[0],f->Cool[1],f->Cool[2],f->Cool[3]};
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const unsigned visual_ticks =
      (unsigned)f->Clock[0] * (unsigned)effect->pulse_ticks;
  for (unsigned i = 0; i < count; ++i) {
    const SceneParticleClock clock = SceneParticleClockAt(
        effect, visual_ticks, i,
        (SceneParticleLifetime){(unsigned)f->Particles[1], (unsigned)f->Particles[2],
                                (unsigned)f->Particles[3]});
    const uint32_t seed = clock.seed;
    const float t = clock.t;
    float x = 0.0f, y = 0.0f, previous_x = 0.0f, previous_y = 0.0f;
    float width, reach = f->Shape[2] + f->Shape[3] * t;
    /* Stable lanes, staggered by identity, provide a slow translucent flow
     * over the fast two-frame source cycle. The varying alpha and length
     * break horizontal bands without blurring away the pixel art. */
    const unsigned columns = (unsigned)f->Motion[0];
    _Static_assert(kActionSceneEffectWaterfallParticleCount % 16u == 0u,
                   "waterfall veil must fill complete lane rows");
    const unsigned column = i % columns;
    const unsigned row = i / columns;
    const float lane = ((float)column + 0.5f) / (float)columns;
    const float left = rect->x0 + f->Motion[1];
    const float width_span = rect->x1 - rect->x0 - f->Motion[2];
    const float y_span = rect->y1 - rect->y0 + f->Motion[3];
    const float phase = (HashUnit(seed ^ 0x29u) +
                         (float)visual_ticks / (f->Motion[4] + (float)row * f->Motion[5]));
    const float wrapped = phase - floorf(phase);
    x = left + width_span * lane + (HashUnit(seed ^ 0x53u) - 0.5f) * f->Motion[6];
    y = rect->y0 - f->Motion[7] + y_span * wrapped;
    previous_x = x + (HashUnit(seed ^ 0x37u) - 0.5f) * f->Motion[8];
    previous_y = y - (f->Motion[9] + f->Motion[10] * HashUnit(seed ^ 0xB5u));
    width = f->Shape[0] + f->Shape[1] * HashUnit(seed ^ 0x71u);
    reach = f->Shape[2] + f->Shape[3] * HashUnit(seed ^ 0xA7u);

    const ArRenderColorF color = SceneParticleColor(hot, cool, clock);
    if (!AppendSceneParticle(writer, effect, x, y, previous_x, previous_y,
                             width, reach, color, project_point, userdata))
      return false;
  }
  return true;
}

static bool AppendWaterfallLighting(ActionEffectGeometryWriter *writer,
                                    const ActionEffectInstance *effect, const ActionSurfaceField *f,
                                    ActionEffectProjectPointFn project_point,
                                    void *userdata) {
  if(!((unsigned)f->Components[0]&1))return true;
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const float mid_x = (rect->x0 + rect->x1) * 0.5f;
  const float mid_y = (rect->y0 + rect->y1) * 0.5f;
  const float pulse = SurfacePulse(effect,f);
  const float half_width=(rect->x1-rect->x0)*0.5f,half_height=(rect->y1-rect->y0)*0.5f;
  ActionEffectGlowStyle spill=SurfaceStyle(f,0,half_width,half_height,effect->generation);
  ActionEffectGlowStyle body=SurfaceStyle(f,1,half_width,half_height,effect->pulse_generation);
  const float spill_x=mid_x+f->Spill[31],body_x=mid_x+f->Body[31];
  const float spill_y=mid_y+f->Spill[32],body_y=mid_y+f->Body[32];
  if (!AppendGlowAtTicks(writer, effect, &spill, pulse, spill_x, spill_y,
                  project_point, userdata,(unsigned)f->Clock[0]*effect->pulse_ticks))
    return false;
  if (!AppendGlowAtTicks(writer, effect, &body, pulse, body_x, body_y, project_point,
                  userdata, (unsigned)f->Clock[0] * effect->pulse_ticks))
    return false;
  return true;
}

static bool AppendWaterfallMistParticles(ActionEffectGeometryWriter *writer,
                                         const ActionEffectInstance *effect,
                                         const ActionSurfaceField *f,
                                         ActionEffectProjectPointFn project_point, void *userdata) {
  if(!((unsigned)f->Components[0]&2))return true;
  const unsigned count=(unsigned)f->Particles[0];
  const ArRenderColorF hot={f->Hot[0],f->Hot[1],f->Hot[2],f->Hot[3]};
  const ArRenderColorF cool={f->Cool[0],f->Cool[1],f->Cool[2],f->Cool[3]};
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const float sx=effect->tuning.source_width_scale>0?effect->tuning.source_width_scale:1;
  const float sy=effect->tuning.source_height_scale>0?effect->tuning.source_height_scale:1;
  const unsigned visual_ticks =
      (unsigned)f->Clock[0] * (unsigned)effect->pulse_ticks;
  for (unsigned i = 0; i < count; ++i) {
    const SceneParticleClock clock = SceneParticleClockAt(
        effect, visual_ticks, i,
        (SceneParticleLifetime){(unsigned)f->Particles[1], (unsigned)f->Particles[2],
                                (unsigned)f->Particles[3]});
    const uint32_t seed = clock.seed;
    const float t = clock.t, previous_t = clock.previous_t;
    float x = 0.0f, y = 0.0f, previous_x = 0.0f, previous_y = 0.0f;
    float width, reach = f->Shape[2] + f->Shape[3] * t;
    /* Foam boils along the lower waterfall edge while lighter droplets
     * drift upward into the fog banks. Horizontal phase offsets avoid a
     * static bright seam over the gap. */
    const float span = rect->x1 - rect->x0;
    const float lane = ((float)i + HashUnit(seed ^ 0x53u)) / (float)count;
    const float drift = (HashUnit(seed ^ 0x37u) - 0.5f) * f->Motion[0] * sx;
    const float base_y = f->Motion[1] + (HashUnit(seed ^ 0xB5u) - 0.5f) * f->Motion[2];
    x = rect->x0 + span * lane + drift * t;
    y = sy*(base_y - f->Motion[3] * t - f->Motion[4] * t * t);
    previous_x = rect->x0 + span * lane + drift * previous_t;
    previous_y = sy*(base_y - f->Motion[3] * previous_t - f->Motion[4] * previous_t * previous_t);
    width = sx*(f->Shape[0] + f->Shape[1] * (1.0f - t));
    reach = sy*(f->Shape[2] + f->Shape[3] * t);

    const ArRenderColorF color = SceneParticleColor(hot, cool, clock);
    if (!AppendSceneParticle(writer, effect, x, y, previous_x, previous_y,
                             width, reach, color, project_point, userdata))
      return false;
  }
  return true;
}

static bool AppendWallTorchParticles(ActionEffectGeometryWriter *writer,
                                     const ActionEffectInstance *effect, const ActionGlowField *f,
                                     ActionEffectProjectPointFn project_point,
                                     void *userdata) {
  if (!((unsigned)f->Components[0]&2)) return true;
  const unsigned count = (unsigned)f->Particles[0];
  const ArRenderColorF hot = {f->ParticleHot[0], f->ParticleHot[1], f->ParticleHot[2],
                              f->ParticleHot[3]};
  const ArRenderColorF cool = {f->ParticleCool[0], f->ParticleCool[1], f->ParticleCool[2],
                               f->ParticleCool[3]};
  const unsigned visual_ticks =
      (unsigned)f->Clock[0] * (unsigned)effect->pulse_ticks;
  for (unsigned i = 0; i < count; ++i) {
    const SceneParticleClock clock = SceneParticleClockAt(
        effect, visual_ticks, i,
        (SceneParticleLifetime){(unsigned)f->Particles[1], (unsigned)f->Particles[2],
                                (unsigned)f->Particles[3]});
    const uint32_t seed = clock.seed;
    const float t = clock.t, previous_t = clock.previous_t;
    float x = 0.0f, y = 0.0f, previous_x = 0.0f, previous_y = 0.0f;
    float width = 0.55f, reach = f->ParticleShape[2] + f->ParticleShape[3] * t;
    const float drift = (HashUnit(seed ^ 0x37u) - 0.5f) * f->ParticleMotion[0];
    const float birth = (HashUnit(seed ^ 0x71u) - 0.5f) * f->ParticleMotion[1];
    x = birth + drift * t * t;
    y = f->ParticleMotion[2] + f->ParticleMotion[3] * t + f->ParticleMotion[4] * t * t;
    previous_x = birth + drift * previous_t * previous_t;
    previous_y = f->ParticleMotion[2] + f->ParticleMotion[3] * previous_t +
                 f->ParticleMotion[4] * previous_t * previous_t;
    width = f->ParticleShape[0] + f->ParticleShape[1] * (1.0f - t);

    const ArRenderColorF color = SceneParticleColor(hot, cool, clock);
    if (!AppendSceneParticle(writer, effect, x, y, previous_x, previous_y,
                             width, reach, color, project_point, userdata))
      return false;
  }
  return true;
}

static bool AppendWallTorchLighting(ActionEffectGeometryWriter *writer,
    const ActionEffectInstance *effect, const ActionGlowField *f,
    ActionEffectProjectPointFn project_point, void *userdata) {
  if (!((unsigned)f->Components[0]&1)) return true;
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const float sway = effect->field_style.shadows
                         ? sinf(effect->pulse_ticks * .071f + effect->generation % 31) * .8f
                         : 0;
  const float mid_x = (rect->x0 + rect->x1) * 0.5f+sway;
  const float mid_y = (rect->y0 + rect->y1) * 0.5f;
  const unsigned ticks=(unsigned)f->Clock[0]*effect->phase_ticks;
  const unsigned glow_ticks=(unsigned)f->Clock[0]*effect->pulse_ticks;
  const unsigned seed=(unsigned)f->Clock[1]*effect->visual;
  const float pulse=f->Pulse[0]+f->Pulse[1]*TriangleWave(ticks+seed,(unsigned)f->Clock[2])+
      f->Pulse[2]*TriangleWave(ticks+seed*(unsigned)f->Clock[4],(unsigned)f->Clock[3]);
  ActionEffectGlowStyle spill=f->spill,body=f->body;
  if (effect->tuning.active) {
    spill.radius_x *= effect->tuning.reach;
    spill.radius_y *= effect->tuning.reach;
  }
  spill.seed = effect->generation;
  body.seed = effect->pulse_generation;
  const int begin=writer->vertex_count;
  if (!AppendGlowAtTicks(writer, effect, &spill, pulse, mid_x, mid_y, project_point, userdata,
                         glow_ticks))
    return false;
  /* Retain broad bounced light; only the direct spill casts a moving shadow. */
  if (effect->field_style.shadows)
    ActionSceneryShadow_Apply(writer, begin, effect, mid_x, mid_y, false, .35f, project_point,
                              userdata);
  return AppendGlowAtTicks(writer, effect, &body, pulse, mid_x + f->BodyOffset[0], f->BodyOffset[1],
                           project_point, userdata, glow_ticks);
}

static bool AppendStatueFireParticles(ActionEffectGeometryWriter *writer,
                                      const ActionEffectInstance *effect,
                                      ActionEffectProjectPointFn project_point,
                                      void *userdata) {
  const unsigned count = kActionSceneEffectParticlesPerInstance;
  const ArRenderColorF hot = {1.00f, 0.96f, 0.62f, 0.96f};
  const ArRenderColorF cool = {0.98f, 0.08f, 0.00f, 0.00f};
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const unsigned visual_ticks =
      EffectVisualTicks(effect, (unsigned)effect->pulse_ticks);
  for (unsigned i = 0; i < count; ++i) {
    const SceneParticleClock clock =
        SceneParticleClockAt(effect, visual_ticks, i, kSceneEmberLifetime);
    const uint32_t seed = clock.seed;
    const float t = clock.t, previous_t = clock.previous_t;
    float x = 0.0f, y = 0.0f, previous_x = 0.0f, previous_y = 0.0f;
    float width = 0.55f, reach = 1.8f + 2.2f * t;
    /* Seed throughout the authored horizontal plume, then let hot flecks
     * continue a little in the facing direction while buoyancy pulls them
     * upward. This reads as a sustained breath rather than a projectile
     * wake, and scales naturally across the $1C-$1F pillar frames. */
    const float direction =
        (effect->flags & kActionEffectFlag_FlipHorizontal) ? -1.0f : 1.0f;
    const float span = fmaxf(8.0f, rect->x1 - rect->x0);
    const float lane = HashUnit(seed ^ 0x71u);
    const float birth_x = rect->x0 + span * lane;
    const float source_y =
        (rect->y0 + rect->y1) * 0.5f + (HashUnit(seed ^ 0xB5u) - 0.5f) * 10.0f;
    const float forward = direction * (3.0f + 10.0f * HashUnit(seed ^ 0x53u));
    const float curl = (HashUnit(seed ^ 0x37u) - 0.5f) * 7.0f;
    x = birth_x + forward * t + curl * t * t;
    y = source_y - 5.0f * t - 17.0f * t * t;
    previous_x =
        birth_x + forward * previous_t + curl * previous_t * previous_t;
    previous_y = source_y - 5.0f * previous_t - 17.0f * previous_t * previous_t;
    width = 0.52f + 0.48f * (1.0f - t);
    reach = 2.0f + 4.0f * t;

    const ArRenderColorF color = SceneParticleColor(hot, cool, clock);
    if (!AppendSceneParticle(writer, effect, x, y, previous_x, previous_y,
                             width, reach, color, project_point, userdata))
      return false;
  }
  return true;
}

static bool AppendStatueFireLighting(ActionEffectGeometryWriter *writer,
                                     const ActionEffectInstance *effect,
                                     ActionEffectProjectPointFn project_point,
                                     void *userdata) {
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const float mid_x = (rect->x0 + rect->x1) * 0.5f;
  const float mid_y = (rect->y0 + rect->y1) * 0.5f;
  const float pulse = DeterministicPulse(effect);
  ActionEffectGlowStyle spill = {0}, body = {0};
  float spill_x = mid_x, spill_y = mid_y;
  float body_x = mid_x, body_y = mid_y;
  const float half_width = (rect->x1 - rect->x0) * 0.5f;
  const float half_height = (rect->y1 - rect->y0) * 0.5f;
  static const ActionEffectGlowStyle kSpill = {
      .ring_scale = {0.24f, 0.66f, 1.0f},
      .centre = {1.00f, 0.48f, 0.07f, 0.23f},
      .ring = {{1.00f, 0.31f, 0.02f, 0.16f},
               {0.86f, 0.08f, 0.00f, 0.06f},
               {0.48f, 0.01f, 0.00f, 0.00f}},
      .flare = 0.15f,
      .rise = 0.18f,
      .axis_x = 1.0f,
      .lift_y = -1.0f};
  spill = kSpill;
  spill.radius_x = fmaxf(28.0f, half_width + 18.0f);
  spill.radius_y = fmaxf(21.0f, half_height + 13.0f);
  spill.seed = (unsigned)effect->record_address;
  static const ActionEffectGlowStyle kBody = {
      .ring_scale = {0.18f, 0.56f, 1.0f},
      .centre = {1.00f, 1.00f, 0.76f, 0.84f},
      .ring = {{1.00f, 0.68f, 0.13f, 0.50f},
               {1.00f, 0.22f, 0.01f, 0.20f},
               {0.72f, 0.03f, 0.00f, 0.00f}},
      .flare = 0.28f,
      .rise = 0.30f,
      .axis_x = 1.0f,
      .lift_y = -1.0f};
  body = kBody;
  body.radius_x = fmaxf(11.0f, half_width + 4.0f);
  body.radius_y = fmaxf(8.0f, half_height + 2.0f);
  body.seed = (unsigned)effect->pulse_generation;
  body_y -= 2.0f;
  if (!AppendGlow(writer, effect, &spill, pulse, spill_x, spill_y,
                  project_point, userdata))
    return false;
  if (!AppendGlow(writer, effect, &body, pulse, body_x, body_y, project_point,
                  userdata))
    return false;
  return true;
}

static bool AppendFireballParticles(ActionEffectGeometryWriter *writer,
                                    const ActionEffectInstance *effect,
                                    const ActionProjectileField *f,
                                    ActionEffectProjectPointFn project_point, void *userdata) {
  if(!((unsigned)f->Components[0]&2))return true;
  const unsigned count=(unsigned)f->Particles[0];
  const ArRenderColorF hot = {f->Hot[0], f->Hot[1], f->Hot[2], f->Hot[3]},
                       cool = {f->Cool[0], f->Cool[1], f->Cool[2], f->Cool[3]};
  const unsigned visual_ticks =
      (unsigned)f->Clock[0]*effect->pulse_ticks;
  float heading_x = 1.0f, heading_y = 0.0f;
  SceneFireballHeading(effect,f, &heading_x, &heading_y);
  for (unsigned i = 0; i < count; ++i) {
    const SceneParticleClock clock = SceneParticleClockAt(
        effect, visual_ticks, i,
        (SceneParticleLifetime){(unsigned)f->Particles[1], (unsigned)f->Particles[2],
                                (unsigned)f->Particles[3]});
    const uint32_t seed = clock.seed;
    const float t = clock.t, previous_t = clock.previous_t;
    float x = 0.0f, y = 0.0f, previous_x = 0.0f, previous_y = 0.0f;
    float width = 0.55f, reach = 1.8f + 2.2f * t;
    const float side = (HashUnit(seed ^ 0x53u) - 0.5f) * (f->Motion[2] + f->Motion[3] * t);
    /* Start beyond the 16px source art instead of hiding the youngest
     * sparks inside its painted red tail. The longer cone makes the host
     * enhancement legible without bleaching the authentic projectile. */
    const float wake=f->Motion[1];
    const float distance = f->Motion[0] + wake*t;
    const float previous_distance = f->Motion[0] + wake*previous_t;
    x = -heading_x * distance - heading_y * side;
    y = -heading_y * distance + heading_x * side;
    previous_x = -heading_x * previous_distance - heading_y * side;
    previous_y = -heading_y * previous_distance + heading_x * side;
    width = f->Shape[0] + f->Shape[1] * (1.0f - t);
    reach = f->Shape[2]+f->Shape[3]*t;

    const ArRenderColorF color = SceneParticleColor(hot, cool, clock);
    if (!AppendSceneParticle(writer, effect, x, y, previous_x, previous_y,
                             width, reach, color, project_point, userdata))
      return false;
  }
  return true;
}

static bool AppendFireballLighting(ActionEffectGeometryWriter *writer,
    const ActionEffectInstance *effect,const ActionProjectileField *f,
    ActionEffectProjectPointFn project_point,void *userdata){
  if(!((unsigned)f->Components[0]&1))return true;
  const ActionEffectLocalRect *r=&effect->geometry.data.rect;
  const float x=(r->x0+r->x1)*.5f,y=(r->y0+r->y1)*.5f;
  const unsigned ticks = (unsigned)f->Clock[0] * effect->phase_ticks,
                 seed = (unsigned)f->Clock[1] * effect->visual;
  const float pulse=f->Pulse[0]+f->Pulse[1]*TriangleWave(ticks+seed,(unsigned)f->Clock[2])+
      f->Pulse[2]*TriangleWave(ticks+seed*(unsigned)f->Clock[4],(unsigned)f->Clock[3]);
  float hx, hy;
  SceneFireballHeading(effect, f, &hx, &hy);
  ActionEffectGlowStyle spill=f->spill,body=f->body;
  spill.axis_x = body.axis_x = hx;
  spill.axis_y = body.axis_y = hy;
  spill.lift_x = body.lift_x = -hx;
  spill.lift_y = body.lift_y = -hy;
  spill.seed = effect->record_address;
  body.seed = effect->pulse_generation;
  const float body_x=x+hx*f->BodyOffset[0]-hy*f->BodyOffset[1];
  const float body_y=y+hy*f->BodyOffset[0]+hx*f->BodyOffset[1];
  const unsigned glow_ticks=(unsigned)f->Clock[0]*effect->pulse_ticks;
  return AppendGlowAtTicks(writer,effect,&spill,pulse,x,y,project_point,userdata,glow_ticks)&&
      AppendGlowAtTicks(writer,effect,&body,pulse,body_x,body_y,project_point,userdata,glow_ticks);
}

static bool AppendFlamingWheelParticles(
    ActionEffectGeometryWriter *writer, const ActionEffectInstance *effect,
    ActionEffectProjectPointFn project_point, void *userdata) {
  const unsigned count = FlamingWheelHasAuthoredFireballRing(effect)
                             ? kActionSceneEffectParticlesPerInstance
                             : 0;
  const ArRenderColorF hot = {1.00f, 0.96f, 0.58f, 0.96f};
  const ArRenderColorF cool = {0.96f, 0.08f, 0.00f, 0.00f};
  const unsigned visual_ticks =
      EffectVisualTicks(effect, (unsigned)effect->pulse_ticks);
  for (unsigned i = 0; i < count; ++i) {
    const SceneParticleClock clock =
        SceneParticleClockAt(effect, visual_ticks, i, kSceneEmberLifetime);
    const uint32_t seed = clock.seed;
    const float t = clock.t, previous_t = clock.previous_t;
    float x = 0.0f, y = 0.0f, previous_x = 0.0f, previous_y = 0.0f;
    float width = 0.55f, reach = 1.8f + 2.2f * t;
    const float *anchor =
        kFlamingWheelFireballAnchors[i %
                                     kActionSceneEffectFlamingWheelFireballs];
    const float birth_x = anchor[0] + (HashUnit(seed ^ 0x53u) - 0.5f) * 3.0f;
    const float base_y =
        anchor[1] - 1.0f + (HashUnit(seed ^ 0x71u) - 0.5f) * 2.0f;
    const float sway = (HashUnit(seed ^ 0x37u) - 0.5f) * 10.0f;
    x = birth_x + sway * t * t;
    y = base_y - 8.0f * t - 24.0f * t * t;
    previous_x = birth_x + sway * previous_t * previous_t;
    previous_y = base_y - 8.0f * previous_t - 24.0f * previous_t * previous_t;
    width = 0.65f + 0.50f * (1.0f - t);
    reach = 2.5f + 4.0f * t;

    const ArRenderColorF color = SceneParticleColor(hot, cool, clock);
    if (!AppendSceneParticle(writer, effect, x, y, previous_x, previous_y,
                             width, reach, color, project_point, userdata))
      return false;
  }
  return true;
}

static bool AppendFlamingWheelLighting(ActionEffectGeometryWriter *writer,
                                       const ActionEffectInstance *effect,
                                       ActionEffectProjectPointFn project_point,
                                       void *userdata) {
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const float mid_x = (rect->x0 + rect->x1) * 0.5f;
  const float mid_y = (rect->y0 + rect->y1) * 0.5f;
  const float pulse = DeterministicPulse(effect);
  ActionEffectGlowStyle spill = {0}, body = {0};
  float spill_x = mid_x, spill_y = mid_y;
  float body_x = mid_x, body_y = mid_y;
  const float half_width = (rect->x1 - rect->x0) * 0.5f;
  const float half_height = (rect->y1 - rect->y0) * 0.5f;
  static const ActionEffectGlowStyle kSpill = {
      .ring_scale = {0.24f, 0.68f, 1.0f},
      .centre = {1.00f, 0.48f, 0.05f, 0.25f},
      .ring = {{1.00f, 0.29f, 0.02f, 0.17f},
               {0.86f, 0.08f, 0.00f, 0.065f},
               {0.48f, 0.01f, 0.00f, 0.00f}},
      .flare = 0.20f,
      .rise = 0.24f,
      .axis_x = 1.0f,
      .lift_y = -1.0f};
  spill = kSpill;
  spill.radius_x = fmaxf(42.0f, half_width + 18.0f);
  spill.radius_y = fmaxf(38.0f, half_height + 18.0f);
  spill.seed = (unsigned)effect->record_address;
  static const ActionEffectGlowStyle kBody = {
      .ring_scale = {0.18f, 0.60f, 1.0f},
      .centre = {1.00f, 1.00f, 0.72f, 0.82f},
      .ring = {{1.00f, 0.67f, 0.12f, 0.52f},
               {1.00f, 0.19f, 0.01f, 0.20f},
               {0.70f, 0.03f, 0.00f, 0.00f}},
      .flare = 0.31f,
      .rise = 0.34f,
      .axis_x = 1.0f,
      .lift_y = -1.0f};
  body = kBody;
  body.radius_x = fmaxf(22.0f, half_width + 4.0f);
  body.radius_y = fmaxf(22.0f, half_height + 4.0f);
  body.seed = (unsigned)effect->pulse_generation;
  body_y -= 3.0f;
  if (!AppendGlow(writer, effect, &spill, pulse, spill_x, spill_y,
                  project_point, userdata))
    return false;
  if (!AppendGlow(writer, effect, &body, pulse, body_x, body_y, project_point,
                  userdata))
    return false;
  return AppendFlamingWheelFireballLighting(writer, effect, pulse,
                                            project_point, userdata);
}

static bool AppendFlamingWheelProjectileParticles(
    ActionEffectGeometryWriter *writer, const ActionEffectInstance *effect,
    ActionEffectProjectPointFn project_point, void *userdata) {
  const unsigned count = kActionSceneEffectParticlesPerInstance;
  const ArRenderColorF hot = {0.88f, 1.00f, 1.00f, 0.96f};
  const ArRenderColorF cool = {0.02f, 0.58f, 0.86f, 0.00f};
  const unsigned visual_ticks =
      EffectVisualTicks(effect, (unsigned)effect->pulse_ticks);
  float heading_x = 1.0f, heading_y = 0.0f;
  SceneActorHeading(effect, &heading_x, &heading_y);
  for (unsigned i = 0; i < count; ++i) {
    const SceneParticleClock clock =
        SceneParticleClockAt(effect, visual_ticks, i, kSceneEmberLifetime);
    const uint32_t seed = clock.seed;
    const float t = clock.t, previous_t = clock.previous_t;
    float x = 0.0f, y = 0.0f, previous_x = 0.0f, previous_y = 0.0f;
    float width = 0.55f, reach = 1.8f + 2.2f * t;
    const float side = (HashUnit(seed ^ 0x53u) - 0.5f) * (4.0f + 13.0f * t);
    const float distance = 5.0f + 36.0f * t;
    const float old_distance = 5.0f + 36.0f * previous_t;
    x = -heading_x * distance - heading_y * side;
    y = -heading_y * distance + heading_x * side;
    previous_x = -heading_x * old_distance - heading_y * side;
    previous_y = -heading_y * old_distance + heading_x * side;
    width = 0.48f + 0.46f * (1.0f - t);
    reach = 2.0f + 3.8f * t;

    const ArRenderColorF color = SceneParticleColor(hot, cool, clock);
    if (!AppendSceneParticle(writer, effect, x, y, previous_x, previous_y,
                             width, reach, color, project_point, userdata))
      return false;
  }
  return true;
}

static bool AppendFlamingWheelProjectileLighting(
    ActionEffectGeometryWriter *writer, const ActionEffectInstance *effect,
    ActionEffectProjectPointFn project_point, void *userdata) {
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const float mid_x = (rect->x0 + rect->x1) * 0.5f;
  const float mid_y = (rect->y0 + rect->y1) * 0.5f;
  const float pulse = DeterministicPulse(effect);
  ActionEffectGlowStyle spill = {0}, body = {0};
  float spill_x = mid_x, spill_y = mid_y;
  float body_x = mid_x, body_y = mid_y;
  float hx = 1.0f, hy = 0.0f;
  SceneActorHeading(effect, &hx, &hy);
  static const ActionEffectGlowStyle kSpill = {
      .radius_x = 29.0f,
      .radius_y = 18.0f,
      .ring_scale = {0.22f, 0.66f, 1.0f},
      .centre = {0.62f, 0.95f, 1.00f, 0.22f},
      .ring = {{0.22f, 0.76f, 1.00f, 0.14f},
               {0.03f, 0.36f, 0.82f, 0.05f},
               {0.01f, 0.12f, 0.36f, 0.00f}},
      .flare = 0.12f,
      .rise = 0.08f};
  spill = kSpill;
  spill.axis_x = hx;
  spill.axis_y = hy;
  spill.lift_x = -hx;
  spill.lift_y = -hy;
  spill.seed = (unsigned)effect->record_address;
  static const ActionEffectGlowStyle kBody = {
      .radius_x = 15.0f,
      .radius_y = 8.0f,
      .ring_scale = {0.16f, 0.58f, 1.0f},
      .centre = {0.94f, 1.00f, 1.00f, 0.88f},
      .ring = {{0.52f, 0.94f, 1.00f, 0.52f},
               {0.06f, 0.62f, 0.94f, 0.18f},
               {0.01f, 0.18f, 0.48f, 0.00f}},
      .flare = 0.18f,
      .rise = 0.12f};
  body = kBody;
  body.axis_x = hx;
  body.axis_y = hy;
  body.lift_x = -hx;
  body.lift_y = -hy;
  body.seed = (unsigned)effect->pulse_generation;
  spill_x = mid_x - hx * 5.0f;
  spill_y = mid_y - hy * 5.0f;
  body_x = mid_x - hx * 2.0f;
  body_y = mid_y - hy * 2.0f;
  if (!AppendGlow(writer, effect, &spill, pulse, spill_x, spill_y,
                  project_point, userdata))
    return false;
  if (!AppendGlow(writer, effect, &body, pulse, body_x, body_y, project_point,
                  userdata))
    return false;
  return true;
}

static bool AppendActorProjectileParticles(
    ActionEffectGeometryWriter *writer, const ActionEffectInstance *effect,
    ActionEffectProjectPointFn project_point, void *userdata) {
  const unsigned count = kActionSceneEffectParticlesPerInstance;
  ArRenderColorF hot, cool;
  switch (effect->kind) {
    case kActionEffect_MinotaurAxe:
      hot = (ArRenderColorF){1.00f, 1.00f, 0.90f, 0.92f};
      cool = (ArRenderColorF){1.00f, 0.48f, 0.06f, 0.00f};
      break;
    case kActionEffect_IceDragonIceBall:
      hot = (ArRenderColorF){0.96f, 1.00f, 1.00f, 0.94f};
      cool = (ArRenderColorF){0.10f, 0.55f, 1.00f, 0.00f};
      break;
    case kActionEffect_TanzaraProjectile:
      hot = (ArRenderColorF){1.00f, 0.94f, 1.00f, 0.94f};
      cool = (ArRenderColorF){0.62f, 0.08f, 1.00f, 0.00f};
      break;
    default:
      return true;
  }
  const unsigned visual_ticks =
      EffectVisualTicks(effect, (unsigned)effect->pulse_ticks);
  float heading_x = 1.0f, heading_y = 0.0f;
  SceneActorHeading(effect, &heading_x, &heading_y);
  for (unsigned i = 0; i < count; ++i) {
    const SceneParticleClock clock =
        SceneParticleClockAt(effect, visual_ticks, i, kSceneEmberLifetime);
    const uint32_t seed = clock.seed;
    const float t = clock.t, previous_t = clock.previous_t;
    float x = 0.0f, y = 0.0f, previous_x = 0.0f, previous_y = 0.0f;
    float width = 0.55f, reach = 1.8f + 2.2f * t;
    const float spread =
        effect->kind == kActionEffect_IceDragonIceBall ? 16.0f : 11.0f;
    const float length =
        effect->kind == kActionEffect_MinotaurAxe ? 32.0f : 42.0f;
    const float side = (HashUnit(seed ^ 0x53u) - 0.5f) * (4.0f + spread * t);
    const float distance = 5.0f + length * t;
    const float old_distance = 5.0f + length * previous_t;
    x = -heading_x * distance - heading_y * side;
    y = -heading_y * distance + heading_x * side;
    previous_x = -heading_x * old_distance - heading_y * side;
    previous_y = -heading_y * old_distance + heading_x * side;
    if (effect->kind == kActionEffect_IceDragonIceBall) {
      y += 5.0f * t * t;
      previous_y += 5.0f * previous_t * previous_t;
    }
    width = 0.50f + 0.48f * (1.0f - t);
    reach = 2.0f + 4.0f * t;

    const ArRenderColorF color = SceneParticleColor(hot, cool, clock);
    if (!AppendSceneParticle(writer, effect, x, y, previous_x, previous_y,
                             width, reach, color, project_point, userdata))
      return false;
  }
  return true;
}

static bool AppendActorProjectileLighting(
    ActionEffectGeometryWriter *writer, const ActionEffectInstance *effect,
    ActionEffectProjectPointFn project_point, void *userdata) {
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  const float mid_x = (rect->x0 + rect->x1) * 0.5f;
  const float mid_y = (rect->y0 + rect->y1) * 0.5f;
  const float pulse = DeterministicPulse(effect);
  ActionEffectGlowStyle spill = {0}, body = {0};
  float spill_x = mid_x, spill_y = mid_y;
  float body_x = mid_x, body_y = mid_y;
  float hx = 1.0f, hy = 0.0f;
  SceneActorHeading(effect, &hx, &hy);
  const bool ice = effect->kind == kActionEffect_IceDragonIceBall;
  const bool axe = effect->kind == kActionEffect_MinotaurAxe;
  const ArRenderColorF spill_centre =
      ice ? (ArRenderColorF){0.42f, 0.84f, 1.00f, 0.22f}
          : (axe ? (ArRenderColorF){1.00f, 0.70f, 0.22f, 0.19f}
                 : (ArRenderColorF){0.76f, 0.28f, 1.00f, 0.22f});
  const ArRenderColorF spill_mid =
      ice ? (ArRenderColorF){0.18f, 0.55f, 1.00f, 0.13f}
          : (axe ? (ArRenderColorF){1.00f, 0.43f, 0.06f, 0.12f}
                 : (ArRenderColorF){0.54f, 0.12f, 1.00f, 0.14f});
  const ArRenderColorF body_mid =
      ice ? (ArRenderColorF){0.56f, 0.91f, 1.00f, 0.52f}
          : (axe ? (ArRenderColorF){1.00f, 0.78f, 0.31f, 0.48f}
                 : (ArRenderColorF){0.88f, 0.54f, 1.00f, 0.50f});
  spill = (ActionEffectGlowStyle){
      .radius_x = ice ? 35.0f : 31.0f,
      .radius_y = ice ? 22.0f : 20.0f,
      .ring_scale = {0.24f, 0.68f, 1.0f},
      .centre = spill_centre,
      .ring = {spill_mid,
               ice ? (ArRenderColorF){0.06f, 0.22f, 0.76f, 0.045f}
                   : (axe ? (ArRenderColorF){0.76f, 0.15f, 0.01f, 0.04f}
                          : (ArRenderColorF){0.28f, 0.04f, 0.70f, 0.05f}),
               {0.03f, 0.02f, 0.25f, 0.00f}},
      .flare = ice ? 0.07f : 0.12f,
      .rise = 0.06f,
      .axis_x = hx,
      .axis_y = hy,
      .lift_x = -hx,
      .lift_y = -hy,
      .seed = (unsigned)effect->record_address,
  };
  body = (ActionEffectGlowStyle){
      .radius_x = ice ? 19.0f : 17.0f,
      .radius_y = ice ? 9.0f : 10.0f,
      .ring_scale = {0.17f, 0.60f, 1.0f},
      .centre = {1.00f, 1.00f, 1.00f, ice ? 0.86f : 0.78f},
      .ring = {body_mid,
               ice ? (ArRenderColorF){0.15f, 0.55f, 1.00f, 0.17f}
                   : (axe ? (ArRenderColorF){1.00f, 0.30f, 0.03f, 0.15f}
                          : (ArRenderColorF){0.58f, 0.12f, 1.00f, 0.18f}),
               {0.05f, 0.02f, 0.30f, 0.00f}},
      .flare = ice ? 0.08f : 0.16f,
      .rise = 0.09f,
      .axis_x = hx,
      .axis_y = hy,
      .lift_x = -hx,
      .lift_y = -hy,
      .seed = (unsigned)effect->pulse_generation,
  };
  spill_x = mid_x - hx * 5.0f;
  spill_y = mid_y - hy * 5.0f;
  body_x = mid_x - hx * 2.0f;
  body_y = mid_y - hy * 2.0f;
  if (!AppendGlow(writer, effect, &spill, pulse, spill_x, spill_y,
                  project_point, userdata))
    return false;
  if (!AppendGlow(writer, effect, &body, pulse, body_x, body_y, project_point,
                  userdata))
    return false;
  return true;
}

/* The Northwall boss embeds the charge in its body compositions. Follow
 * both palm orbs through $0A-$0D and their merged $0E release, rather than
 * illuminating the whole body or inventing a fixed facing-relative origin. */
static unsigned NorthwallMagicAnchors(const ActionEffectInstance *effect,
                                      ArRenderPointF anchors[2]) {
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  if (effect->phase != kActionEffectPhase_NorthwallMagicCharge) {
    anchors[0] = (ArRenderPointF){(rect->x0 + rect->x1) * .5f, (rect->y0 + rect->y1) * .5f};
    return 1;
  }
  static const ArRenderPointF kHands[5][2] = {
      {{-32, -9}, {16, -9}}, {{-36, -9}, {19, -9}}, {{-36, -12}, {19, -12}},
      {{-16, 7}, {8, 7}},    {{-8, 15}, {-8, 15}},
  };
  if (effect->visual < 0x0A || effect->visual > 0x0E) return 0;
  const unsigned count = effect->visual == 0x0E ? 1 : 2;
  for (unsigned i = 0; i < count; ++i) {
    anchors[i] = kHands[effect->visual - 0x0A][i];
    if (effect->flags & kActionEffectFlag_FlipHorizontal) anchors[i].x = -anchors[i].x;
  }
  return count;
}

/* The native impact child is the water contact, independent of the falling
 * projectile. Its bottom stays on the surface as the magic art grows/fades.
 * Emit once: even the shortest regional impact lasts through this burst. */
static bool AppendNorthwallWaterSplashParticles(ActionEffectGeometryWriter *writer,
                                               const ActionEffectInstance *effect,
                                               ActionEffectProjectPointFn project_point,
                                               void *userdata) {
  const unsigned ticks = effect->phase_ticks;
  const float surface_y = effect->geometry.data.rect.y1;
  for (unsigned i = 0; i < kActionSceneEffectParticlesPerInstance; ++i) {
    const uint32_t seed = DeterministicHash_Mix32(
        effect->generation * 0x9E3779B9u ^ (uint32_t)effect->record_address * 0x85EBCA6Bu ^
        i * 0xC2B2AE35u);
    const bool foam = i >= 8;
    const unsigned delay = (seed >> 4) % 3;
    const unsigned lifetime = (foam ? 10 : 15) + ((seed >> 8) & 3);
    if (ticks < delay || ticks >= delay + lifetime) continue;
    const float t = (float)(ticks - delay) / (float)(lifetime - 1);
    const float old_t = fmaxf(0, t - 1.0f / (float)(lifetime - 1));
    const float side = (i & 1) ? 1 : -1;
    const float distance = 16 + 24 * HashUnit(seed ^ 0x37u);
    const float height = foam ? 2 + 2 * HashUnit(seed ^ 0x71u)
                              : 14 + 15 * HashUnit(seed ^ 0x71u);
    const float x = side * (1.5f + distance * t);
    const float y = surface_y - 4 * height * t * (1 - t);
    const float old_x = side * (1.5f + distance * old_t);
    const float old_y = surface_y - 4 * height * old_t * (1 - old_t);
    ArRenderColorF color = MixColor((ArRenderColorF){.92f, 1, 1, 1},
                                    (ArRenderColorF){.18f, .55f, .9f, 1}, t);
    color.a = .9f * (1 - t * t);
    if (!AppendSceneParticle(writer, effect, x, y, old_x, old_y, .55f + .25f * (1 - t),
                             foam ? 2.4f : 1.6f, color, project_point, userdata))
      return false;
  }
  return true;
}

static bool AppendNorthwallMagicParticles(ActionEffectGeometryWriter *writer,
                                          const ActionEffectInstance *effect,
                                          ActionEffectProjectPointFn project_point,
                                          void *userdata) {
  if (effect->phase == kActionEffectPhase_NorthwallMagicImpact)
    return AppendNorthwallWaterSplashParticles(writer, effect, project_point, userdata);
  ArRenderPointF anchors[2];
  const unsigned count = NorthwallMagicAnchors(effect, anchors);
  if (!count) return true;
  const unsigned ticks = EffectVisualTicks(effect, effect->pulse_ticks);
  const bool falling = effect->phase == kActionEffectPhase_NorthwallMagicFall;
  for (unsigned i = 0; i < kActionSceneEffectParticlesPerInstance; ++i) {
    const SceneParticleClock clock = SceneParticleClockAt(effect, ticks, i, kSceneEmberLifetime);
    const float *direction = kCircle32[(i * 11 + (clock.seed >> 8)) & kActionEffectGlowSegmentMask];
    const ArRenderPointF anchor = anchors[i % count];
    const float travel = falling ? -30 : 0;
    const float x = anchor.x + direction[0] * (2 + 14 * clock.t);
    const float y = anchor.y + direction[1] * 8 * clock.t + travel * clock.t;
    const float old_x = anchor.x + direction[0] * (2 + 14 * clock.previous_t);
    const float old_y = anchor.y + direction[1] * 8 * clock.previous_t + travel * clock.previous_t;
    const ArRenderColorF color = SceneParticleColor((ArRenderColorF){.9f, 1, 1, .85f},
                                                    (ArRenderColorF){.1f, .45f, 1, 0}, clock);
    if (!AppendSceneParticle(writer, effect, x, y, old_x, old_y, .65f, 2.5f, color, project_point,
                             userdata))
      return false;
  }
  return true;
}

static bool AppendNorthwallMagicLighting(ActionEffectGeometryWriter *writer,
                                         const ActionEffectInstance *effect,
                                         ActionEffectProjectPointFn project_point, void *userdata) {
  ArRenderPointF anchors[2];
  const unsigned count = NorthwallMagicAnchors(effect, anchors);
  const bool charge = effect->phase == kActionEffectPhase_NorthwallMagicCharge;
  const bool impact = effect->phase == kActionEffectPhase_NorthwallMagicImpact;
  const ActionEffectLocalRect *rect = &effect->geometry.data.rect;
  for (unsigned i = 0; i < count; ++i) {
    ActionEffectGlowStyle glow = {
        .radius_x = charge ? 20 : (impact ? fmaxf(32, (rect->x1 - rect->x0) * .7f + 8) : 24),
        .radius_y = charge ? 20 : (impact ? (rect->y1 - rect->y0) * .7f + 8 : 34),
        .ring_scale = {.2f, .65f, 1},
        .centre = {.8f, .95f, 1, .55f},
        .ring = {{.4f, .8f, 1, .28f}, {.1f, .35f, 1, .10f}, {.08f, .1f, .8f, 0}},
        .axis_x = 1,
        .lift_y = -1,
        .flare = .12f,
        .seed = effect->pulse_generation + i,
    };
    if (!AppendGlow(writer, effect, &glow, DeterministicPulse(effect), anchors[i].x, anchors[i].y,
                    project_point, userdata))
      return false;
  }
  return true;
}

/* These dispatchers select complete family operations. Palettes, motion,
 * timing and phase-specific geometry stay together above. */
static bool
AppendSceneParticles(ActionEffectGeometryWriter *writer, const ActionEffectInstance *effect,
                     const ActionRayField *ray_field, const ActionWaterField *water_field,
                     const ActionAtmosphereField *atmosphere_field,
                     const ActionMoonField *moon_field, const ActionMarshField *marsh_field,
                     const ActionGlowField *glow_field, const ActionArcField *arc_field,
                     const ActionProjectileField *projectile_field,
                     const ActionSurfaceField *surface_field, const ActionNativeMembers *members,
                     ActionEffectProjectPointFn project_point, ActionEffectClipBoundsFn clip_bounds,
                     void *userdata) {
  switch (effect->kind) {
  case kActionEffect_BloodpoolWater:
  case kActionEffect_BloodpoolMist:
  case kActionEffect_BloodpoolMoonReflection:
    return AppendBloodpoolEnvironment(moon_field, marsh_field, writer, effect, project_point,
                                      clip_bounds, userdata);
  case kActionEffect_CaveMist:
  case kActionEffect_TempleGrit:
  case kActionEffect_TempleGroundMist:
  case kActionEffect_CaveWater:
  case kActionEffect_CaveDrips:
  case kActionEffect_TempleDust:
  case kActionEffect_LandingDust:
    return AppendCaveEnvironment(writer, effect, water_field, atmosphere_field, members,
                                 project_point, clip_bounds, userdata);
  case kActionEffect_ForestLeaves:
    return AppendForestLeaves(writer, effect, ray_field, members, project_point, userdata);
  case kActionEffect_ForestCanopyLight:
    return AppendForestMotes(writer, effect, ray_field, members, project_point, userdata);
  case kActionEffect_AitosLavaPit:
    return AppendLavaPitParticles(writer, effect, surface_field, project_point, userdata);
  case kActionEffect_AitosLavaReservoir:
    return AppendLavaReservoirParticles(writer, effect, surface_field, project_point,
                                        userdata);
  case kActionEffect_AitosMoltenRock:
    return AppendMoltenRockParticles(writer, effect, project_point, userdata);
  case kActionEffect_AitosWaterSplash:
    return AppendWaterSplashParticles(writer, effect, surface_field, project_point, userdata);
  case kActionEffect_AitosWaterfall:
    return AppendWaterfallParticles(writer, effect, surface_field, project_point, userdata);
  case kActionEffect_AitosWaterfallMist:
    return AppendWaterfallMistParticles(writer, effect, surface_field, project_point,
                                        userdata);
  case kActionEffect_WallTorch:
    return AppendWallTorchParticles(writer, effect,
                                    glow_field ? glow_field : ActionGlowField_Bundled(2, 3),
                                    project_point, userdata);
  case kActionEffect_AitosStatueFire:
    return AppendStatueFireParticles(writer, effect, project_point, userdata);
  case kActionEffect_EnemyFireball:
  case kActionEffect_FillmoreStatueOrb:
  case kActionEffect_MarahnaFireball:
  case kActionEffect_AitosLavaFireball:
    return AppendFireballParticles(writer, effect, projectile_field, project_point, userdata);
  case kActionEffect_FlamingWheel:
    return AppendFlamingWheelParticles(writer, effect, project_point, userdata);
  case kActionEffect_FlamingWheelProjectile:
    return AppendFlamingWheelProjectileParticles(writer, effect, project_point,
                                                 userdata);
  case kActionEffect_MinotaurAxe:
  case kActionEffect_IceDragonIceBall:
  case kActionEffect_TanzaraProjectile:
    return AppendActorProjectileParticles(writer, effect, project_point,
                                          userdata);
  case kActionEffect_SwordBeam:
    return AppendSwordBeamParticles(writer, effect, project_point, userdata);
  case kActionEffect_MarahnaLightningLink:
    return AppendMarahnaLightningLinkParticles(writer, effect, project_point,
                                               userdata);
  case kActionEffect_MarahnaBossLightning:
    return AppendMarahnaBossLightningParticles(writer, effect, project_point,
                                               userdata);
  case kActionEffect_LightningTrap:
    return AppendLightningTrapParticles(writer, effect, arc_field, project_point,
                                        userdata);
  case kActionEffect_NorthwallBossMagic:
    return AppendNorthwallMagicParticles(writer, effect, project_point, userdata);
  case kActionEffect_CentaurLightning:
  case kActionEffect_BloodpoolBossLightning:
    return AppendBossLightningParticles(writer, effect, arc_field, project_point, userdata);
  default:
    return true;
  }
}

static bool AppendSceneLighting(ActionEffectGeometryWriter *writer,
                                const ActionEffectInstance *effect, const ActionRayField *ray_field,
                                const ActionWaterField *water_field,
                                const ActionAtmosphereField *atmosphere_field,
                                const ActionGlowField *glow_field, const ActionArcField *arc_field,
                                const ActionProjectileField *projectile_field,
                                const ActionSurfaceField *surface_field,
                                const ActionNativeMembers *members,
                                ActionEffectProjectPointFn project_point,
                                ActionEffectClipBoundsFn clip_bounds, void *userdata) {
  switch (effect->kind) {
  case kActionEffect_CaveSheen:
  case kActionEffect_CaveAmbientLight:
  case kActionEffect_TowerWindowLight:
    return AppendCaveEnvironment(writer, effect, water_field, atmosphere_field, members,
                                 project_point, clip_bounds, userdata);
  case kActionEffect_ForestForwardLight:
    return AppendForestRays(writer, effect, ray_field, members, true, project_point, clip_bounds,
                            userdata);
  case kActionEffect_ForestCanopyLight:
    return AppendForestRays(writer, effect, ray_field, members, false, project_point, clip_bounds,
                            userdata);
  case kActionEffect_AitosLavaReservoir:
    return AppendLavaReservoirLighting(writer, effect, surface_field,
                                       SurfacePulse(effect, surface_field), project_point,
                                       clip_bounds, userdata);
  case kActionEffect_WallTorch:
    return AppendWallTorchLighting(writer, effect,
                                   glow_field ? glow_field : ActionGlowField_Bundled(2, 3),
                                   project_point, userdata);
  case kActionEffect_AitosStatueFire:
    return AppendStatueFireLighting(writer, effect, project_point, userdata);
  case kActionEffect_AitosLavaPit:
    return AppendLavaPitLighting(writer, effect, surface_field, project_point, userdata);
  case kActionEffect_AitosMoltenRock:
    return AppendMoltenRockLighting(writer, effect, project_point, userdata);
  case kActionEffect_AitosWaterSplash:
    return AppendWaterSplashLighting(writer, effect, surface_field, project_point, userdata);
  case kActionEffect_AitosWaterfall:
    return AppendWaterfallLighting(writer, effect, surface_field, project_point, userdata);
  case kActionEffect_AitosWaterfallMist:
    return AppendWaterfallMistCloudVolume(
        writer, effect, surface_field, SurfacePulse(effect,surface_field), project_point, userdata);
  case kActionEffect_EnemyFireball:
  case kActionEffect_FillmoreStatueOrb:
  case kActionEffect_MarahnaFireball:
  case kActionEffect_AitosLavaFireball:
    return AppendFireballLighting(writer, effect, projectile_field, project_point, userdata);
  case kActionEffect_FlamingWheel:
    return AppendFlamingWheelLighting(writer, effect, project_point, userdata);
  case kActionEffect_FlamingWheelProjectile:
    return AppendFlamingWheelProjectileLighting(writer, effect, project_point,
                                                userdata);
  case kActionEffect_MinotaurAxe:
  case kActionEffect_IceDragonIceBall:
  case kActionEffect_TanzaraProjectile:
    return AppendActorProjectileLighting(writer, effect, project_point,
                                         userdata);
  case kActionEffect_MarahnaLightningLink:
    return AppendMarahnaLightningLinkLighting(writer, effect, project_point,
                                              userdata);
  case kActionEffect_MarahnaBossLightning:
    return AppendMarahnaBossLightningLighting(writer, effect, project_point,
                                              userdata);
  case kActionEffect_SwordBeam:
    return AppendSwordBeamLighting(writer, effect, project_point, userdata);
  case kActionEffect_LightningTrap:
    return AppendLightningTrapLighting(writer, effect, arc_field, project_point, userdata);
  case kActionEffect_NorthwallBossMagic:
    return AppendNorthwallMagicLighting(writer, effect, project_point, userdata);
  case kActionEffect_CentaurLightning:
  case kActionEffect_BloodpoolBossLightning:
    return AppendBossLightningLighting(writer, effect, arc_field, project_point, userdata);
  default:
    return true;
  }
}

static bool SceneEffectStyleKnown(const ActionEffectInstance *effect) {
  if (!effect) return false;
  switch (effect->kind) {
    case kActionEffect_CastleWater:
      return effect->phase == kActionEffectPhase_CastleEnvironment &&
             effect->environment_room == 5 &&
             effect->render_layer == kActionEffectRenderLayer_Bg1Plane &&
             effect->projection_plane == kActionEffectProjectionPlane_Bg1;
    case kActionEffect_CastleLight:
    case kActionEffect_CastleSky:
    case kActionEffect_CastleMist:
      return effect->phase == kActionEffectPhase_CastleEnvironment &&
          effect->environment_room >= 2 && effect->environment_room <= 8 &&
          effect->render_layer == (effect->kind == kActionEffect_CastleLight ?
              kActionEffectRenderLayer_Bg1Plane : effect->kind == kActionEffect_CastleSky ?
              kActionEffectRenderLayer_Bg2Plane : kActionEffectRenderLayer_Bg1Mist) &&
          effect->projection_plane == (effect->kind == kActionEffect_CastleSky ?
              kActionEffectProjectionPlane_Bg2 : kActionEffectProjectionPlane_Bg1);
    case kActionEffect_BloodpoolTimber:
    case kActionEffect_BloodpoolAir:
    case kActionEffect_BloodpoolCloud:
      return effect->phase == kActionEffectPhase_BloodpoolEnvironment &&
          effect->render_layer == (effect->kind == kActionEffect_BloodpoolTimber ?
              kActionEffectRenderLayer_Bg1Plane : effect->kind == kActionEffect_BloodpoolAir ?
              kActionEffectRenderLayer_Bg2HighAlpha : kActionEffectRenderLayer_Bg2Alpha) &&
          effect->projection_plane == (effect->kind == kActionEffect_BloodpoolCloud ?
              kActionEffectProjectionPlane_Bg2 : kActionEffectProjectionPlane_Bg1);
    case kActionEffect_BloodpoolMoonlight:
    case kActionEffect_BloodpoolMoonReflection:
      return effect->phase == kActionEffectPhase_BloodpoolEnvironment &&
          effect->render_layer == kActionEffectRenderLayer_Bg2Plane &&
          effect->projection_plane == kActionEffectProjectionPlane_Bg2;
    case kActionEffect_BloodpoolWater:
    case kActionEffect_BloodpoolMist:
      return effect->phase == kActionEffectPhase_BloodpoolEnvironment &&
          effect->render_layer == (effect->kind == kActionEffect_BloodpoolWater ?
              kActionEffectRenderLayer_Bg1HighPlane :
              kActionEffectRenderLayer_Bg2HighAlpha) &&
          effect->projection_plane == (effect->kind == kActionEffect_BloodpoolWater ?
              kActionEffectProjectionPlane_Bg1High : kActionEffectProjectionPlane_Bg1);
    case kActionEffect_LandingDust:
      return effect->phase == kActionEffectPhase_CaveEnvironment &&
          effect->dust_strength >= 1 && effect->dust_strength <= 3 &&
          effect->phase_ticks < kActionLandingDustLifetime &&
          effect->render_layer == kActionEffectRenderLayer_WorldDust &&
          effect->projection_plane == kActionEffectProjectionPlane_Bg1;
    case kActionEffect_CaveMist:
      return effect->phase == kActionEffectPhase_CaveEnvironment &&
          effect->render_layer == kActionEffectRenderLayer_WorldDust &&
          effect->projection_plane == kActionEffectProjectionPlane_Bg2High;
    case kActionEffect_CaveSheen:
      return effect->phase == kActionEffectPhase_CaveEnvironment &&
          effect->render_layer == kActionEffectRenderLayer_Bg1Plane &&
          effect->projection_plane == kActionEffectProjectionPlane_Bg1;
    case kActionEffect_TempleGroundMist:
      return effect->phase == kActionEffectPhase_CaveEnvironment &&
             effect->render_layer == kActionEffectRenderLayer_Bg1Mist &&
             effect->projection_plane == kActionEffectProjectionPlane_Bg1 &&
             effect->geometry.data.rect.x0 == 0 && effect->geometry.data.rect.x1 >= 16 &&
             effect->geometry.data.rect.x1 <= 880 && effect->geometry.data.rect.y0 <= -1 &&
             effect->geometry.data.rect.y0 >= -64 && effect->geometry.data.rect.y1 == 0;
    case kActionEffect_CaveAmbientLight:
    case kActionEffect_TempleGrit:
      return effect->phase == kActionEffectPhase_CaveEnvironment &&
          effect->render_layer == (effect->kind == kActionEffect_CaveAmbientLight ?
              kActionEffectRenderLayer_ForegroundLight : kActionEffectRenderLayer_WorldDust) &&
          effect->projection_plane == kActionEffectProjectionPlane_Bg1;
    case kActionEffect_CaveWater:
      return effect->phase == kActionEffectPhase_CaveEnvironment &&
          effect->render_layer == kActionEffectRenderLayer_Bg2HighPlane &&
          effect->projection_plane == kActionEffectProjectionPlane_Bg2High;
    case kActionEffect_CaveDrips:
      return effect->phase == kActionEffectPhase_CaveEnvironment &&
          effect->render_layer == kActionEffectRenderLayer_WorldOverlay &&
          effect->projection_plane == kActionEffectProjectionPlane_Bg1;
    case kActionEffect_TempleDust:
      return effect->phase == kActionEffectPhase_CaveEnvironment &&
          effect->render_layer == kActionEffectRenderLayer_WorldOverlay &&
          effect->projection_plane == kActionEffectProjectionPlane_Bg1;
    case kActionEffect_TowerWindowLight:
      return effect->phase == kActionEffectPhase_CaveEnvironment &&
          effect->render_layer == kActionEffectRenderLayer_ForegroundLight &&
          effect->projection_plane == kActionEffectProjectionPlane_Bg1;
    case kActionEffect_ForestForwardLight:
      return effect->phase == kActionEffectPhase_ForestCanopyLight &&
          effect->render_layer == kActionEffectRenderLayer_ForegroundLight &&
          effect->projection_plane == kActionEffectProjectionPlane_BetweenBackgrounds;
    case kActionEffect_ForestLeaves:
      return effect->phase == kActionEffectPhase_ForestCanopyLight &&
          effect->render_layer == kActionEffectRenderLayer_Bg2Alpha &&
          effect->projection_plane == kActionEffectProjectionPlane_BetweenBackgrounds;
    case kActionEffect_ForestCanopyLight:
      return effect->phase == kActionEffectPhase_ForestCanopyLight &&
          effect->render_layer == kActionEffectRenderLayer_Bg2Plane &&
          effect->projection_plane == kActionEffectProjectionPlane_BetweenBackgrounds &&
          effect->geometry.data.rect.x1 - effect->geometry.data.rect.x0 <= 768 &&
          effect->geometry.data.rect.y1 - effect->geometry.data.rect.y0 <= 544;
    case kActionEffect_WallTorch:
      return effect->phase == kActionEffectPhase_WallTorch;
    case kActionEffect_EnemyFireball:
      return effect->phase == kActionEffectPhase_EnemyFireballFlight;
    case kActionEffect_FillmoreStatueOrb:
      return effect->phase == kActionEffectPhase_EnemyFireballFlight &&
          effect->visual >= 0x1B && effect->visual <= 0x1E;
    case kActionEffect_MarahnaFireball:
      return (effect->phase == kActionEffectPhase_MarahnaFireballOrb &&
              effect->visual >= 0x05u && effect->visual <= 0x08u) ||
             (effect->phase == kActionEffectPhase_MarahnaFireballSplit &&
              (effect->visual == 0x32u || effect->visual == 0x33u)) ||
             (effect->phase == kActionEffectPhase_MarahnaSnakeFireballShot &&
              (effect->visual == 0x1Du || effect->visual == 0x1Eu));
    case kActionEffect_AitosLavaPit:
      return effect->phase == kActionEffectPhase_AitosLavaPit;
    case kActionEffect_AitosLavaReservoir:
      return effect->phase == kActionEffectPhase_AitosLavaReservoir;
    case kActionEffect_AitosLavaFireball:
      return effect->phase == kActionEffectPhase_AitosLavaFireballFlight;
    case kActionEffect_AitosStatueFire:
      return effect->phase == kActionEffectPhase_AitosStatueFireBreath &&
             effect->visual >= 0x1Cu && effect->visual <= 0x1Fu;
    case kActionEffect_AitosMoltenRock:
      return effect->phase == kActionEffectPhase_AitosMoltenRockFlight &&
             effect->visual == 0x2Bu;
    case kActionEffect_AitosWaterSplash:
      return effect->phase == kActionEffectPhase_AitosWaterSplash;
    case kActionEffect_AitosWaterfall:
      return effect->phase == kActionEffectPhase_AitosWaterfallFlow;
    case kActionEffect_AitosWaterfallMist:
      return effect->phase == kActionEffectPhase_AitosWaterfallMist;
    case kActionEffect_MarahnaLightningLink:
      return effect->phase == kActionEffectPhase_MarahnaLightningActive &&
             ((effect->visual == 0x2Eu && effect->animation_state == 0x27u) ||
              (effect->visual == 0x31u && effect->animation_state == 0x28u));
    case kActionEffect_MarahnaBossLightning:
      return (effect->phase == kActionEffectPhase_MarahnaBossLightningCharge &&
              (effect->visual == 0x07u || effect->visual == 0x08u)) ||
             (effect->phase == kActionEffectPhase_MarahnaBossLightningOrb &&
              effect->visual == 0x0Au) ||
             (effect->phase == kActionEffectPhase_MarahnaBossLightningBolt &&
              effect->visual == 0x11u) ||
             (effect->phase ==
                  kActionEffectPhase_MarahnaBossLightningGroundCharge &&
              effect->visual >= 0x12u && effect->visual <= 0x14u);
    case kActionEffect_LightningTrap:
      return effect->phase == kActionEffectPhase_LightningActive;
    case kActionEffect_CentaurLightning:
      return (effect->phase == kActionEffectPhase_CentaurStaffCharge && effect->visual >= 8 &&
              effect->visual <= 11) ||
             (effect->phase == kActionEffectPhase_BossLightningStrike && effect->visual >= 0x19 &&
              effect->visual <= 0x20) ||
             (effect->phase == kActionEffectPhase_BossLightningImpact && effect->visual >= 0x21 &&
              effect->visual <= 0x23);
    case kActionEffect_NorthwallBossMagic:
      return (effect->phase == kActionEffectPhase_NorthwallMagicCharge && effect->visual >= 0x0A &&
              effect->visual <= 0x0E) ||
             (effect->phase == kActionEffectPhase_NorthwallMagicFall && effect->visual == 9) ||
             (effect->phase == kActionEffectPhase_NorthwallMagicImpact && effect->visual >= 3 &&
              effect->visual <= 8);
    case kActionEffect_BloodpoolBossLightning:
      return (effect->phase == kActionEffectPhase_BossLightningStrike &&
              effect->visual <= 5u) ||
             (effect->phase == kActionEffectPhase_BossLightningImpact &&
              effect->visual >= 8u && effect->visual <= 10u);
    case kActionEffect_SwordBeam:
      return effect->phase == kActionEffectPhase_SwordBeamFlight &&
             (effect->visual == 0x20u || effect->visual == 0x21u ||
              effect->visual == 0x30u || effect->visual == 0x31u);
    case kActionEffect_MinotaurAxe:
      return effect->phase == kActionEffectPhase_MinotaurAxeFlight &&
             (effect->visual <= 0x07u || effect->visual == 0x10u);
    case kActionEffect_FlamingWheel:
      return effect->phase == kActionEffectPhase_FlamingWheelBody;
    case kActionEffect_FlamingWheelProjectile:
      return effect->phase ==
                 kActionEffectPhase_FlamingWheelProjectileFlight &&
          effect->visual <= 0x03u;
    case kActionEffect_IceDragonIceBall:
      return effect->phase == kActionEffectPhase_IceDragonIceBallFlight &&
          effect->visual >= 0x12u && effect->visual <= 0x19u;
    case kActionEffect_TanzaraProjectile:
      return effect->phase == kActionEffectPhase_TanzaraProjectileFlight;
    default:
      return false;
  }
}

/* Family membership is explicit: inserting an enum value must not silently
 * change duplicate budgets or select a different stage renderer. Multi-instance
 * dust and floor spans retain their own limits below. */
typedef enum SceneEnvironmentFamily {
  kSceneEnvironment_None, kSceneEnvironment_Cave,
  kSceneEnvironment_Bloodpool, kSceneEnvironment_Castle,
} SceneEnvironmentFamily;

static SceneEnvironmentFamily SceneEnvironmentFamilyFor(uint8_t kind) {
  switch (kind) {
    case kActionEffect_CaveWater: case kActionEffect_CaveDrips:
    case kActionEffect_TempleDust: case kActionEffect_TowerWindowLight:
    case kActionEffect_CaveMist: case kActionEffect_CaveSheen:
    case kActionEffect_CaveAmbientLight: case kActionEffect_TempleGrit:
      return kSceneEnvironment_Cave;
    case kActionEffect_BloodpoolWater: case kActionEffect_BloodpoolMist:
    case kActionEffect_BloodpoolMoonlight: case kActionEffect_BloodpoolMoonReflection:
    case kActionEffect_BloodpoolTimber: case kActionEffect_BloodpoolAir:
    case kActionEffect_BloodpoolCloud:
      return kSceneEnvironment_Bloodpool;
    case kActionEffect_CastleLight: case kActionEffect_CastleSky:
    case kActionEffect_CastleMist: case kActionEffect_CastleWater:
      return kSceneEnvironment_Castle;
    default: return kSceneEnvironment_None;
  }
}

static bool VoxelOwnsFog(const ActionEffectProjectionContext *projection, unsigned claim) {
  return projection &&
         ((projection->diorama_projection ? projection->diorama_projection->voxel_fog_claims
                                          : projection->staged_voxel_fog_claims) &
          claim);
}

static bool BuildSceneEffectList(
    const ActionEffectInstance *effects, uint8_t effect_count,
    const ActionMoonlightOcclusion *moonlight, const ActionBloodpoolDetails *bloodpool,
    const ActionRayField *ray_field, const ActionWaterField *water_field,
    const ActionAtmosphereField *atmosphere_field, const ActionMoonField *moon_field,
    const ActionCastleField *castle_field, const ActionGlowField *glow_field,
    const ActionSceneEffectFrame *field_frame, const ActionNativeMembers *members,
    const ActionMoonlightOcclusion *scenery, uint8_t capacity, bool overflow, bool append,
    uint8_t render_layer, bool want_lighting, bool want_particles,
    ActionEffectProjectPointFn project_point, ActionEffectClipBoundsFn clip_bounds,
    void *project_userdata, ActionSceneEffectRenderBatch *batch) {
  if (!batch) return false;
  /* Submitters consume only [0, count). The scene capacity is deliberately
   * large, so zeroing its unused tail would touch hundreds of KiB per build. */
  if (!append) batch->vertex_count = batch->index_count = 0;
  if (!effects || effect_count > capacity ||
      (field_frame && field_frame->native_bubble_count > kActionNativeBubbleMax) ||
      render_layer >= kActionEffectRenderLayer_Count)
    return false;
  if (overflow || (!want_lighting && !want_particles)) return true;
  if (!project_point) return false;
  ActionEffectGeometryWriter writer = GeometryWriter(
      batch->vertices, kActionSceneEffectRenderMaxVertices,
      batch->indices, kActionSceneEffectRenderMaxIndices);
  if (project_point == ActionEffectSource_ProjectPoint) writer.source = project_userdata;
  writer.vertex_count = batch->vertex_count;
  writer.index_count = batch->index_count;
  writer.frame = field_frame;
  const ActionMarshField *marsh_field=bloodpool&&bloodpool->field_valid?&bloodpool->field:NULL;
  ActionSceneryShadow shadow = {0};
  bool shadow_prepared = false;
  unsigned lightning_filaments = 0;
  unsigned marahna_lightning_links = 0;
  unsigned marahna_boss_lightning_bolts = 0;
  unsigned sword_streams = 0;
  unsigned waterfall_veils = 0;
  unsigned waterfall_mists = 0;
  unsigned lava_reservoirs = 0;
  unsigned lava_glow_segments = 0;
  unsigned flaming_wheels = 0;
  unsigned forest_rays = 0;
  bool environment_seen[kActionEffect_KindCount] = {0};
  const ActionEffectInstance *moon = NULL;
  bool moon_resolved = false;
  unsigned landing_puffs = 0;
  unsigned temple_mist_spans = 0;

  for (uint8_t i = 0; i < effect_count; i++) {
    const ActionEffectInstance *effect = &effects[i];
    const int surface_index=ActionSurfaceField_Index(effect->kind);
    const ActionSurfaceField *surface_field =
        surface_index < 0 ? NULL
        : (field_frame->surface_fields_valid & (1u << surface_index))
            ? &field_frame->surface_fields[surface_index]
            : ActionSurfaceField_Bundled((unsigned)surface_index);
    if(surface_index>=0&&!surface_field)return false;
    const bool lighting_enabled = want_lighting &&
                                  IncludeSurfaceLighting(effect, render_layer, project_point,
                                                         project_userdata, field_frame) &&
                                  !(effect->flags & kActionEffectFlag_LightingOff);
    const bool particles_enabled=want_particles && effect->render_layer==render_layer;
    /* Lakes keep their priority-1 material light and existing embers. Cooling
     * crust needs alpha blending, so only molten detail uses the dust batch,
     * still projected from the captured BG1-high source plane. */
    const bool lake_detail =
        want_particles && surface_index == 1 &&
        render_layer == kActionEffectRenderLayer_WorldDust &&
        ((unsigned)surface_field->Components[0] & 2) &&
        (surface_field->MoltenSurface[0] > 0 || surface_field->MoltenBursts[0] > 0);
    const int first_vertex = writer.vertex_count;
    const ActionEffectProjectionContext *projection = writer.source ? &writer.source->context :
        project_point == ActionEffectProjection_ProjectPoint ? project_userdata : NULL;
    writer.light_receiver = field_frame->light_receiver ? field_frame->light_receiver :
        projection && projection->light_receiver ? projection->light_receiver :
        (projection && projection->scenery_lighting_only) || !HasLightVolume(effect)
            ? kActionReceiver_Scenery : 0;
    if (!(effect->flags & kActionEffectFlag_Visible) ||
        effect->geometry.kind != kActionEffectGeometry_Rect ||
        !RectIsSane(&effect->geometry.data.rect) ||
        !SceneEffectStyleKnown(effect) ||
        effect->obj_priority >= kActionEffectObjPriorityCount ||
        (!lighting_enabled && !particles_enabled && !lake_detail) ||
        effect->projection_plane > kActionEffectProjectionPlane_BetweenBackgrounds)
      continue;
    if ((effect->kind == kActionEffect_CastleMist ||
         effect->kind == kActionEffect_TempleGroundMist) &&
        VoxelOwnsFog(projection, kDioramaFog_Floor))
      continue;
    /* Generated terrain has distinct front and walking planes. Keep native
     * source records unchanged; the same resolved copy feeds CPU and deferred
     * GPU primitives, so ceiling drops and contact dust cannot lag behind on
     * the recessed cave wall. Reflected wall illumination keeps its receiver. */
    ActionEffectInstance contact;
    if(projection && (projection->diorama_projection?projection->diorama_projection->voxel_scenery:
        projection->staged_voxel_scenery) &&
        ((effect->projection_plane==kActionEffectProjectionPlane_Bg1 &&
          (effect->kind==kActionEffect_CaveDrips || effect->kind==kActionEffect_LandingDust ||
           effect->kind==kActionEffect_TempleGroundMist)) ||
         (effect->projection_plane==kActionEffectProjectionPlane_Bg2High &&
          (effect->kind==kActionEffect_CaveWater || effect->kind==kActionEffect_CaveMist)))) {
      contact=*effect;
      contact.projection_plane=effect->kind==kActionEffect_CaveDrips
          ? kActionEffectProjectionPlane_Bg1High : kActionEffectProjectionPlane_Obj;
      if(contact.projection_plane==kActionEffectProjectionPlane_Obj)contact.obj_priority=2;
      effect=&contact;
    }
    if ((effect->kind == kActionEffect_BloodpoolBossLightning ||
         effect->kind == kActionEffect_CentaurLightning) &&
        effect->phase == kActionEffectPhase_BossLightningStrike &&
        ++lightning_filaments > kActionSceneEffectMaxLightningFilaments)
      return false;
    if (effect->kind == kActionEffect_MarahnaLightningLink &&
        ++marahna_lightning_links >
            kActionSceneEffectMaxMarahnaLightningLinks)
      return false;
    if (effect->kind == kActionEffect_MarahnaBossLightning &&
        effect->phase == kActionEffectPhase_MarahnaBossLightningBolt &&
        ++marahna_boss_lightning_bolts >
            kActionSceneEffectMaxMarahnaBossLightningBolts)
      return false;
    if (effect->kind == kActionEffect_SwordBeam &&
        ++sword_streams > kActionSceneEffectMaxSwordStreams)
      return false;
    if (effect->kind == kActionEffect_AitosWaterfall &&
        ++waterfall_veils > kActionSceneEffectMaxWaterfallVeils)
      return false;
    if (effect->kind == kActionEffect_AitosWaterfallMist &&
        ++waterfall_mists > kActionSceneEffectMaxWaterfallVeils)
      return false;
    if (effect->kind == kActionEffect_AitosLavaReservoir) {
      if (++lava_reservoirs > kActionSceneEffectMaxLavaReservoirs)
        return false;
      const unsigned segments = LavaReservoirGlowSegmentCount(effect,surface_field);
      if (!segments ||
          segments > kActionSceneEffectMaxLavaGlowSegments -
              lava_glow_segments)
        return false;
      lava_glow_segments += segments;
    }
    if (effect->kind == kActionEffect_FlamingWheel &&
        ++flaming_wheels > kActionSceneEffectMaxFlamingWheels)
      return false;

    if ((effect->kind == kActionEffect_ForestCanopyLight ||
         effect->kind == kActionEffect_ForestForwardLight) && ++forest_rays > 1)
      return false;
    const SceneEnvironmentFamily family = SceneEnvironmentFamilyFor(effect->kind);
    if(family==kSceneEnvironment_Bloodpool) {
      if(!moon_field)moon_field=ActionMoonField_Bundled();
      if(!marsh_field)marsh_field=ActionMarshField_Bundled();
    }
    if (family != kSceneEnvironment_None) {
      if (environment_seen[effect->kind]) return false;
      environment_seen[effect->kind] = true;
    }
    if (!writer.source && lighting_enabled &&
        (effect->kind == kActionEffect_ForestForwardLight ||
         (surface_index == 1 &&
          (surface_field->UpLight[0] > 0 || surface_field->BurstLight[0] > 0 ||
           surface_field->NativeReaction[0] > 0) &&
          surface_field->UpLight[3] > 0)) &&
        !shadow_prepared) {
      if (!ActionSceneryShadow_Prepare(&shadow, &batch->shadow, scenery, project_point,
                                       clip_bounds, project_userdata))
        return false;
      writer.shadow = &shadow;
      shadow_prepared = true;
    }
    if (family == kSceneEnvironment_Castle &&
        !AppendCastleEnvironment(castle_field ? castle_field
                                              : ActionCastleField_Bundled(effect->environment_room),
                                 &writer, effect, members, lighting_enabled, particles_enabled,
                                 project_point, clip_bounds, project_userdata))
      return false;
    if (effect->kind == kActionEffect_LandingDust &&
        ++landing_puffs > kActionLandingDustMaxPuffs)
      return false;
    if (effect->kind == kActionEffect_TempleGroundMist) {
      if (++temple_mist_spans > kActionTempleMistMaxSpans) return false;
      for (unsigned j = 0; j < i; j++)
        if (effects[j].kind == effect->kind && effects[j].generation == effect->generation)
          return false;
    }
    if (lighting_enabled && effect->kind == kActionEffect_BloodpoolMoonlight &&
        !AppendBloodpoolMoonlight(moon_field, &writer, effect, moonlight, &batch->moonlight,
                                  project_point, clip_bounds, project_userdata))
      return false;
    const bool marsh_mist_owned = effect->kind == kActionEffect_BloodpoolMist &&
        VoxelOwnsFog(projection, kDioramaFog_Marsh);
    if (family == kSceneEnvironment_Bloodpool) {
      /* Resolve once, lazily: unrelated passes must not fail because a moon
       * they never consume is malformed or duplicated. */
      if (!moon_resolved) {
        for (unsigned j = 0; j < effect_count; j++) {
          if (effects[j].kind != kActionEffect_BloodpoolMoonlight ||
              !(effects[j].flags & kActionEffectFlag_Visible) ||
              effects[j].geometry.kind != kActionEffectGeometry_Rect ||
              !RectIsSane(&effects[j].geometry.data.rect) ||
              !SceneEffectStyleKnown(&effects[j])) continue;
          if (moon) return false;
          moon = &effects[j];
        }
        moon_resolved = true;
      }
      if (lighting_enabled && effect->kind == kActionEffect_BloodpoolWater &&
          !AppendBloodpoolWaterMoonlight(moon_field, marsh_field, &writer, effect, moon, moonlight,
                                         &batch->moonlight, project_point, clip_bounds,
                                         project_userdata))
        return false;
      if (lighting_enabled && effect->kind == kActionEffect_BloodpoolTimber &&
          !AppendBloodpoolTimberMoonlight(moon_field, marsh_field, &writer, effect, moon, bloodpool,
                                          moonlight, &batch->moonlight, project_point, clip_bounds,
                                          project_userdata))
        return false;
      if (lighting_enabled && effect->kind == kActionEffect_BloodpoolCloud &&
          !AppendBloodpoolCloud(moon_field, &writer, effect, project_point, clip_bounds,
                                project_userdata))
        return false;
      if (particles_enabled && effect->kind == kActionEffect_BloodpoolMoonReflection &&
          !AppendBloodpoolWaveCaps(moon_field, &writer,effect,bloodpool,project_point,clip_bounds,
              project_userdata)) return false;
      if (particles_enabled && !marsh_mist_owned &&
          !AppendBloodpoolDetailParticles(moon_field, marsh_field, &writer,effect,moon,bloodpool,
              project_point,clip_bounds,project_userdata)) return false;
    }
    const int projectile_index=ActionProjectileField_Index(effect->kind);
    const ActionProjectileField *projectile_field =
        projectile_index < 0 ? NULL
        : (field_frame->projectile_fields_valid & (1u << projectile_index))
            ? &field_frame->projectile_fields[projectile_index]
            : ActionProjectileField_Bundled((unsigned)projectile_index);
    const int arc_index=ActionArcField_Index(effect->kind);
    const ActionArcField *arc_field = arc_index < 0 ? NULL
                                      : (field_frame->arc_fields_valid & (1u << arc_index))
                                          ? &field_frame->arc_fields[arc_index]
                                          : ActionArcField_Bundled((unsigned)arc_index);
    if (lighting_enabled &&
        !AppendSceneLighting(&writer, effect, ray_field, water_field, atmosphere_field, glow_field,
                             arc_field, projectile_field, surface_field, members, project_point,
                             clip_bounds, project_userdata))
      return false;
    if (particles_enabled && !marsh_mist_owned &&
        !AppendSceneParticles(&writer, effect, ray_field, water_field, atmosphere_field, moon_field,
                              marsh_field, glow_field, arc_field, projectile_field, surface_field,
                              members, project_point, clip_bounds, project_userdata))
      return false;
    if(lake_detail) {
      ActionEffectInstance alpha = *effect;
      alpha.render_layer = kActionEffectRenderLayer_WorldDust;
      if (!AppendMoltenSurface(&writer, &alpha, surface_field, project_point, project_userdata))
        return false;
    }
    if (effect->tuning.active) {
      const ActionEffectTuning *t = &effect->tuning;
      if (!isfinite(t->intensity) || t->intensity < 0 ||
          t->intensity > ActionLightKind_MaxIntensity(effect->kind) || !isfinite(t->reach) ||
          t->reach < .25f || t->reach > 4)
        return false;
      const ActionNativeMember tint = {.color=t->color,.intensity=t->intensity};
      TintEffectMember(&writer,&tint,first_vertex,writer.vertex_count,false);
    }
    if (lighting_enabled && !particles_enabled &&
        !ApplyIllumination(&writer,effect,first_vertex,project_point,project_userdata))
      return false;
  }
  batch->vertex_count = writer.vertex_count;
  batch->index_count = writer.index_count;
  return true;
}

bool ActionSceneEffectRender_Build(const ActionSceneEffectFrame *frame,
                                   bool lighting_enabled,
                                   bool particles_enabled,
                                   ActionEffectProjectPointFn project_point,
                                   void *project_userdata,
                                   ActionSceneEffectRenderBatch *batch) {
  if (!frame) {
    if (batch) {
      batch->vertex_count = 0;
      batch->index_count = 0;
    }
    return false;
  }
  return BuildSceneEffectList(
      frame->effects, frame->effect_count, NULL, NULL,
      frame->ray_field_valid ? &frame->ray_field : NULL,
      frame->water_field_valid ? &frame->water_field : NULL,
      frame->atmosphere_field_valid ? &frame->atmosphere_field : NULL,
      frame->moon_field_valid ? &frame->moon_field : NULL,
      frame->castle_field_valid ? &frame->castle_field : NULL,
      frame->glow_field_valid ? &frame->glow_field : NULL, frame, &frame->members, &frame->scenery,
      kActionSceneEffectMaxInstances, frame->overflow, false, kActionEffectRenderLayer_WorldOverlay,
      lighting_enabled, particles_enabled, project_point, NULL, project_userdata, batch);
}

static bool BuildFireballSmoke(const ActionSceneEffectFrame *frame, bool particles,
    ActionEffectProjectPointFn project_point, void *userdata,
    ActionSceneEffectRenderBatch *batch) {
  if (!batch) return false;
  batch->vertex_count = batch->index_count = 0;
  const ActionFireballSmoke *smoke = &frame->fireball_smoke;
  if (smoke->count > kActionFireballSmokeMaxPuffs) return false;
  if (!particles || !smoke->count) return true;
  const unsigned field_index = ActionProjectileField_Index(kActionEffect_EnemyFireball);
  if ((frame->projectile_fields_valid & (1u << field_index)) &&
      !((unsigned)frame->projectile_fields[field_index].Components[0] & 2u)) return true;
  if (!project_point) return false;
  _Static_assert(2 * kActionFireballSmokeMaxPuffs *
      kActionSceneEffectWaterfallMistCloudVertices <= kActionSceneEffectRenderMaxVertices,
      "detached smoke must fit the existing geometry workspace");
  _Static_assert(2 * kActionFireballSmokeMaxPuffs *
      kActionSceneEffectWaterfallMistCloudIndices <= kActionSceneEffectRenderMaxIndices,
      "detached smoke indices must fit the existing geometry workspace");
  _Static_assert(2 * kActionFireballSmokeMaxPuffs *
      (kActionSceneEffectWaterfallMistCloudIndices / 3) <= kActionSourceMaximumPrimitives,
      "detached smoke must also fit the deferred triangle packet");
  ActionEffectGeometryWriter writer = GeometryWriter(
      batch->vertices, kActionSceneEffectRenderMaxVertices,
      batch->indices, kActionSceneEffectRenderMaxIndices);
  if (project_point == ActionEffectSource_ProjectPoint) writer.source = userdata;

  const ActionMoonField *field = frame->moon_field_valid
      ? &frame->moon_field : ActionMoonField_Bundled();
  const ActionEffectInstance *moon = NULL;
  if (frame->decoration_count > kActionSceneDecorationMaxInstances) return false;
  for (unsigned i = 0; i < frame->decoration_count; ++i) {
    const ActionEffectInstance *e = &frame->decorations[i];
    if (e->kind == kActionEffect_BloodpoolMoonlight &&
        (e->flags & kActionEffectFlag_Visible)) moon = e;
  }
  /* Sample the captured native moon-ray field before projection. CPU and
   * deferred packets therefore share tint, even when a retained frame is
   * reprojected by a moving Diorama camera. This is scattered moonlight on
   * airborne smoke, without the foreground surface-shadow receiver mask. */
  BloodpoolMoonProjection light = {
    .origin = {moon ? moon->world_x + smoke->camera_delta_x : 0,
               moon ? moon->world_y + smoke->camera_delta_y : 0},
    .axis = {128, 0}, .vertical = {0, 128}, .orientation = 16384, .field = field,
  };
  const float transmission = moon && field && ((unsigned)field->Components[0] & 1u)
      ? BloodpoolCloudTransmission(field, smoke->clock) : 0;
  for (unsigned i = 0; i < smoke->count; ++i) {
    const ActionFireballSmokePuff *p = &smoke->puffs[i];
    if (p->age >= kActionFireballSmokeLifetime || p->priority >= kActionEffectObjPriorityCount)
      continue;
    const float age = p->age, t = age / kActionFireballSmokeLifetime;
    const float phase = 6.2831853f * HashUnit(p->seed);
    const float x = .045f * age + 5 * t * sinf(age * .045f + phase);
    const float y = -.12f * age - 12 * t * t +
        7 * fminf(1, age / 24) * cosf(age * .035f + phase);
    const float envelope = fminf(1, age / 8) * (1 - t);
    const float rx = 14 + 14 * t + 3 * HashUnit(p->seed ^ 31u);
    const float ry = 9 + 18 * t;
    float moonlight = transmission > 0
        ? BloodpoolMoonProjection_Light(&light, (ArRenderPointF){p->x + x, p->y + y}) *
            transmission * field->RayGain[0] : 0;
    if (moon && moon->tuning.active) moonlight *= moon->tuning.intensity;
    moonlight = fminf(1, fmaxf(0, moonlight));
    const float warm = fmaxf(0, 1 - age / 24);
    const ArRenderColorF tint = {.14f + .15f * warm + .14f * moonlight,
        .15f + .04f * warm + .20f * moonlight, .19f + .28f * moonlight, 1};
    ActionEffectInstance puff = {
      .world_x = p->x, .world_y = p->y, .pulse_ticks = p->age,
      .kind = kActionEffect_EnemyFireball, .obj_priority = p->priority,
      .projection_plane = kActionEffectProjectionPlane_Obj,
      .render_layer = kActionEffectRenderLayer_WorldSmoke,
      .geometry = {.kind = kActionEffectGeometry_Rect, .data.rect = {-40,-72,48,24}},
    };
    if (!AppendSceneSoftCloud(&writer, &puff, x, y, rx, ry,
            tint, .48f * envelope, p->seed, project_point, userdata)) return false;
    const ArRenderColorF upper = MixColor((ArRenderColorF){.22f,.23f,.27f,1},
        (ArRenderColorF){.48f,.67f,.94f,1}, .75f * moonlight);
    if (!AppendSceneSoftCloud(&writer, &puff,
            x + 6 * sinf(age * .032f + phase), y - ry * .38f, rx * .8f, ry * .8f,
            upper, (.27f + .13f * moonlight) * envelope,
            p->seed ^ 47u, project_point, userdata)) return false;
  }
  batch->vertex_count = writer.vertex_count;
  batch->index_count = writer.index_count;
  return true;
}

bool ActionSceneDecorationRender_Build(
    const ActionSceneEffectFrame *frame, uint8_t render_layer,
    bool lighting_enabled, bool particles_enabled,
    ActionEffectProjectPointFn project_point, ActionEffectClipBoundsFn clip_bounds,
    void *project_userdata,
    ActionSceneEffectRenderBatch *batch) {
  if (!frame) {
    if (batch) {
      batch->vertex_count = 0;
      batch->index_count = 0;
    }
    return false;
  }
  if (render_layer == kActionEffectRenderLayer_WorldSmoke)
    return BuildFireballSmoke(frame, particles_enabled, project_point, project_userdata, batch);
  if (!BuildSceneEffectList(frame->decorations, frame->decoration_count, &frame->moonlight,
                            &frame->bloodpool, frame->ray_field_valid ? &frame->ray_field : NULL,
                            frame->water_field_valid ? &frame->water_field : NULL,
                            frame->atmosphere_field_valid ? &frame->atmosphere_field : NULL,
                            frame->moon_field_valid ? &frame->moon_field : NULL,
                            frame->castle_field_valid ? &frame->castle_field : NULL,
                            frame->glow_field_valid ? &frame->glow_field : NULL, frame,
                            &frame->members, &frame->scenery, kActionSceneDecorationMaxInstances,
                            frame->decoration_overflow, false, render_layer, lighting_enabled,
                            particles_enabled, project_point, clip_bounds, project_userdata, batch))
    return false;
  /* Append actor light directly to the caller's retained batch. Each caller
   * owns its geometry, so game-thread receiver sampling and render-thread
   * presentation cannot race through a shared actor scratch buffer. */
  if (render_layer == kActionEffectRenderLayer_Bg1Plane && lighting_enabled &&
      !BuildSceneEffectList(frame->effects, frame->effect_count, NULL, NULL,
                            frame->ray_field_valid ? &frame->ray_field : NULL,
                            frame->water_field_valid ? &frame->water_field : NULL,
                            frame->atmosphere_field_valid ? &frame->atmosphere_field : NULL,
                            frame->moon_field_valid ? &frame->moon_field : NULL,
                            frame->castle_field_valid ? &frame->castle_field : NULL,
                            frame->glow_field_valid ? &frame->glow_field : NULL, frame,
                            &frame->members, &frame->scenery, kActionSceneEffectMaxInstances,
                            frame->overflow, true, render_layer, true, false, project_point,
                            clip_bounds, project_userdata, batch)) {
    batch->vertex_count = batch->index_count = 0;
    return false;
  }
  if (frame->authored_count > kActionAuthoredMaxInstances) {
    batch->vertex_count = batch->index_count = 0;
    return false;
  }
  ActionEffectGeometryWriter writer =
      GeometryWriter(batch->vertices, kActionSceneEffectRenderMaxVertices, batch->indices,
                     kActionSceneEffectRenderMaxIndices);
  if (project_point == ActionEffectSource_ProjectPoint) writer.source = project_userdata;
  writer.vertex_count = batch->vertex_count;
  writer.index_count = batch->index_count;
  writer.frame=frame;
  writer.cloud_light_ready=!lighting_enabled;
  const int base_vertices=writer.vertex_count, base_indices=writer.index_count;
  ActionSceneryShadow shadow = {0};
  bool shadow_prepared = false;
  for (unsigned i=0;i<frame->authored_count;++i) {
    const ActionEffectInstance *e=&frame->authored[i];
    const ActionEffectProjectionContext *projection=writer.source?&writer.source->context:
        project_point==ActionEffectProjection_ProjectPoint?project_userdata:NULL;
    if (e->kind == kActionEffect_AuthoredFloorMist && VoxelOwnsFog(projection, kDioramaFog_Floor))
      continue;
    const bool falling_contact = e->kind == kActionEffect_AuthoredSpray ||
        (e->kind == kActionEffect_AuthoredDrips && e->field_style.debris && e->field_style.landing);
    ActionEffectInstance contact;
    if (falling_contact && e->projection_plane == kActionEffectProjectionPlane_Bg1 &&
        e->field_style.placement == 2 && projection &&
        (projection->diorama_projection ? projection->diorama_projection->voxel_scenery :
                                          projection->staged_voxel_scenery)) {
      /* Foreground impacts meet the walking depth. Flight and impact share
       * this projection so a grain cannot jump in depth as it lands. */
      contact = *e;
      contact.projection_plane = kActionEffectProjectionPlane_Obj;
      contact.obj_priority = 2;
      e = &contact;
    }
    const bool ground_cover=e->kind==kActionEffect_AuthoredCloud&&
        e->render_layer==kActionEffectRenderLayer_WorldDust&&
        e->field_style.ground_depth>0&&e->field_style.ground_width>0;
    writer.voxel_ground_cover_owned=false;
    _Static_assert(kActionAuthoredMaxInstances<=128,"ground-cover claim capacity");
    if(ground_cover&&projection) {
      const uint64_t *claims=projection->diorama_projection
          ?projection->diorama_projection->voxel_ground_cover_claims
          :projection->staged_ground_cover_claims;
      writer.voxel_ground_cover_owned=(claims[i/64] & (UINT64_C(1)<<(i%64)))!=0;
    }
    ActionEffectInstance ground_top;
    if(render_layer==kActionEffectRenderLayer_Bg1Mist&&ground_cover) {
      /* Native scenery gets a broad top separately from its front lip and
       * powder. Voxel receivers own both dense faces at their actual depth;
       * loose grains still follow the unchanged WorldDust route. */
      if(writer.voxel_ground_cover_owned)continue;
      ground_top = *e;
      ground_top.render_layer = render_layer;
      e = &ground_top;
    }
    writer.atmosphere_unlit=projection&&projection->atmosphere_unlit;
    writer.light_receiver = frame->light_receiver                      ? frame->light_receiver
                            : projection && projection->light_receiver ? projection->light_receiver
                            : (projection && projection->scenery_lighting_only) ||
                                    project_point == ActionEffectReceivers_ProjectPoint ||
                                    !HasLightVolume(e)
                                ? kActionReceiver_Scenery
                                : 0;
    const bool light = lighting_enabled && IncludeSurfaceLighting(e, render_layer, project_point,
                                                                  project_userdata, frame);
    const bool particles=particles_enabled&&e->render_layer==render_layer;
    if(!(e->flags&kActionEffectFlag_Visible)||(!light&&!particles))continue;
    const int first_vertex=writer.vertex_count;
    if (!writer.source &&
        (e->kind == kActionEffect_AuthoredFan || e->kind == kActionEffect_AuthoredTorch) &&
        e->field_style.shadows && light && !shadow_prepared) {
      if (!ActionSceneryShadow_Prepare(&shadow, &batch->shadow, &frame->scenery,
                                       project_point, clip_bounds, project_userdata))
        return false;
      writer.shadow = &shadow;
      shadow_prepared = true;
    }
    bool ok;
    if(e->kind==kActionEffect_AuthoredExposure) {
      const ActionEffectProjectionContext *projection=writer.source?&writer.source->context:
          project_point==ActionEffectProjection_ProjectPoint?project_userdata:NULL;
      if(projection&&projection->scenery_exposure_in_mesh)continue;
      if(!(e->tuning.dim_receivers&kActionReceiver_Scenery))continue;
      bool previous=false;
      for (unsigned j = 0; j < i; ++j)
        if (ActionExposure_Matches(e, &frame->authored[j], kActionReceiver_Scenery))
          previous = true;
      if(previous)continue;
      const ActionEffectInstance *boxes[kActionAuthoredMaxInstances];
      unsigned count = 0;
      for (unsigned j = i; j < frame->authored_count; ++j)
        if (ActionExposure_Matches(e, &frame->authored[j], kActionReceiver_Scenery))
          boxes[count++] = &frame->authored[j];
      ok=AppendExposureGroup(&writer,boxes,count,project_point,clip_bounds,project_userdata);
    }else if(e->kind==kActionEffect_AuthoredTorch) {
      const ActionGlowField *field =
          frame->glow_field_valid ? &frame->glow_field : ActionGlowField_Bundled(2, 3);
      ActionEffectInstance torch = *e;
      torch.kind = kActionEffect_WallTorch;
      torch.phase = kActionEffectPhase_WallTorch;
      torch.geometry.data.rect = (ActionEffectLocalRect){field->Geometry[0], field->Geometry[1],
                                                         field->Geometry[2], field->Geometry[3]};
      const int begin=writer.vertex_count;
      ok = (!light ||
            AppendWallTorchLighting(&writer, &torch, field, project_point, project_userdata)) &&
           (!particles ||
            AppendWallTorchParticles(&writer, &torch, field, project_point, project_userdata));
      const ActionNativeMember tint = {.color=e->tuning.color,.intensity=e->tuning.intensity};
      TintEffectMember(&writer,&tint,begin,writer.vertex_count,false);
      if(ok&&particles&&e->particle_count) {
        ActionEffectInstance motes=*e;
        const float rx=fminf(256,field->spill.radius_x*e->tuning.reach);
        const float ry=fminf(256,field->spill.radius_y*e->tuning.reach);
        if(rx>=2&&ry>=2) {
          motes.geometry.data.rect=(ActionEffectLocalRect){-rx,-ry,rx,ry};
          ok = AppendAuthoredEnvironment(&writer, &motes, NULL, false, true, project_point,
                                         clip_bounds, project_userdata);
        }
      }
    } else
      ok = AppendAuthoredEnvironment(&writer, e, &frame->authored_floor[i], light, particles,
                                     project_point, clip_bounds, project_userdata);
    if (ok && light && !particles)
      ok=ApplyIllumination(&writer,e,first_vertex,project_point,project_userdata);
    if (!ok || (!writer.source &&
        (writer.vertex_count-base_vertices>kActionAuthoredMaxVertices ||
         writer.index_count-base_indices>kActionAuthoredMaxIndices))) {
      batch->vertex_count = batch->index_count = 0;
      return false;
    }
  }
  batch->vertex_count = writer.vertex_count;
  batch->index_count = writer.index_count;
  return true;
}
