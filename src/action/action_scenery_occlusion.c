#include "action_environment_scene.h"
#include <string.h>
#include <math.h>

static bool CanopySolid(const ActionEnvironmentScene *s,float x,float y) {
  uint8_t tile;
  if(!s||x<0||y<0||!ActionBgMapView_LookupMetatile(&s->maps[0],(int)x,(int)y,&tile))return false;
  const unsigned quadrant=(((unsigned)y&8)>>2)|(((unsigned)x&8)>>3);
  return (s->collision[tile]&(1u<<quadrant))!=0;
}
static float CanopyHit(const ActionEnvironmentScene *s,float x,float y,float lean,float length) {
  float t=0;
  /* Traverse 8px collision cells. No whole-room bitmap or per-pixel raymarch,
   * and a source above/outside the native map retains its authored position. */
  while(t<length) {
    const float px=x+lean*t,py=y+t;
    if(CanopySolid(s,px,py))return t;
    const float dy=(floorf(py/8)+1)*8-py;
    float step=fmaxf(.01f,dy);
    if(fabsf(lean)>.0001f) {
      const float edge=(lean>0?floorf(px/8)+1:ceilf(px/8)-1)*8;
      step=fminf(step,fmaxf(.01f,(edge-px)/lean));
    }
    t+=step+.001f;
  }
  return length;
}
void ActionEnvironmentScene_CaptureCanopy(const ActionEnvironmentScene *s,
    const ActionEffectInstance *e,ActionEffectFloorField *out) {
  if (!out) return;
  *out = (ActionEffectFloorField){0};
  if(!e||e->geometry.kind!=kActionEffectGeometry_Rect||!isfinite(e->field_style.angle)||
      fabsf(e->field_style.angle)>70)return;
  const ActionEffectLocalRect *r=&e->geometry.data.rect;
  const float width=r->x1-r->x0,length=r->y1-r->y0;
  if(!isfinite(width)||!isfinite(length)||
      width<=0||width>16384||length<=0||length>16384)return;
  const unsigned columns=(unsigned)fminf(kActionCanopyMaxSpans,ceilf(width/16));
  const float top=e->world_y+r->y0,lean=tanf(e->field_style.angle*.01745329252f);
  for(unsigned i=0;i<columns;++i) {
    const float x0=e->world_x+r->x0+width*i/columns,x1=e->world_x+r->x0+width*(i+1)/columns;
    float distance=length;
    if(e->field_style.shadows&&s)for(unsigned j=0;j<3;++j)
      distance=fminf(distance,CanopyHit(s,x0+(x1-x0)*(j==0?.02f:j==1?.5f:.98f),top,lean,length));
    out->spans[out->count++]=(ActionEffectFloorSpan){x0,x1,top+distance,distance<length?1:0};
  }
}

static unsigned Reverse(unsigned b) {
  b = ((b & 0x55) << 1) | ((b >> 1) & 0x55);
  b = ((b & 0x33) << 2) | ((b >> 2) & 0x33);
  return ((b << 4) | (b >> 4)) & 255;
}
static bool Tile(const ActionEnvironmentScene *s, unsigned bg, int x, int y, bool all_bands,
                 ActionEnvironmentTileEdit *out) {
  ActionEnvironmentTileEdit edit;
  const bool edited = s->tile_edit &&
      s->tile_edit(s->tile_edit_context, bg, x / 8, y / 8, &edit);
  /* A resolved replacement already owns its tile word. Occlusion can skip
   * other depths; palette queries also resolve those tiles' native words. */
  if (edited && (edit.replace || edit.blank || (!all_bands && edit.band != 1))) {
    *out = edit;
    return !out->blank && out->band == 1;
  }
  *out = (ActionEnvironmentTileEdit){0};
  uint8_t metatile;
  if (ActionBgMapView_LookupMetatile(&s->maps[bg], x, y, &metatile)) {
    const unsigned q = ((unsigned)y & 8) / 4 + ((unsigned)x & 8) / 8;
    out->entry =
        (ActionEnvironmentScene_Word(s, bg, metatile, q) & s->word_mask[bg]) | s->attributes[bg];
    out->band = (out->entry & 0x2000) ? 2 : 1;
  } else
    out->blank = 1;
  if (edited) {
    out->band = edit.band;
    out->blank = edit.blank;
    memcpy(out->black, edit.black, 8);
    memcpy(out->transparent, edit.transparent, 8);
  }
  return !out->blank && out->band == 1;
}
static unsigned Opacity(const ActionEnvironmentScene *s, unsigned bg,
                        const ActionEnvironmentTileEdit *tile, unsigned row) {
  if (tile->blank || tile->band != 1) return 0;
  const unsigned native_row = (tile->entry & 0x8000) ? 7 - row : row;
  const unsigned at = (s->tile_base[bg] + (tile->entry & 0x3ff) * 16 + native_row) & 32767;
  const unsigned planes = tile->custom_character ?
      tile->character[native_row*2] | tile->character[native_row*2+1] |
      tile->character[native_row*2+16] | tile->character[native_row*2+17] :
      s->vram[at] | s->vram[(at + 8) & 32767];
  unsigned bits = (planes | (planes >> 8)) & 255;
  if (!(tile->entry & 0x4000)) bits = Reverse(bits);
  return (bits | Reverse(tile->black[row])) & ~Reverse(tile->transparent[row]);
}
bool ActionEnvironmentScene_OpacityRow(const ActionEnvironmentScene *s, unsigned bg, int x, int y,
                                       uint8_t *bits) {
  if (!s || !s->vram || bg > 1 || !bits || (x & 7)) return false;
  ActionEnvironmentTileEdit tile;
  Tile(s, bg, x, y, false, &tile);
  *bits = (uint8_t)Opacity(s, bg, &tile, (unsigned)y & 7);
  return true;
}
bool ActionEnvironmentScene_PaletteIndex(const ActionEnvironmentScene *s, unsigned bg,
    int x, int y, unsigned *index) {
  if (!s || !s->vram || bg > 1 || !index || x < 0 || y < 0) return false;
  ActionEnvironmentTileEdit tile;
  (void)Tile(s, bg, x, y, true, &tile);
  const unsigned row = (unsigned)y & 7, bit = 7 - ((unsigned)x & 7);
  if (tile.blank || !tile.band || (tile.transparent[row] & (1u << bit))) return false;
  const unsigned native_row = (tile.entry & 0x8000) ? 7 - row : row;
  const unsigned native_bit = (tile.entry & 0x4000) ? 7 - bit : bit;
  const unsigned at = (s->tile_base[bg] + (tile.entry & 0x3ff) * 16 + native_row) & 32767;
  const unsigned lo = tile.custom_character ? tile.character[native_row*2] |
      ((unsigned)tile.character[native_row*2+1]<<8) : s->vram[at];
  const unsigned hi = tile.custom_character ? tile.character[native_row*2+16] |
      ((unsigned)tile.character[native_row*2+17]<<8) : s->vram[(at + 8) & 32767];
  const unsigned color = ((lo >> native_bit) & 1) | (((lo >> (native_bit + 8)) & 1) << 1) |
      (((hi >> native_bit) & 1) << 2) | (((hi >> (native_bit + 8)) & 1) << 3);
  if (!color || (tile.black[row] & (1u << bit))) return false;
  *index = ((tile.entry >> 10) & 7) * 16 + color;
  return true;
}
static bool CaptureRuns(const ActionEnvironmentScene *s, ActionMoonlightOcclusion *out,
                        const uint8_t *opacity) {
  if (!s || !s->vram || !out) return false;
  /* Match the extended capture plus apron. Negative authored cells are real
   * scenery; tile lookup rejects unpainted padding without a room-wide scan. */
  const int x0 = (s->camera_x[0] - 256) & ~7, x1 = x0 + 768;
  const int y0 = (s->camera_y[0] - 64) & ~7, y1 = y0 + 352;
  if (x0 < -2048 || x1 > 16384 || y0 < -2048 || y1 > 16384) return false;
  uint16_t runs[2][384];
  unsigned previous_count = 0;
  ActionEnvironmentTileEdit tiles[96];
  out->count = out->valid = 0;
  for (int y = y0; y < y1; ++y) {
    if (!opacity && (y == y0 || !(y & 7)))
      for (int x = x0; x < x1; x += 8)
        Tile(s, 0, x, y, false, &tiles[(x - x0) / 8]);
    uint16_t *previous = runs[(y - y0) & 1], *current = runs[(y - y0 + 1) & 1];
    unsigned count = 0, match = 0;
    int start = -1;
    for (int tile_x = x0; tile_x <= x1; tile_x += 8) {
      const unsigned bits =
          tile_x == x1 ? 0 : opacity ? opacity[(y-y0)*96+(tile_x-x0)/8] :
          Opacity(s, 0, &tiles[(tile_x - x0) / 8], (unsigned)y & 7);
      if (bits == 255) {
        if (start < 0) start = tile_x;
        continue;
      }
      if (!bits && start < 0) continue;
      for (int pixel = 0; pixel < 8; ++pixel) {
        const int x = tile_x + pixel;
        if (bits & (1u << pixel)) {
          if (start < 0) start = x;
          continue;
        }
        if (start < 0) continue;
        while (match < previous_count && out->rectangles[previous[match]].x0 < start)
          ++match;
        unsigned index;
        if (match < previous_count && out->rectangles[previous[match]].x0 == start &&
            out->rectangles[previous[match]].x1 == x) {
          index = previous[match++];
          out->rectangles[index].y1 = (int16_t)(y + 1);
        } else {
          if (out->count == kActionMoonlightMaxOccluders) return false;
          index = out->count++;
          out->rectangles[index] =
              (ActionMoonlightOccluder){(int16_t)start, (int16_t)y, (int16_t)x, (int16_t)(y + 1)};
        }
        if (count == 384) return false;
        current[count++] = (uint16_t)index;
        start = -1;
      }
    }
    previous_count = count;
  }
  out->valid = 1;
  return true;
}

bool ActionEnvironmentScene_CaptureScenery(const ActionEnvironmentScene *s,
                                           ActionMoonlightOcclusion *out) {
  if (!s || !s->vram || !out) return false;
  ActionSceneryCaptureCache *cache = s->scenery_cache;
  if (!cache) return CaptureRuns(s, out, NULL);
  const int x0 = (s->camera_x[0] - 256) & ~7, y0 = (s->camera_y[0] - 64) & ~7;
  if (x0 < -2048 || x0 + 768 > 16384 || y0 < -2048 || y0 + 352 > 16384) return false;
  for (unsigned y = 0; y < kActionSceneryRows; y += 8) {
    for (unsigned x = 0; x < kActionSceneryTileColumns; ++x) {
      ActionEnvironmentTileEdit tile;
      Tile(s, 0, x0 + (int)x*8, y0 + (int)y, false, &tile);
      for (unsigned row = 0; row < 8; ++row)
        cache->current[y+row][x] = (uint8_t)Opacity(s, 0, &tile, row);
    }
  }
  if (cache->ready && cache->x == x0 && cache->y == y0 &&
      !memcmp(cache->previous, cache->current, sizeof(cache->current))) {
    out->count = cache->result.count;
    out->valid = cache->result.valid;
    memcpy(out->rectangles, cache->result.rectangles, out->count * sizeof(out->rectangles[0]));
    return true;
  }
  cache->ready = false;
  if (!CaptureRuns(s, out, &cache->current[0][0])) return false;
  cache->x = x0;
  cache->y = y0;
  memcpy(cache->previous, cache->current, sizeof(cache->current));
  cache->result.count = out->count;
  cache->result.valid = out->valid;
  memcpy(cache->result.rectangles, out->rectangles, out->count * sizeof(out->rectangles[0]));
  cache->ready = true;
  return true;
}
