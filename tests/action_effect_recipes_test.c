#include "render/cloud_motion.h"
#include "action/action_effect_recipes.h"
#include "action/action_floor_support.h"
#include "action/action_light_kinds.h"
#include "action/action_storm.h"
#include "action/action_starfield_capture.h"
#include <math.h>
#include "support/test_assert.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static ActionEffectRecipes table, before;
static bool Parse(const char *text) {
  unsigned line;
  return ActionEffectRecipes_Parse(&table, text, strlen(text), &line);
}
static void TestVoxelCloudBounds(void) {
  const char *base = "[effects]\nversion=1\n[emitter:04:01:0:cloud-bank:1]\n"
      "x=1024\ny=186\nanchor=bg2-point\nplacement=background\ntextured=1\nrolling=.8\n";
  char text[512];
  snprintf(text, sizeof(text), "%svoxel-bg1-bounds=0,910,4096,1038\n", base);
  assert(Parse(text));

  ActionEnvironmentScene scene = {0};
  ActionSceneEffectFrame frame = {0};
  ActionEffectRecipes_Apply(&table, 4, 1, 0, 37, &scene, &frame);
  assert(frame.authored_count == 1);
  const ActionEffectInstance *effect = &frame.authored[0];
  assert(effect->world_x == 1024 && effect->world_y == 186);
  assert(effect->projection_plane == kActionEffectProjectionPlane_Bg2);
  assert(effect->render_layer == kActionEffectRenderLayer_Bg2Alpha);
  assert(effect->flags & kActionEffectFlag_StaticAnchor);

  scene.voxel = true;
  ActionEffectRecipes_Apply(&table, 4, 1, 0, 37, &scene, &frame);
  assert(frame.authored_count == 1);
  assert(effect->world_x == 2048 && effect->world_y == 974);
  assert(effect->projection_plane == kActionEffectProjectionPlane_Bg1High);
  assert(effect->render_layer == kActionEffectRenderLayer_Bg1RearMist);
  assert(!(effect->flags & kActionEffectFlag_StaticAnchor));
  assert(effect->geometry.data.rect.x1 == 2048 && effect->geometry.data.rect.y0 == -64);

  before = table;
  snprintf(text, sizeof(text), "%svoxel-bg1-bounds=0,910,4096,910\n", base);
  assert(!Parse(text) && !memcmp(&table, &before, sizeof(table)));
}
static void TestVoxelCloudDepthBudget(void) {
  char text[2048]="[effects]\nversion=1\n";
  for(unsigned i=1;i<=3;++i) {
    const size_t used=strlen(text);
    snprintf(text+used,sizeof(text)-used,
        "[emitter:04:01:0:cloud-bank:%u]\nanchor=bg2-point\nplacement=background\n"
        "textured=1\nrolling=.8\nvolume=1\nstrands=24\nvoxel-bg1-bounds=0,910,4096,1038\n",i);
    if(i<3)assert(Parse(text));
    else {
      before=table;
      assert(!Parse(text)&&!memcmp(&table,&before,sizeof(table)));
    }
  }
}
static void TestVoxelCloudGaps(void) {
  const char *base="[effects]\nversion=1\n[emitter:04:01:0:cloud-bank:1]\n"
      "anchor=bg2-point\nplacement=background\ntextured=1\nrolling=.8\nvolume=1\nstrands=24\n"
      "voxel-bg1-bounds=0,910,4096,1038\n";
  char text[2048];
  snprintf(text,sizeof(text),"%svoxel-bg1-gaps=1648,1712 1888,1952 2144,2208 3616,3744\n",base);
  assert(Parse(text));
  ActionEnvironmentScene scene={.voxel=true};ActionSceneEffectFrame frame={0};
  ActionEffectRecipes_Apply(&table,4,1,0,320,&scene,&frame);
  assert(frame.authored_count==1&&frame.authored[0].field_style.voxel_cloud_gap_count==4);
  assert(frame.authored[0].field_style.voxel_cloud_gaps[0].x0==1648);
  assert(frame.authored[0].field_style.voxel_cloud_gaps[3].x1==3744);
  before=table;
  const char *invalid[]={"", "nan,1712", "1712,1648", "1648.5,1712", "1648,1712x",
      "1648,1712 1700,1744", "1888,1952 1648,1712", "-16,16", "4000,4200",
      "0,4 8,12 16,20 24,28 32,36 40,44 48,52 56,60 64,68"};
  for(unsigned i=0;i<sizeof(invalid)/sizeof(*invalid);++i) {
    snprintf(text,sizeof(text),"%svoxel-bg1-gaps=%s\n",base,invalid[i]);
    assert(!Parse(text)&&!memcmp(&table,&before,sizeof(table)));
  }
  snprintf(text,sizeof(text),"%svoxel-bg1-gaps=1648,1712\nvoxel-bg1-gaps=1888,1952\n",base);
  assert(!Parse(text)&&!memcmp(&table,&before,sizeof(table)));
  assert(!Parse("[effects]\nversion=1\n[emitter:04:01:0:cloud-bank:1]\n"
      "textured=1\nrolling=.8\nvoxel-bg1-gaps=1648,1712\n"));
  assert(!memcmp(&table,&before,sizeof(table)));
  /* Two uncut volume banks fit. Splitting both at the four openings must
   * reserve their extra geometry even when the camera sees only one pit. */
  strcpy(text,"[effects]\nversion=1\n");
  for(unsigned i=1;i<=2;++i) {
    const size_t used=strlen(text);
    snprintf(text+used,sizeof(text)-used,
        "[emitter:04:01:0:cloud-bank:%u]\nanchor=bg2-point\nplacement=background\n"
        "textured=1\nrolling=.8\nvolume=1\nstrands=24\ndrift=-128\n"
        "voxel-bg1-bounds=0,910,4096,1038\n"
        "voxel-bg1-gaps=1632,1728 1872,1968 2128,2224 3600,3760\n",i);
    if(i==1)assert(Parse(text));
    else {before=table;assert(!Parse(text)&&!memcmp(&table,&before,sizeof(table)));}
  }
}
static void TestBackgroundTorchRouting(void) {
  const char *header="[effects]\nversion=1\n[emitter:04:07:0:torch:1]\n"
      "x=168\ny=54\nlight-scenery=1\n";
  const char *placements[]={"background","playfield","foreground"};
  const unsigned layers[]={kActionEffectRenderLayer_Bg2SourceAlpha,
      kActionEffectRenderLayer_Bg1Plane,kActionEffectRenderLayer_WorldOverlay};
  for (unsigned i=0;i<3;++i) {
    char text[512];
    snprintf(text,sizeof(text),"%sanchor=bg2-point\nplacement=%s\n",header,placements[i]);
    assert(Parse(text));
    ActionSceneEffectFrame frame={0};
    ActionEffectRecipes_Apply(&table,4,7,0,37,NULL,&frame);
    assert(frame.authored_count==1 && frame.authored[0].render_layer==layers[i]);
    assert(ActionBackground_HasSourceEffects(&frame,true,true)==(i==0));
    assert(ActionBackground_HasSourceEffects(&frame,false,true)==(i==0));
    assert(!ActionBackground_HasSourceEffects(&frame,true,false));
    frame.authored[0].flags&=~kActionEffectFlag_Visible;
    assert(!ActionBackground_HasSourceEffects(&frame,true,true));
  }
}
static void TestCaveLifeParameters(void) {
  const char *head="[effects]\nversion=1\n[emitter:04:04:0:cloud-bank:1]\n";
  char text[1024];
  snprintf(
      text, sizeof(text),
      "%stextured=1\nplume=1\nactivity=.58\nstrands=3\nanchor=bg2-point\nplacement=background\n",
      head);
  assert(Parse(text));
  ActionSceneEffectFrame frame={0};ActionEffectRecipes_Apply(&table,4,4,0,180,NULL,&frame);
  assert(frame.authored_count==1&&frame.authored[0].field_style.plume==1);
  assert(frame.authored[0].render_layer==kActionEffectRenderLayer_Bg2SourceAlpha);
  assert(ActionBackground_HasSourceEffects(&frame,false,true));
  assert(!ActionBackground_HasSourceEffects(&frame,true,false));
  before=table;
  const char *bad[]={"plume=1\n","textured=1\nplume=2\n","textured=1\nplume=1\nrolling=.2\n",
    "textured=1\nplume=1\nwake=.2\n","textured=1\nplume=1\nactivity=0\n",
    "textured=1\nplume=1\nplume=0\n","textured=1\nplume=1\nparticles=2\n"};
  for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);++i) {
    snprintf(text, sizeof(text), "%s%s", head, bad[i]);
    assert(!Parse(text) && !memcmp(&table, &before, sizeof(table)));
  }
  head="[effects]\nversion=1\n[emitter:04:04:0:drips:1]\n";
  for(unsigned landing=0;landing<3;++landing) {
    snprintf(text,sizeof(text),"%sdebris=1\nlanding=%u\nactivity=.13\nparticles=3\n",head,landing);
    assert(Parse(text));
    frame = (ActionSceneEffectFrame){0};
    ActionEffectRecipes_Apply(&table, 4, 4, 0, 180, NULL, &frame);
    assert(frame.authored[0].field_style.debris&&frame.authored[0].field_style.landing==landing);
    assert(frame.authored[0].render_layer==kActionEffectRenderLayer_WorldDust);
  }
  before=table;
  const char *bad_grit[]={"landing=1\n","debris=2\n","debris=1\nlanding=3\n",
      "debris=1\nripple=1\n","debris=1\nlanding=1.5\n","debris=1\nlanding=nan\n"};
  for(unsigned i=0;i<sizeof(bad_grit)/sizeof(*bad_grit);++i) {
    snprintf(text, sizeof(text), "%s%s", head, bad_grit[i]);
    assert(!Parse(text) && !memcmp(&table, &before, sizeof(table)));
  }
}
static void TestDocumentCapacity(void) {
  static char text[kActionEffectRecipeMaxBytes + 1];
  size_t size = (size_t)snprintf(text, sizeof(text), "[effects]\nversion=1\n");
  for (unsigned i = 0; i < kActionEffectRecipeMax; ++i)
    size += (size_t)snprintf(text + size, sizeof(text) - size,
        "[source:01:02:0:cave-light:%08x]\nintensity=.75\n", i + 1);
  assert(Parse(text) && table.count == kActionEffectRecipeMax);
  before = table;
  strcat(text, "[source:01:02:0:cave-light:ffffffff]\n");
  ActionEffectRecipeError error;
  assert(!ActionEffectRecipes_ParseWithError(&table, text, strlen(text), &error));
  char limit[64];
  snprintf(limit, sizeof(limit), "%u-record limit", kActionEffectRecipeMax);
  assert(error.line == 3 + 2 * kActionEffectRecipeMax && strstr(error.message, limit));
  assert(!memcmp(&table, &before, sizeof(table)));
  const char header[] = "[effects]\nversion=1\n";
  memcpy(text, header, sizeof(header) - 1);
  memset(text + sizeof(header) - 1, '\n', sizeof(text) - sizeof(header) + 1);
  unsigned line;
  assert(ActionEffectRecipes_Parse(&table, text, kActionEffectRecipeMaxBytes, &line));
  before = table;
  assert(!ActionEffectRecipes_Parse(&table, text, sizeof(text), &line));
  assert(!memcmp(&table, &before, sizeof(table)));
}
/* Check the moving, feathered bank as well as its authoring rectangle: a
 * wide rectangle alone can still leave either end or gaps between curls bare. */
static void TempleSpikeMistCoverage(const ActionEffectInstance *e) {
  const ActionEffectLocalRect *r=&e->geometry.data.rect;
  const ActionEffectFieldStyle *s=&e->field_style;
  CloudBankMotion motion={.x=e->world_x+r->x0,.y=e->world_y+r->y0,
    .width=r->x1-r->x0,.height=r->y1-r->y0,.drift=s->drift,.amplitude=s->amplitude,
    .rolling=s->rolling,.intensity=e->tuning.intensity,.strands=s->strands};
  for(unsigned tick=0;tick<e->particle_lifetime;++tick) {
    motion.phase=tick*6.2831853f/e->particle_lifetime;
    motion.wind_phase=sinf(motion.phase);
    CloudBankPatch patches[24][2];
    assert(s->strands <= 24);
    for(unsigned i=0;i<s->strands;++i)
      CloudMotion_Bank(&motion,i,e->particle_style.seed^(i+1)*0x9e3779b9u,patches[i]);
    for(int x=448;x<=656;x+=8) {
      bool covered=false;
      for(unsigned i=0;i<s->strands;++i)
        if(fabsf(x-patches[i][0].x)<=patches[i][0].rx*.75f)covered=true;
      assert(covered); /* Ignore the outer quarter where each mask fades away. */
    }
  }
}
static void TestBundledDocument(const char *path) {
  FILE *file = fopen(path, "rb");
  assert(file);
  char *text = malloc(kActionEffectRecipeMaxBytes + 1);
  assert(text);
  const size_t size = fread(text, 1, kActionEffectRecipeMaxBytes + 1, file);
  assert(!ferror(file) && !fclose(file));
  ActionEffectRecipeError error;
  const bool ok = ActionEffectRecipes_ParseWithError(&table, text, size, &error);
  if (!ok) fprintf(stderr, "%s:%u: %s\n", path, error.line, error.message);
  assert(ok);
  printf("Bundled effects: %u records, %zu bytes, all room budgets valid.\n", table.count, size);
  /* Full shipped temple floor-mist catalog: all rooms and regional profiles
   * must keep their banks behind native foreground pillars. */
  unsigned temple_banks=0;
  const unsigned expected[]={2,2,7,7,1};
  for(unsigned room=4;room<=8;++room)for(unsigned region=0;region<3;++region) {
    static ActionSceneEffectFrame frame;
    ActionEffectRecipes_Apply(&table,5,room,region,320,NULL,&frame);
    unsigned banks=0;
    for(unsigned i=0;i<frame.authored_count;++i) {
      const ActionEffectInstance *e=&frame.authored[i];
      if(e->kind!=kActionEffect_AuthoredCloud)continue;
      ++banks;
      assert(e->field_style.placement == 1 && e->field_style.rolling > 0 &&
             !e->field_style.point_count);
      assert(e->projection_plane==kActionEffectProjectionPlane_Bg1);
      assert(e->render_layer==kActionEffectRenderLayer_Bg1Mist);
      if(room==5 && e->world_x>448) {
        /* The lower hall's native spike run spans x448..656. Keep the
         * feathered ends beyond both banks and retain overlapping curls. */
        const ActionEffectLocalRect *r=&e->geometry.data.rect;
        assert(e->world_x+r->x0<448 && e->world_x+r->x1>656);
        TempleSpikeMistCoverage(e);
        assert(e->field_style.voxel_depth==1);
        /* Rest the feathered base on the y432 floor, leaving the y400
         * spike tips above the bank. */
        assert(fabsf(e->world_y+r->y1-432)<=2);
        assert(e->world_y+r->y0>=404);
        assert((r->x1-r->x0)/e->field_style.strands<=64);
      }
    }
    assert(banks == expected[room - 4]);
    temple_banks += banks;
  }
  assert(temple_banks==57);
  free(text);
}
static void TestMoteParameters(void) {
  const char *header="[effects]\nversion=1\n[emitter:01:02:0:motes:123]\n";
  char text[512];
  snprintf(text,sizeof(text),"%sheight=120\ncolor=abc123\n",header);
  assert(Parse(text));
  ActionSceneEffectFrame frame={0};
  ActionEffectRecipes_Apply(&table,1,2,0,37,NULL,&frame);
  const ActionEffectParticleStyle *style=&frame.authored[0].particle_style;
  assert(style->active && style->size_min==.35f && style->size_max==.75f);
  assert(style->travel_y==-120 && style->travel_x==0 && style->spread==1 && style->wander==2);
  assert(style->seed==0x123 && style->color_end==0xabc123);
  snprintf(text,sizeof(text),"%ssize-min=1.25\nsize-max=3.5\ntravel-x=-512\ntravel-y=0\n"
      "wander=32\nspread=.25\nseed=4294967295\ncolor-end=00ABfF\n",header);
  assert(Parse(text));
  ActionEffectRecipes_Apply(&table,1,2,0,37,NULL,&frame);
  style=&frame.authored[0].particle_style;
  assert(style->size_min == 1.25f && style->size_max == 3.5f && style->travel_x == -512 &&
         style->travel_y == 0);
  assert(style->wander == 32 && style->spread == .25f && style->seed == UINT32_MAX &&
         style->color_end == 0xabff);
  assert(frame.authored[0].generation==0x123); /* Pattern seed is not source identity. */
  before=table;
  const char *invalid[]={"size-min=2\nsize-max=1\n","size-min=.09\n","size-max=4.1\n",
      "travel-x=nan\n","travel-y=513\n","wander=-1\n","spread=1.01\n",
      "seed=4294967296\n","seed=-1\n","seed=1.5\n","seed=\n",
      "seed=0\nseed=0\n","color-end=abcdef0\n","color-end=xyzxyz\n"};
  for(unsigned i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i) {
    snprintf(text,sizeof(text),"%s%s",header,invalid[i]);
    assert(!Parse(text));
    assert(!memcmp(&table, &before, sizeof(table)));
  }
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:free-mist:1]\nspread=1\n"));
  assert(!Parse("[effects]\nversion=1\n[source:01:02:0:temple-dust:1]\nseed=1\n"));
  snprintf(text,sizeof(text),"%ssize-min=.1\nsize-max=4\ntravel-x=512\ntravel-y=-512\n"
      "wander=0\nspread=0\nseed=0\ncolor-end=000000\n",header);
  assert(Parse(text));
}
static void TestSwampLifeParameters(void) {
  const char *head="[effects]\nversion=1\n[emitter:05:01:0:fireflies:1]\n";
  char text[2048];
  snprintf(text,sizeof(text),"%sglow-style=wisps\ntrail=.8\nchorus=.6\n",head);
  assert(Parse(text));
  assert(table.records[0].field_style.glow_style == kActionGlow_Wisps);
  assert(table.records[0].field_style.trail==.8f&&table.records[0].field_style.chorus==.6f);
  before=table;
  const char *bad[] = {"glow-style=clouds\n", "glow-style=moss\nglow-style=insects\n",
                       "chorus=1.01\n", "trail=nan\n", "ripple=1\n"};
  for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);++i) {
    snprintf(text, sizeof(text), "%s%s", head, bad[i]);
    assert(!Parse(text));
    assert(!memcmp(&table, &before, sizeof(table)));
  }
  assert(Parse("[effects]\nversion=1\n[emitter:05:01:0:drips:1]\nactivity=.2\nripple=1\ncanopy-"
               "response=.4\n"));
  assert(table.records[0].field_style.ripple&&table.records[0].field_style.activity==.2f);
  assert(!Parse("[effects]\nversion=1\n[emitter:05:01:0:drips:1]\nripple=2\n"));
  assert(!Parse("[effects]\nversion=1\n[emitter:05:01:0:drips:1]\nactivity=0\n"));
  assert(!Parse(
      "[effects]\nversion=1\n[emitter:05:01:0:drips:1]\nanchor=bg2-point\ncanopy-response=1\n"));
  strcpy(text,"[effects]\nversion=1\n");
  for(unsigned i=0;i<4;++i) {
    char line[256];
    snprintf(line, sizeof(line),
             "[emitter:05:01:0:fireflies:%u]\nparticles=32\nglow-style=wisps\ntrail=1\n", i);
    strcat(text,line);
  }
  assert(!Parse(text)); /* Three trail quads count against the bounded room budget. */
}
static void TestCloudLightParameters(void) {
  const char *header="[effects]\nversion=1\n[emitter:04:01:0:cloud-light:1]\n";
  char text[2048];
  assert(Parse(header));
  assert(table.records[0].anchor==kActionEffectAnchor_Bg2Point);
  assert(table.records[0].field_style.cloud.edge==9);
  assert(table.records[0].field_style.cloud.background_brightness==1);
  assert(table.records[0].particle_style.color_end==0xed8a3d);
  snprintf(text,sizeof(text),"%sbackground-brightness=0.72\n",header);
  assert(Parse(text)&&fabsf(table.records[0].field_style.cloud.background_brightness-.72f)<.0001f);
  before=table;
  const char *bad[]={"falloff=0\n","falloff=nan\n","edge-strength=17\n",
      "cloud-cover=1.1\n","edge-strength=1\nedge-strength=2\n",
      "background-brightness=nan\n","background-brightness=-0.1\n","background-brightness=1.1\n",
      "background-brightness=0.5\nbackground-brightness=0.8\n",
      "strands=6\n","anchor=bg1\n","anchor=bg2-raster\n","placement=foreground\n"};
  for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);++i) {
    snprintf(text,sizeof(text),"%s%s",header,bad[i]);
    assert(!Parse(text)&&!memcmp(&table,&before,sizeof(table)));
  }
  strcpy(text,header);
  for(unsigned i=2;i<=5;++i) {
    char record[100];
    snprintf(record, sizeof(record), "[emitter:04:01:0:cloud-light:%x]\n", i);
    strcat(text, record);
    assert(Parse(text)==(i<=4));
  }
}
static void TestAuroraParameters(void) {
  const char *header="[effects]\nversion=1\n[emitter:06:01:0:aurora:1]\n";
  char text[1024];
  assert(Parse(header));
  const ActionEffectRecipe *r=&table.records[0];
  assert(r->kind==kActionEffect_AuthoredAurora && r->anchor==kActionEffectAnchor_Bg2Point);
  assert(r->lifetime==1800 && r->particles==0 && r->field_style.strands==2);
  assert(r->field_style.gust==.65f);
  assert(r->particle_style.seed==61202);
  assert(r->field_style.placement==0 && r->particle_style.color_end==0x588eb1);
  before=table;
  const char *bad[]={"anchor=bg1\n","anchor=bg2-raster\n","placement=playfield\n",
      "strands=0\n","strands=4\n","angle=71\n","softness=1.1\n","amplitude=33\n",
      "drift=129\n","gust=1.1\n","twinkle=1.1\n","lifetime=0\n","seed=1\nseed=2\n",
      "color-end=notacolor\n","actor-target=player\n","particles=1\n"};
  for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);++i) {
    snprintf(text,sizeof(text),"%s%s",header,bad[i]);
    assert(!Parse(text)&&!memcmp(&table,&before,sizeof(table)));
  }
  snprintf(text,sizeof(text),"%sstrands=3\nangle=-70\nsoftness=1\namplitude=32\n"
      "drift=-128\ntwinkle=1\nlifetime=4096\nseed=4294967295\ncolor-end=ff8899\n",header);
  assert(Parse(text)); /* Maximum clipped curtain budget fits one sky pass. */
  before=table;
  strcat(text,"[emitter:06:01:0:aurora:2]\nstrands=1\n");
  assert(!Parse(text)&&!memcmp(&table,&before,sizeof(table)));
  assert(Parse(
      "[effects]\nversion=1\n[emitter:06:01:0:light-gradient:1]\ntwinkle=.35\nlifetime=3600\n"));
  assert(table.records[0].field_style.twinkle==.35f && table.records[0].lifetime==3600);
}
static void TestStarfield(void) {
  const char *header="[effects]\nversion=1\n[emitter:06:01:0:starfield:1]\n";
  char text[1024];
  assert(Parse(header));
  assert(table.records[0].anchor==kActionEffectAnchor_Bg2Point&&table.records[0].particles==40);
  assert(table.records[0].particle_style.travel_y == 0 &&
         table.records[0].particle_style.color_end == 0x8479bc);
  assert(table.records[0].particle_style.seed==61437);
  before=table;
  const char *bad[]={"particles=65\n","particles=0\n","sky-palettes=8\n","sky-palettes=1,1\n",
      "sky-colors=0\n","sky-colors=16\n","sky-colors=7\nsky-colors=8\n",
      "anchor=bg1\n","placement=foreground\n","actor-target=player\n","travel-y=1\n",
      "scatter=1.1\n","angle=71\n","size-min=2\nsize-max=1\n"};
  for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);++i) {
    snprintf(text,sizeof(text),"%s%s",header,bad[i]);
    assert(!Parse(text)&&!memcmp(&table,&before,sizeof(table)));
  }
  snprintf(text,sizeof(text),"%sparticles=64\nsky-palettes=0,1,2\nsky-colors=7,8,9\n"
      "[emitter:06:01:0:aurora:2]\nstrands=2\n",header);
  assert(Parse(text)); /* Maximum starfield + two curtains fit one sky pass. */
  ActionSceneEffectFrame captured={0};
  ActionEffectRecipes_Apply(&table,6,1,0,360,NULL,&captured);
  assert(captured.authored_count==2&&!captured.authored[0].sky_visibility.valid);
  assert(ActionStarfield_Visibility(&captured.authored[0],0)==0);
  /* A uniform clear sky, an opaque cloud and a scrolling cloud boundary. */
  uint8_t map[256]={0},metatiles[2048]={0};static uint16_t vram[32768];
  for(unsigned q=0;q<4;++q)metatiles[q*2+1]=4; /* palette 1, character 0 */
  for(unsigned y=0;y<8;++y){vram[y]=0xffff;vram[y+8]=0x00ff;} /* index 7 */
  ActionRoomSceneFrameState sky={0};
  ActionEnvironmentScene scene = {.vram = vram,
                                  .metatiles = {NULL, metatiles},
                                  .word_mask = {0xffff, 0xffff},
                                  .maps = {{0},
                                           {.map = map,
                                            .map_size = sizeof(map),
                                            .pages_wide = 1,
                                            .world_width = 256,
                                            .world_height = 256}}};
  ActionEffectInstance *e=&captured.authored[0];
  assert(ActionStarfield_Coverage(&scene,&sky,e,(ArRenderPointF){16,16})==255);
  for(unsigned y=0;y<8;++y){vram[y]=0x00ff;vram[y+8]=0;} /* index 1 cloud */
  assert(ActionStarfield_Coverage(&scene,&sky,e,(ArRenderPointF){16,16})==0);
  for(unsigned y=0;y<8;++y){vram[y]=0xffff;vram[y+8]=0xf0;} /* 7 then 3 across tile */
  const unsigned edge=ActionStarfield_Coverage(&scene,&sky,e,(ArRenderPointF){3,16});
  assert(edge>0&&edge<255);
  for(unsigned y=0;y<224;++y)sky.bg_hscroll[1][y]=4;
  assert(ActionStarfield_Coverage(&scene,&sky,e,(ArRenderPointF){0,16})<
      ActionStarfield_Coverage(&scene,&(ActionRoomSceneFrameState){0},e,(ArRenderPointF){0,16}));
}
static void TestStormParameters(void) {
  const char *header="[effects]\nversion=1\n[emitter:04:01:0:storm-lightning:1]\n";
  char text[512];
  assert(Parse(header));
  const ActionEffectRecipe *r=&table.records[0];
  assert(r->lifetime==720&&r->field_style.strands==3&&r->field_style.placement==0);
  assert(r->width==192&&r->height==112&&r->field_style.activity==.05f);
  before=table;
  const char *bad[]={"lifetime=119\n","lifetime=4097\n","strands=0\n","strands=5\n",
      "strands=2.5\n","activity=0\n","activity=.201\n","activity=nan\n",
      "amplitude=33\n","seed=-1\n","seed=4294967296\n",
      "anchor=bg2-point\nparallax-x=1.1\n","anchor=bg2-point\nparallax-x=nan\n",
      "anchor=bg2-point\nparallax-x=.25\nparallax-x=.5\n",
      "anchor=bg2-point\nground-palette=8\n","anchor=bg2-point\nground-palette=1.5\n",
      "anchor=bg2-point\nground-colors=0\n","anchor=bg2-point\nground-colors=16\n",
      "anchor=bg2-point\nground-colors=1,1\n","anchor=bg2-point\nground-colors=1,\n",
      "anchor=bg1\nground-colors=1\n","anchor=bg2-raster\nparallax-x=.25\n"};
  for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);++i) {
    snprintf(text,sizeof(text),"%s%s",header,bad[i]);
    assert(!Parse(text)&&!memcmp(&table,&before,sizeof(table)));
  }
  snprintf(text, sizeof(text),
           "%slifetime=120\nstrands=4\nactivity=.2\namplitude=32\nseed=4294967295\n", header);
  assert(Parse(text));
  snprintf(text, sizeof(text), "%slifetime=4096\nstrands=1\nactivity=.01\namplitude=0\nseed=0\n",
           header);
  assert(Parse(text));
  snprintf(text, sizeof(text),
           "%sanchor=bg2-point\nparallax-x=.25\nground-palette=1\nground-colors=1,2,9,10\n",
           header);
  assert(Parse(text));
  assert(table.records[0].field_style.storm.parallax_set &&
      table.records[0].field_style.storm.parallax_x==.25f &&
      table.records[0].field_style.storm.ground_palette==1 &&
      table.records[0].field_style.storm.ground_colors==0x606);
}
static void TestSkyWeatherBudgets(void) {
  /* Both background passes fit individually. With no receiving surfaces,
   * their combined geometry must not reserve an unused foreground pass. */
  char text[8192];
  for(unsigned receivers=0;receivers<2;++receivers) {
    strcpy(text,"[effects]\nversion=1\n");
    for(unsigned i=0;i<12;++i) {
      char line[512];
      snprintf(line,sizeof(line),"[emitter:04:01:0:%s:%x]\nstrands=%u\nanchor=bg2-point\n"
          "placement=background\nlight-scenery=%u\nlight-player=0\nlight-enemies=0\n%s",
          i<8?"storm-lightning":"light-fan",i,i<8?1:5,receivers,i<8?"":"twinkle=.6\nshadows=0\n");
      strcat(text,line);
    }
    assert(Parse(text)==!receivers);
  }
  assert(!Parse("[effects]\nversion=1\n[emitter:04:01:0:light-fan:1]\ntwinkle=1.01\n"));
  assert(Parse("[effects]\nversion=1\n[emitter:04:01:0:light-fan:1]\nfade-in=.25\n"));
  assert(!Parse("[effects]\nversion=1\n[emitter:04:01:0:light-fan:1]\nfade-in=.51\n"));
  assert(!Parse("[effects]\nversion=1\n[emitter:04:01:0:light-fan:1]\nfade-in=nan\n"));
}
static void TestFloorSupport(void) {
  uint8_t map[3*256]={0};
  ActionEnvironmentScene scene={.group=1,.room=2,
      .maps={{map,sizeof(map),768,256,3}},.collision={[1]=15,[2]=0,[0x54]=3,[4]=5}};
  /* Independent page-major fixtures: transparent spikes/details above a
   * stepped floor, a one-way temple capital, and an unsupported partial tile. */
  map[8 * 16] = 1;
  map[9 * 16 + 1] = 1;
  map[7 * 16 + 1] = 2;
  map[8 * 16 + 2] = 0x54;
  map[8 * 16 + 3] = 4;
  assert(ActionFloorSupport_Cell(&scene,0,128)==31);
  assert(ActionFloorSupport_Cell(&scene,16,112)==0);
  assert(ActionFloorSupport_Cell(&scene,32,128)==19);
  assert(ActionFloorSupport_Cell(&scene,48,128)==5);
  assert(ActionFloorSupport_Cell(&scene,-1,128)==0);
  ActionEffectFloorField field;
  const ActionEffectLocalRect area={0,64,80,160};
  ActionFloorSupport_Resolve(&scene,&area,26,&field);
  assert(field.count==3);
  assert(field.spans[0].y==128 && field.spans[1].y==144 && field.spans[2].y==128);
  assert(field.spans[1].x0==16 && field.spans[1].x1==32);
  scene.group=2;
  ActionFloorSupport_Resolve(&scene, &area, 26, &field);
  assert(field.count == 2);
  scene.group=1;
  map[6*16]=1; /* Exposed floor at 96 is excluded by the painted area's top. */
  const ActionEffectLocalRect low={0,100,16,160};
  ActionFloorSupport_Resolve(&scene,&low,64,&field);
  assert(field.count==1 && field.spans[0].y==128 && field.spans[0].height==16);
  ActionFloorSupport_Resolve(&scene, &low, NAN, &field);
  assert(!field.count);
  /* Maximum unaligned area, every column at a different height. */
  memset(map,0,sizeof(map));
  for(unsigned x=0;x<33;++x)map[(x/16)*256+(8+(x&1))*16+x%16]=1;
  const ActionEffectLocalRect wide={1,64,513,160};
  ActionFloorSupport_Resolve(&scene,&wide,26,&field);
  assert(field.count==33 && field.spans[0].x0==1 && field.spans[32].x1==513);
  assert(Parse("[effects]\nversion=1\n[emitter:01:02:0:ground-mist:1]\nx=257\ny=112\nwidth="
               "512\nheight=96\nmist-height=26\n"));
  ActionSceneEffectFrame frame={0};
  ActionEffectRecipes_Apply(&table,1,2,0,37,&scene,&frame);
  assert(frame.authored_count==1 && frame.authored_floor[0].count==33);
  assert(frame.authored[0].render_layer==kActionEffectRenderLayer_Bg1Mist);
  memset(map,0,sizeof(map));
  ActionEffectRecipes_Apply(&table,1,2,0,37,&scene,&frame);
  assert(frame.authored_count==1 && !frame.authored_floor[0].count && !frame.authored[0].flags);
  char budget[1024]="[effects]\nversion=1\n";
  for (unsigned i = 0; i < 3; ++i) {
    char line[128];
    snprintf(line, sizeof(line), "[emitter:01:02:0:ground-mist:%x]\nwidth=512\n", i);
    strcat(budget, line);
  }
  before = table;
  assert(!Parse(budget));
  assert(!memcmp(&table, &before, sizeof(table)));
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:ground-mist:1]\nmist-height=65\n"));
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:free-mist:1]\nmist-height=26\n"));
}
static void TestFieldsAndReceivers(void) {
  /* Every catalog light is editable through the same validated INI path.
   * Zero is an explicit override, not an instruction to inherit. */
  unsigned lights_checked=0;
  for(unsigned kind=1;kind<kActionEffect_KindCount;++kind) {
    if(!ActionLightKind_Supported(kind))continue;
    const char *name = ActionEffectRecipes_KindName(kind);
    assert(name);
    char text[256];
    snprintf(text,sizeof(text),"[effects]\nversion=1\n[%s:01:02:0:%s:1]\n",
        ActionEffectRecipes_IsEmitter(kind)?"emitter":"source",name);
    assert(Parse(text));
    assert(!table.records[0].tuning.illumination_set);
    assert(table.records[0].tuning.light_receivers==ActionLightKind_DefaultReceivers(kind));
    if(ActionEffectRecipes_ReachSupported(kind)) {
      assert(table.records[0].tuning.intensity==4 && table.records[0].tuning.reach==2);
      assert(ActionLightKind_Illumination(kind)==1); /* user's 4/2, exactly once */
    }
    strcat(text,"illumination=0\nintensity=1\n");
    assert(Parse(text));
    assert(table.records[0].tuning.illumination_set);
    assert(table.records[0].tuning.illumination==0&&table.records[0].tuning.intensity==1);
    ++lights_checked;
  }
  assert(lights_checked==43);
  assert(Parse("[effects]\nversion=1\n[emitter:06:02:0:soft-light:1]\n"));
  assert(table.records[0].field_style.scatter==0); /* Existing lights keep their look. */
  assert(Parse(
      "[effects]\nversion=1\n[emitter:06:02:0:soft-light:1]\nscatter=.65\nplacement=playfield\n"));
  assert(table.records[0].field_style.scatter == .65f);
  before = table;
  assert(!Parse("[effects]\nversion=1\n[emitter:06:02:0:soft-light:1]\nscatter=1.01\n"));
  assert(!memcmp(&table,&before,sizeof(table)));
  assert(Parse("[effects]\nversion=1\n[emitter:06:02:0:soft-light:1]\n"
      "ripple=1\namplitude=6\ndrift=-27\nlifetime=374\nscatter=0\n"));
  assert(table.records[0].field_style.ripple==1&&table.records[0].field_style.amplitude==6);
  assert(table.records[0].field_style.drift==-27&&table.records[0].lifetime==374);
  const char *lights[] = {"[emitter:01:02:0:soft-light:1]", "[emitter:01:02:0:light-gradient:1]",
                          "[emitter:01:02:0:torch:1]", "[source:01:02:0:wall-torch:0]",
                          "[member:01:01:0:forest-forward:1]"};
  for(unsigned i=0;i<sizeof(lights)/sizeof(lights[0]);++i) {
    char text[256];
    snprintf(text, sizeof(text), "[effects]\nversion=1\n%s\nintensity=16\n", lights[i]);
    assert(Parse(text));
    assert(table.records[0].tuning.intensity == 16);
    before=table;
    snprintf(text,sizeof(text),"[effects]\nversion=1\n%s\nintensity=16.01\n",lights[i]);
    assert(!Parse(text));
    assert(!memcmp(&table, &before, sizeof(table)));
  }
  assert(Parse("[effects]\nversion=1\n[emitter:01:02:0:particle-area:1]\nx=8000\ny=8000\nwidth="
               "16000\nheight=16000\nparticles=8\npattern=snow\n"));
  assert(Parse("[effects]\nversion=1\n[emitter:06:01:0:particle-area:1]\npattern=snow\nwake=."
               "8\ncanopy-response=.7\ntwinkle=.9\n"));
  assert(table.records[0].field_style.wake==.8f);
  assert(Parse("[effects]\nversion=1\n[emitter:06:01:0:cloud-bank:1]\npoints=-32,0 "
               "32,0\nwake=.9\ncanopy-response=.7\ntwinkle=.8\nparticles=24\n"));
  assert(table.records[0].field_style.wake==.9f&&table.records[0].field_style.canopy_response==.7f);
  assert(Parse(
      "[effects]\nversion=1\n[emitter:06:01:0:cloud-bank:1]\npoints=-32,0 32,0\nground-depth=4\n"));
  assert(table.records[0].field_style.ground_depth==4&&table.records[0].field_style.placement==2);
  assert(Parse("[effects]\nversion=1\n[emitter:06:01:0:cloud-bank:1]\npoints=-32,0 "
               "32,0\nground-depth=4\nground-width=8\n"));
  assert(table.records[0].field_style.ground_width==8);
  {
    char cover_budget[4096]="[effects]\nversion=1\n";
    for(unsigned i=0;i<7;++i) {
      char cover[256];
      snprintf(cover, sizeof(cover),
               "[emitter:06:01:0:cloud-bank:%x]\nground-depth=4\npoints=-30,0 -26,0 -22,0 -18,0 "
               "-14,0 -10,0 -6,0 -2,0 2,0 6,0 10,0 14,0 18,0 22,0 26,0 30,0\n",
               i);
      strcat(cover_budget,cover);
      assert(Parse(cover_budget)==(i<6)); /* Contact columns count even with wake=0. */
    }
  }
  {
    char top_budget[4096]="[effects]\nversion=1\n";
    for(unsigned i=0;i<6;++i) {
      char cover[256];
      snprintf(cover, sizeof(cover),
               "[emitter:06:01:0:cloud-bank:%x]\nground-depth=4\nground-width=8\npoints=-30,0 "
               "-26,0 -22,0 -18,0 -14,0 -10,0 -6,0 -2,0 2,0 6,0 10,0 14,0 18,0 22,0 26,0 30,0\n",
               i);
      strcat(top_budget,cover);
    }
    assert(Parse(top_budget));
    for(unsigned i=0;i<3;++i) {
      char particles[256];
      snprintf(particles, sizeof(particles),
               "[emitter:06:01:0:particle-area:%x]\nplacement=playfield\npattern=snow\nparticles="
               "16\nwidth=96\nheight=64\n",
               i);
      strcat(top_budget,particles);
      assert(Parse(top_budget)==(i<2)); /* Independent scenery pass: 4040 fits, 4296 does not. */
    }
  }
  assert(Parse("[effects]\nversion=1\n[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=.8\nwake="
               ".5\ncanopy-response=.8\n"));
  assert(Parse("[effects]\nversion=1\n[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=."
               "8\nvolume=.9\nanchor=bg2-point\n"));
  assert(table.records[0].field_style.volume==.9f);
  assert(Parse("[effects]\nversion=1\n[emitter:05:05:0:cloud-bank:1]\ntextured=1\nrolling=."
               "8\nplacement=playfield\nvoxel-depth=1\n"));
  assert(table.records[0].field_style.voxel_depth==1);
  {
    char budget[2048]="[effects]\nversion=1\n";
    for(unsigned i=0;i<4;++i) {
      char bank[256];
      snprintf(bank, sizeof(bank),
               "[emitter:05:05:0:cloud-bank:%x]\ntextured=1\nrolling=.8\nplacement="
               "playfield\nvoxel-depth=1\nstrands=24\n",
               i);
      strcat(budget, bank);
      assert(Parse(budget) == (i < 3)); /* Reserve all depth slices before culling. */
    }
  }
  assert(Parse("[effects]\nversion=1\n[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=."
               "8\nrainbow=.6\n"));
  assert(table.records[0].field_style.rainbow==.6f);
  assert(table.records[0].field_style.sparkle==0);
  assert(Parse("[effects]\nversion=1\n[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=."
               "8\nsparkle=.75\nanchor=bg2-point\n"));
  assert(table.records[0].field_style.sparkle==.75f);
  assert(Parse("[effects]\nversion=1\n[emitter:01:02:0:particle-area:1]\nanchor=bg2-point\npattern="
               "water-glints\ncanopy-response=1\n"));
  assert(table.records[0].field_style.pattern==kActionParticle_WaterGlints);
  for(unsigned path=0;path<2;++path) {
    char text[512];
    snprintf(text,sizeof(text),"[effects]\nversion=1\n[emitter:06:02:0:%s:1]\n"
        "pattern=ice-crystals\nsoftness=.75\ncanopy-response=.75\nplacement=playfield\n",
        path?"particle-path":"particle-area");
    assert(Parse(text));
    ActionSceneEffectFrame frame={0};ActionEffectRecipes_Apply(&table,6,2,0,180,NULL,&frame);
    assert(frame.authored_count == 1 &&
           frame.authored[0].field_style.pattern == kActionParticle_IceCrystals);
    assert(frame.authored[0].field_style.softness==.75f);
    assert(frame.authored[0].render_layer==kActionEffectRenderLayer_Bg1Mist);
  }
  /* A soft core uses the mask atlas as well as a diamond. Account for both
   * before accepting the recipe, not after overflowing a render batch. */
  assert(Parse("[effects]\nversion=1\n[emitter:06:02:0:particle-area:1]\n"
      "pattern=ice-crystals\nwidth=16000\nheight=16000\nparticles=16\nsoftness=0\n"));
  before=table;
  assert(!Parse("[effects]\nversion=1\n[emitter:06:02:0:particle-area:1]\n"
      "pattern=ice-crystals\nwidth=16000\nheight=16000\nparticles=16\nsoftness=.75\n"));
  assert(!memcmp(&table,&before,sizeof(table)));
  assert(Parse("[effects]\nversion=1\n[emitter:01:02:0:cloud-light:1]\nsun-depth=-35\n"));
  assert(table.records[0].field_style.cloud.sun_depth==-35);
  before=table;
  const char *bad[] = {
      "[emitter:06:02:0:soft-light:1]\nsoftness=nan\n",
      "[emitter:06:02:0:soft-light:1]\nsoftness=1.01\n",
      "[emitter:06:02:0:soft-light:1]\nripple=2\n",
      "[emitter:06:02:0:soft-light:1]\nripple=1\nripple=0\n",
      "[emitter:06:02:0:soft-light:1]\nripple=1\namplitude=32.1\n",
      "[emitter:06:02:0:soft-light:1]\nripple=1\ndrift=nan\n",
      "[emitter:06:02:0:particle-area:1]\npattern=ice-crystals\nsoftness=1.01\n",
      "[emitter:06:02:0:particle-path:1]\npattern=ice-crystals\nsoftness=nan\n",
      "[emitter:06:01:0:particle-area:1]\nwake=nan\n",
      "[emitter:06:01:0:particle-area:1]\nwake=1.01\n",
      "[emitter:06:01:0:particle-area:1]\nwake=.8\nanchor=bg2-point\n",
      "[emitter:06:01:0:cloud-bank:1]\npoints=-32,0 32,0\nwake=.8\nrolling=.8\n",
      "[emitter:01:02:0:cloud-bank:1]\nsparkle=1\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nsparkle=1\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=.8\nsparkle=nan\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=.8\nsparkle=1.1\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=.8\nsparkle=.5\nsparkle=.6\n",
      "[emitter:01:02:0:motes:1]\nsparkle=.5\n",
      "[emitter:01:02:0:particle-area:1]\nanchor=bg2-raster\ncanopy-response=1\n",
      "[emitter:01:02:0:cloud-light:1]\nsun-depth=nan\n",
      "[emitter:01:02:0:cloud-light:1]\nsun-depth=86\n",
      "[emitter:01:02:0:cloud-light:1]\nsun-depth=-86\n",
      "[emitter:01:02:0:cloud-light:1]\nsun-depth=48\nsun-depth=50\n",
      "[emitter:01:02:0:cloud-bank:1]\nsun-depth=48\n",
      "[emitter:01:02:0:cloud-bank:1]\nrainbow=1\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrainbow=1\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=.8\nrainbow=nan\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=.8\nrainbow=1.1\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=.8\nrainbow=.5\nrainbow=.6\n",
      "[emitter:01:02:0:motes:1]\nrainbow=.5\n",
      "[emitter:01:02:0:cloud-bank:1]\nvolume=1\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nvolume=1\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=.8\nvolume=1.01\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=.8\nvolume=nan\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=.8\nvolume=1\nvolume=.5\n",
      "[emitter:01:02:0:motes:1]\nvolume=1\n",
      "[emitter:05:05:0:cloud-bank:1]\ntextured=1\nrolling=.8\nplacement=playfield\nvoxel-depth="
      "nan\n",
      "[emitter:05:05:0:cloud-bank:1]\ntextured=1\nrolling=.8\nplacement=playfield\nvoxel-depth=-."
      "1\n",
      "[emitter:05:05:0:cloud-bank:1]\ntextured=1\nrolling=.8\nplacement=playfield\nvoxel-depth=1."
      "1\n",
      "[emitter:05:05:0:cloud-bank:1]\ntextured=1\nrolling=.8\nplacement=playfield\nvoxel-depth="
      "1\nvoxel-depth=.5\n",
      "[emitter:05:05:0:cloud-bank:1]\ntextured=1\nrolling=.8\nplacement=playfield\nvoxel-depth="
      "1\nanchor=bg2-point\n",
      "[emitter:05:05:0:cloud-bank:1]\ntextured=1\nrolling=.8\nplacement=playfield\nvoxel-depth="
      "1\nplume=1\n",
      "[emitter:05:05:0:cloud-bank:1]\ntextured=1\nrolling=.8\nvoxel-depth=1\n",
      "[emitter:01:02:0:cloud-bank:1]\nrolling=.8\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nwake=.8\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=.8\nwake=1\nanchor=bg2-point\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=.8\nactor-target=player\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=1.1\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=.8\nwake=nan\n",
      "[emitter:01:02:0:cloud-bank:1]\ntextured=1\nrolling=.8\nrolling=.5\n",
      "[emitter:01:02:0:exposure:1]\nbrightness=2.1\n",
      "[emitter:01:02:0:exposure:1]\nfade-top=-1\n",
      "[emitter:01:02:0:exposure:1]\nfade-top=nan\n",
      "[emitter:01:02:0:motes:1]\nbrightness=.5\n",
      "[emitter:01:02:0:exposure:1]\nfade-top=20\nfade-top=40\n",
      "[emitter:01:02:0:particle-area:1]\nparticles=17\n",
      "[emitter:01:02:0:exposure:1]\nintensity=1.01\n",
      "[emitter:01:02:0:soft-light:1]\nillumination=nan\n",
      "[emitter:01:02:0:soft-light:1]\nillumination=-1\n",
      "[emitter:01:02:0:soft-light:1]\nillumination=16.01\n",
      "[emitter:01:02:0:soft-light:1]\nillumination=1\nillumination=2\n",
      "[emitter:01:02:0:motes:1]\nillumination=2\n",
      "[member:01:01:0:forest-forward:1]\nillumination=2\n",
      "[emitter:01:02:0:motes:1]\nintensity=4.01\n",
      "[emitter:01:02:0:light-fan:1]\nintensity=nan\n",
      "[emitter:01:02:0:light-fan:1]\nstrands=33\n",
      "[emitter:01:02:0:light-fan:1]\nangle=nan\n",
      "[emitter:01:02:0:wet-contour:1]\npoints=-32,0 500,0\n",
      "[emitter:01:02:0:wet-contour:1]\npoints=0,0 0,0\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=32,0 -32,0\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=0,0 0,8\n",
      "[emitter:01:02:0:cloud-bank:1]\ncarry=156\n",
      "[emitter:01:02:0:cloud-bank:1]\nground-depth=4\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\nground-width=8\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\nground-depth=4\nground-width=-1\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\nground-depth=4\nground-width=24.1\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\nground-depth=4\nground-width=nan\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 "
      "32,0\nground-depth=4\nground-width=8\nground-width=4\n",
      "[emitter:01:02:0:particle-area:1]\nground-width=8\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\nground-depth=12.1\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\nground-depth=-1\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\nground-depth=nan\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\nground-depth=4\nground-depth=3\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\nground-depth=4\nplacement=background\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\nground-depth=4\nplacement=playfield\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\nground-depth=4\nanchor=bg2-point\n",
      "[emitter:01:02:0:particle-area:1]\nground-depth=4\n",
      "[emitter:01:02:0:cloud-bank:1]\nparticles=32\n",
      "[emitter:01:02:0:cloud-bank:1]\ntwinkle=.8\n",
      "[emitter:01:02:0:particle-path:1]\ntwinkle=1.1\n",
      "[emitter:01:02:0:particle-area:1]\ntwinkle=nan\n",
      "[emitter:01:02:0:particle-area:1]\ntwinkle=.5\ntwinkle=.8\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\ncarry=513\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\ncarry=nan\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\nparticles=129\n",
      "[emitter:01:02:0:torch:1]\nparticles=129\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\nanchor=bg2-point\n",
      "[emitter:01:02:0:cloud-bank:1]\npoints=-32,0 32,0\nactor-target=player\n",
      "[emitter:01:02:0:wet-contour:1]\npoints=0,0\n",
      "[source:01:02:0:temple-dust:0]\nlight-player=1\n",
      "[emitter:01:02:0:soft-light:1]\nlight-player=2\n",
      "[emitter:01:02:0:soft-light:1]\nlight-player=1\nlight-player=1\n"};
  for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
    char text[512];
    snprintf(text, sizeof(text), "[effects]\nversion=1\n%s", bad[i]);
    assert(!Parse(text));
    assert(!memcmp(&table, &before, sizeof(table)));
  }
  assert(Parse(
      "[effects]\nversion=1\n[source:01:02:0:enemy-fireball:0]\nintensity=.5\ncolor=ff9988\n"));
  ActionSceneEffectFrame frame={.effect_count=2,.visible_count=2};
  for (unsigned i = 0; i < 2; ++i)
    frame.effects[i] = (ActionEffectInstance){.kind = kActionEffect_EnemyFireball,
                                              .generation = i + 23,
                                              .flags = kActionEffectFlag_Visible};
  ActionEffectRecipes_Apply(&table,1,2,0,37,NULL,&frame);
  assert(frame.effects[0].tuning.intensity==.5f&&frame.effects[1].tuning.color==0xff9988);
}
static void BenchmarkStorage(void) {
  static char text[kActionEffectRecipeMaxBytes];
  size_t size=(size_t)snprintf(text,sizeof(text),"[effects]\nversion=1\n");
  for(unsigned i=0;i<kActionEffectRecipeMax;++i) {
    const int written =
        snprintf(text + size, sizeof(text) - size,
                 "[source:01:02:0:cave-light:%08x]\nenabled=1\nintensity=.75\ncolor=91bedf\n"
                 "light-scenery=1\nlight-player=1\nlight-enemies=1\ndim-scenery=1\ndim-player="
                 "0\ndim-enemies=1\n",
                 i + 1);
    assert(written > 0 && (size_t)written < sizeof(text) - size);
    size += (size_t)written;
  }
  enum {iterations=500};
  unsigned line = 0;
  const clock_t start = clock();
  for(unsigned i=0;i<iterations;++i)assert(ActionEffectRecipes_Parse(&table,text,size,&line));
  const double ms=(double)(clock()-start)*1000/CLOCKS_PER_SEC/iterations;
  printf("Effects storage: %u records, %zu text bytes, %zu retained table bytes, %.3f ms/parse (%u "
         "iterations, CPU clock).\n",
         table.count, size, sizeof(table), ms, iterations);
}
static void TestLayerAnchors(void) {
  const char *anchors[]={"bg1","bg2-point","bg2-raster"};
  const char *depths[]={"background","playfield","foreground","background-high"};
  const char *kinds[] = {"soft-light",    "motes", "free-mist",       "particle-area", "light-fan",
                         "water-surface", "drips", "waterfall-spray", "cloud-bank"};
  char text[512];
  for(unsigned k=0;k<sizeof(kinds)/sizeof(kinds[0]);++k)
    for(unsigned a=0;a<3;++a)for(unsigned d=0;d<4;++d) {
        snprintf(text, sizeof(text),
                 "[effects]\nversion=1\n[emitter:02:01:0:%s:123]\nx=112\ny=62\nanchor=%"
                 "s\nplacement=%s\n",
                 kinds[k], anchors[a], depths[d]);
        assert(Parse(text));
        ActionSceneEffectFrame frame = {0};
        ActionEffectRecipes_Apply(&table, 2, 1, 0, 37, NULL, &frame);
        assert(frame.authored_count == 1);
        const ActionEffectInstance *e = &frame.authored[0];
        assert(e->world_x == 112 && e->world_y == 62);
        assert(e->projection_plane == (a ? (d == 3 ? kActionEffectProjectionPlane_Bg2High
                                                   : kActionEffectProjectionPlane_Bg2)
                                         : kActionEffectProjectionPlane_Bg1));
        assert(!!(e->flags & kActionEffectFlag_StaticAnchor) == (a == 1));
        assert(ActionEffectRecipes_NeedsBgMask(&table, 2, 1, 0, 1) == (a != 0 || d == 0 || d == 3));
        assert(ActionEffectRecipes_NeedsBgMask(&table, 2, 1, 0, 0) == (a == 0 || d == 1));
        if (d == 3)
          assert(e->render_layer == ((k == 2 || k == 7 || k == 8)
                                         ? kActionEffectRenderLayer_Bg2HighAlpha
                                         : kActionEffectRenderLayer_Bg2HighPlane));
        /* Retained sources don't borrow recipe data or follow the BG1 camera. */
        ActionSceneEffectFrame retained = frame;
        assert(Parse("[effects]\nversion=1\n"));
        assert(!memcmp(&frame, &retained, sizeof(frame)));
    }
  const char *invalid[] = {"anchor=screen", "anchor=bg2-point\nanchor=bg2-point", "anchor=BG2",
                           "anchor="};
  before=table;
  for(unsigned i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i) {
    snprintf(text, sizeof(text), "[effects]\nversion=1\n[emitter:02:01:0:light-fan:123]\n%s\n",
             invalid[i]);
    assert(!Parse(text));
    assert(!memcmp(&table, &before, sizeof(table)));
  }
  const char *terrain[]={"ground-mist","exposure","wet-contour"};
  for(unsigned i=0;i<3;++i) {
    snprintf(text, sizeof(text),
             "[effects]\nversion=1\n[emitter:02:01:0:%s:123]\nanchor=bg2-point\n", terrain[i]);
    assert(!Parse(text));
    assert(!memcmp(&table, &before, sizeof(table)));
  }
}
static void TestPerPassBudgets(void) {
  char text[4096]="[effects]\nversion=1\n";
  for(unsigned i=0;i<2;++i)for(unsigned j=0;j<6;++j) {
      char row[200];
      snprintf(row, sizeof(row), "[emitter:01:02:0:motes:%x]\nparticles=128\nplacement=%s\n",
               i * 6 + j, i ? "background" : "foreground");
      strcat(text, row);
  }
  assert(Parse(text)); /* 3072 in each batch, never 6144 in a single batch. */
  strcat(text,"[emitter:01:02:0:motes:ff]\nparticles=128\nplacement=foreground\n"
      "[emitter:01:02:0:motes:fe]\nparticles=128\nplacement=foreground\n"
      "[emitter:01:02:0:motes:fd]\nparticles=128\nplacement=foreground\n");
  assert(!Parse(text)); /* Per-pass overflow is still rejected atomically. */
  assert(Parse("[effects]\nversion=1\n[emitter:01:02:0:fireflies:1]\n"));
  assert(table.records[0].tuning.light_receivers==7&&table.records[0].tuning.light_receivers_set);
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:fireflies:1]\nparticles=33\n"));
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:foliage-shadow:1]\nshadows=1\n"));
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:foliage-shadow:1]\ntextured=1\nshadows="
                "1\nanchor=bg2-point\n"));
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:foliage-shadow:1]\nbare=1\ntextured=1\n"));
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:foliage-shadow:1]\nbare=2\n"));
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:foliage-shadow:1]\nbare=1\nbare=0\n"));
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:cloud-bank:1]\nbare=1\n"));
  const char *flower_errors[] = {
      "bare=1\n",    "textured=1\n", "shadows=1\n", "anchor=bg2-point\n",
      "angle=1\n",   "width=513\n",  "height=65\n", "placement=foreground\n",
      "flowers=1\n", "strands=25\n", "petals=2\n"};
  for(unsigned i=0;i<sizeof(flower_errors)/sizeof(flower_errors[0]);++i) {
    snprintf(text,sizeof(text),"[effects]\nversion=1\n[emitter:01:02:0:foliage-shadow:1]\n"
      "flowers=1\nheight=24\nplacement=playfield\n%s",flower_errors[i]);
    assert(!Parse(text));
  }
  strcpy(text,"[effects]\nversion=1\n");
  for(unsigned i=0;i<5;++i) {
    char row[200];
    snprintf(row, sizeof(row),
             "[emitter:01:02:0:foliage-shadow:%x]\nflowers=1\nheight=24\nstrands=24\nplacement="
             "playfield\n",
             i);
    strcat(text, row);
    assert(Parse(text) == (i < 4)); /* No camera-dependent budget escape. */
  }
  assert(
      !Parse("[effects]\nversion=1\n[emitter:01:02:0:foliage-shadow:1]\ntextured=1\nstrands=9\n"));
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:foliage-shadow:1]\nflower-style=bells\n"));
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:foliage-shadow:1]\npetals=1\n"));
  assert(
      !Parse("[effects]\nversion=1\n[emitter:01:02:0:particle-path:1]\npattern=motes\nwake=1\n"));
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:particle-path:1]\npattern="
                "butterflies\nanchor=bg2-point\nwake=1\n"));
  for(unsigned petals=0;petals<2;++petals) {
    strcpy(text,"[effects]\nversion=1\n");
    for(unsigned i=0;i<4;++i) {
      char row[220];
      snprintf(row, sizeof(row),
               "[emitter:01:02:0:foliage-shadow:%x]\nflowers=1\nheight=24\nstrands=24\nplacement="
               "playfield\npetals=%u\n",
               i, petals);
      strcat(text,row);
    }
    strcat(text, "[emitter:01:02:0:particle-path:ff]\npattern=butterflies\nparticles=1\nplacement="
                 "playfield\n");
    assert(Parse(text)==!petals); /* Reserve the full petal pair even before a brush. */
  }
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:foliage-shadow:1]\ncrown=1\n"));
  assert(Parse("[effects]\nversion=1\n[emitter:01:02:0:foliage-shadow:1]\ncrown=1\ntextured="
               "1\nanchor=bg2-point\nplacement=background\n"));
  ActionSceneEffectFrame crown_frame = {0};
  ActionEffectRecipes_Apply(&table, 1, 2, 0, 37, NULL, &crown_frame);
  assert(crown_frame.authored[0].render_layer==kActionEffectRenderLayer_Bg2SourceAlpha);
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:particle-area:1]\npattern=butterflies\n"));
  assert(!Parse("[effects]\nversion=1\n[emitter:01:02:0:particle-path:1]\npattern="
                "butterflies\nparticles=5\npoints=0,0 32,0\n"));
  assert(Parse("[effects]\nversion=1\n[emitter:01:02:0:particle-path:1]\npattern=glints\ncanopy-"
               "response=1\n"));
  for(unsigned sparkles=0;sparkles<2;++sparkles) {
    char banks[1024]="[effects]\nversion=1\n";
    for(unsigned i=0;i<3;++i) {
      char row[256];snprintf(row,sizeof(row),"[emitter:01:02:0:cloud-bank:%u]\n"
          "textured=1\nrolling=1\nstrands=24\nrainbow=1\nsparkle=%u\n",i,sparkles);
      strcat(banks,row);
    }
    assert(Parse(banks)==!sparkles); /* Reserve all droplets; never rely on culling. */
  }
}

int main(int argc,char **argv) {
  TestVoxelCloudBounds();
  TestVoxelCloudDepthBudget();
  TestVoxelCloudGaps();
  TestBackgroundTorchRouting();
  TestCaveLifeParameters();
  TestDocumentCapacity();
  TestSwampLifeParameters();
  TestCloudLightParameters();
  TestAuroraParameters();
  TestStarfield();
  TestStormParameters();
  TestSkyWeatherBudgets();
  TestPerPassBudgets();
  TestLayerAnchors();
  TestFieldsAndReceivers();
  TestMoteParameters();
  TestFloorSupport();
  const char *valid = "[effects]\nversion=1\n[source:02:03:1:wall-torch:54000101]\n"
    "reach=2.5\nintensity=.75\ncolor=98abFF\nenabled=1\n";
  assert(Parse(valid));
  assert(table.count == 1);
  before = table;
  const char *invalid[] = {
    "[effects]\nversion=2\n", "[effects]\nversion=1\nversion=1\n",
    "[source:02:03:1:wall-torch:54000101]\n",
    "[effects]\nversion=1\n[source:02:03:1:unknown:0]\n",
    "[effects]\nversion=1\n[source:02:03:4:wall-torch:0]\n",
    "[effects]\nversion=1\n[source:02:03:1:wall-torch:0]\nreach=nan\n",
    "[effects]\nversion=1\n[source:02:03:1:wall-torch:0]\nintensity=inf\n",
    "[effects]\nversion=1\n[source:02:03:1:wall-torch:0]\nintensity=-1\n",
    "[effects]\nversion=1\n[source:02:03:1:wall-torch:0]\ncolor=ZZZZZZ\n",
    "[effects]\nversion=1\n[source:02:03:1:wall-torch:0]\nenabled=2\n",
    "[effects]\nversion=1\n[source:02:03:1:wall-torch:0]\nreach=2\nreach=3\n",
    "[effects]\nversion=1\n[source:02:03:1:castle-light:0]\nreach=2\n",
    "[effects]\nversion=1\n[source:02:03:1:wall-torch:0]\n[source:02:03:1:wall-torch:0]\n",
    "[effects]\nversion=1\n[source:02:03:1:wall-torch:0]garbage\n",
  };
  for (unsigned i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
    assert(!Parse(invalid[i]));
    assert(!memcmp(&table, &before, sizeof(table)));
  }
  ActionSceneEffectFrame frame = {.decoration_count=2,.decoration_visible_count=2};
  frame.decorations[0] = (ActionEffectInstance){.kind=kActionEffect_WallTorch,
      .generation=0x54000101,.flags=kActionEffectFlag_Visible};
  frame.decorations[1] = (ActionEffectInstance){.kind=kActionEffect_WallTorch,
      .generation=0x54000102,.flags=kActionEffectFlag_Visible};
  ActionEffectRecipes_Apply(&table,2,3,0,123,NULL,&frame);
  assert(!frame.decorations[0].tuning.active);
  ActionEffectRecipes_Apply(&table,2,3,1,123,NULL,&frame);
  assert(frame.decorations[0].tuning.active && frame.decorations[0].tuning.reach==2.5f);
  assert(frame.decorations[0].tuning.color==0x98abff && !frame.decorations[1].tuning.active);
  ActionSceneEffectFrame retained = frame;
  assert(Parse("[effects]\nversion=1\n[source:02:03:1:wall-torch:54000101]\nenabled=0\n"));
  ActionEffectRecipes_Apply(&table,2,3,1,123,NULL,&frame);
  assert(frame.decoration_visible_count == 1 &&
         !(frame.decorations[0].flags & kActionEffectFlag_Visible));
  assert(retained.decorations[0].tuning.reach==2.5f && retained.decoration_visible_count==2);
  assert(Parse("[effects]\nversion=1\n"));
  assert(table.count == 0);
  assert(Parse("[effects]\nversion=1\n[emitter:01:02:0:motes:123]\nx=200\ny=500\nparticles="
               "128\nlifetime=180\n"));
  ActionEffectRecipes_Apply(&table,1,2,0,37,NULL,&frame);
  assert(frame.authored_count==1 && frame.authored[0].particle_count==128);
  assert(frame.authored[0].pulse_ticks==37 && frame.authored[0].world_y==500);
  /* Time is supplied by the completed-action clock, not the changing vblank. */
  frame.game_frame=999;
  ActionEffectRecipes_Apply(&table,1,2,0,37,NULL,&frame);
  assert(frame.authored[0].pulse_ticks==37);
  char dense[8192]="[effects]\nversion=1\n";
  for(unsigned i=0;i<kActionAuthoredMaxInstances;++i) {
    char line[128];
    snprintf(line, sizeof(line), "[emitter:01:02:0:motes:%08x]\nparticles=1\n", i);
    strcat(dense,line);
  }
  assert(Parse(dense));
  ActionEffectRecipes_Apply(&table,1,2,0,37,NULL,&frame);
  assert(frame.authored_count==kActionAuthoredMaxInstances);
  assert(frame.authored_sources[kActionAuthoredMaxInstances-1]==kActionAuthoredMaxInstances-1);
  before=table;
  strcat(dense,"[emitter:01:02:0:motes:ffffffff]\nparticles=1\n");
  ActionEffectRecipeError error;
  assert(!ActionEffectRecipes_ParseWithError(&table,dense,strlen(dense),&error));
  char limit[64];
  snprintf(limit, sizeof(limit), "%u active effects; the limit is %u",
           kActionAuthoredMaxInstances + 1, kActionAuthoredMaxInstances);
  assert(strstr(error.message,"Room 01:02 (US)") && strstr(error.message,limit));
  assert(!memcmp(&table,&before,sizeof(table)));
  strcpy(dense,"[effects]\nversion=1\n");
  for(unsigned i=0;i<9;++i) {
    char line[128];
    snprintf(line, sizeof(line), "[emitter:01:02:0:motes:%08x]\nparticles=128\n", i);
    strcat(dense,line);
  }
  assert(!ActionEffectRecipes_ParseWithError(&table,dense,strlen(dense),&error));
  assert(strstr(error.message,"reserved effect vertices; the limit is 4096"));
  assert(!memcmp(&table,&before,sizeof(table)));
  puts("Effect recipes: atomic validation, sparse overrides, mote parameters, source identity, "
       "terrain scope, retained frames passed.");
  if(argc==2&&!strcmp(argv[1],"--benchmark"))BenchmarkStorage();
  else if(argc==2)TestBundledDocument(argv[1]);
  return 0;
}
