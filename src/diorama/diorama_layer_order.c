#include "diorama_layer_order.h"
#include <math.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "actraiser_game.h"
#include "deterministic_hash.h"

/* Files may preserve deliberately extreme experiments beyond the interactive
 * editor's ergonomic range, but still need a finite parse ceiling. */
static const double kManifestStackDensityMaximum = 1000.0;

/* Manifest tokens. These ARE the file grammar — renaming one invalidates every
 * authored manifest, so they are deliberately terse and stable. */
static const struct { int plane; const char *token; } kPlaneTokens[] = {
  { kDioramaPlane_Backdrop, "backdrop" },
  { SR_PPU_OVERLAY_BG1,     "bg1" },
  { kDioramaPlane_Bg1Hi,    "bg1hi" },
  { SR_PPU_OVERLAY_BG2,     "bg2" },
  { kDioramaPlane_Bg2Hi,    "bg2hi" },
  { SR_PPU_OVERLAY_BG3,     "bg3" },
  { SR_PPU_OVERLAY_OBJ,     "obj0" },
  { kDioramaPlane_Obj1,     "obj1" },
  { kDioramaPlane_Obj2,     "obj2" },
  { kDioramaPlane_Obj3,     "obj3" },
};
static const int kPlaneTokenCount =
    (int)(sizeof(kPlaneTokens) / sizeof(kPlaneTokens[0]));

static const char *const kSectionTokens[kDioramaLayerSection_Count] = {
  [kDioramaLayerSection_Room] = NULL,
  [kDioramaLayerSection_AitosWaterfall] = "waterfall",
  [kDioramaLayerSection_DeathHeimCompletion] = "completion",
};

const char *DioramaLayerOrder_SectionToken(int section) {
  if (section <= kDioramaLayerSection_Room ||
      section >= kDioramaLayerSection_Count)
    return NULL;
  return kSectionTokens[section];
}

int DioramaLayerOrder_SectionFromToken(const char *token) {
  if (!token || !token[0]) return kDioramaLayerSection_Room;
  for (int i = kDioramaLayerSection_Room + 1;
       i < kDioramaLayerSection_Count; i++)
    if (kSectionTokens[i] && !strcmp(kSectionTokens[i], token)) return i;
  return -1;
}

const char *DioramaLayerOrder_SourceToken(int source) {
  static char token[20];
  uint8_t group = 0, map = 0, bg = 0;
  if (source == kDioramaLayerSource_Captured) return "captured";
  if (!DioramaLayerOrder_DecodeActionBgSource(source, &group, &map, &bg))
    return "captured";
  snprintf(token, sizeof(token), "rom-%02x-%02x-bg%u", group, map, bg);
  return token;
}

int DioramaLayerOrder_SourceFromToken(const char *token) {
  if (!token) return -1;
  if (!strcmp(token, "captured")) return kDioramaLayerSource_Captured;
  if (!strcmp(token, "aitos-sky")) return kDioramaLayerSource_AitosSky;
  unsigned group = 0, map = 0, bg = 0;
  char tail = 0;
  if (sscanf(token, "rom-%2x-%2x-bg%u%c", &group, &map, &bg, &tail) != 3 ||
      group > 0xFF || map > 0xFF || bg > 0xFF)
    return -1;
  return DioramaLayerOrder_ActionBgSource(
      (uint8_t)group, (uint8_t)map, (uint8_t)bg);
}

int DioramaLayerOrder_ActionBgSource(uint8_t map_group, uint8_t map_number,
                                     uint8_t bg_layer) {
  if (!ActRaiser_IsActionMap(map_group, map_number) ||
      (bg_layer != 1 && bg_layer != 2))
    return -1;
  return kDioramaLayerSource_ActionBgFirst +
      (((int)map_group - 1) * 8 + ((int)map_number - 1)) * 2 +
      ((int)bg_layer - 1);
}

bool DioramaLayerOrder_DecodeActionBgSource(int source,
                                            uint8_t *out_map_group,
                                            uint8_t *out_map_number,
                                            uint8_t *out_bg_layer) {
  const int slot = source - kDioramaLayerSource_ActionBgFirst;
  if (slot < 0 || slot >= 7 * 8 * 2) return false;
  const uint8_t group = (uint8_t)(slot / (8 * 2) + 1);
  const uint8_t map = (uint8_t)((slot / 2) % 8 + 1);
  const uint8_t bg = (uint8_t)(slot % 2 + 1);
  if (!ActRaiser_IsActionMap(group, map)) return false;
  if (out_map_group) *out_map_group = group;
  if (out_map_number) *out_map_number = map;
  if (out_bg_layer) *out_bg_layer = bg;
  return true;
}

bool DioramaLayerOrder_SourceIsValid(int source) {
  return source == kDioramaLayerSource_Captured ||
      DioramaLayerOrder_DecodeActionBgSource(source, NULL, NULL, NULL);
}

int DioramaLayerOrder_NextSource(int source, int direction) {
  if (!DioramaLayerOrder_SourceIsValid(source))
    source = kDioramaLayerSource_Captured;
  for (int attempts = 0; attempts < kDioramaLayerSource_Count; attempts++) {
    source += direction < 0 ? -1 : 1;
    if (source < 0) source = kDioramaLayerSource_Count - 1;
    if (source >= kDioramaLayerSource_Count) source = 0;
    if (DioramaLayerOrder_SourceIsValid(source)) return source;
  }
  return kDioramaLayerSource_Captured;
}

const char *DioramaLayerOrder_PlaneToken(int plane) {
  for (int i = 0; i < kPlaneTokenCount; i++)
    if (kPlaneTokens[i].plane == plane) return kPlaneTokens[i].token;
  return NULL;
}

int DioramaLayerOrder_PlaneFromToken(const char *token) {
  if (!token) return -1;
  for (int i = 0; i < kPlaneTokenCount; i++)
    if (!strcmp(kPlaneTokens[i].token, token)) return kPlaneTokens[i].plane;
  return -1;
}

int DioramaLayerOrder_PlaneCount(void) { return kPlaneTokenCount; }

int DioramaLayerOrder_PlaneAt(int index) {
  if (index < 0 || index >= kPlaneTokenCount) return -1;
  return kPlaneTokens[index].plane;
}

static const char *const kStrategyNames[] = {
  "flat", "rake", "bow", "thick", "stack", "voxel",
};

const char *DioramaLayerOrder_StrategyName(DioramaDepthStrategy strategy) {
  if (strategy < 0 || strategy >= kDioramaDepth_StrategyCount) return "flat";
  return kStrategyNames[strategy];
}

DioramaDepthStrategy DioramaLayerOrder_StrategyOf(
    const DioramaResolvedLayer *l) {
  if (!l) return kDioramaDepth_Flat;
  /* Same precedence the renderer applies, most specific first. A plane can carry
   * several keys at once -- the manifest deliberately allows it -- so this reports
   * the one that dominates the look rather than pretending they are exclusive. */
  if (l->stack > 0.0f && l->stack_solid) return kDioramaDepth_Voxel;
  if (l->stack > 0.0f && l->stack_copies > 1) return kDioramaDepth_Stack;
  if (l->thickness > 0.0f) return kDioramaDepth_Thick;
  if (l->bow != 0.0f) return kDioramaDepth_Bow;
  if (l->rake != 0.0f) return kDioramaDepth_Rake;
  return kDioramaDepth_Flat;
}

int DioramaLayerOrder_SkyboxSource(const DioramaResolvedLayer *layers,
                                   int count) {
  if (!layers || count <= 0) return kDioramaLayerSource_Captured;
  for (int i = 0; i < count; i++) {
    if (layers[i].plane == kDioramaPlane_Backdrop &&
        DioramaLayerOrder_SourceIsValid(layers[i].source))
      return layers[i].source;
  }
  return kDioramaLayerSource_Captured;
}

static const struct { int direction; const char *token; } kStackDirTokens[] = {
  { kDioramaStack_Forward,  "forward" },
  { kDioramaStack_Backward, "backward" },
  { kDioramaStack_Both,     "both" },
};

const char *DioramaLayerOrder_StackDirectionToken(int direction) {
  for (size_t i = 0; i < sizeof(kStackDirTokens) / sizeof(kStackDirTokens[0]); i++)
    if (kStackDirTokens[i].direction == direction) return kStackDirTokens[i].token;
  return "forward";
}

int DioramaLayerOrder_StackDirectionFromToken(const char *token) {
  if (!token) return -1;
  for (size_t i = 0; i < sizeof(kStackDirTokens) / sizeof(kStackDirTokens[0]); i++)
    if (!strcmp(kStackDirTokens[i].token, token)) return kStackDirTokens[i].direction;
  return -1;
}

int DioramaLayerOrder_StackCopiesForDensity(float depth, float density) {
  if (!(depth > 0.0f) || !(density > 0.0f)) return 1;   /* also catches NaN */
  /* +1 because N slices span N-1 intervals: a density of 10 over a 0.2 fill wants
   * 2 intervals and therefore 3 planes. */
  float exact = depth * density;
  int copies = (int)(exact + 0.5f) + 1;
  if (copies < 2) copies = 2;
  if (copies > kDioramaStackMax) copies = kDioramaStackMax;
  return copies;
}

const DioramaRoomOverride *DioramaLayerOrder_Find(
    const DioramaLayerOrderTable *table, uint8_t map_group,
    uint8_t map_number) {
  return DioramaLayerOrder_FindSection(
      table, map_group, map_number, kDioramaLayerSection_Room);
}

static int FindSectionIndex(const DioramaLayerOrderTable *table,
                            uint8_t map_group, uint8_t map_number,
                            uint8_t section) {
  if (!table) return -1;
  for (int i = 0; i < table->count; i++) {
    const DioramaRoomOverride *room = table->rooms[i];
    if (room->used && room->map_group == map_group &&
        room->map_number == map_number && room->section == section)
      return i;
  }
  return -1;
}

const DioramaRoomOverride *DioramaLayerOrder_FindSection(
    const DioramaLayerOrderTable *table, uint8_t map_group,
    uint8_t map_number, uint8_t section) {
  const int index = FindSectionIndex(
      table, map_group, map_number, section);
  return index >= 0 ? table->rooms[index] : NULL;
}

DioramaRoomOverride *DioramaLayerOrder_FindMutableSection(
    DioramaLayerOrderTable *table, uint8_t map_group,
    uint8_t map_number, uint8_t section) {
  const int index = FindSectionIndex(
      table, map_group, map_number, section);
  return index >= 0 ? table->rooms[index] : NULL;
}

DioramaRoomOverride *DioramaLayerOrder_FindOrAdd(
    DioramaLayerOrderTable *table, uint8_t map_group, uint8_t map_number) {
  return DioramaLayerOrder_FindOrAddSection(
      table, map_group, map_number, kDioramaLayerSection_Room);
}

DioramaRoomOverride *DioramaLayerOrder_FindOrAddSection(
    DioramaLayerOrderTable *table, uint8_t map_group, uint8_t map_number,
    uint8_t section) {
  if (section >= kDioramaLayerSection_Count) return NULL;
  if (!table) return NULL;
  DioramaRoomOverride *existing = DioramaLayerOrder_FindMutableSection(
      table, map_group, map_number, section);
  if (existing) return existing;
  /* Reuse a slot vacated by a reset before growing. */
  for (int i = 0; i < table->count; i++) {
    if (!table->rooms[i]->used) {
      DioramaRoomOverride *room = table->rooms[i];
      memset(room, 0, sizeof(*room));
      room->used = true;
      room->map_group = map_group;
      room->map_number = map_number;
      room->section = section;
      return room;
    }
  }
  if (table->count >= kDioramaRoomOverrideMax) return NULL;
  DioramaRoomOverride *room = calloc(1, sizeof(*room));
  if (!room) return NULL;
  room->used = true;
  room->map_group = map_group;
  room->map_number = map_number;
  room->section = section;
  table->rooms[table->count++] = room;
  return room;
}

/* True when the author set any of a plane's twelve override knobs. RoomIsActive
 * and the per-plane emit skip in FormatRoomBody must agree on this exact set, so
 * it lives in one place. NOT the same as the editor's shape-only clear subset. */
static bool PlaneOverrideIsAuthored(const DioramaPlaneOverride *o) {
  return o->set_order || o->set_z || o->set_alpha || o->set_source ||
         o->set_transparent_fill ||
         o->set_rake || o->set_bow ||
         o->set_thickness || o->set_stack || o->set_stack_copies ||
         o->set_stack_density || o->set_stack_direction || o->set_voxel ||
         o->set_voxel_copies;
}

bool DioramaLayerOrder_VirtualLayerIsAuthored(
    const DioramaVirtualLayerOverride *layer) {
  if (!layer) return false;
  if (layer->set_z || layer->set_order || layer->set_alpha)
    return true;
  return DioramaLayerOrder_VirtualLayerHasClassification(layer);
}

bool DioramaLayerOrder_VirtualLayerHasClassification(
    const DioramaVirtualLayerOverride *layer) {
  if (!layer) return false;
  if (layer->cell_span_count) return true;
  for (size_t i = 0; i < sizeof(layer->metatile_set); i++)
    if (layer->metatile_set[i]) return true;
  for (unsigned region = 0; region < 2; region++)
    for (size_t i = 0; i < sizeof(layer->metatile_set); i++)
      if (layer->regional_metatile_set[region][i]) return true;
  return false;
}

static unsigned TerrainMask(unsigned mask) { return mask ? mask : 1u; }

static size_t CellHash(int x, int y) {
  return (uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u;
}

static size_t PixelCellSlot(const DioramaPixelLayerOverride *layer, int x, int y) {
  _Static_assert((kDioramaPixelEditMax & (kDioramaPixelEditMax - 1)) == 0,
      "Pixel cell table must have power-of-two capacity");
  const size_t mask = sizeof(layer->cell_index) / sizeof(*layer->cell_index) - 1;
  size_t slot = CellHash(x, y) & mask;
  while (layer->cell_index[slot]) {
    const DioramaPixelEdit *edit = &layer->edits[layer->cell_index[slot] - 1];
    if (edit->x == x && edit->y == y) break;
    slot = (slot + 1) & mask;
  }
  return slot;
}

static size_t StampSlot(const DioramaStampLayerOverride *layer, int x, int y,
                         unsigned terrain, bool match_terrain) {
  size_t slot = CellHash(x, y) & (layer->index_capacity - 1);
  while (layer->cell_index[slot]) {
    const DioramaTileStamp *cell = &layer->cells[layer->cell_index[slot] - 1];
    if (cell->x == x && cell->y == y &&
        (!match_terrain || cell->terrain_mask == terrain)) break;
    slot = (slot + 1) & (layer->index_capacity - 1);
  }
  return slot;
}

static bool ReserveStamps(DioramaStampLayerOverride *layer, size_t count) {
  if (!count) return true;
  if (count > SIZE_MAX / 2) return false;
  if (count > layer->capacity) {
    size_t capacity = layer->capacity ? layer->capacity : 16;
    while (capacity < count) {
      if (capacity > SIZE_MAX / 2) return false;
      capacity *= 2;
    }
    if (capacity > SIZE_MAX / sizeof(*layer->cells)) return false;
    DioramaTileStamp *cells = realloc(layer->cells, capacity * sizeof(*cells));
    if (!cells) return false;
    layer->cells = cells;
    layer->capacity = capacity;
  }
  if (count * 2 > layer->index_capacity) {
    size_t capacity = layer->index_capacity ? layer->index_capacity : 32;
    while (capacity < count * 2) {
      if (capacity > SIZE_MAX / 2) return false;
      capacity *= 2;
    }
    if (capacity > SIZE_MAX / sizeof(*layer->cell_index)) return false;
    size_t *index = calloc(capacity, sizeof(*index));
    if (!index) return false;
    for (size_t i = 0; i < layer->count; i++) {
      size_t slot = CellHash(layer->cells[i].x, layer->cells[i].y) & (capacity - 1);
      while (index[slot]) slot = (slot + 1) & (capacity - 1);
      index[slot] = i + 1;
    }
    free(layer->cell_index);
    layer->cell_index = index;
    layer->index_capacity = capacity;
  }
  return true;
}

static void PutStamp(DioramaStampLayerOverride *layer,
                      const DioramaTileStamp *cell, bool match_terrain) {
  const size_t slot = StampSlot(layer, cell->x, cell->y,
                                 cell->terrain_mask, match_terrain);
  size_t index = layer->cell_index[slot];
  if (!index) {
    index = ++layer->count;
    layer->cell_index[slot] = index;
  }
  layer->cells[index - 1] = *cell;
}

const DioramaTileStamp *DioramaLayerOrder_StampAt(
    const DioramaStampLayerOverride *layer, int x, int y) {
  if (!layer || !layer->count) return NULL;
  if (!layer->index_capacity) {
    /* Also accept explicitly assembled layers used by pure callers. */
    for (size_t i = layer->count; i > 0; i--)
      if (layer->cells[i - 1].x == x && layer->cells[i - 1].y == y)
        return &layer->cells[i - 1];
    return NULL;
  }
  const size_t index = layer->cell_index[StampSlot(layer, x, y, 0, false)];
  return index && index <= layer->count ? &layer->cells[index - 1] : NULL;
}

const DioramaTileStamp *DioramaLayerOrder_ExtendedRowStampAt(
    const DioramaStampLayerOverride *layer, int x, int y,
    int native_width, int native_height, ActionBgEdgeMode row_edge) {
  const DioramaTileStamp *stamp = DioramaLayerOrder_StampAt(layer, x, y);
  if (stamp || !layer || !layer->count || native_width <= 0 || native_height <= 0 ||
      (y >= 0 && y < native_height) ||
      (row_edge != kActionBgEdge_Repeat && row_edge != kActionBgEdge_RawWrap)) return stamp;
  int wrapped_x = x % native_width;
  if (wrapped_x < 0) wrapped_x += native_width;
  return wrapped_x == x ? NULL : DioramaLayerOrder_StampAt(layer, wrapped_x, y);
}

void DioramaLayerOrder_ClearRoom(DioramaRoomOverride *room) {
  if (!room) return;
  for (unsigned bg = 0; bg < 2; bg++) {
    free(room->stamp_layers[bg].cells);
    free(room->stamp_layers[bg].cell_index);
  }
  memset(room, 0, sizeof(*room));
}

void DioramaLayerOrder_ClearTable(DioramaLayerOrderTable *table) {
  if (!table) return;
  for (int i = 0; i < table->count; i++) {
    DioramaLayerOrder_ClearRoom(table->rooms[i]);
    free(table->rooms[i]);
  }
  memset(table, 0, sizeof(*table));
}

/* Read the same inputs for hashing and exact comparison. This keeps room
 * entry and the live cache in agreement when a field starts affecting geometry. */
static bool VoxelInputBytes(uint64_t *hash, const void *a, const void *b, size_t size) {
  if (hash) {
    *hash = DeterministicHash_Fnv1a64(*hash, a, size);
    return true;
  }
  return !size || memcmp(a, b, size) == 0;
}

#define VOXEL_INPUT_FIELD(a, b, member) \
  VoxelInputBytes(hash, &(a)->member, &(b)->member, sizeof((a)->member))

static bool VoxelCellInputs(uint64_t *hash, const DioramaVoxelCell *a, const DioramaVoxelCell *b) {
  const uint16_t a_size[] = {DioramaVoxelCell_Width(a), DioramaVoxelCell_Height(a)};
  const uint16_t b_size[] = {DioramaVoxelCell_Width(b), DioramaVoxelCell_Height(b)};
  if (!VOXEL_INPUT_FIELD(a, b, x) || !VOXEL_INPUT_FIELD(a, b, y) ||
      !VoxelInputBytes(hash, a_size, b_size, sizeof(a_size)) ||
      !VOXEL_INPUT_FIELD(a, b, fields) || !VOXEL_INPUT_FIELD(a, b, terrain_mask)) return false;

#define VOXEL_CELL_FIELD(flag, member) \
  if ((a->fields & kDioramaVoxelCell_##flag) && !VOXEL_INPUT_FIELD(a, b, member)) return false
  VOXEL_CELL_FIELD(Front, front);
  VOXEL_CELL_FIELD(Back, back);
  VOXEL_CELL_FIELD(Width, width);
  VOXEL_CELL_FIELD(Offset, offset_x);
  VOXEL_CELL_FIELD(Backing, backing);
  VOXEL_CELL_FIELD(Faces, faces);
  VOXEL_CELL_FIELD(Shape, shape);
  if ((a->fields & kDioramaVoxelCell_Shape) && a->shape != kDioramaVoxelShape_Box &&
      (!VOXEL_INPUT_FIELD(a, b, shape_y) || !VOXEL_INPUT_FIELD(a, b, shape_h))) return false;
  VOXEL_CELL_FIELD(FrontEnd, front_end);
  VOXEL_CELL_FIELD(BackEnd, back_end);
  VOXEL_CELL_FIELD(Bend, bend.axis);
  VOXEL_CELL_FIELD(Bend, bend.anchor);
  VOXEL_CELL_FIELD(Bend, bend.tip);
  VOXEL_CELL_FIELD(Bend, bend.dx);
  VOXEL_CELL_FIELD(Bend, bend.dy);
  VOXEL_CELL_FIELD(Bend, bend.dz);
  VOXEL_CELL_FIELD(Transform, transform.px);
  VOXEL_CELL_FIELD(Transform, transform.py);
  VOXEL_CELL_FIELD(Transform, transform.pz);
  VOXEL_CELL_FIELD(Transform, transform.dx);
  VOXEL_CELL_FIELD(Transform, transform.dy);
  VOXEL_CELL_FIELD(Transform, transform.dz);
  VOXEL_CELL_FIELD(Transform, transform.sx);
  VOXEL_CELL_FIELD(Transform, transform.sy);
  VOXEL_CELL_FIELD(Transform, transform.sz);
#undef VOXEL_CELL_FIELD

  const DioramaVoxelArtField *fields = DioramaVoxelCell_ArtFields();
  for (unsigned i = 0; i < kDioramaVoxelArtSlotCount; ++i) {
    if (!(a->fields & fields[i].flag)) continue;
    const DioramaVoxelArt *left = DioramaVoxelCell_Art(a, &fields[i]);
    const DioramaVoxelArt *right = DioramaVoxelCell_Art(b, &fields[i]);
    if (!VOXEL_INPUT_FIELD(left, right, set)) return false;
    if (left->set && (!VOXEL_INPUT_FIELD(left, right, words) ||
        !VOXEL_INPUT_FIELD(left, right, bg) || !VOXEL_INPUT_FIELD(left, right, x) ||
        !VOXEL_INPUT_FIELD(left, right, y) || !VOXEL_INPUT_FIELD(left, right, size))) return false;
  }
  return true;
}

static bool VoxelObjectInputs(uint64_t *hash, const DioramaVoxelObject *a,
                              const DioramaVoxelObject *b) {
  if (!VOXEL_INPUT_FIELD(a, b, source) || !VOXEL_INPUT_FIELD(a, b, selector_fields) ||
      !VOXEL_INPUT_FIELD(a, b, fields) || !VOXEL_INPUT_FIELD(a, b, terrain_mask)) return false;
  if ((a->selector_fields & kDioramaVoxelObject_Parent) && !VOXEL_INPUT_FIELD(a, b, parent))
    return false;
  if ((a->selector_fields & kDioramaVoxelObject_Animation) && !VOXEL_INPUT_FIELD(a, b, animation))
    return false;
  if ((a->fields & kDioramaVoxelObject_Mode) && !VOXEL_INPUT_FIELD(a, b, mode)) return false;
  if ((a->fields & kDioramaVoxelObject_Offset) && !VOXEL_INPUT_FIELD(a, b, offset)) return false;
  if ((a->fields & kDioramaVoxelObject_Thickness) && !VOXEL_INPUT_FIELD(a, b, thickness))
    return false;
  if ((a->fields & kDioramaVoxelObject_Width) && !VOXEL_INPUT_FIELD(a, b, width_scale))
    return false;
  return true;
}

static bool VoxelEditInputs(uint64_t *hash, const DioramaVoxelEdits *a,
                            const DioramaVoxelEdits *b) {
  if (!a || !b || a->cell_count > kDioramaVoxelCellMax ||
      a->object_count > kDioramaVoxelObjectMax || !VOXEL_INPUT_FIELD(a, b, cell_count) ||
      !VOXEL_INPUT_FIELD(a, b, object_count))
    return false;
  for (unsigned i = 0; i < a->cell_count; ++i)
    if (!VoxelCellInputs(hash, &a->cells[i], &b->cells[i])) return false;
  for (unsigned i = 0; i < a->object_count; ++i)
    if (!VoxelObjectInputs(hash, &a->objects[i], &b->objects[i])) return false;
  return true;
}

static bool VoxelRoomEditInputs(uint64_t *hash, const DioramaRoomOverride *a,
    const DioramaRoomOverride *b, bool include_bg2) {
  if (!a || !b) return a == b;
  for (unsigned bg = 0; bg < (include_bg2 ? 2u : 1u); ++bg) {
    const DioramaStampLayerOverride *left = &a->stamp_layers[bg], *right = &b->stamp_layers[bg];
    if (!VOXEL_INPUT_FIELD(left, right, set_bounds)) return false;
    if (left->set_bounds &&
        (!VOXEL_INPUT_FIELD(left, right, x0) || !VOXEL_INPUT_FIELD(left, right, y0) ||
         !VOXEL_INPUT_FIELD(left, right, x1) || !VOXEL_INPUT_FIELD(left, right, y1)))
      return false;
    if (!VOXEL_INPUT_FIELD(left, right, count) ||
        !VoxelInputBytes(hash, left->cells, right->cells, left->count * sizeof(*left->cells)))
      return false;
    const DioramaPixelLayerOverride *left_pixels = &a->pixel_layers[bg],
                                    *right_pixels = &b->pixel_layers[bg];
    if (left_pixels->count > kDioramaPixelEditMax ||
        !VOXEL_INPUT_FIELD(left_pixels, right_pixels, count)) return false;
    for (unsigned i = 0; i < left_pixels->count; ++i) {
      const DioramaPixelEdit *p = &left_pixels->edits[i], *q = &right_pixels->edits[i];
      if (!VOXEL_INPUT_FIELD(p, q, by_cell) || !VOXEL_INPUT_FIELD(p, q, metatile) ||
          !VOXEL_INPUT_FIELD(p, q, terrain_mask) || !VOXEL_INPUT_FIELD(p, q, x) ||
          !VOXEL_INPUT_FIELD(p, q, y) || !VOXEL_INPUT_FIELD(p, q, black) ||
          !VOXEL_INPUT_FIELD(p, q, transparent)) return false;
    }
  }
  return VoxelEditInputs(hash, &a->voxel, &b->voxel);
}
#undef VOXEL_INPUT_FIELD

uint64_t DioramaLayerOrder_VoxelGeometryKey(const DioramaRoomOverride *room, bool include_bg2) {
  uint64_t hash = DETERMINISTIC_HASH_FNV1A64_OFFSET;
  if (room && room->voxel_geometry_keys[include_bg2]) return room->voxel_geometry_keys[include_bg2];
  VoxelRoomEditInputs(&hash, room, room, include_bg2);
  return hash;
}

bool DioramaLayerOrder_VoxelGeometryInputsEqual(const DioramaRoomOverride *a,
    const DioramaRoomOverride *b, bool include_bg2) {
  return VoxelRoomEditInputs(NULL, a, b, include_bg2);
}

bool DioramaLayerOrder_ForTerrain(const DioramaRoomOverride *room,
                                  unsigned profile, DioramaRoomOverride *out) {
  if (!room || !out || profile >= kDioramaTerrainProfileCount || room == out ||
      room->voxel.cell_count > kDioramaVoxelCellMax ||
      room->voxel.object_count > kDioramaVoxelObjectMax ||
      room->pixel_layers[0].count > kDioramaPixelEditMax ||
      room->pixel_layers[1].count > kDioramaPixelEditMax)
    return false;
  for (unsigned bg = 0; bg < 2; bg++)
    if (!ReserveStamps(&out->stamp_layers[bg], room->stamp_layers[bg].count))
      return false;
  const DioramaStampLayerOverride buffers[2] = {
      out->stamp_layers[0], out->stamp_layers[1]};
  *out = *room;
  memset(out->voxel_geometry_keys,0,sizeof(out->voxel_geometry_keys));
  for (unsigned bg = 0; bg < 2; bg++) {
    out->stamp_layers[bg].cells = buffers[bg].cells;
    out->stamp_layers[bg].capacity = buffers[bg].capacity;
    out->stamp_layers[bg].cell_index = buffers[bg].cell_index;
    out->stamp_layers[bg].index_capacity = buffers[bg].index_capacity;
  }
  out->framing[0] = room->framing[profile];
  memset(&out->framing[1], 0, sizeof(out->framing) - sizeof(out->framing[0]));
  const unsigned bit = 1u << profile;
  for (unsigned bg = 0; bg < 2; bg++) {
    const DioramaVirtualLayerOverride *source = &room->virtual_layers[bg];
    DioramaVirtualLayerOverride *v = &out->virtual_layers[bg];
    if (profile) {
      memcpy(v->metatile_set, source->regional_metatile_set[profile - 1],
             sizeof(v->metatile_set));
      memcpy(v->metatile_bands, source->regional_metatile_bands[profile - 1],
             sizeof(v->metatile_bands));
    }
    memset(v->regional_metatile_set, 0, sizeof(v->regional_metatile_set));
    memset(v->regional_metatile_bands, 0, sizeof(v->regional_metatile_bands));
    v->cell_span_count = 0;
    for (unsigned i = 0; i < source->cell_span_count; i++)
      if (TerrainMask(source->cell_spans[i].terrain_mask) & bit)
        v->cell_spans[v->cell_span_count++] = source->cell_spans[i];
    DioramaPixelLayerOverride *pixels = &out->pixel_layers[bg];
    pixels->count = 0;
    memset(pixels->cell_index, 0, sizeof(pixels->cell_index));
    memset(pixels->metatile_index, 0, sizeof(pixels->metatile_index));
    for (unsigned i = 0; i < room->pixel_layers[bg].count; i++) {
      const DioramaPixelEdit *edit = &room->pixel_layers[bg].edits[i];
      if (!(TerrainMask(edit->terrain_mask) & bit)) continue;
      uint16_t *index = edit->by_cell ? &pixels->cell_index[PixelCellSlot(pixels, edit->x, edit->y)]
          : &pixels->metatile_index[edit->metatile];
      if (!*index) *index = ++pixels->count;
      pixels->edits[*index - 1] = *edit;
    }
    pixels->indexed = true;
    DioramaStampLayerOverride *stamps = &out->stamp_layers[bg];
    stamps->count = 0;
    stamps->occupied_bounds = (DioramaMapBounds){0};
    if (stamps->index_capacity)
      memset(stamps->cell_index, 0, stamps->index_capacity * sizeof(*stamps->cell_index));
    if (profile) {
      const DioramaMapBounds *b = &room->stamp_layers[bg].regional_bounds[profile - 1];
      stamps->set_bounds = b->set;
      stamps->x0 = b->x0;
      stamps->y0 = b->y0;
      stamps->x1 = b->x1;
      stamps->y1 = b->y1;
    }
    memset(stamps->regional_bounds, 0, sizeof(stamps->regional_bounds));
    for (size_t i = 0; i < room->stamp_layers[bg].count; i++) {
      const DioramaTileStamp *cell = &room->stamp_layers[bg].cells[i];
      if (!(TerrainMask(cell->terrain_mask) & bit)) continue;
      PutStamp(stamps, cell, false);
    }
  }
  out->voxel.cell_count = out->voxel.object_count = 0;
  for (unsigned i = 0; i < room->voxel.cell_count; ++i) {
    const DioramaVoxelCell *cell = &room->voxel.cells[i];
    if (!(TerrainMask(cell->terrain_mask) & bit)) continue;
    unsigned at = out->voxel.cell_count;
    for (unsigned j = 0; j < at; ++j)
      if (DioramaVoxelCell_SameRegion(&out->voxel.cells[j], cell)) {
        at = j;
        break;
      }
    /* Move replacements to the end: matching object filters and overlapping
     * regional records consistently use the last authored complete record. */
    if (at < out->voxel.cell_count) {
      memmove(&out->voxel.cells[at], &out->voxel.cells[at + 1],
              (out->voxel.cell_count - at - 1) * sizeof(*cell));
      --out->voxel.cell_count;
    }
    out->voxel.cells[out->voxel.cell_count++] = *cell;
  }
  for (unsigned i = 0; i < room->voxel.object_count; ++i) {
    const DioramaVoxelObject *object = &room->voxel.objects[i];
    if (!(TerrainMask(object->terrain_mask) & bit)) continue;
    unsigned at = out->voxel.object_count;
    for (unsigned j = 0; j < at; ++j)
      if (DioramaVoxelObject_SameSelector(&out->voxel.objects[j], object)) {
        at = j;
        break;
      }
    if (at < out->voxel.object_count) {
      memmove(&out->voxel.objects[at], &out->voxel.objects[at + 1],
              (out->voxel.object_count - at - 1) * sizeof(*object));
      --out->voxel.object_count;
    }
    out->voxel.objects[out->voxel.object_count++] = *object;
  }

  return true;
}

int DioramaLayerOrder_VirtualBand(const DioramaRoomOverride *room, int bg,
                                  int cell_x, int cell_y,
                                  uint8_t metatile, uint16_t tile_word) {
  const int authentic = (tile_word & 0x2000u) ? 2 : 1;
  if (!room || bg < 0 || bg >= 2 || cell_x < 0 || cell_y < 0)
    return authentic;
  const DioramaVirtualLayerOverride *layer = &room->virtual_layers[bg];
  for (int i = (int)layer->cell_span_count - 1; i >= 0; i--) {
    const DioramaVirtualCellSpan *span = &layer->cell_spans[i];
    if ((unsigned)cell_x >= span->x0 && (unsigned)cell_x <= span->x1 &&
        (unsigned)cell_y >= span->y0 && (unsigned)cell_y <= span->y1)
      return span->band;
  }
  if (layer->metatile_set[metatile >> 3] & (1u << (metatile & 7u)))
    return layer->metatile_bands[metatile];
  return authentic;
}

bool DioramaLayerOrder_RoomIsActive(const DioramaRoomOverride *room) {
  if (!room || !room->used) return false;
  if (room->scenery_grade.set || room->native_bloom.set || room->trunk.set ||
      room->voxel.cell_count || room->voxel.object_count) return true;
  for (unsigned profile = 0; profile < kDioramaTerrainProfileCount; profile++)
    if (room->framing[profile].set) return true;
  for (int plane = 0; plane < kDioramaPlane_Count; plane++) {
    if (PlaneOverrideIsAuthored(&room->planes[plane]))
      return true;
  }
  for (int bg = 0; bg < 2; bg++)
    if (DioramaBgPolicy_IsAuthored(&room->bg_policy[bg]) ||
        room->pixel_layers[bg].count || room->stamp_layers[bg].count ||
        room->stamp_layers[bg].set_bounds ||
        room->stamp_layers[bg].regional_bounds[0].set ||
        room->stamp_layers[bg].regional_bounds[1].set ||
        DioramaLayerOrder_VirtualLayerIsAuthored(
            &room->virtual_layers[bg]))
      return true;
  return false;
}

void DioramaLayerOrder_ResetRoom(DioramaLayerOrderTable *table,
                                 uint8_t map_group, uint8_t map_number) {
  DioramaLayerOrder_ResetSection(
      table, map_group, map_number, kDioramaLayerSection_Room);
}

void DioramaLayerOrder_ResetPlaneOverridesSection(
    DioramaLayerOrderTable *table, uint8_t map_group, uint8_t map_number,
    uint8_t section) {
  if (!table) return;
  for (int i = 0; i < table->count; i++) {
    DioramaRoomOverride *room = table->rooms[i];
    if (!room->used || room->map_group != map_group ||
        room->map_number != map_number || room->section != section)
      continue;
    memset(room->planes, 0, sizeof(room->planes));
    if (!DioramaLayerOrder_RoomIsActive(room))
      DioramaLayerOrder_ClearRoom(room);
    return;
  }
}

void DioramaLayerOrder_ResetSection(DioramaLayerOrderTable *table,
                                    uint8_t map_group, uint8_t map_number,
                                    uint8_t section) {
  if (!table) return;
  for (int i = 0; i < table->count; i++) {
    DioramaRoomOverride *room = table->rooms[i];
    if (room->used && room->map_group == map_group &&
        room->map_number == map_number && room->section == section) {
      DioramaLayerOrder_ClearRoom(room);
      /* Left !used so the slot is recycled; count is not decremented because
       * later entries must keep their indices. */
      return;
    }
  }
}

/* Virtual far planes share their anchor's legacy paint slot. This preserves
 * every existing authored `order` number while stably inserting the new empty
 * surface immediately before its anchor. Unknown planes retain input order. */
static int DefaultPaintKey(int plane, int input_index) {
  switch (plane) {
    case kDioramaPlane_Backdrop: return 0;
    case SR_PPU_OVERLAY_OBJ: return 1;
    case kDioramaPlane_Obj1: return 2;
    case kDioramaPlane_Bg2Far:
    case SR_PPU_OVERLAY_BG2: return 3;
    case kDioramaPlane_Bg1Far:
    case SR_PPU_OVERLAY_BG1: return 4;
    case kDioramaPlane_Obj2: return 5;
    case kDioramaPlane_Bg2Hi: return 6;
    case kDioramaPlane_Bg1Hi: return 7;
    case kDioramaPlane_Obj3: return 8;
    case SR_PPU_OVERLAY_BG3: return 9;
    default: return input_index;
  }
}

int DioramaLayerOrder_Resolve(const DioramaLayerOrderTable *table,
                              uint8_t map_group, uint8_t map_number,
                              const DioramaResolvedLayer *defaults,
                              int default_count,
                              DioramaResolvedLayer *out, int capacity) {
  return DioramaLayerOrder_ResolveSection(
      table, map_group, map_number, kDioramaLayerSection_Room,
      defaults, default_count, out, capacity);
}

DioramaSceneryGrade DioramaLayerOrder_SceneryGrade(const DioramaLayerOrderTable *table,
    uint8_t group, uint8_t number, uint8_t section) {
  DioramaSceneryGrade grade = {0};
  const DioramaRoomOverride *base = section == kDioramaLayerSection_DeathHeimCompletion ? NULL :
      DioramaLayerOrder_Find(table, group, number);
  const DioramaRoomOverride *detail = DioramaLayerOrder_FindSection(table, group, number, section);
  if (base && base->scenery_grade.set) grade = base->scenery_grade;
  if (detail && detail->scenery_grade.set) grade = detail->scenery_grade;
  return grade;
}

bool DioramaLayerOrder_ResolveTransparentFill(
    const DioramaLayerOrderTable *table,
    uint8_t map_group, uint8_t map_number, uint8_t section, int plane,
    DioramaTransparentFill *out_kind, uint8_t *out_cgram) {
  if (!table || (plane != SR_PPU_OVERLAY_BG1 &&
                 plane != SR_PPU_OVERLAY_BG2))
    return false;
  const DioramaRoomOverride *rooms[2] = {
    section == kDioramaLayerSection_DeathHeimCompletion ? NULL :
        DioramaLayerOrder_Find(table, map_group, map_number),
    section == kDioramaLayerSection_Room ? NULL :
        DioramaLayerOrder_FindSection(table, map_group, map_number, section),
  };
  bool found = false;
  DioramaTransparentFill kind = kDioramaTransparentFill_None;
  uint8_t cgram = 0;
  for (int scope = 0; scope < 2; scope++) {
    const DioramaRoomOverride *room = rooms[scope];
    if (!room) continue;
    const DioramaPlaneOverride *override = &room->planes[plane];
    if (!override->set_transparent_fill) continue;
    kind = (DioramaTransparentFill)override->transparent_fill_kind;
    cgram = override->transparent_fill_cgram;
    found = true;
  }
  if (out_kind) *out_kind = kind;
  if (out_cgram) *out_cgram = cgram;
  /* An explicitly authored None is the scoped tombstone that suppresses an
   * inherited room fill. Return `found`, not "fill active", so capture can
   * preserve the difference between explicit Off and no authored policy for
   * ROM backdrop composition. */
  return found;
}

int DioramaLayerOrder_ResolveSection(const DioramaLayerOrderTable *table,
                                     uint8_t map_group, uint8_t map_number,
                                     uint8_t section,
                                     const DioramaResolvedLayer *defaults,
                                     int default_count,
                                     DioramaResolvedLayer *out, int capacity) {
  if (!defaults || !out || default_count <= 0 || capacity <= 0) return 0;
  int n = default_count < capacity ? default_count : capacity;

  const DioramaRoomOverride *rooms[2] = {
    section == kDioramaLayerSection_DeathHeimCompletion ? NULL :
        DioramaLayerOrder_Find(table, map_group, map_number),
    section == kDioramaLayerSection_Room ? NULL :
        DioramaLayerOrder_FindSection(table, map_group, map_number, section),
  };
  const bool active = DioramaLayerOrder_RoomIsActive(rooms[0]) ||
                      DioramaLayerOrder_RoomIsActive(rooms[1]);

  /* Sort keys, parallel to `out`. A plane with no authored order keeps its
   * built-in slot, so it cannot drift: only authored planes move. */
  int keys[kDioramaPlane_Count > 32 ? kDioramaPlane_Count : 32];

  for (int i = 0; i < n; i++) {
    out[i] = defaults[i];
    if (out[i].alpha == 0) out[i].alpha = kDioramaLayerAlphaOpaque;
    keys[i] = DefaultPaintKey(out[i].plane, i);
    if (!active) continue;
    for (int scope = 0; scope < 2; scope++) {
      const DioramaRoomOverride *room = rooms[scope];
      if (!DioramaLayerOrder_RoomIsActive(room)) continue;
      int virtual_bg = -1;
      if (out[i].plane == kDioramaPlane_Bg1Far) virtual_bg = 0;
      if (out[i].plane == kDioramaPlane_Bg2Far) virtual_bg = 1;
      if (virtual_bg >= 0) {
        const DioramaVirtualLayerOverride *v =
            &room->virtual_layers[virtual_bg];
        if (v->set_z) out[i].z = v->z;
        if (v->set_alpha) out[i].alpha = v->alpha;
        if (v->set_order) keys[i] = v->order;
        continue;
      }
      const DioramaPlaneOverride *o = NULL;
      if (out[i].plane >= 0 && out[i].plane < kDioramaPlane_Count)
        o = &room->planes[out[i].plane];
      if (!o) continue;
      if (o->set_z) out[i].z = o->z;
      if (o->set_alpha) out[i].alpha = o->alpha;
      if (o->set_source) out[i].source = o->source;
      if (o->set_rake) out[i].rake = o->rake;
      if (o->set_bow) out[i].bow = o->bow;
      if (o->set_thickness) out[i].thickness = o->thickness;
      if (o->set_stack) out[i].stack = o->stack;
      if (o->set_stack_direction) out[i].stack_direction = o->stack_direction;
      /* Later section values refine inherited room values. A scoped `density`
       * therefore resolves against the base room's fill depth, while a scoped
       * plain `stack` intentionally replaces an inherited copy policy. */
      if (o->set_stack_copies) {
        out[i].stack_copies = o->stack_copies;
      } else if (o->set_stack_density) {
        out[i].stack_copies = DioramaLayerOrder_StackCopiesForDensity(
            out[i].stack, o->stack_density);
      } else if (o->set_stack) {
        out[i].stack_copies = kDioramaStackCopiesDefault;
      }
      if (o->set_voxel) {
        out[i].stack = o->voxel;
        out[i].stack_solid = true;
        out[i].stack_copies = o->set_voxel_copies ? o->voxel_copies
                                                  : kDioramaVoxelCopiesDefault;
        if (out[i].stack_copies > kDioramaVoxelMax)
          out[i].stack_copies = kDioramaVoxelMax;
      }
      if (o->set_order) keys[i] = o->order;
    }
  }
  if (!active) return n;

  /* Stable insertion sort on the paint key.
   *
   * Deliberately NOT a sort by z. diorama.c's default order is table order, and
   * the two disagree: Bg2Hi (z=0.21) paints after Bg1 (z=0.50). Sorting by z
   * would therefore reshuffle planes for an edit that changed nothing — an
   * earlier revision of this file did exactly that, moving five planes on a
   * no-op edit. Sorting on an explicit key that defaults to the built-in slot
   * makes an un-authored plane provably immovable.
   *
   * Stability matters for the same reason it did before: the four OBJ planes
   * share z and adjacent slots, and reshuffling them would change the sprite
   * priority interleave the defaults get right. */
  for (int i = 1; i < n; i++) {
    DioramaResolvedLayer value = out[i];
    int key = keys[i];
    int j = i - 1;
    while (j >= 0 && keys[j] > key) {
      out[j + 1] = out[j];
      keys[j + 1] = keys[j];
      j--;
    }
    out[j + 1] = value;
    keys[j + 1] = key;
  }
  return n;
}

/* ── manifest text ───────────────────────────────────────────────────── */

/* Parse one bounded float key. Returns false on a malformed or out-of-range
 * value, leaving *out untouched.
 *
 * ONE helper rather than the range test repeated per key, because the obvious
 * spelling of that test is WRONG FOR NaN: every comparison with NaN is false, so
 * `v < lo || v > hi` accepts it, and strtod parses "nan", "NaN", "-nan" and
 * "nan(0)" consuming the whole token so the trailing-character check passes too.
 * Six keys had that shape. A NaN then survives into the vertex depth, where
 * `rake == 0.0f` is false so the tilt branch is taken, and every projected
 * vertex is non-finite -- so the layer silently vanishes while the load log
 * still reports the override as applied.
 *
 * `!(v >= lo)` rather than `v < lo` is the load-bearing detail: it is true for
 * NaN, so one expression rejects both out-of-range and non-finite values.
 * (Infinities were already rejected by the range tests, being > any bound.) */
static bool ParseBoundedFloat(const char *value, double lo, double hi,
                              float *out) {
  char *end = NULL;
  double v = strtod(value, &end);
  if (end == value || (end && *end)) return false;
  if (!(v >= lo) || !(v <= hi)) return false;   /* also rejects NaN */
  *out = (float)v;
  return true;
}

static const char *SkipSpace(const char *p) {
  while (*p == ' ' || *p == '\t') p++;
  return p;
}

/* Copy the next whitespace-delimited word into `out`. Returns the position
 * after it, or NULL when there is no word left. */
static const char *NextWord(const char *p, char *out, size_t size) {
  p = SkipSpace(p);
  if (!*p) return NULL;
  size_t n = 0;
  while (*p && *p != ' ' && *p != '\t') {
    if (n + 1 < size) out[n++] = *p;
    p++;
  }
  out[n] = '\0';
  return p;
}

bool DioramaLayerOrder_ParseSection(const char *section, uint8_t *out_group,
                                    uint8_t *out_map) {
  uint8_t scope = kDioramaLayerSection_Room;
  return DioramaLayerOrder_ParseScopedSection(
             section, out_group, out_map, &scope) &&
         scope == kDioramaLayerSection_Room;
}

bool DioramaLayerOrder_ParseScopedSection(const char *section,
                                          uint8_t *out_group,
                                          uint8_t *out_map,
                                          uint8_t *out_layer_section) {
  if (!section) return false;
  static const char kPrefix[] = "layers:";
  const size_t prefix_len = sizeof(kPrefix) - 1;
  if (strncmp(section, kPrefix, prefix_len) != 0) return false;
  const char *rest = section + prefix_len;

  char *end = NULL;
  long group = strtol(rest, &end, 16);
  if (end == rest || !end || *end != ':') return false;
  const char *map_text = end + 1;
  long map = strtol(map_text, &end, 16);
  if (end == map_text || !end) return false;
  if (group < 0 || group > 0xFF || map < 0 || map > 0xFF) return false;

  int layer_section = kDioramaLayerSection_Room;
  if (*end == ':') {
    layer_section = DioramaLayerOrder_SectionFromToken(end + 1);
    if (layer_section <= kDioramaLayerSection_Room) return false;
  } else if (*end != '\0') {
    return false;
  }

  if (layer_section == kDioramaLayerSection_DeathHeimCompletion &&
      (group != kActRaiserMapGroup_DeathHeim || map != kActRaiserDeathHeimMap_Hub))
    return false;

  if (out_group) *out_group = (uint8_t)group;
  if (out_map) *out_map = (uint8_t)map;
  if (out_layer_section) *out_layer_section = (uint8_t)layer_section;
  return true;
}

static bool ParseVirtualCells(const char *value,
                              DioramaVirtualCellSpan *span) {
  unsigned x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  char tail = 0;
  if (!value || !span ||
      sscanf(value, "%u,%u-%u,%u%c", &x0, &y0, &x1, &y1, &tail) != 4 ||
      x0 > UINT16_MAX || y0 > UINT16_MAX ||
      x1 > UINT16_MAX || y1 > UINT16_MAX || x0 > x1 || y0 > y1)
    return false;
  *span = (DioramaVirtualCellSpan) {
    .x0 = (uint16_t)x0, .y0 = (uint16_t)y0,
    .x1 = (uint16_t)x1, .y1 = (uint16_t)y1,
  };
  return true;
}

/* Parse one `bgN-virtual` record. Geometry is a single sparse plane record;
 * classification records select either one metatile id or one inclusive cell
 * rectangle and pair it with a band. Keeping every record below 512 bytes is
 * part of the file-wrapper contract in diorama.c. */
static bool ParseVirtualLine(DioramaRoomOverride *room, int bg,
                             unsigned terrain, bool scoped, const char *values,
                             const char **out_error) {
  DioramaVirtualLayerOverride edit = room->virtual_layers[bg];
  bool touched_geometry = false;
  int selector = 0;  /* 0 none, 1 metatile, 2 cells */
  int metatile = -1;
  DioramaVirtualCellSpan cells = {0};
  int band = -1;
  const char *p = values;
  char word[64];
  while ((p = NextWord(p, word, sizeof(word))) != NULL) {
    if (!word[0]) break;
    char *colon = strchr(word, ':');
    if (!colon) {
      if (out_error) *out_error = "expected key:value";
      return false;
    }
    *colon = '\0';
    const char *value = colon + 1;
    if (!*value) {
      if (out_error) *out_error = "empty value";
      return false;
    }
    char *end = NULL;
    if (!strcmp(word, "z")) {
      if (!ParseBoundedFloat(value, -1.0, 2.0, &edit.z)) {
        if (out_error) *out_error = "bad virtual z (-1..2)";
        return false;
      }
      edit.set_z = true;
      touched_geometry = true;
    } else if (!strcmp(word, "order")) {
      long slot = strtol(value, &end, 10);
      if (end == value || (end && *end) || slot < 0 ||
          slot >= kDioramaPlane_Count * 4) {
        if (out_error) *out_error = "bad virtual order";
        return false;
      }
      edit.order = (int)slot;
      edit.set_order = true;
      touched_geometry = true;
    } else if (!strcmp(word, "alpha")) {
      long alpha = strtol(value, &end, 10);
      if (end == value || (end && *end) || alpha < 0 ||
          alpha > kDioramaLayerAlphaOpaque) {
        if (out_error) *out_error = "bad virtual alpha (0-255)";
        return false;
      }
      edit.alpha = (uint8_t)alpha;
      edit.set_alpha = true;
      touched_geometry = true;
    } else if (!strcmp(word, "metatile")) {
      long id = strtol(value, &end, 16);
      if (selector || end == value || (end && *end) || id < 0 || id > 0xFF) {
        if (out_error) *out_error = "bad virtual metatile (00-FF hex)";
        return false;
      }
      selector = 1;
      metatile = (int)id;
    } else if (!strcmp(word, "cells")) {
      if (selector || !ParseVirtualCells(value, &cells)) {
        if (out_error) *out_error =
            "bad virtual cells (expected x0,y0-x1,y1)";
        return false;
      }
      selector = 2;
    } else if (!strcmp(word, "band")) {
      long parsed = strtol(value, &end, 10);
      if (band >= 0 || end == value || (end && *end) || parsed < 0 ||
          parsed >= kDioramaVirtualBandCount) {
        if (out_error) *out_error = "bad virtual band (0-2)";
        return false;
      }
      band = (int)parsed;
    } else {
      if (out_error) *out_error = "unknown virtual key";
      return false;
    }
  }

  if (selector) {
    if (touched_geometry) {
      if (out_error) *out_error =
          "virtual geometry and classification need separate lines";
      return false;
    }
    if (band < 0) {
      if (out_error) *out_error = "virtual classification needs band:0-2";
      return false;
    }
    if (selector == 1) {
      for (unsigned profile = 0; profile < kDioramaTerrainProfileCount; profile++) {
        if (!(TerrainMask(terrain) & (1u << profile))) continue;
        uint8_t *set = profile ? edit.regional_metatile_set[profile - 1] : edit.metatile_set;
        uint8_t *bands = profile ? edit.regional_metatile_bands[profile - 1] : edit.metatile_bands;
        set[metatile >> 3] |= (uint8_t)(1u << (metatile & 7));
        bands[metatile] = (uint8_t)band;
      }
    } else {
      if (edit.cell_span_count >= kDioramaVirtualCellSpanMax) {
        if (out_error) *out_error = "too many virtual cell spans";
        return false;
      }
      cells.band = (uint8_t)band;
      cells.terrain_mask = (uint8_t)terrain;
      edit.cell_spans[edit.cell_span_count++] = cells;
    }
  } else if (band >= 0) {
    if (out_error) *out_error = "virtual band needs metatile or cells";
    return false;
  } else if (scoped) {
    if (out_error) *out_error = "regional virtual keys need a tile selector";
    return false;
  } else if (!touched_geometry) {
    if (out_error) *out_error = "no virtual values";
    return false;
  }

  room->virtual_layers[bg] = edit;
  return true;
}

const DioramaPixelEdit *DioramaLayerOrder_PixelEditAt(
    const DioramaRoomOverride *room, unsigned bg, int cell_x,
    int cell_y, int metatile) {
  if (!room || bg >= 2) return NULL;
  const DioramaPixelLayerOverride *layer = &room->pixel_layers[bg];
  if (!layer->count) return NULL;
  if (layer->indexed) {
    unsigned index = layer->cell_index[PixelCellSlot(layer, cell_x, cell_y)];
    if (!index && (unsigned)metatile < 256) index = layer->metatile_index[metatile];
    return index ? &layer->edits[index - 1] : NULL;
  }
  /* Unresolved authoring and callers that assemble records directly. */
  const DioramaPixelEdit *fallback = NULL;
  for (unsigned i = 0; i < layer->count; i++) {
    const DioramaPixelEdit *edit = &layer->edits[i];
    if (edit->by_cell && edit->x == cell_x && edit->y == cell_y)
      return edit;
    if (!edit->by_cell && edit->metatile == metatile) fallback = edit;
  }
  return fallback;
}
const uint16_t *DioramaLayerOrder_PixelMask(
    const DioramaRoomOverride *room, unsigned bg, int cell_x,
    int cell_y, int metatile) {
  const DioramaPixelEdit *edit = DioramaLayerOrder_PixelEditAt(
      room, bg, cell_x, cell_y, metatile);
  return edit ? edit->black : NULL;
}

static bool ParsePixelLine(DioramaRoomOverride *room, unsigned bg,
                           unsigned terrain, const char *values, const char **out_error) {
  DioramaPixelEdit edit = {.terrain_mask = (uint8_t)terrain};
  bool selector = false, mask = false, transparent_mask = false;
  char word[96];
  const char *p = values;
  while ((p = NextWord(p, word, sizeof(word))) != NULL && word[0]) {
    char *colon = strchr(word, ':');
    if (!colon) goto invalid;
    *colon++ = '\0';
    if (!strcmp(word, "metatile")) {
      char *end;
      long id = strtol(colon, &end, 16);
      if (selector || end == colon || *end || id < 0 || id > 255)
        goto invalid;
      edit.metatile = (uint8_t)id;
      selector = true;
    } else if (!strcmp(word, "cell")) {
      int x, y;
      int consumed = 0;
      if (selector || sscanf(colon, "%d,%d%n", &x, &y, &consumed) != 2 ||
          colon[consumed] || x < -512 || y < -512 || x > 65535 || y > 65535)
        goto invalid;
      edit.by_cell = true;
      edit.x = x;
      edit.y = y;
      selector = true;
    } else if (!strcmp(word, "black") || !strcmp(word, "transparent")) {
      const bool transparent = !strcmp(word, "transparent");
      if ((transparent ? transparent_mask : mask) || strlen(colon) != 64) goto invalid;
      for (int row = 0; row < 16; row++) {
        unsigned value = 0;
        for (int x = 0; x < 4; x++) {
          const char c = colon[row * 4 + x];
          const int digit = c >= '0' && c <= '9' ? c - '0' :
              c >= 'a' && c <= 'f' ? c - 'a' + 10 :
              c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
          if (digit < 0) goto invalid;
          value = (value << 4) | (unsigned)digit;
        }
        (transparent ? edit.transparent : edit.black)[row] = (uint16_t)value;
      }
      if (transparent)
        transparent_mask = true;
      else
        mask = true;
    } else goto invalid;
  }
  if (!selector || (!mask && !transparent_mask)) goto invalid;
  for (unsigned row = 0; row < 16; ++row)
    if (edit.black[row] & edit.transparent[row]) goto invalid;
  DioramaPixelLayerOverride *layer = &room->pixel_layers[bg];
  unsigned index = layer->count;
  for (unsigned i = 0; i < layer->count; i++) {
    const DioramaPixelEdit *old = &layer->edits[i];
    if (old->terrain_mask == edit.terrain_mask &&
        old->by_cell == edit.by_cell && (edit.by_cell
        ? old->x == edit.x && old->y == edit.y
        : old->metatile == edit.metatile)) { index = i; break; }
  }
  if (index >= kDioramaPixelEditMax) {
    if (out_error) *out_error = "too many pixel edits";
    return false;
  }
  layer->edits[index] = edit;
  if (index == layer->count) layer->count++;
  layer->indexed = false;
  return true;
invalid:
  if (out_error)
    *out_error = "expected cell:x,y or metatile:HH and non-overlapping black:64hex / "
                 "transparent:64hex masks";
  return false;
}

static bool ParseStampLine(DioramaRoomOverride *room, unsigned bg,
                           unsigned terrain, const char *values, const char **out_error) {
  DioramaTileStamp edit = {.terrain_mask = (uint8_t)terrain};
  unsigned fields = 0;
  char word[96], tail;
  const char *p = values;
  while ((p = NextWord(p, word, sizeof(word))) != NULL && word[0]) {
    char *colon = strchr(word, ':');
    if (!colon) goto invalid;
    *colon++ = '\0';
    if (!strcmp(word, "cell")) {
      int x, y;
      if ((fields & 1) || sscanf(colon, "%d,%d%c", &x, &y, &tail) != 2 ||
          x < -512 || y < -512 || x > 511 || y > 511) goto invalid;
      edit.x = (int16_t)x;
      edit.y = (int16_t)y;
      fields |= 1;
    } else if (!strcmp(word, "words")) {
      unsigned words[4];
      if (!strcmp(colon, "blank")) {
        if (fields & 2) goto invalid;
        edit.blank = true;
        fields |= 2;
        continue;
      }
      if ((fields & 2) ||
          sscanf(colon, "%x,%x,%x,%x%c", &words[0], &words[1],
                 &words[2], &words[3], &tail) != 4) goto invalid;
      for (unsigned i = 0; i < 4; i++) {
        if (words[i] > 65535) goto invalid;
        edit.words[i] = (uint16_t)words[i];
      }
      fields |= 2;
    } else if (!strcmp(word, "bands")) {
      unsigned bands[4];
      if ((fields & 4) ||
          sscanf(colon, "%u,%u,%u,%u%c", &bands[0], &bands[1],
                 &bands[2], &bands[3], &tail) != 4) goto invalid;
      for (unsigned i = 0; i < 4; i++) {
        if (bands[i] >= 3) goto invalid;
        edit.bands |= (uint8_t)(bands[i] << (i * 2));
      }
      fields |= 4;
    } else if (!strcmp(word, "metatile")) {
      unsigned id;
      if ((fields & 8) || sscanf(colon, "%x%c", &id, &tail) != 1 || id > 255)
        goto invalid;
      edit.metatile = (uint8_t)id;
      fields |= 8;
    } else goto invalid;
  }
  if (fields != 15) goto invalid;
  DioramaStampLayerOverride *layer = &room->stamp_layers[bg];
  if (!ReserveStamps(layer, layer->count + 1)) {
    if (out_error) *out_error = "out of memory storing pasted tiles";
    return false;
  }
  PutStamp(layer, &edit, true);
  return true;
invalid:
  if (out_error) *out_error = "expected cell, words, bands and metatile for stamp";
  return false;
}

static bool ParseMapBounds(DioramaRoomOverride *room, unsigned bg,
                           unsigned terrain, const char *values, const char **out_error) {
  int x0, y0, x1, y1;
  char word[96], tail;
  const char *after = NextWord(values, word, sizeof(word));
  if (!after || strncmp(word, "bounds:", 7) ||
      sscanf(word + 7, "%d,%d,%d,%d%c", &x0, &y0, &x1, &y1, &tail) != 4 ||
      x0 < -512 || y0 < -512 || x1 > 512 || y1 > 512 ||
      x0 >= x1 || y0 >= y1 || x1 - x0 > 512 || y1 - y0 > 512) goto invalid;
  after = NextWord(after, word, sizeof(word));
  if (after && word[0]) goto invalid;
  DioramaStampLayerOverride *layer = &room->stamp_layers[bg];
  if (TerrainMask(terrain) & 1u) {
    layer->set_bounds = true;
    layer->x0 = (int16_t)x0;
    layer->y0 = (int16_t)y0;
    layer->x1 = (int16_t)x1;
    layer->y1 = (int16_t)y1;
  }
  for (unsigned profile = 1; profile < kDioramaTerrainProfileCount; profile++)
    if (TerrainMask(terrain) & (1u << profile))
      layer->regional_bounds[profile - 1] = (DioramaMapBounds){
          true, (int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1};
  return true;
invalid:
  if (out_error) *out_error = "bad map bounds (x0,y0,x1,y1, exclusive upper edges)";
  return false;
}


/* Voxel records are parsed into a local value before publication. These are
 * visual material edits, independent of tile IDs, collision and sprite rank. */
static bool VoxelUnsigned(const char *text, unsigned base, unsigned maximum,
                           unsigned *out) {
  if (!*text) return false;
  unsigned value = 0;
  for (const char *p = text; *p; ++p) {
    unsigned digit = *p >= '0' && *p <= '9' ? (unsigned)(*p - '0') :
        *p >= 'a' && *p <= 'f' ? (unsigned)(*p - 'a' + 10) :
        *p >= 'A' && *p <= 'F' ? (unsigned)(*p - 'A' + 10) : 16;
    if (digit >= base || digit > maximum || value > (maximum - digit) / base)
      return false;
    value = value * base + digit;
  }
  *out = value;
  return true;
}

/* Compare rounded floats so the lossless %.9g formatter can round-trip the
 * inclusive endpoints (-.4f and .8f lie just outside their decimal values). */
static bool VoxelFloat(const char *text, float lo, float hi, float *out) {
  char *end;
  const double value = strtod(text, &end);
  const float rounded = (float)value;
  if (end == text || *end || !isfinite(value) || !isfinite(rounded) ||
      rounded < lo || rounded > hi) return false;
  *out = rounded;
  return true;
}

static bool ParseVoxelArt(char *text, DioramaVoxelArt *out) {
  if (!strcmp(text, "auto")) { *out = (DioramaVoxelArt){0}; return true; }
  unsigned values[8];
  for (unsigned i = 0; i < 8; ++i) {
    char *comma = strchr(text, ',');
    if ((i != 7) != (comma != NULL)) return false;
    if (comma) *comma = '\0';
    if (!VoxelUnsigned(text, i >= 1 && i <= 4 ? 16 : 10,
                       i >= 1 && i <= 4 ? 65535 : 16, &values[i])) return false;
    if (comma) text = comma + 1;
  }
  if (values[0] > 1 || (values[7] != 8 && values[7] != 16) ||
      values[5] + values[7] > 16 || values[6] + values[7] > 16) return false;
  *out = (DioramaVoxelArt){.bg = values[0], .x = values[5], .y = values[6],
                           .size = values[7], .set = true};
  for (unsigned i = 0; i < 4; ++i) out->words[i] = (uint16_t)values[i + 1];
  return true;
}

static bool ParseVoxelPair(char *text, int lo, int hi, int second_lo,
                           int second_hi, int *first, int *second) {
  char *end;
  const long a = strtol(text, &end, 10);
  if (end == text || *end != ',' || a < lo || a > hi) return false;
  const char *tail = end + 1;
  const long b = strtol(tail, &end, 10);
  if (end == tail || *end || b < second_lo || b > second_hi) return false;
  *first = (int)a; *second = (int)b;
  return true;
}

static bool ParseVoxelFaces(char *text, uint8_t *out) {
  if (!strcmp(text, "all")) { *out = kDioramaVoxelFaceMask_All; return true; }
  if (!strcmp(text, "none")) { *out = 0; return true; }
  static const char *const names[] = {"front", "back", "top", "bottom", "left", "right"};
  unsigned faces = 0;
  for (;;) {
    char *plus = strchr(text, '+');
    if (plus) *plus = '\0';
    unsigned i = 0;
    while (i < 6 && strcmp(text, names[i])) ++i;
    if (i == 6 || (faces & (1u << i))) return false;
    faces |= 1u << i;
    if (!plus) break;
    text = plus + 1;
  }
  *out = (uint8_t)faces;
  return true;
}

static bool ParseVoxelBend(char *text, DioramaVoxelBend *out) {
  char *parts[6];
  for (unsigned i = 0; i < 6; ++i) {
    parts[i] = text;
    char *comma = strchr(text, ',');
    if ((i != 5) != (comma != NULL)) return false;
    if (comma) { *comma = '\0'; text = comma + 1; }
  }
  DioramaVoxelBend bend = {0};
  if (!strcmp(parts[0], "x")) bend.axis = kDioramaVoxelBend_X;
  else if (!strcmp(parts[0], "y")) bend.axis = kDioramaVoxelBend_Y;
  else return false;
  int16_t *domain[] = {&bend.anchor, &bend.tip};
  for (unsigned i = 0; i < 2; ++i) {
    char *end;
    const long n = strtol(parts[i + 1], &end, 10);
    if (end == parts[i + 1] || *end || n < -8192 || n > 8192) return false;
    *domain[i] = (int16_t)n;
  }
  if (bend.anchor == bend.tip || !VoxelFloat(parts[3], -256, 256, &bend.dx) ||
      !VoxelFloat(parts[4], -256, 256, &bend.dy) ||
      !VoxelFloat(parts[5], -1.2f, 1.2f, &bend.dz)) return false;
  *out = bend;
  return true;
}

static bool ParseVoxelCell(DioramaRoomOverride *room, unsigned terrain,
                            const char *text, const char **error) {
  DioramaVoxelCell next = {.terrain_mask = (uint8_t)terrain, .w = 1, .h = 1};
  enum { kCell = 1u << 24, kAuto = 1u << 25, kSize = 1u << 26, kSpan = 1u << 27 };
  unsigned seen = 0;
  char word[192];
  const char *p = text, *after;
  while ((after = NextWord(p, word, sizeof(word))) != NULL) {
    if ((size_t)(after - SkipSpace(p)) >= sizeof(word)) goto bad;
    p = after;
    char *value = strchr(word, ':');
    if (!value) goto bad;
    *value++ = '\0';
    unsigned flag = 0;
    if (!strcmp(word, "cell")) {
      int x, y;
      flag = kCell;
      if (!ParseVoxelPair(value, -512, 511, -512, 511, &x, &y)) goto bad;
      next.x = (int16_t)x;
      next.y = (int16_t)y;
    } else if (!strcmp(word, "size")) {
      int w, h;
      flag = kSize;
      if (!ParseVoxelPair(value, 1, 1024, 1, 1024, &w, &h)) goto bad;
      next.w = (uint16_t)w;
      next.h = (uint16_t)h;
    } else if (!strcmp(word, "auto")) {
      flag = kAuto;
      if (strcmp(value, "1")) goto bad;
    } else if (!strcmp(word, "front")) {
      flag = kDioramaVoxelCell_Front;
      if (!VoxelFloat(value, -.4, .8, &next.front)) goto bad;
    } else if (!strcmp(word, "back")) {
      flag = kDioramaVoxelCell_Back;
      if (!VoxelFloat(value, -.4, .8, &next.back)) goto bad;
    } else if (!strcmp(word, "width")) {
      flag = kDioramaVoxelCell_Width;
      if (!VoxelFloat(value, 1, 64, &next.width)) goto bad;
    } else if (!strcmp(word, "offset")) {
      flag = kDioramaVoxelCell_Offset;
      if (!VoxelFloat(value, -32, 32, &next.offset_x)) goto bad;
    } else if (!strcmp(word, "backing")) {
      static const char *const names[] = {"auto", "none", "fill", "replace"};
      flag = kDioramaVoxelCell_Backing;
      unsigned i = 0;
      while (i < 4 && strcmp(value, names[i])) ++i;
      if (i == 4) goto bad;
      next.backing = (uint8_t)i;
    } else if (!strcmp(word, "faces")) {
      flag = kDioramaVoxelCell_Faces;
      if (!ParseVoxelFaces(value, &next.faces)) goto bad;
    } else if (!strcmp(word, "shape")) {
      static const char *const names[] = {"box", "taper", "curve"};
      flag = kDioramaVoxelCell_Shape;
      unsigned i = 0;
      while (i < 3 && strcmp(value, names[i])) ++i;
      if (i == 3) goto bad;
      next.shape = (uint8_t)i;
    } else if (!strcmp(word, "shape-span")) {
      int y, h;
      flag = kSpan;
      if (!ParseVoxelPair(value, -8192, 8191, 1, 16384, &y, &h) || y + h > 8192) goto bad;
      next.shape_y = (int16_t)y;
      next.shape_h = (uint16_t)h;
    } else if (!strcmp(word, "front-end")) {
      flag = kDioramaVoxelCell_FrontEnd;
      if (!VoxelFloat(value, -.4, .8, &next.front_end)) goto bad;
    } else if (!strcmp(word, "back-end")) {
      flag = kDioramaVoxelCell_BackEnd;
      if (!VoxelFloat(value, -.4, .8, &next.back_end)) goto bad;
    } else if (!strcmp(word, "bend")) {
      flag = kDioramaVoxelCell_Bend;
      if (!ParseVoxelBend(value, &next.bend)) goto bad;
    } else if (!strcmp(word, "transform")) {
      flag = kDioramaVoxelCell_Transform;
      float *fields[] = {&next.transform.px, &next.transform.py, &next.transform.pz,
          &next.transform.dx, &next.transform.dy, &next.transform.dz,
          &next.transform.sx, &next.transform.sy, &next.transform.sz};
      const float lo[] = {-8192,-8192,-2,-256,-256,-1.2f,.125f,.125f,.125f};
      const float hi[] = {8192,8192,2,256,256,1.2f,4,4,4};
      for(unsigned i=0;i<9;++i) {
        char *comma = strchr(value, ',');
        if ((i != 8) != (comma != NULL)) goto bad;
        if(comma)*comma='\0';
        if(!VoxelFloat(value,lo[i],hi[i],fields[i]))goto bad;
        if(comma)value=comma+1;
      }
    } else {
      const DioramaVoxelArtField *fields = DioramaVoxelCell_ArtFields();
      unsigned i = 0;
      while (i < kDioramaVoxelArtSlotCount && strcmp(word, fields[i].token)) ++i;
      if (i == kDioramaVoxelArtSlotCount ||
          !ParseVoxelArt(value, DioramaVoxelCell_MutableArt(&next, &fields[i]))) goto bad;
      flag = fields[i].flag;
    }
    if (seen & flag) goto bad;
    seen |= flag;
  }
  next.fields = seen & ((1u << 18) - 1);
  if (!(seen & kCell) || (!next.fields && !(seen & kAuto)) ||
      (next.fields && (seen & kAuto)) || next.x + next.w > 512 || next.y + next.h > 512 ||
      ((next.fields & 3u) == 3u && next.back < next.front)) goto bad;
  if ((seen & (kSpan | kDioramaVoxelCell_FrontEnd | kDioramaVoxelCell_BackEnd)) &&
      (!(next.fields & kDioramaVoxelCell_Shape) || next.shape == kDioramaVoxelShape_Box)) goto bad;
  if ((next.fields & kDioramaVoxelCell_Shape) && next.shape != kDioramaVoxelShape_Box) {
    if (!(seen & kSpan)) { next.shape_y = next.y * 16; next.shape_h = next.h * 16; }
    if ((next.fields & (kDioramaVoxelCell_FrontEnd | kDioramaVoxelCell_BackEnd)) ==
        (kDioramaVoxelCell_FrontEnd | kDioramaVoxelCell_BackEnd) &&
        next.back_end < next.front_end) goto bad;
  }
  DioramaVoxelEdits *edits = &room->voxel;
  if (edits->cell_count > kDioramaVoxelCellMax) goto bad;
  unsigned at = edits->cell_count;
  for (unsigned i = 0; i < edits->cell_count; ++i)
    if (DioramaVoxelCell_SameRegion(&edits->cells[i], &next) &&
        edits->cells[i].terrain_mask == next.terrain_mask) { at = i; break; }
  if (at == kDioramaVoxelCellMax) goto full;
  if (at < edits->cell_count) {
    memmove(&edits->cells[at], &edits->cells[at + 1],
            (edits->cell_count - at - 1) * sizeof(next));
    --edits->cell_count;
  }
  edits->cells[edits->cell_count++] = next;
  return true;
 full:
  if (error) *error = "too many voxel regions (maximum 256 records per room)";
  return false;
 bad:
   if (error)
     *error = "invalid voxel region, depth/width, faces, shape, bend, transform, backing or "
              "current-room artwork";
   return false;
}

static bool ParseVoxelObject(DioramaRoomOverride *room, unsigned terrain,
                              const char *text, const char **error) {
  DioramaVoxelObject next = {.terrain_mask = (uint8_t)terrain};
  unsigned seen = 0;
  char word[96];
  const char *p = text, *after;
  while ((after = NextWord(p, word, sizeof(word))) != NULL) {
    if ((size_t)(after - SkipSpace(p)) >= sizeof(word)) goto bad;
    p = after;
    char *value = strchr(word, ':');
    if (!value) goto bad;
    *value++ = '\0';
    unsigned flag = 0, n;
    if (!strcmp(word, "source")) {
      flag = 1u << 8;
      if (!VoxelUnsigned(value, 16, 65535, &n) || !n) goto bad;
      next.source = (uint16_t)n;
    } else if (!strcmp(word, "parent")) {
      flag = 1u << 9;
      if (!VoxelUnsigned(value, 16, 65535, &n)) goto bad;
      next.parent = (uint16_t)n;
      next.selector_fields |= kDioramaVoxelObject_Parent;
    } else if (!strcmp(word, "animation")) {
      flag = 1u << 10;
      if (!VoxelUnsigned(value, 16, 65535, &n)) goto bad;
      next.animation = (uint16_t)n;
      next.selector_fields |= kDioramaVoxelObject_Animation;
    } else if (!strcmp(word, "mode")) {
      static const char *const names[] = {"auto", "flat", "extruded"};
      flag = kDioramaVoxelObject_Mode;
      unsigned i = 0;
      while (i < 3 && strcmp(value, names[i])) ++i;
      if (i == 3) goto bad;
      next.mode = (uint8_t)i;
    } else if (!strcmp(word, "offset")) {
      flag = kDioramaVoxelObject_Offset;
      if (!VoxelFloat(value, -.4, .8, &next.offset)) goto bad;
    } else if (!strcmp(word, "thickness")) {
      flag = kDioramaVoxelObject_Thickness;
      if (!VoxelFloat(value, 0, .8, &next.thickness)) goto bad;
    } else if (!strcmp(word, "width")) {
      flag = kDioramaVoxelObject_Width;
      if (!VoxelFloat(value, .125, 4, &next.width_scale)) goto bad;
    } else goto bad;
    if (seen & flag) goto bad;
    seen |= flag;
  }
  next.fields = (uint8_t)(seen & 15u);
  if (!(seen & (1u << 8)) || !next.fields) goto bad;
  DioramaVoxelEdits *edits = &room->voxel;
  if (edits->object_count > kDioramaVoxelObjectMax) goto bad;
  unsigned at = edits->object_count;
  for (unsigned i = 0; i < edits->object_count; ++i)
    if (edits->objects[i].terrain_mask == next.terrain_mask &&
        DioramaVoxelObject_SameSelector(&edits->objects[i], &next)) { at = i; break; }
  if (at == kDioramaVoxelObjectMax) goto full;
  if (at < edits->object_count) {
    memmove(&edits->objects[at], &edits->objects[at + 1],
            (edits->object_count - at - 1) * sizeof(next));
    --edits->object_count;
  }
  edits->objects[edits->object_count++] = next;
  return true;
 full:
  if (error) *error = "too many voxel object rules (maximum 64 per room)";
  return false;
 bad:
  if (error) *error = "invalid voxel source/parent/animation selector, mode, depth or width";
  return false;
}

/* Key suffixes use stable region codes. German shares the European terrain
 * profile; a combined suffix shares one record across matching layouts. */
static bool ParseTerrainSuffix(char *token, unsigned *mask) {
  *mask = 0;
  char *region = strchr(token, ':');
  if (!region) return true;
  *region++ = '\0';
  if (!*region) return false;
  unsigned result = 0;
  while (*region) {
    char *end = strchr(region, '+');
    const size_t length = end ? (size_t)(end - region) : strlen(region);
    if (length != 2) return false;
    if (!strncmp(region, "us", 2)) result |= 1;
    else if (!strncmp(region, "jp", 2)) result |= 2;
    else if (!strncmp(region, "eu", 2) || !strncmp(region, "ge", 2)) result |= 4;
    else return false;
    if (!end) break;
    region = end + 1;
    if (!*region) return false;
  }
  *mask = result == 1 ? 0 : result;
  return true;
}

static const char *TerrainSuffix(unsigned mask) {
  static const char *const suffixes[] = {
    "", "", ":jp", ":us+jp", ":eu", ":us+eu", ":jp+eu", ":us+jp+eu"
  };
  return mask < 8 ? suffixes[mask] : "";
}

/* Policy token tables are local to the manifest codec, so this codec remains
 * usable without linking the planner. Enum order is part of the file contract. */
static const char *const kPolicyEdges[] = {
  "transparent", "world", "clamp", "mirror", "repeat", "raw",
};
static const char *const kPolicyMotions[] = { "fill", "normal" };
static const char *const kPolicyExtents[] = { "inherit", "available", "fixed" };
static const char *const kPolicyAnchors[] = { "screen", "world" };

static int PolicyEnum(const char *value, const char *const *names, unsigned count) {
  for (unsigned i = 0; i < count; i++)
    if (!strcmp(value, names[i])) return (int)i;
  return -1;
}

static bool PolicyNumber(const char *value, unsigned max, uint16_t *out) {
  if (!*value) return false;
  for (const char *p = value; *p; p++)
    if (*p < '0' || *p > '9') return false;
  char *end;
  unsigned long n = strtoul(value, &end, 10);
  if (*end || n > max) return false;
  *out = (uint16_t)n;
  return true;
}

static bool ParsePolicyLine(DioramaRoomOverride *room, unsigned bg, bool is_band,
                            const char *text, const char **error) {
  DioramaBgPolicyOverride next = room->bg_policy[bg];
  ActionBgBand band = {0};
  uint16_t index = 0, left = 0, right = 0, top = 0, bottom = 0;
  unsigned seen = 0;
  char word[64];
  const char *at = text;
  while ((at = NextWord(at, word, sizeof(word))) != NULL) {
    char *value = strchr(word, ':');
    if (!value) goto bad;
    *value++ = 0;
    unsigned bit = 0;
    int n;
    if (!strcmp(word, "edge")) {
      bit = 1u;
      n = PolicyEnum(value, kPolicyEdges, 6);
      if (n < 0) goto bad;
      if (is_band) band.edge = (ActionBgEdgeMode)n;
      else { next.set_edge = true; next.edge = (ActionBgEdgeMode)n; }
    } else if (!strcmp(word, "motion")) {
      bit = 2u;
      n = PolicyEnum(value, kPolicyMotions, 2);
      if (n < 0) goto bad;
      if (is_band) band.motion = (ActionBgMotionMode)n;
      else { next.set_motion = true; next.motion = (ActionBgMotionMode)n; }
    } else if (!strcmp(word, "horizontal")) {
      bit = 4u;
      n = PolicyEnum(value, kPolicyExtents, 3);
      if (n < 0 || (!is_band && n == 0)) goto bad;
      if (is_band) band.horizontal_extent.mode = (ActionBgExtentMode)n;
      else {
        next.set_horizontal = true;
        next.horizontal = (ActionBgHorizontalExtent){.mode = (ActionBgExtentMode)n};
      }
    } else if (!is_band && !strcmp(word, "vertical")) {
      bit = 8u;
      n = PolicyEnum(value, kPolicyExtents, 3);
      if (n <= 0) goto bad;
      next.set_vertical = true;
      next.vertical = (ActionBgVerticalExtent){.mode = (ActionBgExtentMode)n};
    } else if (!strcmp(word, "left")) {
      bit = 16u;
      if (!PolicyNumber(value, 128, &left)) goto bad;
    } else if (!strcmp(word, "right")) {
      bit = 32u;
      if (!PolicyNumber(value, 128, &right)) goto bad;
    } else if (!is_band && !strcmp(word, "top")) {
      bit = 64u;
      if (!PolicyNumber(value, 128, &top)) goto bad;
    } else if (!is_band && !strcmp(word, "bottom")) {
      bit = 128u;
      if (!PolicyNumber(value, 128, &bottom)) goto bad;
    } else if (!is_band && !strcmp(word, "bands")) {
      bit = 256u;
      uint16_t count;
      if (!PolicyNumber(value, kActionBgMaxBands, &count)) goto bad;
      next.set_bands = true;
      next.band_count = (uint8_t)count;
      next.band_mask = 0;
      memset(next.bands, 0, sizeof(next.bands));
    } else if (is_band && !strcmp(word, "index")) {
      bit = 512u;
      if (!PolicyNumber(value, kActionBgMaxBands - 1, &index)) goto bad;
    } else if (is_band && !strcmp(word, "anchor")) {
      bit = 1024u;
      n = PolicyEnum(value, kPolicyAnchors, 2);
      if (n < 0) goto bad;
      band.anchor = (ActionBgBandAnchor)n;
    } else if (is_band && !strcmp(word, "rows")) {
      bit = 2048u;
      char *end = strchr(value, ',');
      if (!end) goto bad;
      *end++ = 0;
      if (!PolicyNumber(value, 65535, &band.y0) ||
          !PolicyNumber(end, 65535, &band.y1) || band.y0 >= band.y1) goto bad;
    } else goto bad;
    if (seen & bit) goto bad;
    seen |= bit;
  }
  if (!seen) goto bad;
  ActionBgHorizontalExtent *h = is_band ? &band.horizontal_extent : &next.horizontal;
  if (seen & 4u) {
    if (h->mode == kActionBgExtent_Fixed) {
      if ((seen & 48u) != 48u) goto bad;
      h->left = left;
      h->right = right;
    } else if (seen & 48u) goto bad;
  } else if (seen & 48u) goto bad;
  if (seen & 8u) {
    if (next.vertical.mode == kActionBgExtent_Fixed) {
      if ((seen & 192u) != 192u) goto bad;
      next.vertical.top = top;
      next.vertical.bottom = bottom;
    } else if (seen & 192u) goto bad;
  } else if (seen & 192u) goto bad;
  if (is_band) {
    const unsigned required = 1u | 2u | 4u | 512u | 1024u | 2048u;
    if ((seen & required) != required || !next.set_bands ||
        index >= next.band_count || (next.band_mask & (1u << index)) ||
        (band.anchor == kActionBgBandAnchor_Screen && band.y1 > 224)) goto bad;
    next.bands[index] = band;
    next.band_mask |= (uint8_t)(1u << index);
  }
  room->bg_policy[bg] = next;
  return true;
 bad:
  if (error) *error = "invalid background policy (caps 0..128; bands 0..4)";
  return false;
}

bool DioramaLayerOrder_ParseLine(DioramaRoomOverride *room, const char *line,
                                 const char **out_error) {
  if (out_error) *out_error = NULL;
  if (!room || !line) {
    if (out_error) *out_error = "no room";
    return false;
  }

  /* "<plane> = <key:value> [<key:value>...]" */
  const char *equals = strchr(line, '=');
  if (!equals) {
    if (out_error) *out_error = "expected 'plane = ...'";
    return false;
  }

  char token[32];
  const char *after = NextWord(line, token, sizeof(token));
  if (!after || after > equals) {
    if (out_error) *out_error = "missing plane name";
    return false;
  }
  unsigned terrain;
  const bool scoped = strchr(token, ':') != NULL;
  if (!strcmp(token, "voxel-cell:all") || !strcmp(token, "voxel-object:all")) {
    *strchr(token, ':') = '\0';
    terrain = 7;
  } else if (!ParseTerrainSuffix(token, &terrain)) {
    if (out_error) *out_error = "bad terrain suffix (us, jp, eu or ge)";
    return false;
  }
  if (!strcmp(token, "voxel-cell"))
    return ParseVoxelCell(room, terrain, equals + 1, out_error);
  if (!strcmp(token, "voxel-object"))
    return ParseVoxelObject(room, terrain, equals + 1, out_error);
  if (!strcmp(token, "trunk")) {
    DioramaTrunkSettings t=DioramaTrunk_Default();
    unsigned enabled;
    int used = 0;
    char tail;
    if(scoped || !DioramaTrunk_Room(room->map_group,room->map_number) ||
        sscanf(equals+1," enabled:%u depth:%f recess:%f wrap:%f gust:%f frost:%f bark:%f %n",
          &enabled,&t.depth,&t.recess,&t.wrap,&t.gust,&t.frost,&t.bark,&used)!=7 ||
        !used || sscanf(equals+1+used," %c",&tail)==1 || enabled>1 ||
        !isfinite(t.depth)||t.depth<0||t.depth>.4f ||
        !isfinite(t.recess)||t.recess<0||t.recess>.35f ||
        !isfinite(t.wrap)||t.wrap<0||t.wrap>1 || !isfinite(t.gust)||t.gust<0||t.gust>1 ||
        !isfinite(t.frost)||t.frost<0||t.frost>1 || !isfinite(t.bark)||t.bark<0||t.bark>1) {
      if(out_error)*out_error="invalid trunk enclosure settings";
      return false;
    }
    t.enabled = enabled != 0;
    t.set = true;
    room->trunk = t;
    return true;
  }
  if (!strcmp(token, "native-bloom")) {
    DioramaNativeBloom b = DioramaNativeBloom_Default();
    int consumed = 0;
    char tail;
    if (scoped || sscanf(equals+1,
        " strength:%f radius:%f threshold:%f saturation:%f contrast:%f light:%f receivers:%u %n",
        &b.strength, &b.radius, &b.threshold, &b.saturation, &b.contrast,
        &b.light, &b.receivers, &consumed) != 7 ||
        !isfinite(b.strength) || b.strength < 0 || b.strength > 3 ||
        !isfinite(b.radius) || b.radius < 1 || b.radius > 24 ||
        !isfinite(b.threshold) || b.threshold < 0 || b.threshold > .95f ||
        !isfinite(b.saturation) || b.saturation < 0 || b.saturation > 2 ||
        !isfinite(b.contrast) || b.contrast < .5f || b.contrast > 2 ||
        !isfinite(b.light) || b.light < 0 || b.light > 4 || (b.receivers & ~6u)) {
      if (out_error)
        *out_error =
            "invalid native-bloom strength/radius/threshold/saturation/contrast/light/receivers";
      return false;
    }
    /* Old saved projects omit dust; new saves write the complete material. */
    if (equals[1+consumed] && (sscanf(equals+1+consumed,
        "dust:%f dust-scale:%f dust-speed:%u dust-blue:%6x dust-rose:%6x %c",
        &b.dust,&b.dust_scale,&b.dust_speed,&b.dust_blue,&b.dust_rose,&tail)!=5 ||
        !isfinite(b.dust)||b.dust<0||b.dust>1 ||
        !isfinite(b.dust_scale)||b.dust_scale<.5f||b.dust_scale>2 || b.dust_speed>4 ||
        b.dust_blue>0xffffffu||b.dust_rose>0xffffffu)) {
      if(out_error)*out_error="invalid native-bloom dust/dust-scale/dust-speed/dust-blue/dust-rose";
      return false;
    }
    room->native_bloom=b;
    return true;
  }
  if (!strcmp(token, "scenery-grade")) {
    DioramaSceneryGrade grade = {.set=true};
    unsigned shadow, highlight;
    char tail;
    if (scoped || sscanf(equals+1, " strength:%f saturation:%f shadows:%6x highlights:%6x %c",
        &grade.strength, &grade.saturation, &shadow, &highlight, &tail) != 4 ||
        !isfinite(grade.strength) || grade.strength < 0 || grade.strength > 1 ||
        !isfinite(grade.saturation) || grade.saturation < 0 || grade.saturation > 2 ||
        shadow > 0xffffff || highlight > 0xffffff) {
      if (out_error)
        *out_error = "expected scenery-grade = strength:0..1 saturation:0..2 shadows:RRGGBB "
                     "highlights:RRGGBB";
      return false;
    }
    grade.shadows = shadow;
    grade.highlights = highlight;
    room->scenery_grade=grade;
    return true;
  }
  if (!strcmp(token, "framing")) {
    int x, y;
    char tail;
    if (sscanf(equals + 1, " x:%d y:%d %c", &x, &y, &tail) != 2 ||
        x < -64 || x > 64 || y < -64 || y > 64) {
      if (out_error) *out_error = "expected framing = x:-64..64 y:-64..64";
      return false;
    }
    for (unsigned profile = 0; profile < kDioramaTerrainProfileCount; profile++) {
      if (!(TerrainMask(terrain) & (1u << profile))) continue;
      room->framing[profile].set = true;
      room->framing[profile].x = (int16_t)x;
      room->framing[profile].y = (int16_t)y;
    }
    return true;
  }
  int stamp_bg = !strcmp(token, "bg1-stamp") ? 0 :
                 !strcmp(token, "bg2-stamp") ? 1 : -1;
  if (stamp_bg >= 0)
    return ParseStampLine(room, (unsigned)stamp_bg, terrain, equals + 1, out_error);
  int map_bg = !strcmp(token, "bg1-map") ? 0 : !strcmp(token, "bg2-map") ? 1 : -1;
  if (map_bg >= 0)
    return ParseMapBounds(room, (unsigned)map_bg, terrain, equals + 1, out_error);
  int pixel_bg = !strcmp(token, "bg1-pixels") ? 0 :
                 !strcmp(token, "bg2-pixels") ? 1 : -1;
  if (pixel_bg >= 0)
    return ParsePixelLine(room, (unsigned)pixel_bg, terrain, equals + 1, out_error);
  int virtual_bg = !strcmp(token, "bg1-virtual") ? 0 :
                   !strcmp(token, "bg2-virtual") ? 1 : -1;
  if (virtual_bg >= 0)
    return ParseVirtualLine(room, virtual_bg, terrain, scoped, equals + 1, out_error);
  if (scoped) {
    if (out_error) *out_error = "terrain suffix only applies to tile edit keys";
    return false;
  }
  for (unsigned bg = 0; bg < 2; bg++) {
    const char *policy = bg ? "bg2-policy" : "bg1-policy";
    const char *band = bg ? "bg2-policy-band" : "bg1-policy-band";
    if ((!strcmp(token, policy) || !strcmp(token, band)) &&
        room->section != kDioramaLayerSection_Room &&
        room->section != kDioramaLayerSection_DeathHeimCompletion) {
      if (out_error) *out_error = "background policy belongs in a room scene section";
      return false;
    }
    if (!strcmp(token, policy) || !strcmp(token, band))
      return ParsePolicyLine(room, bg, !strcmp(token, band), equals + 1, out_error);
  }
  int plane = DioramaLayerOrder_PlaneFromToken(token);
  if (plane < 0 || plane >= kDioramaPlane_Count) {
    if (out_error) *out_error = "unknown plane";
    return false;
  }

  /* Start from whatever the room already holds so a second line for the same
   * plane refines rather than clobbers. */
  DioramaPlaneOverride edit = room->planes[plane];
  bool touched = false;
  const char *p = equals + 1;
  char word[64];
  while ((p = NextWord(p, word, sizeof(word))) != NULL) {
    if (!word[0]) break;
    char *colon = strchr(word, ':');
    if (!colon) {
      if (out_error) *out_error = "expected key:value";
      return false;
    }
    *colon = '\0';
    const char *value = colon + 1;
    if (!*value) {
      if (out_error) *out_error = "empty value";
      return false;
    }
    char *end = NULL;
    if (!strcmp(word, "order")) {
      long slot = strtol(value, &end, 10);
      if (end == value || (end && *end) || slot < 0 ||
          slot >= kDioramaPlane_Count * 4) {
        if (out_error) *out_error = "bad order";
        return false;
      }
      edit.order = (int)slot;
      edit.set_order = true;
      touched = true;
    } else if (!strcmp(word, "z")) {
      /* Bounded, unlike every earlier revision of this parser, which accepted
       * any float at all. The scene places the backdrop at 0.00 and the HUD at
       * 0.95, so a z outside 0..1 is not a deep layer -- it is a layer BEHIND
       * the camera. `z:3` at the tightest legal camera pose gives a clip w of
       * -0.23, Scene3D_ProjectWorldPoint rejects every vertex, BuildLayerMesh
       * returns with no geometry, and the layer VANISHES with no diagnostic. A
       * typo in a hand-edited file therefore looked like a renderer bug.
       *
       * The range is deliberately wider than the planes the game ships (0.00 ..
       * 0.95) so authoring slightly outside the existing spread stays possible;
       * it only excludes the values that cannot project. */
      if (!ParseBoundedFloat(value, -1.0, 2.0, &edit.z)) {
        if (out_error) *out_error = "bad z (-1..2)";
        return false;
      }
      edit.set_z = true;
      touched = true;
    } else if (!strcmp(word, "alpha")) {
      long a = strtol(value, &end, 10);
      if (end == value || (end && *end) || a < 0 ||
          a > kDioramaLayerAlphaOpaque) {
        if (out_error) *out_error = "bad alpha (0-255)";
        return false;
      }
      edit.alpha = (uint8_t)a;
      edit.set_alpha = true;
      touched = true;
    } else if (!strcmp(word, "source")) {
      int source = DioramaLayerOrder_SourceFromToken(value);
      if (plane != kDioramaPlane_Backdrop ||
          !DioramaLayerOrder_SourceIsValid(source)) {
        if (out_error) *out_error =
            "bad skybox source (backdrop captured/rom-GG-MM-bgN)";
        return false;
      }
      edit.source = (uint8_t)source;
      edit.set_source = true;
      touched = true;
    } else if (!strcmp(word, "transparent")) {
      if (plane != SR_PPU_OVERLAY_BG1 &&
          plane != SR_PPU_OVERLAY_BG2) {
        if (out_error) *out_error =
            "bad transparent fill (base BG1/BG2 only)";
        return false;
      }
      if (!strcmp(value, "off")) {
        edit.transparent_fill_kind = kDioramaTransparentFill_None;
        edit.transparent_fill_cgram = 0;
      } else if (!strcmp(value, "black")) {
        edit.transparent_fill_kind = kDioramaTransparentFill_Black;
        edit.transparent_fill_cgram = 0;
      } else if (!strncmp(value, "cgram-", 6) && strlen(value + 6) == 2) {
        long index = strtol(value + 6, &end, 16);
        if (end == value + 6 || (end && *end) || index < 0 || index > 0xff) {
          if (out_error) *out_error =
              "bad transparent fill (off, black or cgram-00..FF)";
          return false;
        }
        edit.transparent_fill_kind = kDioramaTransparentFill_Cgram;
        edit.transparent_fill_cgram = (uint8_t)index;
      } else {
        if (out_error) *out_error =
            "bad transparent fill (off, black or cgram-00..FF)";
        return false;
      }
      edit.set_transparent_fill = true;
      touched = true;
    } else if (!strcmp(word, "rake")) {
      /* Signed: a negative rake tilts the bottom edge AWAY, which is the right
       * shape for a ceiling. Bounded to one world unit so a typo cannot fling a
       * plane through the camera. */
      if (!ParseBoundedFloat(value, -1.0, 1.0, &edit.rake)) {
        if (out_error) *out_error = "bad rake (-1..1)";
        return false;
      }
      edit.set_rake = true;
      touched = true;
    } else if (!strcmp(word, "stack")) {
      /* Non-negative and same units as rake. Fills FORWARD (toward the camera),
       * matching thickness; a stack behind the plane would be hidden by it. */
      if (!ParseBoundedFloat(value, 0.0, 1.0, &edit.stack)) {
        if (out_error) *out_error = "bad stack (0..1)";
        return false;
      }
      edit.set_stack = true;
      touched = true;
    } else if (!strcmp(word, "bow")) {
      /* Signed like a rake, and the same range: a bow is a rake's curve, not a
       * different quantity. */
      if (!ParseBoundedFloat(value, -1.0, 1.0, &edit.bow)) {
        if (out_error) *out_error = "bad bow (-1..1)";
        return false;
      }
      edit.set_bow = true;
      touched = true;
    } else if (!strcmp(word, "voxel")) {
      if (!ParseBoundedFloat(value, 0.0, 1.0, &edit.voxel)) {
        if (out_error) *out_error = "bad voxel (0..1)";
        return false;
      }
      edit.set_voxel = true;
      touched = true;
    } else if (!strcmp(word, "slices")) {
      long slices = strtol(value, &end, 10);
      if (end == value || (end && *end) || slices < 2 ||
          slices > kDioramaVoxelMax) {
        if (out_error) *out_error = "bad slices (2..24)";
        return false;
      }
      edit.voxel_copies = (int)slices;
      edit.set_voxel_copies = true;
      touched = true;
    } else if (!strcmp(word, "density")) {
      /* Copies per unit depth. Upper bound is generous because the resolved count
       * is clamped anyway; this only rejects nonsense. */
      /* Not ParseBoundedFloat: density's lower bound is EXCLUSIVE (zero slices
       * per unit depth is not a density), and that helper's inclusive `>= lo`
       * would admit 0. The NaN case is still covered, because `!(v > 0.0)` is
       * true for NaN exactly as `!(v >= lo)` is. */
      double density = strtod(value, &end);
      if (end == value || (end && *end) || !(density > 0.0) ||
          !(density <= kManifestStackDensityMaximum)) {
        if (out_error) *out_error = "bad density (>0)";
        return false;
      }
      edit.stack_density = (float)density;
      edit.set_stack_density = true;
      touched = true;
    } else if (!strcmp(word, "dir")) {
      int dir = DioramaLayerOrder_StackDirectionFromToken(value);
      if (dir < 0) {
        if (out_error) *out_error = "bad dir (forward/backward/both)";
        return false;
      }
      edit.stack_direction = dir;
      edit.set_stack_direction = true;
      touched = true;
    } else if (!strcmp(word, "copies")) {
      long copies = strtol(value, &end, 10);
      if (end == value || (end && *end) || copies < 1 ||
          copies > kDioramaStackMax) {
        if (out_error) *out_error = "bad copies (1..8)";
        return false;
      }
      edit.stack_copies = (int)copies;
      edit.set_stack_copies = true;
      touched = true;
    } else if (!strcmp(word, "thick")) {
      /* Non-negative: a thickness extrudes the bottom edge FORWARD only (toward
       * the camera). For the other direction, author a negative rake instead --
       * they are different shapes, so this is not an arbitrary restriction. */
      if (!ParseBoundedFloat(value, 0.0, 1.0, &edit.thickness)) {
        if (out_error) *out_error = "bad thick (0..1)";
        return false;
      }
      edit.set_thickness = true;
      touched = true;
    } else {
      if (out_error) *out_error = "unknown key";
      return false;
    }
  }
  if (!touched) {
    if (out_error) *out_error = "no values";
    return false;
  }
  /* A line that authored alpha:0 means it; one that never mentioned alpha must
   * not leave a zeroed struct behind, which would render the plane invisible. */
  if (!edit.set_alpha && edit.alpha == 0)
    edit.alpha = kDioramaLayerAlphaOpaque;
  room->planes[plane] = edit;
  return true;
}

static void DioramaLayerOrder_FormatRoomBody(const DioramaRoomOverride *room,
                                             size_t *total_io, char *buffer,
                                             size_t size);

size_t DioramaLayerOrder_FormatRoom(const DioramaRoomOverride *room,
                                    char *buffer, size_t size) {
  if (!DioramaLayerOrder_RoomIsActive(room)) {
    if (buffer && size) buffer[0] = '\0';
    return 0;
  }
  size_t total = 0;
  DioramaLayerOrder_FormatRoomBody(room, &total, buffer, size);
  if (buffer && size) buffer[size - 1] = '\0';
  return total;
}

/* The body of FormatRoom, factored out so the merge can regenerate one room's
 * text into a running snprintf-style accumulator without a second copy of the
 * emit rules. Appends to `*total` and writes into `buffer`/`size` exactly as
 * FormatRoom does; caller owns the trailing NUL guarantee. */
static void DioramaLayerOrder_FormatRoomBody(const DioramaRoomOverride *room,
                                             size_t *total_io, char *buffer,
                                             size_t size) {
  size_t total = *total_io;
#define APPEND(...)                                                        \
  do {                                                                     \
    size_t remaining = (total < size) ? size - total : 0;                   \
    char *at = buffer ? buffer + (total < size ? total : size) : NULL;      \
    int wrote = snprintf(at, remaining, __VA_ARGS__);                       \
    if (wrote > 0) total += (size_t)wrote;                                  \
  } while (0)

  const char *section = DioramaLayerOrder_SectionToken(room->section);
  if (section)
    APPEND("[layers:%02X:%02X:%s]\n", room->map_group, room->map_number,
           section);
  else
    APPEND("[layers:%02X:%02X]\n", room->map_group, room->map_number);
  if (room->trunk.set) {
    const DioramaTrunkSettings *t=&room->trunk;
    APPEND("trunk = enabled:%u depth:%.6g recess:%.6g wrap:%.6g gust:%.6g frost:%.6g bark:%.6g\n",
        t->enabled,t->depth,t->recess,t->wrap,t->gust,t->frost,t->bark);
  }
  if (room->native_bloom.set) {
    const DioramaNativeBloom *b=&room->native_bloom;
    APPEND("native-bloom = strength:%.6g radius:%.6g threshold:%.6g saturation:%.6g contrast:%.6g "
           "light:%.6g receivers:%u dust:%.6g dust-scale:%.6g dust-speed:%u dust-blue:%06x "
           "dust-rose:%06x\n",
           b->strength, b->radius, b->threshold, b->saturation, b->contrast, b->light, b->receivers,
           b->dust, b->dust_scale, b->dust_speed, (unsigned)b->dust_blue, (unsigned)b->dust_rose);
  }
  if (room->scenery_grade.set) {
    const DioramaSceneryGrade *g=&room->scenery_grade;
    APPEND("scenery-grade = strength:%.6g saturation:%.6g shadows:%06x highlights:%06x\n",
        g->strength,g->saturation,(unsigned)g->shadows,(unsigned)g->highlights);
  }
  unsigned written_framing = 0;
  for (unsigned profile = 0; profile < kDioramaTerrainProfileCount; profile++) {
    if (!room->framing[profile].set || (written_framing & (1u << profile))) continue;
    unsigned mask = 0;
    for (unsigned other = profile; other < kDioramaTerrainProfileCount; other++)
      if (room->framing[other].set && room->framing[other].x == room->framing[profile].x &&
          room->framing[other].y == room->framing[profile].y) mask |= 1u << other;
    written_framing |= mask;
    APPEND("framing%s = x:%d y:%d\n", TerrainSuffix(mask),
           room->framing[profile].x, room->framing[profile].y);
  }
  for (unsigned bg = 0; bg < 2; bg++) {
    const DioramaBgPolicyOverride *p = &room->bg_policy[bg];
    if (!DioramaBgPolicy_IsAuthored(p)) continue;
    APPEND("bg%u-policy =", bg + 1);
    if (p->set_edge) APPEND(" edge:%s", kPolicyEdges[p->edge]);
    if (p->set_motion) APPEND(" motion:%s", kPolicyMotions[p->motion]);
    if (p->set_horizontal) {
      APPEND(" horizontal:%s", kPolicyExtents[p->horizontal.mode]);
      if (p->horizontal.mode == kActionBgExtent_Fixed)
        APPEND(" left:%u right:%u", p->horizontal.left, p->horizontal.right);
    }
    if (p->set_vertical) {
      APPEND(" vertical:%s", kPolicyExtents[p->vertical.mode]);
      if (p->vertical.mode == kActionBgExtent_Fixed)
        APPEND(" top:%u bottom:%u", p->vertical.top, p->vertical.bottom);
    }
    if (p->set_bands) APPEND(" bands:%u", p->band_count);
    APPEND("\n");
    for (unsigned i = 0; i < kActionBgMaxBands; i++) {
      if (!(p->band_mask & (1u << i))) continue;
      const ActionBgBand *b = &p->bands[i];
      APPEND("bg%u-policy-band = index:%u anchor:%s rows:%u,%u edge:%s motion:%s"
             " horizontal:%s", bg + 1, i, kPolicyAnchors[b->anchor], b->y0, b->y1,
             kPolicyEdges[b->edge], kPolicyMotions[b->motion],
             kPolicyExtents[b->horizontal_extent.mode]);
      if (b->horizontal_extent.mode == kActionBgExtent_Fixed)
        APPEND(" left:%u right:%u", b->horizontal_extent.left, b->horizontal_extent.right);
      APPEND("\n");
    }
  }
  /* Emit in table-token order, not plane-index order, so a diff between two
   * exports is stable and readable. */
  for (int i = 0; i < kPlaneTokenCount; i++) {
    int plane = kPlaneTokens[i].plane;
    const DioramaPlaneOverride *o = &room->planes[plane];
    if (!PlaneOverrideIsAuthored(o))
      continue;
    /* Emit only the authored knobs, so a re-import reproduces exactly this
     * override rather than pinning the two the author never touched. */
    APPEND("%s =", kPlaneTokens[i].token);
    if (o->set_order) APPEND(" order:%d", o->order);
    if (o->set_z) APPEND(" z:%.4g", (double)o->z);
    if (o->set_alpha) APPEND(" alpha:%u", (unsigned)o->alpha);
    if (o->set_source)
      APPEND(" source:%s", DioramaLayerOrder_SourceToken(o->source));
    if (o->set_transparent_fill) {
      if (o->transparent_fill_kind == kDioramaTransparentFill_Cgram)
        APPEND(" transparent:cgram-%02X",
               (unsigned)o->transparent_fill_cgram);
      else if (o->transparent_fill_kind == kDioramaTransparentFill_None)
        APPEND(" transparent:off");
      else
        APPEND(" transparent:black");
    }
    if (o->set_rake) APPEND(" rake:%.4g", (double)o->rake);
    if (o->set_bow) APPEND(" bow:%.4g", (double)o->bow);
    if (o->set_thickness) APPEND(" thick:%.4g", (double)o->thickness);
    if (o->set_stack) APPEND(" stack:%.4g", (double)o->stack);
    if (o->set_stack_copies) APPEND(" copies:%d", o->stack_copies);
    if (o->set_voxel) APPEND(" voxel:%.4g", (double)o->voxel);
    if (o->set_voxel_copies) APPEND(" slices:%d", o->voxel_copies);
    if (o->set_stack_density) APPEND(" density:%.4g", (double)o->stack_density);
    if (o->set_stack_direction)
      APPEND(" dir:%s", DioramaLayerOrder_StackDirectionToken(
                            o->stack_direction));
    APPEND("\n");
  }
  /* Virtual classification records follow the ordinary plane list. Geometry
   * is one line; sparse mappings are one short line each so the loader's
   * bounded 512-byte input buffer can never split a valid authored record. */
  for (int bg = 0; bg < 2; bg++) {
    const DioramaVirtualLayerOverride *v = &room->virtual_layers[bg];
    if (!DioramaLayerOrder_VirtualLayerIsAuthored(v)) continue;
    const char *token = bg == 0 ? "bg1-virtual" : "bg2-virtual";
    if (v->set_z || v->set_order || v->set_alpha) {
      APPEND("%s =", token);
      if (v->set_z) APPEND(" z:%.4g", (double)v->z);
      if (v->set_order) APPEND(" order:%d", v->order);
      if (v->set_alpha) APPEND(" alpha:%u", (unsigned)v->alpha);
      APPEND("\n");
    }
    for (int id = 0; id < 256; id++) {
      for (unsigned band = 0; band < kDioramaVirtualBandCount; band++) {
        unsigned mask = 0;
        for (unsigned profile = 0; profile < kDioramaTerrainProfileCount; profile++) {
          const uint8_t *set = profile ? v->regional_metatile_set[profile - 1] : v->metatile_set;
          const uint8_t *bands = profile
              ? v->regional_metatile_bands[profile - 1] : v->metatile_bands;
          if ((set[id >> 3] & (1u << (id & 7))) && bands[id] == band)
            mask |= 1u << profile;
        }
        if (mask) APPEND("%s%s = metatile:%02X band:%u\n", token, TerrainSuffix(mask), id, band);
      }
    }
    for (unsigned i = 0; i < v->cell_span_count; i++) {
      const DioramaVirtualCellSpan *span = &v->cell_spans[i];
      APPEND("%s%s = cells:%u,%u-%u,%u band:%u\n", token, TerrainSuffix(span->terrain_mask),
             (unsigned)span->x0, (unsigned)span->y0,
             (unsigned)span->x1, (unsigned)span->y1,
             (unsigned)span->band);
    }
  }
  for (unsigned bg = 0; bg < 2; bg++) {
    const DioramaPixelLayerOverride *layer = &room->pixel_layers[bg];
    for (unsigned i = 0; i < layer->count; i++) {
      const DioramaPixelEdit *edit = &layer->edits[i];
      APPEND("bg%u-pixels%s =", bg + 1, TerrainSuffix(edit->terrain_mask));
      if (edit->by_cell)
        APPEND(" cell:%d,%d", (int)edit->x, (int)edit->y);
      else APPEND(" metatile:%02X", (unsigned)edit->metatile);
      APPEND(" black:");
      for (unsigned row = 0; row < 16; row++)
        APPEND("%04X", (unsigned)edit->black[row]);
      bool transparent = false;
      for (unsigned row = 0; row < 16; row++)
        transparent |= edit->transparent[row] != 0;
      if (transparent) {
        APPEND(" transparent:");
        for (unsigned row = 0; row < 16; row++)
          APPEND("%04X", (unsigned)edit->transparent[row]);
      }
      APPEND("\n");
    }
  }
  for (unsigned bg = 0; bg < 2; bg++) {
    const DioramaStampLayerOverride *layer = &room->stamp_layers[bg];
    const DioramaMapBounds bounds[3] = {
      {layer->set_bounds, layer->x0, layer->y0, layer->x1, layer->y1},
      layer->regional_bounds[0], layer->regional_bounds[1]
    };
    unsigned written_bounds = 0;
    for (unsigned profile = 0; profile < kDioramaTerrainProfileCount; profile++) {
      const DioramaMapBounds *b = &bounds[profile];
      if (!b->set || (written_bounds & (1u << profile))) continue;
      unsigned mask = 0;
      for (unsigned other = profile; other < kDioramaTerrainProfileCount; other++) {
        const DioramaMapBounds *c = &bounds[other];
        if (c->set && b->x0 == c->x0 && b->y0 == c->y0 && b->x1 == c->x1 && b->y1 == c->y1)
          mask |= 1u << other;
      }
      written_bounds |= mask;
      APPEND("bg%u-map%s = bounds:%d,%d,%d,%d\n", bg + 1,
             TerrainSuffix(mask), b->x0, b->y0, b->x1, b->y1);
    }
    for (size_t i = 0; i < layer->count; i++) {
      const DioramaTileStamp *cell = &layer->cells[i];
      APPEND("bg%u-stamp%s = cell:%d,%d metatile:%02X words:",
             bg + 1, TerrainSuffix(cell->terrain_mask), cell->x, cell->y,
             cell->metatile);
      if (cell->blank) APPEND("blank");
      else APPEND("%04X,%04X,%04X,%04X", cell->words[0],
             cell->words[1], cell->words[2], cell->words[3]);
      APPEND(" bands:%u,%u,%u,%u\n", cell->bands & 3u,
             (cell->bands >> 2) & 3u, (cell->bands >> 4) & 3u,
             (cell->bands >> 6) & 3u);
    }
  }
  for (unsigned i = 0; i < room->voxel.cell_count && i < kDioramaVoxelCellMax; ++i) {
    const DioramaVoxelCell *cell = &room->voxel.cells[i];
    APPEND("voxel-cell%s = cell:%d,%d", TerrainSuffix(cell->terrain_mask), cell->x, cell->y);
    if (DioramaVoxelCell_Width(cell) != 1 || DioramaVoxelCell_Height(cell) != 1)
      APPEND(" size:%u,%u", DioramaVoxelCell_Width(cell), DioramaVoxelCell_Height(cell));
    if (!cell->fields) APPEND(" auto:1");
    if (cell->fields & kDioramaVoxelCell_Front) APPEND(" front:%.9g", (double)cell->front);
    if (cell->fields & kDioramaVoxelCell_Back) APPEND(" back:%.9g", (double)cell->back);
    if (cell->fields & kDioramaVoxelCell_Width) APPEND(" width:%.9g", (double)cell->width);
    if (cell->fields & kDioramaVoxelCell_Offset) APPEND(" offset:%.9g", (double)cell->offset_x);
    if (cell->fields & kDioramaVoxelCell_Backing) {
      static const char *const names[] = {"auto", "none", "fill", "replace"};
      APPEND(" backing:%s", names[cell->backing < 4 ? cell->backing : 0]);
    }
    const DioramaVoxelArtField *art_fields = DioramaVoxelCell_ArtFields();
    for (uint32_t flag = kDioramaVoxelCell_BackArt; flag <= kDioramaVoxelCell_BottomArt;
         flag <<= 1) {
      if (!(cell->fields & flag)) continue;
      for (unsigned j = 0; j < kDioramaVoxelArtSlotCount; ++j) {
        const DioramaVoxelArtField *field = &art_fields[j];
        if (field->flag != flag) continue;
        const DioramaVoxelArt *art = DioramaVoxelCell_Art(cell, field);
        APPEND(" %s:", field->token);
        if (!art->set) APPEND("auto");
        else APPEND("%u,%04X,%04X,%04X,%04X,%u,%u,%u", art->bg,
            art->words[0], art->words[1], art->words[2], art->words[3], art->x, art->y, art->size);
        break;
      }
    }
    if (cell->fields & kDioramaVoxelCell_Faces) {
      APPEND(" faces:");
      if (!cell->faces) APPEND("none");
      else if (cell->faces == kDioramaVoxelFaceMask_All) APPEND("all");
      else {
        static const char *const names[] = {"front", "back", "top", "bottom", "left", "right"};
        bool first = true;
        for (unsigned j = 0; j < 6; ++j) if (cell->faces & (1u << j)) {
            APPEND("%s%s", first ? "" : "+", names[j]);
            first = false;
        }
      }
    }
    if (cell->fields & kDioramaVoxelCell_Shape) {
      static const char *const names[] = {"box", "taper", "curve"};
      APPEND(" shape:%s", names[cell->shape < 3 ? cell->shape : 0]);
      if (cell->shape != kDioramaVoxelShape_Box)
        APPEND(" shape-span:%d,%u", cell->shape_y, cell->shape_h);
    }
    if (cell->fields & kDioramaVoxelCell_FrontEnd)
      APPEND(" front-end:%.9g", (double)cell->front_end);
    if (cell->fields & kDioramaVoxelCell_BackEnd) APPEND(" back-end:%.9g", (double)cell->back_end);
    if (cell->fields & kDioramaVoxelCell_Bend)
      APPEND(" bend:%c,%d,%d,%.9g,%.9g,%.9g", cell->bend.axis == kDioramaVoxelBend_X ? 'x' : 'y',
             cell->bend.anchor, cell->bend.tip, (double)cell->bend.dx, (double)cell->bend.dy,
             (double)cell->bend.dz);
    if (cell->fields & kDioramaVoxelCell_Transform)
      APPEND(" transform:%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g",
          (double)cell->transform.px, (double)cell->transform.py, (double)cell->transform.pz,
          (double)cell->transform.dx, (double)cell->transform.dy, (double)cell->transform.dz,
          (double)cell->transform.sx, (double)cell->transform.sy, (double)cell->transform.sz);
    APPEND("\n");
  }
  for (unsigned i = 0; i < room->voxel.object_count && i < kDioramaVoxelObjectMax; ++i) {
    const DioramaVoxelObject *object = &room->voxel.objects[i];
    APPEND("voxel-object%s = source:%04X", TerrainSuffix(object->terrain_mask), object->source);
    if (object->selector_fields & kDioramaVoxelObject_Parent)
      APPEND(" parent:%04X", object->parent);
    if (object->selector_fields & kDioramaVoxelObject_Animation)
      APPEND(" animation:%04X", object->animation);
    if (object->fields & kDioramaVoxelObject_Mode) {
      static const char *const names[] = {"auto", "flat", "extruded"};
      APPEND(" mode:%s", names[object->mode < 3 ? object->mode : 0]);
    }
    if (object->fields & kDioramaVoxelObject_Offset) APPEND(" offset:%.9g", (double)object->offset);
    if (object->fields & kDioramaVoxelObject_Thickness)
      APPEND(" thickness:%.9g", (double)object->thickness);
    if (object->fields & kDioramaVoxelObject_Width)
      APPEND(" width:%.9g", (double)object->width_scale);
    APPEND("\n");
  }

#undef APPEND
  *total_io = total;
}

/* True when the line, once leading space and any trailing `;`/`#` comment are
 * removed, still has non-header content -- i.e. it is a plane-override line, the
 * kind FormatRoomBody regenerates. Blank lines and comment-only lines return
 * false: those are the user's, and the merge passes them through even inside a
 * managed section, so a comment written next to a room survives the save. */
static bool MergeLineIsPlaneBody(const char *line) {
  const char *at = line;
  while (*at == ' ' || *at == '\t') at++;
  if (*at == '\0' || *at == '\n' || *at == '\r') return false;  /* blank */
  if (*at == ';' || *at == '#') return false;                   /* comment */
  if (*at == '[') return false;                                 /* a section */
  /* Something is here before any comment marker: a plane line. */
  return true;
}

/* Is `line` (a raw file line, possibly with leading space and a trailing
 * newline) a section header "[...]"? If so and it is one of ours, report the
 * room. Mirrors the loader's own header handling in diorama.c so the merge
 * splits the file on exactly the sections the loader would recognise. */
static bool MergeLineIsSection(const char *line, bool *is_ours,
                               uint8_t *group, uint8_t *map,
                               uint8_t *section) {
  *is_ours = false;
  const char *at = line;
  while (*at == ' ' || *at == '\t') at++;
  if (*at != '[') return false;
  const char *close = strchr(at, ']');
  if (!close) return true;   /* a malformed header, but still a section line */
  char inner[64];
  size_t n = 0;
  for (const char *p = at + 1; p < close && n + 1 < sizeof(inner); p++)
    inner[n++] = *p;
  inner[n] = '\0';
  uint8_t g = 0, m = 0, s = kDioramaLayerSection_Room;
  if (DioramaLayerOrder_ParseScopedSection(inner, &g, &m, &s)) {
    *is_ours = true;
    if (group) *group = g;
    if (map) *map = m;
    if (section) *section = s;
  }
  return true;
}

size_t DioramaLayerOrder_MergeManifest(const DioramaLayerOrderTable *table,
                                       const char *existing,
                                       const char *default_preamble,
                                       char *buffer, size_t size) {
  size_t total = 0;
#define OUT(...)                                                            \
  do {                                                                      \
    size_t remaining = (total < size) ? size - total : 0;                    \
    char *at = buffer ? buffer + (total < size ? total : size) : NULL;       \
    int wrote = snprintf(at, remaining, __VA_ARGS__);                        \
    if (wrote > 0) total += (size_t)wrote;                                   \
  } while (0)
#define OUT_TEXT(str)                                                       \
  do {                                                                      \
    size_t len = strlen(str);                                               \
    if (buffer && total < size) {                                           \
      size_t room_left = size - total;                                      \
      size_t copy = len < room_left ? len : (room_left ? room_left - 1 : 0); \
      memcpy(buffer + total, (str), copy);                                  \
    }                                                                       \
    total += len;                                                           \
  } while (0)

  if (existing == NULL) existing = "";

  /* Tracks which managed rooms have been written, so an active room with no
   * section in the file can be appended once at the end. Sized to the table's
   * own capacity; a room index maps 1:1. */
  bool written[kDioramaRoomOverrideMax];
  memset(written, 0, sizeof(written));

  /* A genuinely new file gets the shipped preamble; an existing one keeps whatever
   * it already has. The test is simply "did the walk below emit anything" -- see
   * the branch after it. */
  bool wrote_any_line = false;

  const char *cursor = existing;
  bool skipping_managed_body = false;
  while (*cursor) {
    const char *newline = strchr(cursor, '\n');
    size_t line_len = newline ? (size_t)(newline - cursor) + 1
                              : strlen(cursor);
    /* Copy the line into a small scratch buffer for inspection; long lines are
     * still emitted in full, only the classification uses the prefix. */
    char probe[128];
    size_t probe_len = line_len < sizeof(probe) - 1 ? line_len : sizeof(probe) - 1;
    memcpy(probe, cursor, probe_len);
    probe[probe_len] = '\0';

    bool is_ours = false;
    uint8_t group = 0, map = 0, section = kDioramaLayerSection_Room;
    if (MergeLineIsSection(probe, &is_ours, &group, &map, &section)) {
      const DioramaRoomOverride *managed = DioramaLayerOrder_FindSection(
          table, group, map, section);
      if (is_ours && managed &&
          DioramaLayerOrder_RoomIsActive(
              managed)) {
        /* A section we manage and the table still marks active: regenerate its
         * body here, then skip the file's old body until the next section. */
        const DioramaRoomOverride *room = managed;
        /* Preserve any inline comment the user put ON the header line
         * ("[layers:01:02]  ; Fillmore act 2"). FormatRoomBody re-emits the header
         * bare, so without this the label is silently dropped -- a small loss, but
         * the same class as everything else this merge exists to prevent. Emitted
         * as its own line before the regenerated body, since the body must start
         * with the canonical header. */
        {
          const char *marker = NULL;
          for (const char *scan = probe; *scan; scan++) {
            if (*scan == ']') { marker = scan + 1; break; }
          }
          if (marker) {
            while (*marker == ' ' || *marker == '\t') marker++;
            if (*marker == ';' || *marker == '#') {
              char note[128];
              size_t note_len = 0;
              for (; marker[note_len] && marker[note_len] != '\n' &&
                     marker[note_len] != '\r' && note_len + 1 < sizeof(note);
                   note_len++)
                note[note_len] = marker[note_len];
              note[note_len] = '\0';
              if (note[0]) OUT("%s\n", note);
            }
          }
        }
        DioramaLayerOrder_FormatRoomBody(room, &total, buffer, size);
        wrote_any_line = true;
        skipping_managed_body = true;
        /* Mark it written so it is not appended again below. */
        for (int i = 0; i < table->count; i++)
          if (table->rooms[i] == room) { written[i] = true; break; }
        cursor += line_len;
        continue;
      }
      /* A section of OURS that the table no longer marks active is a room the
       * editor RESET. Its header and comments pass through, but its plane lines
       * must be dropped -- otherwise "Reset room" does not persist: the stale
       * overrides stay in the file and the next load makes the room active again,
       * silently undoing the reset the user asked for. Emptying the section rather
       * than deleting it keeps any comments they wrote around it.
       *
       * A FOREIGN section (not ours at all) is passed through whole, bodies
       * included -- we do not own it and must not touch it. */
      if (is_ours) {
        skipping_managed_body = true;   /* drop this reset room's plane lines */
      } else {
        skipping_managed_body = false;
      }
    } else if (skipping_managed_body && MergeLineIsPlaneBody(probe)) {
      /* A plane line under a managed section we just regenerated: drop it, since
       * FormatRoomBody already emitted the current planes.
       *
       * The skip is NOT cleared by a comment or blank line, only by the next
       * SECTION header. An earlier revision cleared it on the first non-plane
       * line, which let every plane line AFTER a mid-body comment survive -- and
       * because ParseLine refines rather than clobbers, the loader then applied
       * those stale lines over the regenerated ones, silently reverting the edit.
       * A plane the user CLEARED came back. Comments and blanks still pass
       * through untouched (they fall to the verbatim copy below); the difference
       * is that they no longer end the skip. */
      cursor += line_len;
      continue;
    }

    /* Pass the line through verbatim. */
    if (buffer && total < size) {
      size_t room_left = size - total;
      size_t copy = line_len < room_left ? line_len : room_left - 1;
      memcpy(buffer + total, cursor, copy);
    }
    total += line_len;
    wrote_any_line = true;
    cursor += line_len;
  }

  /* Seed the shipped preamble only when the input is empty. An existing file,
   * even one with no managed section, must keep its own preamble unchanged. */
  if (!wrote_any_line && default_preamble && default_preamble[0]) {
    total = 0;
    OUT_TEXT(default_preamble);
    for (int i = 0; i < table->count; i++) {
      const DioramaRoomOverride *room = table->rooms[i];
      if (!DioramaLayerOrder_RoomIsActive(room)) continue;
      DioramaLayerOrder_FormatRoomBody(room, &total, buffer, size);
      OUT("\n");
      written[i] = true;
    }
    if (buffer && size) buffer[size - 1] = '\0';
    return total;
  }

  /* Append any active room that had no section in the file. A blank line before
   * each keeps them readable against whatever preceded. */
  for (int i = 0; i < table->count; i++) {
    const DioramaRoomOverride *room = table->rooms[i];
    if (written[i] || !DioramaLayerOrder_RoomIsActive(room)) continue;
    /* Separate from prior content with a blank line, unless the file is empty. */
    if (total > 0) OUT("\n");
    DioramaLayerOrder_FormatRoomBody(room, &total, buffer, size);
  }

#undef OUT
#undef OUT_TEXT
  if (buffer && size) buffer[size - 1] = '\0';
  return total;
}
