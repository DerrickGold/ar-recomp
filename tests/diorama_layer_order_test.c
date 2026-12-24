/* Per-room diorama layer overrides (F3/F4 from the 2026-07-26 handback).
 *
 * The load-bearing assertions here are:
 *   1. NO-OP: with no override, Resolve returns the defaults verbatim IN ORDER.
 *      If that ever breaks, every unedited room in the game changes.
 *   2. AN ORDER-ONLY EDIT MOVES ONLY WHAT IT NAMES. Paint order is an explicit
 *      key that defaults to the plane's built-in slot -- NOT a sort by z. The
 *      two disagree (Bg2Hi z=0.21 paints after Bg1 z=0.50), so sorting by
 *      z would reshuffle planes for an edit that changed nothing.
 *   3. ORDER AND Z ARE INDEPENDENT: z feeds depth-of-field
 *      (DofRadiusForLayer), so reordering must not silently
 *      refocus a layer.
 *   4. STABILITY: planes with equal keys keep built-in order, or the four OBJ
 *      priority planes would reshuffle against each other.
 */
#include "diorama_layer_order.h"

#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int s_failures;

#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                       \
      s_failures++;                                                                                \
    }                                                                                              \
  } while (0)

/* A stand-in for diorama.c's kDioramaLayers, in its real order and with its
 * real z values. Keeping the real numbers means a test
 * failure maps directly onto what the game would do. */
static const DioramaResolvedLayer kDefaults[] = {
    {kDioramaPlane_Backdrop, 0.00f, 255}, {SR_PPU_OVERLAY_OBJ, 0.51f, 255},
    {kDioramaPlane_Obj1, 0.51f, 255},     {kDioramaPlane_Bg2Far, 0.05f, 255},
    {SR_PPU_OVERLAY_BG2, 0.20f, 255},     {kDioramaPlane_Bg1Far, 0.35f, 255},
    {SR_PPU_OVERLAY_BG1, 0.50f, 255},     {kDioramaPlane_Obj2, 0.51f, 255},
    {kDioramaPlane_Bg2Hi, 0.21f, 255},    {kDioramaPlane_Bg1Hi, 0.51f, 255},
    {kDioramaPlane_Obj3, 0.52f, 255},     {SR_PPU_OVERLAY_BG3, 0.95f, 255},
};
static const int kDefaultCount = (int)(sizeof(kDefaults) / sizeof(kDefaults[0]));

/* THE no-op guarantee: an empty table must not perturb anything. */
static void TestNoOverrideIsIdentity(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaResolvedLayer out[16];
  int n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  CHECK(n == kDefaultCount);
  for (int i = 0; i < n; i++) {
    CHECK(out[i].plane == kDefaults[i].plane);
    CHECK(out[i].z == kDefaults[i].z);
    CHECK(out[i].alpha == 255);
  }
}

/* A room authored for a DIFFERENT room must not leak. */
static void TestOverrideIsScopedToItsRoom(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  CHECK(room != NULL);
  room->planes[SR_PPU_OVERLAY_BG1].set_order = true;
  room->planes[SR_PPU_OVERLAY_BG1].order = 0;

  /* Same group, different room ($19 differs) — must be untouched. */
  DioramaResolvedLayer out[16];
  int n = DioramaLayerOrder_Resolve(&table, 0x01, 0x03, kDefaults, kDefaultCount, out, 16);
  CHECK(n == kDefaultCount);
  for (int i = 0; i < n; i++)
    CHECK(out[i].plane == kDefaults[i].plane);
  DioramaLayerOrder_ClearTable(&table);
}

/* Fillmore Act 2's case: get the water plane painting in FRONT of the rock
 * path. */
static void TestOrderEditReordersPaint(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  CHECK(room != NULL);
  /* Push BG2 (built-in slot 3) past BG1 (built-in slot 4) by authoring an
   * explicit paint slot. Note this does NOT touch z, so depth-of-field is
   * unaffected -- which is the whole reason order and z are separate keys. */
  room->planes[SR_PPU_OVERLAY_BG2].set_order = true;
  room->planes[SR_PPU_OVERLAY_BG2].order = 5;

  DioramaResolvedLayer out[16];
  int n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  CHECK(n == kDefaultCount);

  int bg2_at = -1, bg1_at = -1;
  for (int i = 0; i < n; i++) {
    if (out[i].plane == SR_PPU_OVERLAY_BG2) bg2_at = i;
    if (out[i].plane == SR_PPU_OVERLAY_BG1) bg1_at = i;
  }
  CHECK(bg2_at >= 0 && bg1_at >= 0);
  /* The whole point: BG2 now paints AFTER BG1, i.e. in front of it. */
  CHECK(bg2_at > bg1_at);
  /* z is untouched by an order-only edit: BG2 keeps its default 0.20, so its
   * DOF blur is unchanged. */
  CHECK(out[bg2_at].z == 0.20f);
  DioramaLayerOrder_ClearTable(&table);
}

/* Planes the override does not name must keep their built-in relative order.
 * The four OBJ planes reshuffling would change sprite priority interleave the
 * defaults already get right. */
static void TestSortIsStableForUnnamedPlanes(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x07, 0x02);
  CHECK(room != NULL);
  /* Any single edit activates the room and therefore the sort. */
  room->planes[kDioramaPlane_Backdrop].set_order = true;
  room->planes[kDioramaPlane_Backdrop].order = 0;

  DioramaResolvedLayer out[16];
  int n = DioramaLayerOrder_Resolve(&table, 0x07, 0x02, kDefaults, kDefaultCount, out, 16);
  /* Among the z==0.51 group, built-in order is Obj0, Obj1, Obj2, Bg1Hi. */
  int seen[4], k = 0;
  for (int i = 0; i < n && k < 4; i++) {
    if (out[i].z != 0.51f) continue;
    seen[k++] = out[i].plane;
  }
  CHECK(k == 4);
  CHECK(seen[0] == SR_PPU_OVERLAY_OBJ);
  CHECK(seen[1] == kDioramaPlane_Obj1);
  CHECK(seen[2] == kDioramaPlane_Obj2);
  CHECK(seen[3] == kDioramaPlane_Bg1Hi);
  DioramaLayerOrder_ClearTable(&table);
}

/* THE regression this design exists for. An edit that authors only z or only
 * alpha -- or authors an order equal to the built-in slot -- must leave the
 * paint sequence byte-identical. The previous revision sorted by ascending z
 * whenever a room was active, which moved FIVE planes for a no-op edit because
 * z and paint order disagree in the defaults (Bg2Hi z=0.21 paints after Bg1
 * z=0.50). */
static void TestNonOrderEditDoesNotReorder(void) {
  const struct {
    const char *what;
    int plane;
    bool z, alpha;
  } cases[] = {
      {"z only", SR_PPU_OVERLAY_BG2, true, false},
      {"alpha only", SR_PPU_OVERLAY_BG1, false, true},
      {"both", kDioramaPlane_Bg2Hi, true, true},
  };
  for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
    DioramaLayerOrderTable table;
    memset(&table, 0, sizeof(table));
    DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
    DioramaPlaneOverride *o = &room->planes[cases[c].plane];
    if (cases[c].z) {
      o->set_z = true;
      o->z = 0.33f;
    }
    if (cases[c].alpha) {
      o->set_alpha = true;
      o->alpha = 200;
    }

    DioramaResolvedLayer out[16];
    int n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
    CHECK(n == kDefaultCount);
    for (int i = 0; i < n; i++) {
      if (out[i].plane == kDefaults[i].plane) continue;
      printf("FAIL %s reordered slot %d: got %s\n", cases[c].what, i,
             DioramaLayerOrder_PlaneToken(out[i].plane));
      s_failures++;
    }
    DioramaLayerOrder_ClearTable(&table);
  }

  /* An order authored to the plane's OWN built-in slot is also a no-op. */
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  room->planes[SR_PPU_OVERLAY_BG2].set_order = true;
  room->planes[SR_PPU_OVERLAY_BG2].order = 3; /* its built-in slot */
  DioramaResolvedLayer out[16];
  int n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  for (int i = 0; i < n; i++)
    CHECK(out[i].plane == kDefaults[i].plane);
  DioramaLayerOrder_ClearTable(&table);
}

/* Alpha must reach the output, and an un-authored plane stays opaque. */
static void TestAlphaOverride(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  room->planes[SR_PPU_OVERLAY_BG2].set_alpha = true;
  room->planes[SR_PPU_OVERLAY_BG2].alpha = 128;

  DioramaResolvedLayer out[16];
  int n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  for (int i = 0; i < n; i++) {
    if (out[i].plane == SR_PPU_OVERLAY_BG2)
      CHECK(out[i].alpha == 128);
    else
      CHECK(out[i].alpha == 255);
  }
  DioramaLayerOrder_ClearTable(&table);
}

/* Reset must be a true undo: the room becomes inactive and Resolve returns to
 * the identity path, including the original table ORDER. */
static void TestResetRoomRestoresDefaults(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  room->planes[SR_PPU_OVERLAY_BG2].set_order = true;
  room->planes[SR_PPU_OVERLAY_BG2].order = 9;
  CHECK(DioramaLayerOrder_RoomIsActive(DioramaLayerOrder_Find(&table, 0x01, 0x02)));

  DioramaLayerOrder_ResetRoom(&table, 0x01, 0x02);
  CHECK(DioramaLayerOrder_Find(&table, 0x01, 0x02) == NULL);

  DioramaResolvedLayer out[16];
  int n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  for (int i = 0; i < n; i++)
    CHECK(out[i].plane == kDefaults[i].plane);
  DioramaLayerOrder_ClearTable(&table);
}

/* A reset slot must be recycled rather than leaking table capacity. */
static void TestResetSlotIsRecycled(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *a = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x01);
  a->planes[SR_PPU_OVERLAY_BG1].set_order = true;
  int after_first = table.count;
  DioramaLayerOrder_ResetRoom(&table, 0x01, 0x01);
  DioramaRoomOverride *b = DioramaLayerOrder_FindOrAdd(&table, 0x02, 0x02);
  CHECK(b != NULL);
  CHECK(table.count == after_first); /* reused, did not grow */
  CHECK(b->map_group == 0x02 && b->map_number == 0x02);
  /* And the recycled slot carries none of the old room's edits. */
  CHECK(!b->planes[SR_PPU_OVERLAY_BG1].set_order);
  DioramaLayerOrder_ClearTable(&table);
}

static void TestSectionParsing(void) {
  uint8_t group = 0, map = 0, section = 0xFF;
  CHECK(DioramaLayerOrder_ParseSection("layers:01:02", &group, &map));
  CHECK(group == 0x01 && map == 0x02);
  /* Hex, because these are the WRAM bytes as everything else prints them. */
  CHECK(DioramaLayerOrder_ParseSection("layers:07:08", &group, &map));
  CHECK(group == 0x07 && map == 0x08);
  CHECK(DioramaLayerOrder_ParseSection("layers:0A:FF", &group, &map));
  CHECK(group == 0x0A && map == 0xFF);
  /* Not ours, or malformed. */
  CHECK(!DioramaLayerOrder_ParseSection("replace:bg1", &group, &map));
  CHECK(!DioramaLayerOrder_ParseSection("layers:01", &group, &map));
  CHECK(!DioramaLayerOrder_ParseSection("layers:01:02:03", &group, &map));
  CHECK(!DioramaLayerOrder_ParseSection("layers::", &group, &map));
  CHECK(!DioramaLayerOrder_ParseSection("", &group, &map));

  CHECK(DioramaLayerOrder_ParseScopedSection("layers:04:02:waterfall", &group, &map, &section));
  CHECK(group == 0x04 && map == 0x02);
  CHECK(section == kDioramaLayerSection_AitosWaterfall);
  CHECK(!DioramaLayerOrder_ParseScopedSection("layers:04:02:unknown", &group, &map, &section));
  /* The legacy parser intentionally addresses only the base room. */
  CHECK(!DioramaLayerOrder_ParseSection("layers:04:02:waterfall", &group, &map));
}

static void TestScopedSourceInheritsBaseRoom(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *base = DioramaLayerOrder_FindOrAdd(&table, 0x04, 0x02);
  DioramaRoomOverride *waterfall =
      DioramaLayerOrder_FindOrAddSection(&table, 0x04, 0x02, kDioramaLayerSection_AitosWaterfall);
  CHECK(base != NULL && waterfall != NULL);
  if (!base || !waterfall) return;

  base->planes[SR_PPU_OVERLAY_BG1].set_z = true;
  base->planes[SR_PPU_OVERLAY_BG1].z = 0.63f;
  waterfall->planes[kDioramaPlane_Backdrop].set_source = true;
  waterfall->planes[kDioramaPlane_Backdrop].source = kDioramaLayerSource_AitosSky;
  /* The Backdrop plane may be hidden while its source still drives the
   * independently drawn skybox. */
  waterfall->planes[kDioramaPlane_Backdrop].set_alpha = true;
  waterfall->planes[kDioramaPlane_Backdrop].alpha = 0;

  DioramaResolvedLayer out[16];
  int n = DioramaLayerOrder_ResolveSection(&table, 0x04, 0x02, kDioramaLayerSection_AitosWaterfall,
                                           kDefaults, kDefaultCount, out, 16);
  bool saw_bg1 = false, saw_backdrop = false;
  for (int i = 0; i < n; i++) {
    if (out[i].plane == SR_PPU_OVERLAY_BG1) {
      saw_bg1 = true;
      CHECK(out[i].z == 0.63f); /* inherited from base room */
    }
    if (out[i].plane == kDioramaPlane_Backdrop) {
      saw_backdrop = true;
      CHECK(out[i].source == kDioramaLayerSource_AitosSky);
      CHECK(out[i].alpha == 0);
    }
  }
  CHECK(saw_bg1 && saw_backdrop);
  CHECK(DioramaLayerOrder_SkyboxSource(out, n) == kDioramaLayerSource_AitosSky);

  /* Outside the positively identified section, only the base applies. */
  n = DioramaLayerOrder_Resolve(&table, 0x04, 0x02, kDefaults, kDefaultCount, out, 16);
  for (int i = 0; i < n; i++)
    if (out[i].plane == kDioramaPlane_Backdrop)
      CHECK(out[i].source == kDioramaLayerSource_Captured);
  CHECK(DioramaLayerOrder_SkyboxSource(out, n) == kDioramaLayerSource_Captured);
  CHECK(DioramaLayerOrder_SkyboxSource(NULL, n) == kDioramaLayerSource_Captured);

  char text[256];
  CHECK(DioramaLayerOrder_FormatRoom(waterfall, text, sizeof(text)) > 0);
  CHECK(strstr(text, "[layers:04:02:waterfall]") != NULL);
  CHECK(strstr(text, "source:rom-04-01-bg2") != NULL);
  DioramaLayerOrder_ClearTable(&table);
}

static void TestRomSourceCatalogue(void) {
  CHECK(DioramaLayerOrder_ActionBgSource(0x04, 0x01, 2) == kDioramaLayerSource_AitosSky);
  CHECK(DioramaLayerOrder_SourceFromToken("aitos-sky") ==
        kDioramaLayerSource_AitosSky); /* compatibility alias */
  CHECK(DioramaLayerOrder_SourceFromToken("rom-04-01-bg2") == kDioramaLayerSource_AitosSky);
  CHECK(!strcmp(DioramaLayerOrder_SourceToken(kDioramaLayerSource_AitosSky), "rom-04-01-bg2"));

  uint8_t group = 0, map = 0, bg = 0;
  const int northwall = DioramaLayerOrder_ActionBgSource(0x06, 0x08, 1);
  CHECK(DioramaLayerOrder_DecodeActionBgSource(northwall, &group, &map, &bg));
  CHECK(group == 0x06 && map == 0x08 && bg == 1);
  CHECK(DioramaLayerOrder_ActionBgSource(0x01, 0x05, 1) < 0);
  CHECK(DioramaLayerOrder_ActionBgSource(0x04, 0x01, 3) < 0);
  CHECK(DioramaLayerOrder_SourceFromToken("rom-01-05-bg1") < 0);

  int source = kDioramaLayerSource_Captured;
  int valid = 1;
  for (;;) {
    source = DioramaLayerOrder_NextSource(source, +1);
    if (source == kDioramaLayerSource_Captured) break;
    CHECK(DioramaLayerOrder_SourceIsValid(source));
    valid++;
    CHECK(valid < kDioramaLayerSource_Count);
  }
  CHECK(valid == (4 + 8 + 6 + 7 + 8 + 8 + 8) * 2 + 1);
  CHECK(DioramaLayerOrder_NextSource(kDioramaLayerSource_Captured, -1) ==
        DioramaLayerOrder_ActionBgSource(0x07, 0x08, 2));
}

static void TestLineParsing(void) {
  DioramaRoomOverride room;
  memset(&room, 0, sizeof(room));
  const char *error = NULL;

  CHECK(DioramaLayerOrder_ParseLine(&room, "bg2 = z:0.9 alpha:128", &error));
  CHECK(room.planes[SR_PPU_OVERLAY_BG2].set_z);
  CHECK(room.planes[SR_PPU_OVERLAY_BG2].set_alpha);
  CHECK(room.planes[SR_PPU_OVERLAY_BG2].z == 0.9f);
  CHECK(room.planes[SR_PPU_OVERLAY_BG2].alpha == 128);
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg2 = transparent:black", &error));
  CHECK(room.planes[SR_PPU_OVERLAY_BG2].set_transparent_fill);
  CHECK(room.planes[SR_PPU_OVERLAY_BG2].transparent_fill_kind == kDioramaTransparentFill_Black);
  room.used = true;
  room.map_group = 4;
  room.map_number = 5;
  char transparent_text[256];
  CHECK(DioramaLayerOrder_FormatRoom(&room, transparent_text, sizeof(transparent_text)) > 0);
  CHECK(strstr(transparent_text, "bg2 = z:0.9 alpha:128 transparent:black") != NULL);
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg1 = transparent:cgram-2A", &error));
  CHECK(room.planes[SR_PPU_OVERLAY_BG1].set_transparent_fill);
  CHECK(room.planes[SR_PPU_OVERLAY_BG1].transparent_fill_kind == kDioramaTransparentFill_Cgram);
  CHECK(room.planes[SR_PPU_OVERLAY_BG1].transparent_fill_cgram == 0x2a);
  CHECK(DioramaLayerOrder_FormatRoom(&room, transparent_text, sizeof(transparent_text)) > 0);
  CHECK(strstr(transparent_text, "bg1 = transparent:cgram-2A") != NULL);
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg2 = transparent:off", &error));
  CHECK(room.planes[SR_PPU_OVERLAY_BG2].set_transparent_fill);
  CHECK(room.planes[SR_PPU_OVERLAY_BG2].transparent_fill_kind == kDioramaTransparentFill_None);
  CHECK(DioramaLayerOrder_FormatRoom(&room, transparent_text, sizeof(transparent_text)) > 0);
  CHECK(strstr(transparent_text, "bg2 = z:0.9 alpha:128 transparent:off") != NULL);

  /* z only: alpha must default to opaque, NOT to 0 (invisible). */
  memset(&room, 0, sizeof(room));
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg1 = z:0.55", &error));
  CHECK(room.planes[SR_PPU_OVERLAY_BG1].alpha == 255);

  /* Whitespace tolerance and the band planes. */
  memset(&room, 0, sizeof(room));
  CHECK(DioramaLayerOrder_ParseLine(&room, "  bg2hi   =   z:0.21  ", &error));
  CHECK(room.planes[kDioramaPlane_Bg2Hi].set_z);

  /* A second line for the same plane refines rather than clobbers. */
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg2hi = alpha:64", &error));
  CHECK(room.planes[kDioramaPlane_Bg2Hi].z == 0.21f);
  CHECK(room.planes[kDioramaPlane_Bg2Hi].alpha == 64);

  memset(&room, 0, sizeof(room));
  CHECK(DioramaLayerOrder_ParseLine(&room, "backdrop = source:aitos-sky", &error));
  CHECK(room.planes[kDioramaPlane_Backdrop].set_source);
  CHECK(room.planes[kDioramaPlane_Backdrop].source == kDioramaLayerSource_AitosSky);
  memset(&room, 0, sizeof(room));
  CHECK(DioramaLayerOrder_ParseLine(&room, "backdrop = source:rom-06-08-bg1 alpha:0", &error));
  CHECK(room.planes[kDioramaPlane_Backdrop].source ==
        DioramaLayerOrder_ActionBgSource(0x06, 0x08, 1));
  CHECK(room.planes[kDioramaPlane_Backdrop].set_alpha);
  CHECK(room.planes[kDioramaPlane_Backdrop].alpha == 0);

  /* Rejections, each with a reason for the log. */
  const char *cases[] = {
      "nosuchplane = z:0.5",
      "bg1 z:0.5", /* no '=' */
      "bg1 = ",    /* no values */
      "bg1 = z",   /* no colon */
      "bg1 = z:",  /* empty value */
      "bg1 = z:abc",
      "bg1 = alpha:999",
      "bg1 = alpha:-1",
      "bg1 = source:aitos-sky",
      "bg2hi = transparent:black",
      "bg2 = transparent:red",
      "bg2 = transparent:cgram-0",
      "bg2 = transparent:cgram-XYZ",
      "backdrop = source:unknown",
      "backdrop = source:rom-01-05-bg1", /* Fillmore has no map 5 */
      "backdrop = source:rom-04-01-bg3",
      "bg1 = colour:red",
      "= z:0.5", /* no plane */
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    DioramaRoomOverride tmp;
    memset(&tmp, 0, sizeof(tmp));
    error = NULL;
    if (DioramaLayerOrder_ParseLine(&tmp, cases[i], &error)) {
      printf("FAIL accepted bad line: %s\n", cases[i]);
      s_failures++;
    } else if (!error) {
      printf("FAIL rejected without a reason: %s\n", cases[i]);
      s_failures++;
    }
  }
}

/* Export then re-import must round-trip: that is what makes the authored
 * manifest reusable rather than a one-off. */
static void TestFormatRoundTrips(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  room->planes[SR_PPU_OVERLAY_BG2].set_order = true;
  room->planes[SR_PPU_OVERLAY_BG2].order = 5;
  room->planes[SR_PPU_OVERLAY_BG2].set_z = true;
  room->planes[SR_PPU_OVERLAY_BG2].z = 0.875f;
  room->planes[SR_PPU_OVERLAY_BG2].set_alpha = true;
  room->planes[SR_PPU_OVERLAY_BG2].alpha = 128;
  room->planes[SR_PPU_OVERLAY_BG1].set_z = true;
  room->planes[SR_PPU_OVERLAY_BG1].z = 0.5f;

  char text[512];
  size_t need = DioramaLayerOrder_FormatRoom(room, text, sizeof(text));
  CHECK(need > 0 && need < sizeof(text));
  CHECK(strstr(text, "[layers:01:02]") != NULL);
  CHECK(strstr(text, "bg1 = z:0.5\n") != NULL); /* only the authored knob */
  CHECK(strstr(text, "bg2 = order:5 z:0.875 alpha:128") != NULL);

  /* Feed it back through the parsers. */
  DioramaRoomOverride reparsed;
  memset(&reparsed, 0, sizeof(reparsed));
  uint8_t group = 0, map = 0;
  char *save = NULL;
  char copy[512];
  snprintf(copy, sizeof(copy), "%s", text);
  for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
    if (line[0] == '[') {
      char section[64];
      snprintf(section, sizeof(section), "%s", line + 1);
      char *close = strchr(section, ']');
      if (close) *close = '\0';
      CHECK(DioramaLayerOrder_ParseSection(section, &group, &map));
      continue;
    }
    const char *error = NULL;
    CHECK(DioramaLayerOrder_ParseLine(&reparsed, line, &error));
  }
  CHECK(group == 0x01 && map == 0x02);
  CHECK(reparsed.planes[SR_PPU_OVERLAY_BG2].order == 5);
  CHECK(reparsed.planes[SR_PPU_OVERLAY_BG2].z == 0.875f);
  CHECK(reparsed.planes[SR_PPU_OVERLAY_BG2].alpha == 128);
  CHECK(reparsed.planes[SR_PPU_OVERLAY_BG1].set_z);
  CHECK(reparsed.planes[SR_PPU_OVERLAY_BG1].z == 0.5f);
  /* BG1 never authored order or alpha, so the re-import must not invent them. */
  CHECK(!reparsed.planes[SR_PPU_OVERLAY_BG1].set_order);
  CHECK(!reparsed.planes[SR_PPU_OVERLAY_BG1].set_alpha);
  DioramaLayerOrder_ClearTable(&table);
}

/* An inactive room emits nothing, so a manifest never gains empty sections. */
/* The rake is what closes the visible void between two parallel planes once the
 * diorama camera tilts (Fillmore act 2: water at Bg2Hi z=0.21 floating behind a
 * gap, rock path at Bg1 z=0.50). Thickness ships parsed-but-inert alongside it. */
static void TestRakeAndThicknessResolve(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  room->planes[SR_PPU_OVERLAY_BG2].set_rake = true;
  room->planes[SR_PPU_OVERLAY_BG2].rake = 0.29f;
  room->planes[SR_PPU_OVERLAY_BG2].set_thickness = true;
  room->planes[SR_PPU_OVERLAY_BG2].thickness = 0.10f;

  DioramaResolvedLayer out[16];
  int n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  CHECK(n == kDefaultCount);
  for (int i = 0; i < n; i++) {
    if (out[i].plane == SR_PPU_OVERLAY_BG2) {
      CHECK(out[i].rake == 0.29f);
      CHECK(out[i].thickness == 0.10f);
    } else {
      /* Every other plane stays parallel — a rake is per-plane, never global. */
      CHECK(out[i].rake == 0.0f);
      CHECK(out[i].thickness == 0.0f);
    }
  }
  /* A rake alone must not reorder anything: paint order is keyed on `order`. */
  for (int i = 0; i < n; i++)
    CHECK(out[i].plane == kDefaults[i].plane);
  DioramaLayerOrder_ClearTable(&table);
}

/* STACK: a third shape for the same void. The reason it exists is that a rake
 * TILTS the plane, which puts one layer's own rows at different depths -- so it
 * picks up two parallax rates within itself and shears as the camera moves. A
 * stack repeats the layer at parallel depths instead, so each copy has a single
 * depth and the layer keeps one parallax rate. */
static void TestStackResolve(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  room->planes[kDioramaPlane_Bg2Hi].set_stack = true;
  room->planes[kDioramaPlane_Bg2Hi].stack = 0.29f;

  DioramaResolvedLayer out[16];
  int n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  CHECK(n == kDefaultCount);
  for (int i = 0; i < n; i++) {
    if (out[i].plane == kDioramaPlane_Bg2Hi) {
      CHECK(out[i].stack == 0.29f);
      /* A stack depth with NO explicit count must resolve to a usable default,
       * or `stack:` alone silently draws nothing and looks broken. */
      CHECK(out[i].stack_copies == kDioramaStackCopiesDefault);
      CHECK(out[i].stack_copies > 1);
    } else {
      CHECK(out[i].stack == 0.0f);
    }
  }
  /* A stack alone must not reorder: paint order is keyed on `order` only. */
  for (int i = 0; i < n; i++)
    CHECK(out[i].plane == kDefaults[i].plane);
  /* Nor tilt: stack and rake are independent shapes. */
  for (int i = 0; i < n; i++)
    CHECK(out[i].rake == 0.0f);

  /* An explicit count wins over the default. */
  room->planes[kDioramaPlane_Bg2Hi].set_stack_copies = true;
  room->planes[kDioramaPlane_Bg2Hi].stack_copies = 6;
  n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  for (int i = 0; i < n; i++)
    if (out[i].plane == kDioramaPlane_Bg2Hi) CHECK(out[i].stack_copies == 6);
  DioramaLayerOrder_ClearTable(&table);
}

/* A stack-only room is a real override: "Reset room" must have something to undo
 * and the exporter must emit it, or an authored stack vanishes on save. */
static void TestStackParseAndRoundTrip(void) {
  DioramaRoomOverride room;
  memset(&room, 0, sizeof(room));
  const char *error = NULL;

  CHECK(DioramaLayerOrder_ParseLine(&room, "bg2hi = stack:0.29 copies:4", &error));
  CHECK(room.planes[kDioramaPlane_Bg2Hi].set_stack);
  CHECK(room.planes[kDioramaPlane_Bg2Hi].stack == 0.29f);
  CHECK(room.planes[kDioramaPlane_Bg2Hi].set_stack_copies);
  CHECK(room.planes[kDioramaPlane_Bg2Hi].stack_copies == 4);
  room.used = true;
  room.map_group = 0x01;
  room.map_number = 0x02;
  CHECK(DioramaLayerOrder_RoomIsActive(&room));

  /* Bounds. copies must be >= 1 (zero copies is not a shape) and <= the cap,
   * since every copy is another full-layer draw call. */
  const char *bad[] = {
      "bg2hi = stack:-0.1", "bg2hi = stack:9",  "bg2hi = stack:abc",
      "bg2hi = copies:0",   "bg2hi = copies:9", "bg2hi = copies:2.5",
  };
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    DioramaRoomOverride tmp;
    memset(&tmp, 0, sizeof(tmp));
    error = NULL;
    if (DioramaLayerOrder_ParseLine(&tmp, bad[i], &error)) {
      printf("FAIL accepted bad stack line: %s\n", bad[i]);
      s_failures++;
    } else if (!error) {
      printf("FAIL rejected without a reason: %s\n", bad[i]);
      s_failures++;
    }
  }

  /* Export then re-import losslessly, so an authored stack survives a save. */
  char text[512];
  size_t need = DioramaLayerOrder_FormatRoom(&room, text, sizeof(text));
  CHECK(need > 0 && need < sizeof(text));
  CHECK(strstr(text, "stack:0.29") != NULL);
  CHECK(strstr(text, "copies:4") != NULL);
  DioramaRoomOverride reparsed;
  memset(&reparsed, 0, sizeof(reparsed));
  error = NULL;
  CHECK(DioramaLayerOrder_ParseLine(&reparsed, "bg2hi = stack:0.29 copies:4", &error));
  CHECK(reparsed.planes[kDioramaPlane_Bg2Hi].stack == 0.29f);
  CHECK(reparsed.planes[kDioramaPlane_Bg2Hi].stack_copies == 4);
  /* And it must not invent the OTHER shapes it never authored. */
  CHECK(!reparsed.planes[kDioramaPlane_Bg2Hi].set_rake);
  CHECK(!reparsed.planes[kDioramaPlane_Bg2Hi].set_thickness);
}

/* DENSITY resolves to a count against the room's own fill depth. Density rather
 * than a bare count because slice SPACING is what the eye judges, and a fixed
 * count spaces slices differently in every room: copies:4 over a 0.29 gap spaces
 * them 0.097 apart, over a 0.10 gap only 0.033. */
static void TestStackDensityAndDirection(void) {
  /* Count grows with the gap at a fixed density, which is the whole point. */
  int wide = DioramaLayerOrder_StackCopiesForDensity(0.60f, 14.0f);
  int narrow = DioramaLayerOrder_StackCopiesForDensity(0.10f, 14.0f);
  CHECK(wide > narrow);
  /* Spacing stays roughly constant across those two, unlike a fixed count. */
  float space_wide = 0.60f / (float)(wide - 1);
  float space_narrow = 0.10f / (float)(narrow - 1);
  CHECK(space_wide < space_narrow * 3.0f);

  /* EXACT counts, computed by hand rather than by calling the function under
   * test. N slices span N-1 intervals, so a density of D over a depth of P wants
   * round(P*D) intervals and therefore round(P*D)+1 planes. Asserting only
   * relative properties here let an off-by-one survive: without the +1 a 0.29
   * fill at density 14 gives 4 slices instead of 5. */
  CHECK(DioramaLayerOrder_StackCopiesForDensity(0.29f, 14.0f) == 5); /* 4.06 -> 4+1 */
  CHECK(DioramaLayerOrder_StackCopiesForDensity(0.20f, 10.0f) == 3); /* 2.00 -> 2+1 */
  CHECK(DioramaLayerOrder_StackCopiesForDensity(0.50f, 6.0f) == 4);  /* 3.00 -> 3+1 */
  /* A fractional interval count must ROUND, not truncate: 0.30 x 9 = 2.7 intervals
   * is nearer 3 than 2, so 4 slices. Truncating would give 3 and quietly space
   * them wider than the author asked for. The cases above are all whole or
   * near-whole, so they cannot tell the two apart. */
  CHECK(DioramaLayerOrder_StackCopiesForDensity(0.30f, 9.0f) == 4);  /* 2.70 -> 3+1 */
  CHECK(DioramaLayerOrder_StackCopiesForDensity(0.13f, 20.0f) == 4); /* 2.60 -> 3+1 */
  /* Spacing therefore lands on the authored density's reciprocal: 0.20 over
   * 3 slices = 2 intervals of 0.10, which is 1/density. */
  {
    int c = DioramaLayerOrder_StackCopiesForDensity(0.20f, 10.0f);
    float spacing = 0.20f / (float)(c - 1);
    CHECK(spacing > 0.099f && spacing < 0.101f);
  }

  /* Never 1 for a real fill: one copy is just the plane again, so a density that
   * rounded down to 1 would silently disable the stack it was asked for. */
  CHECK(DioramaLayerOrder_StackCopiesForDensity(0.01f, 1.0f) >= 2);
  /* Clamped to the cap, since every copy is another full-layer draw call. */
  CHECK(DioramaLayerOrder_StackCopiesForDensity(1.0f, 1000.0f) == kDioramaStackMax);
  /* No fill or no density means no stack. */
  CHECK(DioramaLayerOrder_StackCopiesForDensity(0.0f, 14.0f) == 1);
  CHECK(DioramaLayerOrder_StackCopiesForDensity(0.29f, 0.0f) == 1);
  CHECK(DioramaLayerOrder_StackCopiesForDensity(-1.0f, 14.0f) == 1);

  /* Resolve: a density authored with a stack yields that count. */
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  room->planes[kDioramaPlane_Bg2Hi].set_stack = true;
  room->planes[kDioramaPlane_Bg2Hi].stack = 0.29f;
  room->planes[kDioramaPlane_Bg2Hi].set_stack_density = true;
  room->planes[kDioramaPlane_Bg2Hi].stack_density = 14.0f;
  DioramaResolvedLayer out[16];
  int n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  /* Hand-computed, NOT via the function under test -- otherwise this assertion
   * holds for any implementation, including a wrong one. */
  for (int i = 0; i < n; i++)
    if (out[i].plane == kDioramaPlane_Bg2Hi) CHECK(out[i].stack_copies == 5);

  /* An explicit count is the more specific instruction and must WIN over a
   * density authored alongside it. */
  room->planes[kDioramaPlane_Bg2Hi].set_stack_copies = true;
  room->planes[kDioramaPlane_Bg2Hi].stack_copies = 2;
  n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  for (int i = 0; i < n; i++)
    if (out[i].plane == kDioramaPlane_Bg2Hi) CHECK(out[i].stack_copies == 2);

  /* Direction tokens round-trip, and default to forward. */
  CHECK(DioramaLayerOrder_StackDirectionFromToken("forward") == kDioramaStack_Forward);
  CHECK(DioramaLayerOrder_StackDirectionFromToken("backward") == kDioramaStack_Backward);
  CHECK(DioramaLayerOrder_StackDirectionFromToken("both") == kDioramaStack_Both);
  CHECK(DioramaLayerOrder_StackDirectionFromToken("sideways") == -1);
  CHECK(DioramaLayerOrder_StackDirectionFromToken(NULL) == -1);
  for (int d = 0; d < kDioramaStack_DirectionCount; d++)
    CHECK(DioramaLayerOrder_StackDirectionFromToken(DioramaLayerOrder_StackDirectionToken(d)) == d);
  /* An unresolved plane keeps forward, so an unauthored room is unchanged. */
  for (int i = 0; i < n; i++)
    if (out[i].plane != kDioramaPlane_Bg2Hi) CHECK(out[i].stack_direction == kDioramaStack_Forward);

  /* Parse + export both keys. */
  DioramaRoomOverride parsed;
  memset(&parsed, 0, sizeof(parsed));
  const char *error = NULL;
  CHECK(DioramaLayerOrder_ParseLine(&parsed, "bg2hi = stack:0.29 density:14 dir:both", &error));
  CHECK(parsed.planes[kDioramaPlane_Bg2Hi].stack_density == 14.0f);
  CHECK(parsed.planes[kDioramaPlane_Bg2Hi].stack_direction == kDioramaStack_Both);
  parsed.used = true;
  parsed.map_group = 0x01;
  parsed.map_number = 0x02;
  CHECK(DioramaLayerOrder_RoomIsActive(&parsed));
  char text[512];
  CHECK(DioramaLayerOrder_FormatRoom(&parsed, text, sizeof(text)) > 0);
  CHECK(strstr(text, "density:14") != NULL);
  CHECK(strstr(text, "dir:both") != NULL);

  const char *bad[] = {
      "bg2hi = density:0",    "bg2hi = density:-3", "bg2hi = density:abc",
      "bg2hi = dir:sideways", "bg2hi = dir:",       "bg2hi = dir:1",
  };
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    DioramaRoomOverride tmp;
    memset(&tmp, 0, sizeof(tmp));
    error = NULL;
    if (DioramaLayerOrder_ParseLine(&tmp, bad[i], &error)) {
      printf("FAIL accepted bad line: %s\n", bad[i]);
      s_failures++;
    }
  }
  DioramaLayerOrder_ClearTable(&table);
}

/* VOXEL resolves onto the stack fields plus the solid flag, with its own higher
 * cap: solidity is a function of how close consecutive slices land, so it needs
 * many more than a stack whose job is to read as distinguishable layers. */
static void TestVoxelResolve(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  room->planes[SR_PPU_OVERLAY_BG1].set_voxel = true;
  room->planes[SR_PPU_OVERLAY_BG1].voxel = 0.20f;

  DioramaResolvedLayer out[16];
  int n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  for (int i = 0; i < n; i++) {
    if (out[i].plane == SR_PPU_OVERLAY_BG1) {
      CHECK(out[i].stack == 0.20f); /* shares the stack's depth field */
      CHECK(out[i].stack_solid);
      /* A voxel default must be dense enough to read as solid, so it is much
       * higher than the stack default -- otherwise `voxel:` alone looks striped. */
      CHECK(out[i].stack_copies == kDioramaVoxelCopiesDefault);
      CHECK(out[i].stack_copies > kDioramaStackCopiesDefault);
    } else {
      CHECK(!out[i].stack_solid); /* per-plane, never global */
      CHECK(out[i].stack == 0.0f);
    }
  }
  /* Neither reorders nor tilts. */
  for (int i = 0; i < n; i++) {
    CHECK(out[i].plane == kDefaults[i].plane);
    CHECK(out[i].rake == 0.0f);
  }

  /* An explicit slice count wins, and is clamped to the VOXEL cap (not the
   * stack's), since that is the budget the author opted into. */
  room->planes[SR_PPU_OVERLAY_BG1].set_voxel_copies = true;
  room->planes[SR_PPU_OVERLAY_BG1].voxel_copies = kDioramaVoxelMax;
  n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  for (int i = 0; i < n; i++)
    if (out[i].plane == SR_PPU_OVERLAY_BG1) CHECK(out[i].stack_copies == kDioramaVoxelMax);
  CHECK(kDioramaVoxelMax > kDioramaStackMax);

  /* The resolve-side clamp is defence in depth: the PARSER already rejects
   * slices > kDioramaVoxelMax, so a manifest cannot reach this -- but the editor
   * and any future caller set the struct field directly, and an unclamped count
   * blows the per-frame draw budget. Set it out of range on purpose. */
  room->planes[SR_PPU_OVERLAY_BG1].voxel_copies = kDioramaVoxelMax + 50;
  n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  for (int i = 0; i < n; i++)
    if (out[i].plane == SR_PPU_OVERLAY_BG1) CHECK(out[i].stack_copies == kDioramaVoxelMax);

  /* A voxel authored alongside a stack WINS -- it is the more specific intent,
   * and silently blending the two would give neither. */
  DioramaLayerOrder_ClearTable(&table);
  room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  room->planes[SR_PPU_OVERLAY_BG1].set_stack = true;
  room->planes[SR_PPU_OVERLAY_BG1].stack = 0.50f;
  room->planes[SR_PPU_OVERLAY_BG1].set_voxel = true;
  room->planes[SR_PPU_OVERLAY_BG1].voxel = 0.20f;
  n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  for (int i = 0; i < n; i++)
    if (out[i].plane == SR_PPU_OVERLAY_BG1) {
      CHECK(out[i].stack == 0.20f);
      CHECK(out[i].stack_solid);
    }

  /* Parse, bounds, activity, round-trip. */
  DioramaRoomOverride parsed;
  memset(&parsed, 0, sizeof(parsed));
  const char *error = NULL;
  CHECK(DioramaLayerOrder_ParseLine(&parsed, "bg1 = voxel:0.20 slices:16", &error));
  CHECK(parsed.planes[SR_PPU_OVERLAY_BG1].voxel == 0.20f);
  CHECK(parsed.planes[SR_PPU_OVERLAY_BG1].voxel_copies == 16);
  parsed.used = true;
  parsed.map_group = 0x01;
  parsed.map_number = 0x02;
  CHECK(DioramaLayerOrder_RoomIsActive(&parsed));
  char text[512];
  CHECK(DioramaLayerOrder_FormatRoom(&parsed, text, sizeof(text)) > 0);
  CHECK(strstr(text, "voxel:0.2") != NULL);
  CHECK(strstr(text, "slices:16") != NULL);

  const char *bad[] = {
      "bg1 = voxel:-0.1", "bg1 = voxel:9",
      "bg1 = voxel:abc",  "bg1 = slices:1", /* one slice is not an extrusion */
      "bg1 = slices:25",                    /* past the voxel cap */
      "bg1 = slices:abc",
  };
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    DioramaRoomOverride tmp;
    memset(&tmp, 0, sizeof(tmp));
    error = NULL;
    if (DioramaLayerOrder_ParseLine(&tmp, bad[i], &error)) {
      printf("FAIL accepted bad voxel line: %s\n", bad[i]);
      s_failures++;
    }
  }

  /* `slices:` with no `voxel:` is inert rather than inventing a depth -- but it
   * still marks the room active so the value survives a round trip. */
  DioramaLayerOrderTable lone;
  memset(&lone, 0, sizeof(lone));
  DioramaRoomOverride *r2 = DioramaLayerOrder_FindOrAdd(&lone, 0x02, 0x01);
  r2->planes[SR_PPU_OVERLAY_BG1].set_voxel_copies = true;
  r2->planes[SR_PPU_OVERLAY_BG1].voxel_copies = 16;
  CHECK(DioramaLayerOrder_RoomIsActive(r2));
  n = DioramaLayerOrder_Resolve(&lone, 0x02, 0x01, kDefaults, kDefaultCount, out, 16);
  for (int i = 0; i < n; i++) {
    CHECK(!out[i].stack_solid);
    CHECK(out[i].stack == 0.0f);
  }
  DioramaLayerOrder_ClearTable(&lone);
  DioramaLayerOrder_ClearTable(&table);
}

/* The STRATEGY enum is what the layer editor will cycle a plane through, so it has
 * to name exactly one strategy per plane even though the manifest lets a plane
 * carry several keys at once. */
static void TestStrategyOf(void) {
  DioramaResolvedLayer l;

  /* An unauthored plane is Flat -- which is every plane in every shipped room, so
   * getting this wrong mislabels the entire game. */
  memset(&l, 0, sizeof(l));
  CHECK(DioramaLayerOrder_StrategyOf(&l) == kDioramaDepth_Flat);
  CHECK(DioramaLayerOrder_StrategyOf(NULL) == kDioramaDepth_Flat);

  memset(&l, 0, sizeof(l));
  l.rake = 0.29f;
  CHECK(DioramaLayerOrder_StrategyOf(&l) == kDioramaDepth_Rake);

  memset(&l, 0, sizeof(l));
  l.bow = 0.29f;
  CHECK(DioramaLayerOrder_StrategyOf(&l) == kDioramaDepth_Bow);

  memset(&l, 0, sizeof(l));
  l.thickness = 0.20f;
  CHECK(DioramaLayerOrder_StrategyOf(&l) == kDioramaDepth_Thick);

  memset(&l, 0, sizeof(l));
  l.stack = 0.29f;
  l.stack_copies = 4;
  CHECK(DioramaLayerOrder_StrategyOf(&l) == kDioramaDepth_Stack);

  memset(&l, 0, sizeof(l));
  l.stack = 0.20f;
  l.stack_copies = 12;
  l.stack_solid = true;
  CHECK(DioramaLayerOrder_StrategyOf(&l) == kDioramaDepth_Voxel);

  /* PRECEDENCE, when a plane carries several. Most specific wins, matching the
   * order the renderer applies them -- otherwise the editor's label would
   * disagree with what is on screen. */
  memset(&l, 0, sizeof(l));
  l.rake = 0.29f;
  l.bow = 0.10f;
  CHECK(DioramaLayerOrder_StrategyOf(&l) == kDioramaDepth_Bow);
  l.thickness = 0.20f;
  CHECK(DioramaLayerOrder_StrategyOf(&l) == kDioramaDepth_Thick);
  l.stack = 0.29f;
  l.stack_copies = 4;
  CHECK(DioramaLayerOrder_StrategyOf(&l) == kDioramaDepth_Stack);
  l.stack_solid = true;
  CHECK(DioramaLayerOrder_StrategyOf(&l) == kDioramaDepth_Voxel);

  /* A stack depth with only ONE copy is not a stack -- the single copy is the
   * plane itself -- so it must not be labelled one. */
  memset(&l, 0, sizeof(l));
  l.stack = 0.29f;
  l.stack_copies = 1;
  CHECK(DioramaLayerOrder_StrategyOf(&l) == kDioramaDepth_Flat);

  /* Every strategy has a distinct, non-empty name for the editor row. */
  for (int a = 0; a < kDioramaDepth_StrategyCount; a++) {
    const char *na = DioramaLayerOrder_StrategyName(a);
    CHECK(na && na[0]);
    for (int b = a + 1; b < kDioramaDepth_StrategyCount; b++)
      CHECK(strcmp(na, DioramaLayerOrder_StrategyName(b)) != 0);
  }
  /* Out of range never returns NULL, since the editor prints it unconditionally. */
  CHECK(DioramaLayerOrder_StrategyName(-1) != NULL);
  CHECK(DioramaLayerOrder_StrategyName(kDioramaDepth_StrategyCount) != NULL);
  /* Flat is 0 so a zeroed struct means "no depth", and the cheapest strategies
   * come first so cycling forward escalates cost. */
  CHECK(kDioramaDepth_Flat == 0);
  CHECK(kDioramaDepth_Voxel == kDioramaDepth_StrategyCount - 1);
}

/* BOW resolves and round-trips like a rake, being the same quantity curved. */
static void TestBowResolveAndRoundTrip(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  room->planes[kDioramaPlane_Bg2Hi].set_bow = true;
  room->planes[kDioramaPlane_Bg2Hi].bow = 0.29f;

  DioramaResolvedLayer out[16];
  int n = DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, out, 16);
  for (int i = 0; i < n; i++) {
    if (out[i].plane == kDioramaPlane_Bg2Hi) {
      CHECK(out[i].bow == 0.29f);
      CHECK(out[i].rake == 0.0f); /* independent of the linear tilt */
      CHECK(DioramaLayerOrder_StrategyOf(&out[i]) == kDioramaDepth_Bow);
    } else {
      CHECK(out[i].bow == 0.0f);
    }
  }
  /* A bow alone must not reorder. */
  for (int i = 0; i < n; i++)
    CHECK(out[i].plane == kDefaults[i].plane);

  DioramaRoomOverride parsed;
  memset(&parsed, 0, sizeof(parsed));
  const char *error = NULL;
  CHECK(DioramaLayerOrder_ParseLine(&parsed, "bg2hi = bow:0.29", &error));
  CHECK(parsed.planes[kDioramaPlane_Bg2Hi].bow == 0.29f);
  CHECK(DioramaLayerOrder_ParseLine(&parsed, "bg1 = rake:0.1 bow:0.2", &error));
  CHECK(parsed.planes[SR_PPU_OVERLAY_BG1].rake == 0.1f);
  CHECK(parsed.planes[SR_PPU_OVERLAY_BG1].bow == 0.2f);
  parsed.used = true;
  parsed.map_group = 0x01;
  parsed.map_number = 0x02;
  CHECK(DioramaLayerOrder_RoomIsActive(&parsed));
  char text[512];
  CHECK(DioramaLayerOrder_FormatRoom(&parsed, text, sizeof(text)) > 0);
  CHECK(strstr(text, "bow:0.29") != NULL);

  const char *bad[] = {"bg2hi = bow:2", "bg2hi = bow:-2", "bg2hi = bow:abc"};
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    DioramaRoomOverride tmp;
    memset(&tmp, 0, sizeof(tmp));
    error = NULL;
    if (DioramaLayerOrder_ParseLine(&tmp, bad[i], &error)) {
      printf("FAIL accepted bad bow line: %s\n", bad[i]);
      s_failures++;
    }
  }
  DioramaLayerOrder_ClearTable(&table);
}

/* A rake-only room is a real override, so "Reset room" has something to undo and
 * the exporter must emit it. Getting RoomIsActive wrong here would make an
 * authored rake vanish on save. */
static void TestRakeOnlyRoomIsActiveAndRoundTrips(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  room->planes[kDioramaPlane_Bg2Hi].set_rake = true;
  room->planes[kDioramaPlane_Bg2Hi].rake = -0.25f;
  CHECK(DioramaLayerOrder_RoomIsActive(room));

  char text[512];
  size_t need = DioramaLayerOrder_FormatRoom(room, text, sizeof(text));
  CHECK(need > 0 && need < sizeof(text));
  CHECK(strstr(text, "bg2hi = rake:-0.25\n") != NULL);

  DioramaRoomOverride reparsed;
  memset(&reparsed, 0, sizeof(reparsed));
  const char *error = NULL;
  CHECK(DioramaLayerOrder_ParseLine(&reparsed, "bg2hi = rake:-0.25", &error));
  CHECK(error == NULL);
  CHECK(reparsed.planes[kDioramaPlane_Bg2Hi].set_rake);
  CHECK(reparsed.planes[kDioramaPlane_Bg2Hi].rake == -0.25f);
  /* Parsing a rake must not imply the other knobs. */
  CHECK(!reparsed.planes[kDioramaPlane_Bg2Hi].set_z);
  CHECK(!reparsed.planes[kDioramaPlane_Bg2Hi].set_order);
  CHECK(!reparsed.planes[kDioramaPlane_Bg2Hi].set_thickness);

  /* Both knobs together, and the reserved one round-trips even though nothing
   * consumes it yet — otherwise authored files would silently lose it. */
  memset(&reparsed, 0, sizeof(reparsed));
  CHECK(DioramaLayerOrder_ParseLine(&reparsed, "bg2 = rake:0.3 thick:0.125", &error));
  CHECK(reparsed.planes[SR_PPU_OVERLAY_BG2].rake == 0.3f);
  CHECK(reparsed.planes[SR_PPU_OVERLAY_BG2].thickness == 0.125f);
  DioramaLayerOrder_ClearTable(&table);
}

static void TestRakeAndThicknessRejectBadValues(void) {
  DioramaRoomOverride room;
  memset(&room, 0, sizeof(room));
  const char *error = NULL;
  /* Out of range in both directions — a typo must not fling a plane through
   * the camera. */
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg2 = rake:2.5", &error));
  CHECK(error != NULL);
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg2 = rake:-2.5", &error));
  /* Thickness extrudes forward only; negative is a rake's job. */
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg2 = thick:-0.1", &error));
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg2 = thick:9", &error));
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg2 = rake:abc", &error));
  /* A rejected line leaves nothing behind. */
  CHECK(!room.planes[SR_PPU_OVERLAY_BG2].set_rake);
  CHECK(!room.planes[SR_PPU_OVERLAY_BG2].set_thickness);
}

/* NON-FINITE values, which every earlier version of this parser ACCEPTED.
 *
 * This test exists because the one above passed the whole time: it only ever
 * tried finite out-of-range values, and the natural spelling of a range check --
 * `v < lo || v > hi` -- is FALSE for NaN, since every comparison with NaN is.
 * strtod also parses "nan"/"NaN"/"-nan"/"nan(0)" consuming the whole token, so
 * the trailing-character check passed too. Six float keys had that shape.
 *
 * What it cost: a NaN survives into the vertex depth (`rake == 0.0f` is false,
 * so the tilt branch runs), every projected vertex is non-finite, and the layer
 * VANISHES -- while the load log still counts the override as applied. A typo
 * therefore presented as a renderer bug with no diagnostic pointing at the file.
 *
 * Infinities were already rejected, being greater than any bound; they are
 * asserted anyway so a future refactor cannot lose that for free. */
static void TestNonFiniteValuesAreRejected(void) {
  static const char *const kSpellings[] = {
      "nan", "NaN", "-nan", "nan(0)", "inf", "-inf", "INF",
  };
  /* Every float key in the grammar. If a key is added without a bound, adding it
   * here is what catches it. */
  static const char *const kKeys[] = {
      "z", "rake", "bow", "thick", "stack", "voxel", "density",
  };
  for (size_t k = 0; k < sizeof(kKeys) / sizeof(kKeys[0]); k++) {
    for (size_t s = 0; s < sizeof(kSpellings) / sizeof(kSpellings[0]); s++) {
      DioramaRoomOverride room;
      memset(&room, 0, sizeof(room));
      char line[64];
      snprintf(line, sizeof(line), "bg2 = %s:%s", kKeys[k], kSpellings[s]);
      const char *error = NULL;
      CHECK(!DioramaLayerOrder_ParseLine(&room, line, &error));
      CHECK(error != NULL);
      /* And the room stays untouched, so a bad line cannot make an otherwise
       * unauthored room active. */
      CHECK(!DioramaLayerOrder_RoomIsActive(&room));
    }
  }
}

/* `z` is now bounded. It was the one float key with NO range check at all, and
 * it is the REACHABLE version of the "plane behind the camera" hazard: `z:3` in
 * a hand-edited manifest puts the plane past the near plane at the tightest
 * legal camera pose, every vertex fails projection, and the layer disappears
 * silently. No editor or in-memory writer needed. */
static void TestZIsBounded(void) {
  DioramaRoomOverride room;
  memset(&room, 0, sizeof(room));
  const char *error = NULL;
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg2 = z:3", &error));
  CHECK(error != NULL);
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg2 = z:-99", &error));
  CHECK(!DioramaLayerOrder_RoomIsActive(&room));

  /* The range stays wider than the planes the game ships (0.00 .. 0.95) so a
   * room can still author just outside the existing spread. */
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg2 = z:0", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg2 = z:0.95", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg2 = z:1.5", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg2 = z:-0.5", &error));
  CHECK(room.planes[SR_PPU_OVERLAY_BG2].set_z);
}

static void TestInactiveRoomEmitsNothing(void) {
  DioramaRoomOverride room;
  memset(&room, 0, sizeof(room));
  room.used = true;
  room.map_group = 0x01;
  room.map_number = 0x02;
  char text[64];
  CHECK(DioramaLayerOrder_FormatRoom(&room, text, sizeof(text)) == 0);
  CHECK(text[0] == '\0');
}

/* Truncation must be reported, not silently produce a half-written section. */
static void TestFormatReportsTruncation(void) {
  DioramaRoomOverride room;
  memset(&room, 0, sizeof(room));
  room.used = true;
  room.map_group = 0x01;
  room.map_number = 0x02;
  room.planes[SR_PPU_OVERLAY_BG1].set_z = true;
  room.planes[SR_PPU_OVERLAY_BG1].z = 0.5f;
  char tiny[8];
  size_t need = DioramaLayerOrder_FormatRoom(&room, tiny, sizeof(tiny));
  CHECK(need >= sizeof(tiny));           /* caller can detect it did not fit */
  CHECK(tiny[sizeof(tiny) - 1] == '\0'); /* still NUL-terminated */
}

static void TestTokenRoundTrip(void) {
  static const int kPlanes[] = {
      kDioramaPlane_Backdrop, SR_PPU_OVERLAY_BG1, kDioramaPlane_Bg1Hi, SR_PPU_OVERLAY_BG2,
      kDioramaPlane_Bg2Hi,    SR_PPU_OVERLAY_BG3, SR_PPU_OVERLAY_OBJ,  kDioramaPlane_Obj1,
      kDioramaPlane_Obj2,     kDioramaPlane_Obj3,
  };
  for (size_t i = 0; i < sizeof(kPlanes) / sizeof(kPlanes[0]); i++) {
    const char *token = DioramaLayerOrder_PlaneToken(kPlanes[i]);
    CHECK(token != NULL);
    CHECK(DioramaLayerOrder_PlaneFromToken(token) == kPlanes[i]);
  }
  CHECK(DioramaLayerOrder_PlaneFromToken("nope") == -1);
  CHECK(DioramaLayerOrder_PlaneFromToken(NULL) == -1);
}

/* Capacity is bounded and reported rather than overrunning. */
static void TestTableCapacity(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  for (int i = 0; i < kDioramaRoomOverrideMax; i++) {
    DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, (uint8_t)i);
    CHECK(room != NULL);
    room->planes[SR_PPU_OVERLAY_BG1].set_order = true;
  }
  CHECK(DioramaLayerOrder_FindOrAdd(&table, 0x7F, 0x7F) == NULL);
  /* An existing room is still findable when full. */
  CHECK(DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x00) != NULL);
  DioramaLayerOrder_ClearTable(&table);
}

/* ── merge: the save path must preserve everything the editor does not own ──
 *
 * The whole reason this exists: the editor's save used to rewrite the file from
 * the table, wiping the documentation preamble and every hand-written comment.
 * These pin that it no longer does -- a user's file survives a save byte-for-byte
 * except the managed section bodies. */

static char *MergeToHeap(const DioramaLayerOrderTable *table, const char *existing,
                         const char *preamble) {
  size_t need = DioramaLayerOrder_MergeManifest(table, existing, preamble, NULL, 0);
  char *out = (char *)malloc(need + 1);
  CHECK(out != NULL);
  if (!out) return NULL;
  size_t wrote = DioramaLayerOrder_MergeManifest(table, existing, preamble, out, need + 1);
  /* The sizing pass and the writing pass must agree, or a caller that trusts
   * the first to size its buffer overflows or truncates. */
  CHECK(wrote == need);
  return out;
}

static void TestMergePreservesUnownedContent(void) {
  /* A file with a documentation preamble, a comment, a foreign section, and a
   * managed section. Everything except the managed body must survive verbatim. */
  const char *existing = "# my own notes about this file\n"
                         "# do not delete me\n"
                         "\n"
                         "[notes:whatever]\n"
                         "this is not a layers section and must pass through\n"
                         "\n"
                         "[layers:01:02]  ; Fillmore act 2 -- this HEADER stays\n"
                         "bg2hi = rake:0.29\n";

  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  CHECK(room != NULL);
  /* The table now says stack, not rake -- the editor changed the shape. */
  room->planes[kDioramaPlane_Bg2Hi].set_stack = true;
  room->planes[kDioramaPlane_Bg2Hi].stack = 0.29f;
  room->planes[kDioramaPlane_Bg2Hi].set_stack_copies = true;
  room->planes[kDioramaPlane_Bg2Hi].stack_copies = 4;

  char *out = MergeToHeap(&table, existing, NULL);
  if (!out) return;

  /* Every unowned line survived. */
  CHECK(strstr(out, "# my own notes about this file\n") != NULL);
  CHECK(strstr(out, "# do not delete me\n") != NULL);
  CHECK(strstr(out, "[notes:whatever]\n") != NULL);
  CHECK(strstr(out, "this is not a layers section and must pass through\n") != NULL);
  /* The managed body was regenerated: rake gone, stack present. */
  CHECK(strstr(out, "rake:0.29") == NULL);
  CHECK(strstr(out, "bg2hi = stack:0.29 copies:4") != NULL);
  /* No default preamble was injected, because the file already had content. */
  CHECK(strstr(out, "THERE IS AN IN-GAME EDITOR") == NULL);
  free(out);
  DioramaLayerOrder_ClearTable(&table);
}

static void TestMergeRegeneratesManagedSectionInPlace(void) {
  /* The managed section is NOT at the end of the file. Its body must be replaced
   * where it sits, and the content after it must remain after it. */
  const char *existing = "[layers:01:02]\n"
                         "bg2hi = rake:0.29\n"
                         "bg1 = z:0.5\n"
                         "\n"
                         "# a trailing comment that must stay BELOW the room\n";

  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  CHECK(room != NULL);
  room->planes[kDioramaPlane_Bg2Hi].set_bow = true;
  room->planes[kDioramaPlane_Bg2Hi].bow = 0.2f;

  char *out = MergeToHeap(&table, existing, NULL);
  if (!out) return;

  /* Old body gone, new body present, trailing comment still after it. */
  CHECK(strstr(out, "rake:0.29") == NULL);
  CHECK(strstr(out, "z:0.5") == NULL); /* bg1 is no longer authored */
  const char *bow = strstr(out, "bg2hi = bow:0.2");
  const char *tail = strstr(out, "# a trailing comment");
  CHECK(bow != NULL);
  CHECK(tail != NULL);
  CHECK(bow != NULL && tail != NULL && bow < tail);
  free(out);
  DioramaLayerOrder_ClearTable(&table);
}

static void TestMergeAppendsNewRooms(void) {
  /* A room the file has never mentioned is appended, without disturbing the
   * existing content. */
  const char *existing = "# preamble\n"
                         "[layers:01:02]\n"
                         "bg2hi = rake:0.29\n";

  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *keep = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  keep->planes[kDioramaPlane_Bg2Hi].set_rake = true;
  keep->planes[kDioramaPlane_Bg2Hi].rake = 0.29f;
  DioramaRoomOverride *fresh = DioramaLayerOrder_FindOrAdd(&table, 0x02, 0x01);
  fresh->planes[SR_PPU_OVERLAY_BG1].set_thickness = true;
  fresh->planes[SR_PPU_OVERLAY_BG1].thickness = 0.2f;

  char *out = MergeToHeap(&table, existing, NULL);
  if (!out) return;

  CHECK(strstr(out, "# preamble\n") != NULL);
  CHECK(strstr(out, "[layers:01:02]") != NULL);
  const char *first = strstr(out, "[layers:01:02]");
  const char *second = strstr(out, "[layers:02:01]");
  CHECK(second != NULL);
  CHECK(first != NULL && second != NULL && first < second); /* appended AFTER */
  CHECK(strstr(out, "bg1 = thick:0.2") != NULL);
  free(out);
  DioramaLayerOrder_ClearTable(&table);
}

static void TestMergeSeedsPreambleOnlyForANewFile(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  room->planes[kDioramaPlane_Bg2Hi].set_rake = true;
  room->planes[kDioramaPlane_Bg2Hi].rake = 0.29f;

  const char *preamble = "# SHIPPED DOCS\n\n";

  /* New file (NULL existing): preamble leads, room follows. */
  char *fresh = MergeToHeap(&table, NULL, preamble);
  if (fresh) {
    CHECK(strncmp(fresh, "# SHIPPED DOCS\n", 15) == 0);
    CHECK(strstr(fresh, "bg2hi = rake:0.29") != NULL);
    free(fresh);
  }

  /* Existing file with its OWN preamble: the shipped one must NOT appear. */
  char *kept =
      MergeToHeap(&table, "# the user's own header\n[layers:01:02]\nbg2hi = rake:0.29\n", preamble);
  if (kept) {
    CHECK(strstr(kept, "SHIPPED DOCS") == NULL);
    CHECK(strstr(kept, "# the user's own header") != NULL);
    free(kept);
  }
  DioramaLayerOrder_ClearTable(&table);
}

static void TestMergeKeepsAnInactiveSectionsText(void) {
  /* A room the editor RESET must actually STAY reset. Its plane lines are dropped
   * -- otherwise the stale overrides remain in the file and the next load makes
   * the room active again, silently undoing the reset the user asked for. The
   * section HEADER and any standalone comments around it are kept, so the user's
   * own annotations survive; only the machine-owned override lines go.
   *
   * An earlier revision of this test asserted the opposite (that an inline comment
   * ON a plane line survived), which encoded the wrong priority: a comment
   * attached to a dropped override cannot outlive it, and "Reset room" silently
   * not persisting is far worse than losing a trailing note. Standalone comment
   * lines are asserted below because those CAN be kept. */
  const char *existing = "; a note ABOUT this room that must survive\n"
                         "[layers:01:02]\n"
                         "bg2hi = rake:0.29  ; an inline note, tied to the override\n"
                         "; a standalone note after it\n";

  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  /* Room present in the table but INACTIVE (reset). */
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  CHECK(room != NULL);
  DioramaLayerOrder_ResetRoom(&table, 0x01, 0x02);
  CHECK(!DioramaLayerOrder_RoomIsActive(DioramaLayerOrder_Find(&table, 0x01, 0x02)) ||
        DioramaLayerOrder_Find(&table, 0x01, 0x02) == NULL);

  char *out = MergeToHeap(&table, existing, NULL);
  if (!out) return;
  /* The header and the standalone comments survive; the override does NOT. */
  CHECK(strstr(out, "[layers:01:02]") != NULL);
  CHECK(strstr(out, "a note ABOUT this room that must survive") != NULL);
  CHECK(strstr(out, "a standalone note after it") != NULL);
  CHECK(strstr(out, "rake:0.29") == NULL); /* the reset actually persisted */

  /* And re-loading the merged file leaves the room INACTIVE, which is the whole
   * point -- asserted through the parser rather than by eyeballing the text. */
  DioramaRoomOverride reloaded;
  memset(&reloaded, 0, sizeof(reloaded));
  reloaded.used = true;
  char *scratch = strdup(out);
  char *save = NULL;
  for (char *line = strtok_r(scratch, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
    char *at = line;
    while (*at == ' ' || *at == '\t')
      at++;
    for (char *c = at; *c; c++)
      if (*c == ';' || *c == '#') {
        *c = '\0';
        break;
      }
    char *end = at + strlen(at);
    while (end > at && (end[-1] == ' ' || end[-1] == '\t'))
      *--end = '\0';
    if (!*at || *at == '[') continue;
    const char *error = NULL;
    (void)DioramaLayerOrder_ParseLine(&reloaded, at, &error);
  }
  CHECK(!DioramaLayerOrder_RoomIsActive(&reloaded));
  free(scratch);
  free(out);
  DioramaLayerOrder_ClearTable(&table);
}

/* A COMMENT MID-BODY MUST NOT RESURRECT STALE OVERRIDES.
 *
 * Regression: an earlier fix made a comment inside a managed section end the
 * body skip, so every plane line AFTER that comment survived. Because ParseLine
 * refines rather than clobbers, the loader then applied those stale lines over the
 * regenerated ones -- silently reverting the edit, and bringing back a plane the
 * user had CLEARED. Found by an audit lens.
 *
 * The skip now ends only at the next SECTION header; comments and blanks still
 * pass through, they just no longer re-arm the copy of old overrides. */
static void TestMergeDropsStalePlaneLinesAfterAComment(void) {
  const char *existing = "[layers:01:02]\n"
                         "bg2hi = rake:0.29\n"
                         "; a note in the middle of the body\n"
                         "bg1 = z:0.6\n"
                         "bg3 = alpha:100\n";

  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  CHECK(room != NULL);
  if (!room) return;
  /* The table authors ONLY bg2hi -- bg1 and bg3 were cleared in the editor. */
  room->planes[kDioramaPlane_Bg2Hi].set_bow = true;
  room->planes[kDioramaPlane_Bg2Hi].bow = 0.2f;

  char *out = MergeToHeap(&table, existing, NULL);
  if (!out) return;
  CHECK(strstr(out, "bg2hi = bow:0.2") != NULL);        /* the live edit */
  CHECK(strstr(out, "; a note in the middle") != NULL); /* comment survives */
  CHECK(strstr(out, "bg1 = z:0.6") == NULL);            /* stale line GONE */
  CHECK(strstr(out, "bg3 = alpha:100") == NULL);

  /* Prove it through the PARSER, since the loader is what the bug fooled: the
   * reloaded room must carry bow on bg2hi and nothing on bg1/bg3. */
  DioramaRoomOverride back;
  memset(&back, 0, sizeof(back));
  back.used = true;
  char *scratch = strdup(out);
  char *save = NULL;
  for (char *line = strtok_r(scratch, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
    char *at = line;
    while (*at == ' ' || *at == '\t')
      at++;
    for (char *c = at; *c; c++)
      if (*c == ';' || *c == '#') {
        *c = '\0';
        break;
      }
    char *end = at + strlen(at);
    while (end > at && (end[-1] == ' ' || end[-1] == '\t'))
      *--end = '\0';
    if (!*at || *at == '[') continue;
    const char *error = NULL;
    (void)DioramaLayerOrder_ParseLine(&back, at, &error);
  }
  CHECK(back.planes[kDioramaPlane_Bg2Hi].set_bow);
  CHECK(!back.planes[SR_PPU_OVERLAY_BG1].set_z);
  CHECK(!back.planes[SR_PPU_OVERLAY_BG3].set_alpha);
  free(scratch);
  free(out);
  DioramaLayerOrder_ClearTable(&table);
}

static void TestMergeIsIdempotentAndRoundTrips(void) {
  /* Saving twice with no change between must be a no-op, and the merged file
   * must reload into the same table -- the file is still a valid manifest. */
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  room->planes[kDioramaPlane_Bg2Hi].set_stack = true;
  room->planes[kDioramaPlane_Bg2Hi].stack = 0.29f;
  room->planes[kDioramaPlane_Bg2Hi].set_stack_copies = true;
  room->planes[kDioramaPlane_Bg2Hi].stack_copies = 4;

  char *first = MergeToHeap(&table, "# docs\n\n", NULL);
  if (!first) return;
  char *second = MergeToHeap(&table, first, NULL); /* feed it back in */
  if (second) {
    CHECK(strcmp(first, second) == 0); /* idempotent */
    free(second);
  }

  /* Re-parse the merged text: the managed room must come back identical. */
  DioramaRoomOverride reloaded;
  memset(&reloaded, 0, sizeof(reloaded));
  reloaded.used = true;
  char *scratch = strdup(first);
  char *save = NULL;
  for (char *line = strtok_r(scratch, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
    char *at = line;
    while (*at == ' ' || *at == '\t')
      at++;
    for (char *s = at; *s; s++)
      if (*s == ';' || *s == '#') {
        *s = '\0';
        break;
      }
    char *end = at + strlen(at);
    while (end > at && (end[-1] == ' ' || end[-1] == '\t'))
      *--end = '\0';
    if (!*at || *at == '[') continue;
    const char *error = NULL;
    CHECK(DioramaLayerOrder_ParseLine(&reloaded, at, &error));
  }
  const DioramaPlaneOverride *back = &reloaded.planes[kDioramaPlane_Bg2Hi];
  CHECK(back->set_stack && back->stack == 0.29f);
  CHECK(back->set_stack_copies && back->stack_copies == 4);
  free(scratch);
  free(first);
  DioramaLayerOrder_ClearTable(&table);
}

static void TestMergeSizingContract(void) {
  /* The size-0 pass returns the exact length the write pass produces, and the
   * write never exceeds the buffer -- the contract diorama.c relies on to size
   * its allocation in one probe. */
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x03, 0x04);
  room->planes[SR_PPU_OVERLAY_BG1].set_voxel = true;
  room->planes[SR_PPU_OVERLAY_BG1].voxel = 0.18f;
  room->planes[SR_PPU_OVERLAY_BG1].set_voxel_copies = true;
  room->planes[SR_PPU_OVERLAY_BG1].voxel_copies = 14;

  const char *existing =
      "# doc line one\n# doc line two\n\n[layers:03:04]\nbg1 = voxel:0.18 slices:14\n";
  size_t need = DioramaLayerOrder_MergeManifest(&table, existing, NULL, NULL, 0);
  CHECK(need > 0);

  /* An exactly-sized buffer: result is NUL-terminated and full. */
  char *exact = (char *)malloc(need + 1);
  CHECK(exact != NULL);
  if (exact) {
    size_t wrote = DioramaLayerOrder_MergeManifest(&table, existing, NULL, exact, need + 1);
    CHECK(wrote == need);
    CHECK(strlen(exact) == need);
    free(exact);
  }

  /* An UNDERSIZED buffer must not overflow and must stay terminated. */
  char small[16];
  memset(small, 0x7F, sizeof(small));
  size_t wrote_small =
      DioramaLayerOrder_MergeManifest(&table, existing, NULL, small, sizeof(small));
  CHECK(wrote_small == need);              /* still reports the true length */
  CHECK(small[sizeof(small) - 1] == '\0'); /* never wrote past the end */

  /* The NEW-FILE path writes the preamble through a different accumulator
   * (OUT_TEXT); its size pass and write pass must agree just as tightly, or a
   * first save into a fresh file mis-sizes. Exercised with a NULL existing so
   * the preamble branch is taken. */
  const char *preamble = "# a preamble whose exact length must be counted\n\n";
  size_t new_need = DioramaLayerOrder_MergeManifest(&table, NULL, preamble, NULL, 0);
  char *new_out = (char *)malloc(new_need + 1);
  CHECK(new_out != NULL);
  if (new_out) {
    size_t new_wrote =
        DioramaLayerOrder_MergeManifest(&table, NULL, preamble, new_out, new_need + 1);
    CHECK(new_wrote == new_need);
    CHECK(strlen(new_out) == new_need);
    /* The preamble is actually there and complete -- a miscount that happened to
     * net out would still be caught by the substring. */
    CHECK(strstr(new_out, "whose exact length must be counted") != NULL);
    free(new_out);
  }
  DioramaLayerOrder_ClearTable(&table);
}

static void TestVirtualLayerParseResolveAndRoundTrip(void) {
  DioramaRoomOverride room;
  memset(&room, 0, sizeof(room));
  room.used = true;
  room.map_group = 0x01;
  room.map_number = 0x02;
  const char *error = NULL;

  CHECK(DioramaLayerOrder_ParseLine(&room, "bg1-virtual = z:0.35 order:4 alpha:192", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg1-virtual = metatile:23 band:2", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg1-virtual = cells:4,5-6,7 band:0", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg1-virtual = cells:5,6-5,6 band:1", &error));

  const DioramaVirtualLayerOverride *v = &room.virtual_layers[0];
  CHECK(DioramaLayerOrder_VirtualLayerIsAuthored(v));
  CHECK(DioramaLayerOrder_VirtualLayerHasClassification(v));
  CHECK(v->set_z && v->z == 0.35f);
  CHECK(v->set_order && v->order == 4);
  CHECK(v->set_alpha && v->alpha == 192);
  CHECK(v->cell_span_count == 2);
  CHECK(DioramaLayerOrder_RoomIsActive(&room));

  /* ROM priority is the fallback, metatile is the first override tier, and a
   * later cell rule wins over both an earlier rectangle and the metatile. */
  CHECK(DioramaLayerOrder_VirtualBand(&room, 0, 0, 0, 0x10, 0) == 1);
  CHECK(DioramaLayerOrder_VirtualBand(&room, 0, 0, 0, 0x10, 0x2000) == 2);
  CHECK(DioramaLayerOrder_VirtualBand(&room, 0, 0, 0, 0x23, 0) == 2);
  CHECK(DioramaLayerOrder_VirtualBand(&room, 0, 4, 5, 0x23, 0x2000) == 0);
  CHECK(DioramaLayerOrder_VirtualBand(&room, 0, 5, 6, 0x23, 0x2000) == 1);
  CHECK(DioramaLayerOrder_VirtualBand(&room, 2, 5, 6, 0x23, 0x2000) == 2);

  char text[4096];
  size_t need = DioramaLayerOrder_FormatRoom(&room, text, sizeof(text));
  CHECK(need < sizeof(text));
  CHECK(strstr(text, "bg1-virtual = z:0.35 order:4 alpha:192") != NULL);
  CHECK(strstr(text, "bg1-virtual = metatile:23 band:2") != NULL);
  CHECK(strstr(text, "bg1-virtual = cells:4,5-6,7 band:0") != NULL);

  DioramaRoomOverride reparsed;
  memset(&reparsed, 0, sizeof(reparsed));
  reparsed.used = true;
  char copy[4096];
  snprintf(copy, sizeof(copy), "%s", text);
  for (char *line = strtok(copy, "\n"); line; line = strtok(NULL, "\n")) {
    if (line[0] == '[') continue;
    CHECK(DioramaLayerOrder_ParseLine(&reparsed, line, &error));
  }
  CHECK(DioramaLayerOrder_VirtualBand(&reparsed, 0, 4, 5, 0x23, 0x2000) == 0);
  CHECK(DioramaLayerOrder_VirtualBand(&reparsed, 0, 5, 6, 0x23, 0x2000) == 1);
  CHECK(reparsed.virtual_layers[0].z == 0.35f);

  DioramaVirtualLayerOverride geometry_only;
  memset(&geometry_only, 0, sizeof(geometry_only));
  geometry_only.set_z = true;
  CHECK(DioramaLayerOrder_VirtualLayerIsAuthored(&geometry_only));
  CHECK(!DioramaLayerOrder_VirtualLayerHasClassification(&geometry_only));

  static const char *bad[] = {
      "bg1-virtual = metatile:100 band:0",
      "bg1-virtual = metatile:23 band:3",
      "bg1-virtual = cells:7,5-4,6 band:0",
      "bg1-virtual = cells:1,2-3,4",
      "bg1-virtual = band:0",
      "bg1-virtual = z:0.2 metatile:23 band:0",
      "bg3-virtual = metatile:23 band:0",
  };
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    DioramaRoomOverride rejected;
    memset(&rejected, 0, sizeof(rejected));
    if (DioramaLayerOrder_ParseLine(&rejected, bad[i], &error)) {
      printf("unexpected virtual parse success: %s\n", bad[i]);
      s_failures++;
    }
  }
}

static void TestInGamePlaneResetPreservesVirtualLayers(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *room = DioramaLayerOrder_FindOrAdd(&table, 0x01, 0x02);
  CHECK(room != NULL);
  if (!room) return;
  room->planes[SR_PPU_OVERLAY_BG1].set_z = true;
  room->planes[SR_PPU_OVERLAY_BG1].z = 0.4f;
  room->virtual_layers[0].metatile_set[0x23 >> 3] |= (uint8_t)(1u << (0x23 & 7));
  room->virtual_layers[0].metatile_bands[0x23] = 0;
  room->virtual_layers[0].set_z = true;
  room->virtual_layers[0].z = 0.27f;
  room->virtual_layers[0].set_alpha = true;
  room->virtual_layers[0].alpha = 128;
  room->virtual_layers[0].set_order = true;
  room->virtual_layers[0].order = 1;

  DioramaLayerOrder_ResetPlaneOverridesSection(&table, 0x01, 0x02, kDioramaLayerSection_Room);
  const DioramaRoomOverride *found = DioramaLayerOrder_Find(&table, 0x01, 0x02);
  CHECK(found != NULL);
  if (!found) return;
  CHECK(!found->planes[SR_PPU_OVERLAY_BG1].set_z);
  CHECK(DioramaLayerOrder_VirtualLayerIsAuthored(&found->virtual_layers[0]));
  CHECK(DioramaLayerOrder_VirtualBand(found, 0, 0, 0, 0x23, 0x2000) == 0);

  DioramaResolvedLayer resolved[16];
  const int resolved_count =
      DioramaLayerOrder_Resolve(&table, 0x01, 0x02, kDefaults, kDefaultCount, resolved, 16);
  const DioramaResolvedLayer *far = NULL;
  for (int i = 0; i < resolved_count; i++)
    if (resolved[i].plane == kDioramaPlane_Bg1Far) far = &resolved[i];
  CHECK(far != NULL);
  if (far) {
    CHECK(far->z == 0.27f);
    CHECK(far->alpha == 128);
  }

  char text[512];
  CHECK(DioramaLayerOrder_FormatRoom(found, text, sizeof(text)) < sizeof(text));
  CHECK(strstr(text, "bg1 =") == NULL);
  CHECK(strstr(text, "bg1-virtual = z:0.27 order:1 alpha:128") != NULL);
  CHECK(strstr(text, "bg1-virtual = metatile:23 band:0") != NULL);
  DioramaLayerOrder_ClearTable(&table);
}

static void TestDeathHeimHubFaceBandStopsBeforeWater(void) {
  DioramaRoomOverride room;
  memset(&room, 0, sizeof(room));
  room.used = true;
  room.map_group = 0x07;
  room.map_number = 0x01;
  const char *error = NULL;

  CHECK(DioramaLayerOrder_ParseLine(&room, "bg2-virtual = z:0.5 order:3 alpha:255", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg2-virtual = cells:0,0-15,8 band:0", &error));
  CHECK(DioramaLayerOrder_VirtualLayerIsAuthored(&room.virtual_layers[1]));
  CHECK(DioramaLayerOrder_VirtualLayerHasClassification(&room.virtual_layers[1]));
  CHECK(room.virtual_layers[1].set_z && room.virtual_layers[1].z == 0.5f);
  CHECK(room.virtual_layers[1].set_order && room.virtual_layers[1].order == 3);

  /* Every statue cell is focal band 0. The very next row is the divider and
   * water; it must fall back to the authentic low/high priority split. */
  CHECK(DioramaLayerOrder_VirtualBand(&room, 1, 0, 0, 0x2D, 0) == 0);
  CHECK(DioramaLayerOrder_VirtualBand(&room, 1, 15, 8, 0x5D, 0x2000) == 0);
  CHECK(DioramaLayerOrder_VirtualBand(&room, 1, 0, 9, 0x6A, 0) == 1);
  CHECK(DioramaLayerOrder_VirtualBand(&room, 1, 0, 9, 0x6A, 0x2000) == 2);
}

static void TestTransparentFillInheritsAndRefines(void) {
  DioramaLayerOrderTable table;
  memset(&table, 0, sizeof(table));
  DioramaRoomOverride *base = DioramaLayerOrder_FindOrAdd(&table, 0x04, 0x05);
  DioramaRoomOverride *scoped =
      DioramaLayerOrder_FindOrAddSection(&table, 0x04, 0x05, kDioramaLayerSection_AitosWaterfall);
  CHECK(base != NULL && scoped != NULL);
  if (!base || !scoped) return;
  base->planes[SR_PPU_OVERLAY_BG2].set_transparent_fill = true;
  base->planes[SR_PPU_OVERLAY_BG2].transparent_fill_kind = kDioramaTransparentFill_Black;

  DioramaTransparentFill kind = kDioramaTransparentFill_None;
  uint8_t cgram = 0xff;
  CHECK(DioramaLayerOrder_ResolveTransparentFill(
      &table, 0x04, 0x05, kDioramaLayerSection_AitosWaterfall, SR_PPU_OVERLAY_BG2, &kind, &cgram));
  CHECK(kind == kDioramaTransparentFill_Black && cgram == 0);

  scoped->planes[SR_PPU_OVERLAY_BG2].set_transparent_fill = true;
  scoped->planes[SR_PPU_OVERLAY_BG2].transparent_fill_kind = kDioramaTransparentFill_Cgram;
  scoped->planes[SR_PPU_OVERLAY_BG2].transparent_fill_cgram = 0x36;
  CHECK(DioramaLayerOrder_ResolveTransparentFill(
      &table, 0x04, 0x05, kDioramaLayerSection_AitosWaterfall, SR_PPU_OVERLAY_BG2, &kind, &cgram));
  CHECK(kind == kDioramaTransparentFill_Cgram && cgram == 0x36);
  scoped->planes[SR_PPU_OVERLAY_BG2].transparent_fill_kind = kDioramaTransparentFill_None;
  scoped->planes[SR_PPU_OVERLAY_BG2].transparent_fill_cgram = 0;
  CHECK(DioramaLayerOrder_ResolveTransparentFill(
      &table, 0x04, 0x05, kDioramaLayerSection_AitosWaterfall, SR_PPU_OVERLAY_BG2, &kind, &cgram));
  CHECK(kind == kDioramaTransparentFill_None && cgram == 0);
  CHECK(!DioramaLayerOrder_ResolveTransparentFill(&table, 0x04, 0x05, kDioramaLayerSection_Room,
                                                  kDioramaPlane_Bg2Hi, &kind, &cgram));
  DioramaLayerOrder_ClearTable(&table);
}

static void TestPixelMasksRoundTrip(void) {
  DioramaRoomOverride room = {.used = true, .map_group = 3, .map_number = 8};
  const char *error = NULL;
  const char *mask = "8000000000000000000000010000000000000000000000000000000000000001";
  char line[128];
  snprintf(line, sizeof(line), "bg1-pixels = metatile:23 black:%s", mask);
  CHECK(DioramaLayerOrder_ParseLine(&room, line, &error));
  CHECK(DioramaLayerOrder_RoomIsActive(&room));
  const uint16_t *bits = DioramaLayerOrder_PixelMask(&room, 0, 2, 3, 0x23);
  CHECK(bits && bits[0] == 0x8000 && bits[5] == 1 && bits[15] == 1);
  CHECK(!DioramaLayerOrder_PixelMask(&room, 0, 2, 3, 0x24));
  CHECK(!DioramaLayerOrder_PixelMask(&room, 2, 2, 3, 0x23));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg1-pixels = cell:2,3 black:"
      "0000000000000000000000000000000000000000000000000000000000000000",
      &error));
  CHECK(DioramaLayerOrder_PixelMask(&room, 0, 2, 3, 0x23)[0] == 0);
  CHECK(DioramaLayerOrder_PixelMask(&room, 0, 3, 3, 0x23)[0] == 0x8000);
  DioramaPixelLayerOverride saved = room.pixel_layers[0];
  CHECK(!DioramaLayerOrder_ParseLine(&room,
      "bg1-pixels = cell:2,3 black:ZZZZ", &error));
  CHECK(!memcmp(&saved, &room.pixel_layers[0], sizeof(saved)));
  CHECK(DioramaLayerOrder_ParseLine(&room, line, &error));
  CHECK(room.pixel_layers[0].count == 2); /* replaces duplicate selector */
  char text[1024];
  CHECK(DioramaLayerOrder_FormatRoom(&room, text, sizeof(text)) < sizeof(text));
  CHECK(strstr(text, "[layers:03:08]") && strstr(text, line));
  DioramaRoomOverride reparsed = {.used = true};
  for (char *record = strtok(text, "\n"); record; record = strtok(NULL, "\n"))
    if (record[0] != '[')
      CHECK(DioramaLayerOrder_ParseLine(&reparsed, record, &error));
  CHECK(!memcmp(&saved, &reparsed.pixel_layers[0], sizeof(saved)));
}

static void TestTransparentPixelMasks(void) {
  DioramaRoomOverride room = {.used = true}, resolved = {0}, reparsed = {.used = true};
  const char *error = NULL;
  const char *zero = "0000000000000000000000000000000000000000000000000000000000000000";
  char line[256], text[2048];
  snprintf(line, sizeof(line), "bg1-pixels:us+eu = metatile:23 black:8000%s transparent:4000%s",
      zero + 4, zero + 4);
  CHECK(DioramaLayerOrder_ParseLine(&room, line, &error));
  snprintf(line, sizeof(line), "bg1-pixels:us+eu = cell:-1,2 transparent:0001%s", zero + 4);
  CHECK(DioramaLayerOrder_ParseLine(&room, line, &error));
  snprintf(line, sizeof(line), "bg1-pixels:eu = cell:511,2 transparent:0002%s", zero + 4);
  CHECK(DioramaLayerOrder_ParseLine(&room, line, &error));
  snprintf(line, sizeof(line), "bg1-pixels:eu = metatile:23 black:2000%s", zero + 4);
  CHECK(DioramaLayerOrder_ParseLine(&room, line, &error));
  DioramaLayerOrder_ForTerrain(&room, 0, &resolved);
  const DioramaPixelEdit *edit = DioramaLayerOrder_PixelEditAt(&resolved, 0, 1, 2, 0x23);
  CHECK(edit && edit->black[0] == 0x8000 && edit->transparent[0] == 0x4000);
  edit = DioramaLayerOrder_PixelEditAt(&resolved, 0, -1, 2, 0x23);
  CHECK(edit && !edit->black[0] && edit->transparent[0] == 1); /* whole-record cell precedence */
  CHECK(!DioramaLayerOrder_PixelEditAt(&resolved, 1, 0, 0, 0x23));
  DioramaLayerOrder_ForTerrain(&room, 1, &resolved);
  CHECK(!DioramaLayerOrder_PixelEditAt(&resolved, 0, -1, 2, 0x23));
  DioramaLayerOrder_ForTerrain(&room, 2, &resolved);
  CHECK(DioramaLayerOrder_PixelEditAt(&resolved, 0, -1, 2, 0x23)->transparent[0] == 1);
  CHECK(DioramaLayerOrder_PixelEditAt(&resolved, 0, 511, 2, -1)->transparent[0] == 2);
  CHECK(DioramaLayerOrder_PixelEditAt(&resolved, 0, 1023, 2, 0x23)->black[0] == 0x2000);
  CHECK(!DioramaLayerOrder_PixelEditAt(&resolved, 0, 1023, 2, -1));
  const DioramaPixelLayerOverride saved = room.pixel_layers[0];
  snprintf(line, sizeof(line), "bg1-pixels = cell:0,0 black:8000%s transparent:8000%s", zero + 4,
           zero + 4);
  CHECK(!DioramaLayerOrder_ParseLine(&room, line, &error));
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg1-pixels = cell:0,0 transparent:ZZZZ", &error));
  CHECK(!memcmp(&saved, &room.pixel_layers[0], sizeof(saved)));
  CHECK(DioramaLayerOrder_FormatRoom(&room, text, sizeof(text)) < sizeof(text));
  CHECK(strstr(text, " transparent:4000") && strstr(text, " transparent:0001"));
  for (char *record = strtok(text, "\n"); record; record = strtok(NULL, "\n"))
    if (record[0] != '[') CHECK(DioramaLayerOrder_ParseLine(&reparsed, record, &error));
  CHECK(!memcmp(&saved, &reparsed.pixel_layers[0], sizeof(saved)));
  DioramaLayerOrder_ClearRoom(&resolved);
}

static bool SameStamps(const DioramaStampLayerOverride *a,
                        const DioramaStampLayerOverride *b) {
  return a->set_bounds == b->set_bounds && a->x0 == b->x0 && a->y0 == b->y0 &&
      a->x1 == b->x1 && a->y1 == b->y1 && a->count == b->count &&
      !memcmp(a->regional_bounds, b->regional_bounds, sizeof(a->regional_bounds)) &&
      (!a->count || !memcmp(a->cells, b->cells, a->count * sizeof(*a->cells)));
}

static void TestTileStampsRoundTrip(void) {
  DioramaRoomOverride room = {.used = true, .map_group = 3, .map_number = 4};
  const char *error = NULL;
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg2-map = bounds:-4,-2,32,16", &error));
  const char *line = "bg2-stamp = cell:-1,0 metatile:23 "
      "words:0010,4011,8012,E013 bands:0,1,2,1";
  CHECK(DioramaLayerOrder_ParseLine(&room, line, &error));
  CHECK(DioramaLayerOrder_RoomIsActive(&room));
  CHECK(room.stamp_layers[1].count == 1 && room.stamp_layers[1].cells[0].x == -1);
  CHECK(room.stamp_layers[1].cells[0].words[3] == 0xe013);
  CHECK(room.stamp_layers[1].cells[0].bands == (0 | (1 << 2) | (2 << 4) | (1 << 6)));
  CHECK(DioramaLayerOrder_ParseLine(&room, line, &error));
  CHECK(room.stamp_layers[1].count == 1); /* same destination replaces */
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg2-pixels = cell:-1,0 black:"
      "8000000000000000000000000000000000000000000000000000000000000000", &error));
  CHECK(DioramaLayerOrder_PixelMask(&room, 1, -1, 0, 0x23)[0] == 0x8000);
  const DioramaStampLayerOverride saved = room.stamp_layers[1];
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg2-stamp = cell:-1,0 metatile:23 "
      "words:0010,4011,8012,E013 bands:0,1,3,1", &error));
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg2-stamp = cell:512,0 metatile:23 "
      "words:0010,4011,8012,E013 bands:0,1,2,1", &error));
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg2-map = bounds:0,0,513,16", &error));
  CHECK(!memcmp(&saved, &room.stamp_layers[1], sizeof(saved)));
  char text[1024];
  CHECK(DioramaLayerOrder_FormatRoom(&room, text, sizeof(text)) < sizeof(text));
  CHECK(strstr(text, line) && strstr(text, "bg2-map = bounds:-4,-2,32,16"));
  DioramaRoomOverride reparsed = {.used = true};
  for (char *record = strtok(text, "\n"); record; record = strtok(NULL, "\n"))
    if (record[0] != '[')
      CHECK(DioramaLayerOrder_ParseLine(&reparsed, record, &error));
  CHECK(SameStamps(&saved, &reparsed.stamp_layers[1]));
  CHECK(!memcmp(&room.pixel_layers[1], &reparsed.pixel_layers[1], sizeof(room.pixel_layers[1])));
  DioramaLayerOrder_ClearRoom(&reparsed);
  /* Cross both the old 512 cap and a 16-bit count, exercising index growth. */
  for (int i = 0; i < 65536; i++) {
    snprintf(text, sizeof(text), "bg2-stamp = cell:%d,%d metatile:23 "
        "words:0010,4011,8012,E013 bands:0,1,2,1", i % 256, i / 256);
    CHECK(DioramaLayerOrder_ParseLine(&room, text, &error));
  }
  CHECK(room.stamp_layers[1].count == 65537);
  CHECK(DioramaLayerOrder_ParseLine(&room, line, &error));
  CHECK(room.stamp_layers[1].count == 65537); /* duplicates still replace */
  DioramaRoomOverride resolved = {0};
  CHECK(DioramaLayerOrder_ForTerrain(&room, 0, &resolved));
  CHECK(resolved.stamp_layers[1].count == 65537);
  CHECK(resolved.stamp_layers[1].cells != room.stamp_layers[1].cells);
  for (int i = 0; i < 65536; i++) {
    const DioramaTileStamp *cell = DioramaLayerOrder_StampAt(
        &resolved.stamp_layers[1], i % 256, i / 256);
    CHECK(cell && cell->words[3] == 0xe013);
  }
  CHECK(!DioramaLayerOrder_StampAt(&resolved.stamp_layers[1], 256, 255));
  const size_t length = DioramaLayerOrder_FormatRoom(&room, NULL, 0);
  char *large = malloc(length + 1);
  CHECK(large != NULL);
  if (large) {
    CHECK(DioramaLayerOrder_FormatRoom(&room, large, length + 1) == length);
    for (char *record = strtok(large, "\n"); record; record = strtok(NULL, "\n"))
      if (record[0] != '[')
        CHECK(DioramaLayerOrder_ParseLine(&reparsed, record, &error));
    CHECK(SameStamps(&room.stamp_layers[1], &reparsed.stamp_layers[1]));
    free(large);
  }
  DioramaLayerOrder_ClearRoom(&resolved);
  DioramaLayerOrder_ClearRoom(&reparsed);
  DioramaLayerOrder_ClearRoom(&room);
  CHECK(!room.stamp_layers[1].cells && !room.stamp_layers[1].count);
}

static void TestBlankTilesAndFraming(void) {
  DioramaRoomOverride room = {.used = true, .map_group = 1, .map_number = 4};
  DioramaRoomOverride resolved = {0};
  const char *error = NULL;
  CHECK(DioramaLayerOrder_ParseLine(&room, "framing:us+eu = x:-40 y:0", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room, "framing:jp = x:16 y:-8", &error));
  CHECK(DioramaLayerOrder_RoomIsActive(&room));
  CHECK(!DioramaLayerOrder_ParseLine(&room, "framing = x:65 y:0", &error));
  CHECK(!DioramaLayerOrder_ParseLine(&room, "framing = x:0 y:-65", &error));
  CHECK(!DioramaLayerOrder_ParseLine(&room, "framing = x:0 y:0 garbage", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg1-stamp:us+eu = cell:-2,-1 "
      "metatile:00 words:blank bands:1,1,1,1", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg1-pixels:us+eu = metatile:00 black:"
      "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF", &error));
  CHECK(DioramaLayerOrder_ForTerrain(&room, 0, &resolved));
  CHECK(resolved.framing[0].x == -40 && resolved.framing[0].y == 0);
  CHECK(resolved.stamp_layers[0].cells[0].blank);
  CHECK(!DioramaLayerOrder_PixelMask(&resolved, 0, -2, -1, -1));
  CHECK(DioramaLayerOrder_PixelMask(&resolved, 0, -2, -1, 0));
  CHECK(DioramaLayerOrder_ForTerrain(&room, 1, &resolved));
  CHECK(resolved.framing[0].x == 16 && resolved.framing[0].y == -8);
  CHECK(resolved.stamp_layers[0].count == 0);
  char text[2048];
  CHECK(DioramaLayerOrder_FormatRoom(&room, text, sizeof(text)) < sizeof(text));
  CHECK(strstr(text, "framing:us+eu = x:-40 y:0"));
  CHECK(strstr(text, "words:blank"));
  DioramaRoomOverride reparsed = {.used = true};
  for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n"))
    if (line[0] != '[') CHECK(DioramaLayerOrder_ParseLine(&reparsed, line, &error));
  CHECK(!memcmp(room.framing, reparsed.framing, sizeof(room.framing)));
  for (unsigned bg = 0; bg < 2; bg++)
    CHECK(SameStamps(&room.stamp_layers[bg], &reparsed.stamp_layers[bg]));
  DioramaLayerOrder_ClearRoom(&room);
  DioramaLayerOrder_ClearRoom(&resolved);
  DioramaLayerOrder_ClearRoom(&reparsed);
}

static void TestRegionalTileKeys(void) {
  DioramaRoomOverride room = {.used = true, .map_group = 3, .map_number = 4};
  DioramaRoomOverride resolved = {0};
  const char *error = NULL;
  const char *const suffixes[] = {"", ":jp", ":ge"};
  char line[256];
  for (unsigned profile = 0; profile < 3; profile++) {
    const char *suffix = suffixes[profile];
    snprintf(line, sizeof(line), "bg1-pixels%s = cell:0,0 black:%04X%060X",
             suffix, 0x8000u >> profile, 0);
    CHECK(DioramaLayerOrder_ParseLine(&room, line, &error));
    snprintf(line, sizeof(line), "bg1-virtual%s = metatile:23 band:%u", suffix, profile);
    CHECK(DioramaLayerOrder_ParseLine(&room, line, &error));
    snprintf(line, sizeof(line), "bg1-map%s = bounds:-%u,0,32,16", suffix, profile + 1);
    CHECK(DioramaLayerOrder_ParseLine(&room, line, &error));
    snprintf(line, sizeof(line), "bg1-stamp%s = cell:-1,0 metatile:23 "
             "words:%04X,0010,0010,0010 bands:0,1,2,1", suffix, 0x10 + profile);
    CHECK(DioramaLayerOrder_ParseLine(&room, line, &error));
  }
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg1-virtual:us+jp+eu = cells:1,0-1,0 band:0", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room, "bg1 = z:0.6", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg2-virtual:us+jp+eu = metatile:23 band:0", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg2-map:us+jp+eu = bounds:-1,0,32,16", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg2-pixels = cell:0,0 black:80000000000000000000000000000000"
      "00000000000000000000000000000000", &error));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg2-stamp = cell:0,0 metatile:23 words:0010,0010,0010,0010 bands:0,1,2,1", &error));
  CHECK(DioramaLayerOrder_RoomIsActive(&room));
  const DioramaRoomOverride saved = room;
  CHECK(!DioramaLayerOrder_ParseLine(&room,
      "bg1-pixels:xx = cell:0,0 black:00000000000000000000000000000000"
      "00000000000000000000000000000000", &error));
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg1-map:jp+ = bounds:0,0,32,16", &error));
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg1:eu = z:0.5", &error));
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg1-virtual:jp = z:0.5", &error));
  CHECK(!memcmp(&room, &saved, sizeof(room)));
  CHECK(!DioramaLayerOrder_ForTerrain(&room, 3, &resolved));
  CHECK(!DioramaLayerOrder_ForTerrain(&room, 0, &room));
  char text[4096];
  CHECK(DioramaLayerOrder_FormatRoom(&room, text, sizeof(text)) < sizeof(text));
  CHECK(strstr(text, "bg1-pixels = cell:0,0"));
  CHECK(strstr(text, "bg1-pixels:jp = cell:0,0"));
  CHECK(strstr(text, "bg1-pixels:eu = cell:0,0"));
  CHECK(strstr(text, "bg2-map:us+jp+eu = bounds:"));
  CHECK(strstr(text, "bg2-virtual:us+jp+eu = metatile:23 band:0"));
  DioramaRoomOverride reparsed = {.used = true};
  for (char *record = strtok(text, "\n"); record; record = strtok(NULL, "\n"))
    if (record[0] != '[')
      CHECK(DioramaLayerOrder_ParseLine(&reparsed, record, &error));
  for (unsigned profile = 0; profile < 3; profile++) {
    CHECK(DioramaLayerOrder_ForTerrain(&reparsed, profile, &resolved));
    CHECK(resolved.pixel_layers[0].count == 1);
    const uint16_t *mask = DioramaLayerOrder_PixelMask(&resolved, 0, 0, 0, 0x23);
    CHECK(mask && mask[0] == (0x8000u >> profile));
    CHECK(DioramaLayerOrder_VirtualBand(&resolved, 0, 0, 0, 0x23, 0) == (int)profile);
    CHECK(DioramaLayerOrder_VirtualBand(&resolved, 0, 1, 0, 0x23, 0) == 0);
    CHECK(resolved.stamp_layers[0].count == 1);
    CHECK(resolved.stamp_layers[0].cells[0].words[0] == 0x10 + profile);
    CHECK(resolved.stamp_layers[0].x0 == -(int)(profile + 1));
    CHECK(resolved.planes[SR_PPU_OVERLAY_BG1].set_z);
    CHECK(resolved.stamp_layers[1].set_bounds);
    CHECK(DioramaLayerOrder_VirtualBand(&resolved, 1, 0, 0, 0x23, 0) == 0);
    CHECK(resolved.pixel_layers[1].count == (profile == 0 ? 1 : 0));
    CHECK(resolved.stamp_layers[1].count == (profile == 0 ? 1 : 0));
  }
  DioramaLayerOrderTable *table = calloc(1, sizeof(*table));
  CHECK(table != NULL);
  if (!table) return;
  DioramaRoomOverride *entry = DioramaLayerOrder_FindOrAdd(table, 3, 4);
  CHECK(entry != NULL);
  if (!entry) { free(table); return; }
  *entry = room;
  CHECK(DioramaLayerOrder_MergeManifest(table, "# keep\n[layers:03:04]\n"
      "bg1-pixels:jp = obsolete\n", NULL, text, sizeof(text)) < sizeof(text));
  CHECK(strstr(text, "# keep") && !strstr(text, "obsolete"));
  CHECK(strstr(text, "bg1-stamp:eu") && strstr(text, "bg1-map:jp"));
  DioramaLayerOrder_ClearTable(table); /* owns the transferred `room` */
  DioramaLayerOrder_ClearRoom(&resolved);
  DioramaLayerOrder_ClearRoom(&reparsed);
  free(table);
}

static void TestCyclicPageExtendedRows(void) {
  DioramaTileStamp cells[] = {
    {.x = 3, .y = 0}, {.x = 3, .y = -1}, {.x = 3, .y = 16},
    {.x = 19, .y = 16, .blank = true}, {.x = -1, .y = 16},
  };
  DioramaStampLayerOverride layer = {.cells = cells, .count = 5};
  CHECK(DioramaLayerOrder_ExtendedRowStampAt(&layer, 3, 0, 16, 16, kActionBgEdge_Repeat) ==
        &cells[0]);
  CHECK(!DioramaLayerOrder_ExtendedRowStampAt(&layer, 19, 0, 16, 16, kActionBgEdge_Repeat));
  CHECK(DioramaLayerOrder_ExtendedRowStampAt(&layer, 35, -1, 16, 16, kActionBgEdge_Repeat) ==
        &cells[1]);
  CHECK(DioramaLayerOrder_ExtendedRowStampAt(&layer, 35, 16, 16, 16, kActionBgEdge_Repeat) ==
        &cells[2]);
  CHECK(DioramaLayerOrder_ExtendedRowStampAt(&layer, -13, 16, 16, 16, kActionBgEdge_Repeat) ==
        &cells[2]);
  CHECK(DioramaLayerOrder_ExtendedRowStampAt(&layer, 19, 16, 16, 16, kActionBgEdge_Repeat) ==
        &cells[3]);
  CHECK(DioramaLayerOrder_ExtendedRowStampAt(&layer, -1, 16, 16, 16, kActionBgEdge_Repeat) ==
        &cells[4]);
  CHECK(!DioramaLayerOrder_ExtendedRowStampAt(&layer, 35, 16, 0, 0, kActionBgEdge_Repeat));
  CHECK(!DioramaLayerOrder_ExtendedRowStampAt(&layer, 35, 32, 16, 16, kActionBgEdge_Repeat));
  CHECK(!DioramaLayerOrder_ExtendedRowStampAt(&layer, 36, 16, 16, 16, kActionBgEdge_Repeat));
  for (ActionBgEdgeMode edge = kActionBgEdge_Transparent; edge <= kActionBgEdge_RawWrap; ++edge) {
    const bool cycles = edge == kActionBgEdge_Repeat || edge == kActionBgEdge_RawWrap;
    CHECK((DioramaLayerOrder_ExtendedRowStampAt(&layer, 35, -1, 16, 16, edge) != NULL) == cycles);
    CHECK((DioramaLayerOrder_ExtendedRowStampAt(&layer, -13, 16, 16, 16, edge) != NULL) == cycles);
    CHECK((DioramaLayerOrder_ExtendedRowStampAt(&layer, 35, 16, 16, 16, edge) != NULL) == cycles);
    /* An exact negative cell and a far authored blank are never suppressed. */
    CHECK(DioramaLayerOrder_ExtendedRowStampAt(&layer, -1, 16, 16, 16, edge) == &cells[4]);
    CHECK(DioramaLayerOrder_ExtendedRowStampAt(&layer, 19, 16, 16, 16, edge) == &cells[3]);
  }
}

static void TestBackgroundPolicyPersistence(void) {
  DioramaRoomOverride room = {.used = true, .map_group = 7, .map_number = 3};
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg1-policy = edge:world motion:normal horizontal:available vertical:fixed"
      " top:0 bottom:48 bands:1", NULL));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg1-policy-band = index:0 rows:0,136 anchor:screen edge:mirror"
      " motion:fill horizontal:fixed left:32 right:64", NULL));
  CHECK(DioramaLayerOrder_RoomIsActive(&room));
  CHECK(room.bg_policy[0].band_mask == 1);
  CHECK(!DioramaBgPolicy_IsAuthored(&room.bg_policy[1]));
  DioramaBgPolicyOverride previous = room.bg_policy[0];
  CHECK(!DioramaLayerOrder_ParseLine(&room,
      "bg1-policy = edge:repeat horizontal:fixed left:129 right:0", NULL));
  CHECK(!DioramaLayerOrder_ParseLine(&room,
      "bg1-policy = edge:mirror edge:repeat", NULL));
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg1-policy = horizontal:inherit", NULL));
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg1-policy = left:4", NULL));
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg1-policy:jp = edge:mirror", NULL));
  CHECK(!memcmp(&room.bg_policy[0], &previous, sizeof(previous)));
  room.section = kDioramaLayerSection_AitosWaterfall;
  CHECK(!DioramaLayerOrder_ParseLine(&room, "bg1-policy = edge:mirror", NULL));
  room.section = kDioramaLayerSection_Room;
  char text[2048];
  CHECK(DioramaLayerOrder_FormatRoom(&room, text, sizeof(text)) < sizeof(text));
  CHECK(strstr(text, "bg1-policy = edge:world motion:normal horizontal:available") != NULL);
  DioramaRoomOverride copy = {.used = true};
  for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n"))
    if (*line != '[') CHECK(DioramaLayerOrder_ParseLine(&copy, line, NULL));
  CHECK(!memcmp(copy.bg_policy, room.bg_policy, sizeof(copy.bg_policy)));
  DioramaRoomOverride terrain = {0};
  CHECK(DioramaLayerOrder_ForTerrain(&room, 1, &terrain));
  CHECK(!memcmp(terrain.bg_policy, room.bg_policy, sizeof(room.bg_policy)));
  CHECK(DioramaLayerOrder_ParseLine(&copy, "bg1-policy = bands:0", NULL));
  CHECK(copy.bg_policy[0].set_bands && !copy.bg_policy[0].band_count &&
        !copy.bg_policy[0].band_mask);
  DioramaLayerOrder_ClearRoom(&room);
  DioramaLayerOrder_ClearRoom(&copy);
  DioramaLayerOrder_ClearRoom(&terrain);
}

static void TestDeathHeimIndependentScenes(void) {
  DioramaLayerOrderTable table = {0};
  uint8_t group, map, section;
  CHECK(DioramaLayerOrder_ParseScopedSection("layers:07:01:completion", &group, &map, &section));
  CHECK(group == 7 && map == 1 && section == kDioramaLayerSection_DeathHeimCompletion);
  CHECK(!DioramaLayerOrder_ParseScopedSection("layers:07:02:completion", NULL, NULL, NULL));
  DioramaRoomOverride *a = DioramaLayerOrder_FindOrAdd(&table, 7, 1);
  CHECK(DioramaLayerOrder_ParseLine(a, "bg2 = z:0.8 transparent:black", NULL));
  CHECK(DioramaLayerOrder_ParseLine(a, "bg2-policy = edge:repeat", NULL));
  DioramaResolvedLayer resolved[32];
  const int count = sizeof(kDefaults) / sizeof(kDefaults[0]);
  CHECK(DioramaLayerOrder_ResolveSection(
      &table, 7, 1, section, kDefaults, count, resolved, 32) == count);
  for (int i = 0; i < count; i++) CHECK(resolved[i].z == kDefaults[i].z);
  DioramaTransparentFill fill;
  CHECK(!DioramaLayerOrder_ResolveTransparentFill(
      &table, 7, 1, section, SR_PPU_OVERLAY_BG2, &fill, NULL));
  DioramaRoomOverride *b = DioramaLayerOrder_FindOrAddSection(&table, 7, 1, section);
  CHECK(DioramaLayerOrder_ParseLine(b, "bg2 = z:0.3", NULL));
  CHECK(DioramaLayerOrder_ParseLine(b, "bg2-policy = edge:transparent bands:0", NULL));
  CHECK(a->bg_policy[1].edge == kActionBgEdge_Repeat);
  CHECK(b->bg_policy[1].edge == kActionBgEdge_Transparent);
  CHECK(!b->virtual_layers[1].cell_span_count);
  CHECK(DioramaLayerOrder_ResolveSection(
      &table, 7, 1, section, kDefaults, count, resolved, 32) == count);
  for (int i = 0; i < count; i++)
    CHECK(resolved[i].z == (kDefaults[i].plane == SR_PPU_OVERLAY_BG2 ? 0.3f : kDefaults[i].z));
  char text[4096];
  CHECK(DioramaLayerOrder_MergeManifest(
      &table, "; scenes\n", NULL, text, sizeof(text)) < sizeof(text));
  CHECK(strstr(text, "[layers:07:01]") && strstr(text, "[layers:07:01:completion]"));
  CHECK(strstr(text, "bg2-policy = edge:transparent bands:0"));
  DioramaLayerOrder_ClearTable(&table);
}

static void TestSceneryGrade(void) {
  DioramaRoomOverride room={.used=true,.map_group=5,.map_number=1};
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "scenery-grade = strength:0.48 saturation:1.25 shadows:34675e highlights:d9d38b",NULL));
  CHECK(room.scenery_grade.set && room.scenery_grade.shadows==0x34675e);
  const DioramaSceneryGrade before=room.scenery_grade;
  CHECK(!DioramaLayerOrder_ParseLine(&room,
      "scenery-grade = strength:nan saturation:1 shadows:ffffff highlights:ffffff",NULL));
  CHECK(!memcmp(&before,&room.scenery_grade,sizeof(before)));
  CHECK(!DioramaLayerOrder_ParseLine(&room,
      "scenery-grade:jp = strength:1 saturation:1 shadows:ffffff highlights:ffffff",NULL));
  char text[512];
  CHECK(DioramaLayerOrder_FormatRoom(&room, text, sizeof(text)) < sizeof(text));
  DioramaRoomOverride copy={.used=true,.map_group=5,.map_number=1};
  for(char *line=strtok(text,"\n");line;line=strtok(NULL,"\n"))
    if(*line!='[')CHECK(DioramaLayerOrder_ParseLine(&copy,line,NULL));
  CHECK(copy.scenery_grade.shadows == before.shadows &&
        copy.scenery_grade.highlights == before.highlights);
  CHECK(fabsf(copy.scenery_grade.strength-before.strength)<.0001f);
  CHECK(copy.scenery_grade.saturation==before.saturation);
  CHECK(DioramaLayerOrder_RoomIsActive(&copy));
  DioramaLayerOrder_ClearRoom(&room);
  DioramaLayerOrder_ClearRoom(&copy);
}

static void TestNativeBloom(void) {
  DioramaRoomOverride room={.used=true,.map_group=7,.map_number=8};
  const char *line = "native-bloom = strength:0.8 radius:7 threshold:0.28 saturation:1.18 "
                     "contrast:1.08 light:1.1 receivers:6";
  CHECK(DioramaLayerOrder_ParseLine(&room,line,NULL));
  CHECK(room.native_bloom.set && room.native_bloom.receivers==6);
  CHECK(room.native_bloom.dust==DioramaNativeBloom_Default().dust);
  const char *clouds =
      "native-bloom = strength:0.8 radius:7 threshold:0.28 saturation:1.18 contrast:1.08 light:1.1 "
      "receivers:6 dust:0.45 dust-scale:1.7 dust-speed:3 dust-blue:123456 dust-rose:abcdef";
  CHECK(DioramaLayerOrder_ParseLine(&room,clouds,NULL));
  const DioramaNativeBloom before=room.native_bloom;
  CHECK(!DioramaLayerOrder_ParseLine(&room,
                                     "native-bloom = strength:nan radius:7 threshold:0.28 "
                                     "saturation:1.18 contrast:1.08 light:1.1 receivers:6",
                                     NULL));
  CHECK(!memcmp(&room.native_bloom,&before,sizeof(before)));
  CHECK(!DioramaLayerOrder_ParseLine(&room,
                                     "native-bloom = strength:1 radius:7 threshold:0.28 "
                                     "saturation:1 contrast:1 light:1 receivers:7",
                                     NULL));
  const char *invalid[]={"dust:2 dust-scale:1 dust-speed:1 dust-blue:123456 dust-rose:abcdef",
    "dust:.3 dust-scale:.4 dust-speed:1 dust-blue:123456 dust-rose:abcdef",
    "dust:.3 dust-scale:1 dust-speed:1.5 dust-blue:123456 dust-rose:abcdef",
    "dust:.3 dust-scale:1 dust-speed:5 dust-blue:123456 dust-rose:abcdef",
    "dust:.3 dust-scale:1 dust-speed:1 dust-blue:invalid dust-rose:abcdef",
    "dust:.3 dust-scale:1 dust-speed:1 dust-blue:123456 dust-rose:abcdef junk"};
  for(unsigned i=0;i<sizeof(invalid)/sizeof(*invalid);++i) {
    char bad[512];
    snprintf(bad, sizeof(bad), "%s %s", line, invalid[i]);
    CHECK(!DioramaLayerOrder_ParseLine(&room,bad,NULL));
    CHECK(!memcmp(&room.native_bloom,&before,sizeof(before)));
  }
  char text[512];
  CHECK(DioramaLayerOrder_FormatRoom(&room, text, sizeof(text)) < sizeof(text));
  DioramaRoomOverride copy={.used=true,.map_group=7,.map_number=8};
  for(char *p=strtok(text,"\n");p;p=strtok(NULL,"\n"))
    if(*p!='[')CHECK(DioramaLayerOrder_ParseLine(&copy,p,NULL));
  CHECK(copy.native_bloom.set && copy.native_bloom.receivers==6 && copy.native_bloom.radius==7);
  CHECK(fabsf(copy.native_bloom.strength-before.strength)<.0001f);
  CHECK(copy.native_bloom.dust==before.dust && copy.native_bloom.dust_scale==before.dust_scale);
  CHECK(copy.native_bloom.dust_speed == 3 && copy.native_bloom.dust_blue == 0x123456 &&
        copy.native_bloom.dust_rose == 0xabcdef);
  CHECK(DioramaLayerOrder_RoomIsActive(&copy));
}

static void TestTrunkSettings(void) {
  DioramaRoomOverride room={.used=true,.map_group=6,.map_number=6};
  const char *line="trunk = enabled:1 depth:0.38 recess:0.24 wrap:1 gust:0.6 frost:0.4 bark:0";
  CHECK(DioramaLayerOrder_ParseLine(&room,line,NULL));
  CHECK(room.trunk.set&&room.trunk.enabled&&room.trunk.gust==.6f);
  char text[512];
  CHECK(DioramaLayerOrder_FormatRoom(&room, text, sizeof(text)) < sizeof(text));
  const char *record = strstr(text, "trunk = ");
  CHECK(record != NULL);
  DioramaRoomOverride copy={.used=true,.map_group=6,.map_number=6};
  CHECK(record&&DioramaLayerOrder_ParseLine(&copy,record,NULL));
  CHECK(!memcmp(&room.trunk,&copy.trunk,sizeof(room.trunk)));
  const char *invalid[]={
    "trunk = enabled:1 depth:nan recess:0.24 wrap:1 gust:1 frost:1 bark:1",
    "trunk = enabled:1 depth:0.5 recess:0.24 wrap:1 gust:1 frost:1 bark:1",
    "trunk = enabled:1 depth:0.38 recess:0.4 wrap:1 gust:1 frost:1 bark:1",
    "trunk = enabled:2 depth:0.38 recess:0.24 wrap:1 gust:1 frost:1 bark:1",
    "trunk:jp = enabled:1 depth:0.38 recess:0.24 wrap:1 gust:1 frost:1 bark:1"};
  for(unsigned i=0;i<sizeof(invalid)/sizeof(*invalid);++i) {
    CHECK(!DioramaLayerOrder_ParseLine(&copy,invalid[i],NULL));
    CHECK(!memcmp(&room.trunk,&copy.trunk,sizeof(room.trunk)));
  }
  copy.map_number = 5;
  CHECK(!DioramaLayerOrder_ParseLine(&copy, line, NULL));
  CHECK(!DioramaTrunk_Resolve(6,5,&copy).enabled);
  CHECK(DioramaTrunk_Resolve(6,7,NULL).enabled);
  for(int mode=kAction3D_Off;mode<kAction3D_Count;++mode){
    CHECK(DioramaTrunk_ResolveForMode(mode,6,6,&room).enabled==(mode==kAction3D_Voxel));
    CHECK(DioramaTrunk_ResolveForMode(mode,6,7,NULL).enabled==(mode==kAction3D_Voxel));
    CHECK(!DioramaTrunk_ResolveForMode(mode,2,5,NULL).enabled);
  }
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "trunk = enabled:0 depth:0.38 recess:0.24 wrap:1 gust:1 frost:1 bark:1",NULL));
  CHECK(!DioramaTrunk_Resolve(6,6,&room).enabled);
  CHECK(!DioramaTrunk_ResolveForMode(kAction3D_Voxel,6,6,&room).enabled);
}


static void TestVoxelAuthoringCodec(void) {
  DioramaRoomOverride room = {.used=true, .map_group=2, .map_number=1};
  const char *error = NULL;
  CHECK(DioramaLayerOrder_ParseLine(
      &room,
      "voxel-cell:all = cell:-1,511 front:-0.4 back:0.8 width:24 offset:-4 backing:fill "
      "back-art:1,8410,8411,C412,C413,8,0,8 top-art:0,0010,0011,0012,0013,0,0,16 side-art:auto",
      &error));
  CHECK(error == NULL && room.voxel.cell_count == 1);
  CHECK(room.voxel.cells[0].fields == 255 && room.voxel.cells[0].terrain_mask == 7);
  CHECK(room.voxel.cells[0].backing_art.words[3] == 0xC413 && !room.voxel.cells[0].side_art.set);
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "voxel-object:jp+eu = source:A123 parent:9123 animation:0000 mode:extruded "
      "offset:-0.4 thickness:0.8 width:0.125", &error));
  CHECK(room.voxel.object_count == 1 && room.voxel.objects[0].fields == 15);
  CHECK(DioramaLayerOrder_RoomIsActive(&room));
  char text[2048];
  CHECK(DioramaLayerOrder_FormatRoom(&room, text, sizeof(text)) < sizeof(text));
  CHECK(strstr(text, "voxel-cell:us+jp+eu =") != NULL);
  DioramaRoomOverride copy = {.used=true, .map_group=2, .map_number=1};
  char *line = strtok(text, "\n");
  while (line) {
    if (line[0] != '[') CHECK(DioramaLayerOrder_ParseLine(&copy, line, &error));
    line = strtok(NULL, "\n");
  }
  CHECK(!memcmp(&room.voxel, &copy.voxel, sizeof(room.voxel)));
  const char *invalid[] = {
    "voxel-cell = cell:0,0",
    "voxel-cell = cell:0,0 front:nan",
    "voxel-cell = cell:0,0 back:inf",
    "voxel-cell = cell:0,0 front:.3 back:.2",
    "voxel-cell = cell:0,0 width:0",
    "voxel-cell = cell:0,0 offset:33",
    "voxel-cell = cell:0,0 front:.9",
    "voxel-cell = cell:0,0 width:1 width:2",
    "voxel-cell = cell:0,0 auto:1 width:2",
    "voxel-cell = cell:0,0 top-art:2,0000,0000,0000,0000,0,0,16",
    "voxel-cell = cell:0,0 top-art:0,10000,0000,0000,0000,0,0,16",
    "voxel-cell = cell:0,0 top-art:0,0000,0000,0000,0000,0,0,12",
    "voxel-cell = cell:0,0 top-art:0,0000,0000,0000,0000,9,0,8",
    "voxel-cell = cell:512,0 width:12",
    "voxel-cell = cell:0,-513 width:12",
    "voxel-cell = cell:0,0 backing:invalid",
    "voxel-cell = cell:0,0 unsupported:1",
    "voxel-cell:moon = cell:0,0 auto:1",
    "voxel-object = source:0000 mode:flat",
    "voxel-object = source:10000 mode:flat",
    "voxel-object = source:ZZZZ mode:flat",
    "voxel-object = source:1234",
    "voxel-object = source:1234 mode:unknown",
    "voxel-object = source:1234 parent:1 parent:2 mode:flat",
    "voxel-object = source:1234 mode:flat mode:extruded",
    "voxel-object = source:1234 thickness:-.1",
    "voxel-object = source:1234 width:4.1",
    "voxel-object = source:1234 offset:-.5",
    "voxel-object = source:1234 width:nan"
  };
  for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
    CHECK(!DioramaLayerOrder_ParseLine(&copy, invalid[i], &error));
    CHECK(error != NULL && !memcmp(&room.voxel, &copy.voxel, sizeof(room.voxel)));
  }
  const uint64_t hash = DioramaLayerOrder_VoxelGeometryKey(&copy, false);
  copy.voxel.cells[0].side_art.words[0] = 0x9999; /* auto art has no latent dependency. */
  CHECK(DioramaLayerOrder_VoxelGeometryKey(&copy, false) == hash);
  CHECK(DioramaLayerOrder_VoxelGeometryInputsEqual(&room, &copy, false));
  copy.voxel.cells[0].backing_art.words[0] ^= 1;
  CHECK(DioramaLayerOrder_VoxelGeometryKey(&copy, false) != hash);
  CHECK(!DioramaLayerOrder_VoxelGeometryInputsEqual(&room, &copy, false));
  copy.voxel = room.voxel;
  copy.voxel.cells[0].fields &= ~kDioramaVoxelCell_SideArt;
  CHECK(DioramaLayerOrder_VoxelGeometryKey(&copy, false) != hash);
  CHECK(!DioramaLayerOrder_VoxelGeometryInputsEqual(&room, &copy, false));
  copy.voxel = room.voxel;
  copy.voxel.objects[0].width_scale = 1;
  CHECK(DioramaLayerOrder_VoxelGeometryKey(&copy, false) != hash);
  CHECK(!DioramaLayerOrder_VoxelGeometryInputsEqual(&room, &copy, false));

  copy.voxel = room.voxel;
  CHECK(DioramaLayerOrder_ParseLine(&copy,
      "bg2-stamp = cell:1,2 metatile:03 words:0010,0011,0012,0013 bands:1,1,1,1", NULL));
  CHECK(DioramaLayerOrder_VoxelGeometryInputsEqual(&room, &copy, false));
  CHECK(DioramaLayerOrder_VoxelGeometryKey(&room, false) ==
        DioramaLayerOrder_VoxelGeometryKey(&copy, false));
  CHECK(!DioramaLayerOrder_VoxelGeometryInputsEqual(&room, &copy, true));
  CHECK(DioramaLayerOrder_VoxelGeometryKey(&room, true) !=
        DioramaLayerOrder_VoxelGeometryKey(&copy, true));

  CHECK(DioramaLayerOrder_ParseLine(&room, "bg1-pixels = cell:1,2 transparent:"
      "8000000000000000000000000000000000000000000000000000000000000000", NULL));
  CHECK(DioramaLayerOrder_ParseLine(&copy, "bg1-pixels = cell:1,2 transparent:"
      "8000000000000000000000000000000000000000000000000000000000000000", NULL));
  CHECK(DioramaLayerOrder_VoxelGeometryInputsEqual(&room, &copy, false));
  CHECK(DioramaLayerOrder_VoxelGeometryKey(&room, false) ==
        DioramaLayerOrder_VoxelGeometryKey(&copy, false));
  copy.pixel_layers[0].edits[0].transparent[0] ^= 1;
  CHECK(!DioramaLayerOrder_VoxelGeometryInputsEqual(&room, &copy, false));
  CHECK(DioramaLayerOrder_VoxelGeometryKey(&room, false) !=
        DioramaLayerOrder_VoxelGeometryKey(&copy, false));
  copy.pixel_layers[0].edits[0].transparent[0] ^= 1;

  CHECK(DioramaLayerOrder_ParseLine(&room,
      "bg1-map = bounds:-2,0,4,6", NULL));
  CHECK(DioramaLayerOrder_ParseLine(&copy,
      "bg1-map = bounds:-1,0,4,6", NULL));
  CHECK(!DioramaLayerOrder_VoxelGeometryInputsEqual(&room, &copy, false));
  CHECK(DioramaLayerOrder_VoxelGeometryKey(&room, false) !=
        DioramaLayerOrder_VoxelGeometryKey(&copy, false));
  DioramaLayerOrder_ClearRoom(&copy);
  DioramaLayerOrder_ClearRoom(&room);
}

static void TestVoxelAuthoringRegionsAndLimits(void) {
  DioramaRoomOverride room = {.used=true, .map_group=2, .map_number=1}, resolved = {0};
  CHECK(DioramaLayerOrder_ParseLine(&room, "voxel-cell:all = cell:1,2 front:.1 width:24", NULL));
  CHECK(DioramaLayerOrder_ParseLine(&room, "voxel-cell:jp = cell:1,2 auto:1", NULL));
  CHECK(DioramaLayerOrder_ParseLine(&room, "voxel-object:all = source:1234 mode:extruded", NULL));
  CHECK(DioramaLayerOrder_ParseLine(&room, "voxel-object:all = source:1234 parent:2345 mode:flat",
                                    NULL));
  CHECK(DioramaLayerOrder_ParseLine(&room, "voxel-object:jp = source:1234 mode:auto", NULL));
  CHECK(DioramaLayerOrder_ForTerrain(&room, 0, &resolved));
  CHECK(resolved.voxel.cell_count == 1 && resolved.voxel.cells[0].fields == 5);
  CHECK(DioramaVoxelEdits_Object(&resolved.voxel, 0x1234, 0x2345, 0)->mode ==
        kDioramaVoxelObject_Flat);
  CHECK(DioramaVoxelEdits_Object(&resolved.voxel, 0x1234, 0, 0)->mode ==
        kDioramaVoxelObject_Extruded);
  CHECK(DioramaLayerOrder_ForTerrain(&room, 1, &resolved));
  CHECK(resolved.voxel.cell_count == 1 && !resolved.voxel.cells[0].fields);
  CHECK(resolved.voxel.object_count == 2);
  CHECK(DioramaVoxelEdits_Object(&resolved.voxel, 0x1234, 0x2345, 0)->mode ==
        kDioramaVoxelObject_Auto);
  CHECK(!DioramaVoxelEdits_Object(&resolved.voxel, 0, 0, 0));
  CHECK(!DioramaVoxelEdits_Cell(&resolved.voxel, 9, 9));
  CHECK(DioramaLayerOrder_ForTerrain(&room, 2, &resolved));
  CHECK(resolved.voxel.cell_count == 1 && resolved.voxel.cells[0].width == 24);
  DioramaLayerOrder_ClearRoom(&resolved);
  DioramaLayerOrder_ClearRoom(&room);
  room.used = true;
  char line[128];
  for (unsigned i = 0; i < kDioramaVoxelCellMax; ++i) {
    snprintf(line, sizeof(line), "voxel-cell = cell:%u,0 width:12", i);
    CHECK(DioramaLayerOrder_ParseLine(&room, line, NULL));
  }
  CHECK(!DioramaLayerOrder_ParseLine(&room, "voxel-cell = cell:256,0 width:12", NULL));
  CHECK(DioramaLayerOrder_ParseLine(&room, "voxel-cell = cell:0,0 width:8", NULL));
  CHECK(room.voxel.cell_count == kDioramaVoxelCellMax &&
        DioramaVoxelEdits_Cell(&room.voxel, 0, 0)->width == 8);
  for (unsigned i = 1; i <= kDioramaVoxelObjectMax; ++i) {
    snprintf(line, sizeof(line), "voxel-object = source:%04X mode:flat", i);
    CHECK(DioramaLayerOrder_ParseLine(&room, line, NULL));
  }
  CHECK(!DioramaLayerOrder_ParseLine(&room, "voxel-object = source:FFFF mode:flat", NULL));
  CHECK(DioramaLayerOrder_ParseLine(&room, "voxel-object = source:0001 mode:extruded", NULL));
  CHECK(room.voxel.object_count == kDioramaVoxelObjectMax);
  CHECK(DioramaVoxelEdits_Object(&room.voxel, 1, 0, 0)->mode == kDioramaVoxelObject_Extruded);
  DioramaLayerOrder_ClearRoom(&room);
  CHECK(!room.voxel.cell_count && !room.voxel.object_count);
}

static void TestVoxelCompactRegionsAndShapes(void) {
  DioramaRoomOverride room = {.used=true, .map_group=2, .map_number=3}, copy = {0}, resolved = {0};
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "voxel-cell:all = cell:-8,-4 size:32,24 front:-.2 back:.6 width:12 offset:2 "
      "backing:replace back-art:0,0010,4011,8012,C013,0,0,16 "
      "top-art:auto side-art:1,0200,0201,0202,0203,8,8,8 "
      "front-art:0,0020,4021,8022,C023,0,0,8 left-art:auto "
      "right-art:1,0230,4231,8232,C233,8,0,8 bottom-art:auto "
      "faces:front+top+left shape:curve front-end:.4 back-end:.8", NULL));
  const DioramaVoxelCell *c = &room.voxel.cells[0];
  CHECK(room.voxel.cell_count == 1 && c->fields == 65535);
  CHECK(c->w == 32 && c->h == 24 && c->shape_y == -64 && c->shape_h == 384);
  CHECK(c->faces ==
        (kDioramaVoxelFaceMask_Front | kDioramaVoxelFaceMask_Top | kDioramaVoxelFaceMask_Left));
  CHECK(DioramaVoxelEdits_Cell(&room.voxel, 23, 19) == c);
  CHECK(!DioramaVoxelEdits_Cell(&room.voxel, 24, 19));
  CHECK(!DioramaVoxelEdits_Cell(&room.voxel, -9, -4));
  /* One compact record covers 768 cells; serialization retains its domain. */
  char text[2048];
  CHECK(DioramaLayerOrder_FormatRoom(&room, text, sizeof(text)) < sizeof(text));
  CHECK(strstr(text, "size:32,24") && strstr(text, "shape-span:-64,384"));
  char *line = strtok(text, "\n");
  while (line) {
    if (line[0] != '[') CHECK(DioramaLayerOrder_ParseLine(&copy, line, NULL));
    line = strtok(NULL, "\n");
  }
  CHECK(!memcmp(&room.voxel, &copy.voxel, sizeof(room.voxel)));
  const char *invalid[] = {
    "voxel-cell = cell:0,0 size:0,1 front:.1",
    "voxel-cell = cell:511,511 size:2,1 front:.1",
    "voxel-cell = cell:-512,-512 size:1025,1 front:.1",
    "voxel-cell = cell:0,0 size:1,1 size:1,1 auto:1",
    "voxel-cell = cell:0,0 faces:front+front",
    "voxel-cell = cell:0,0 faces:front+",
    "voxel-cell = cell:0,0 faces:front+invalid",
    "voxel-cell = cell:0,0 faces:auto",
    "voxel-cell = cell:0,0 faces:all faces:none",
    "voxel-cell = cell:0,0 shape:invalid",
    "voxel-cell = cell:0,0 shape-span:0,16 front:.1",
    "voxel-cell = cell:0,0 shape:box shape-span:0,16",
    "voxel-cell = cell:0,0 shape:curve shape-span:8191,2",
    "voxel-cell = cell:0,0 shape:curve shape-span:-8193,16",
    "voxel-cell = cell:0,0 shape:curve shape-span:0,0",
    "voxel-cell = cell:0,0 shape:curve shape-span:0,16 shape-span:0,16",
    "voxel-cell = cell:0,0 front-end:.2",
    "voxel-cell = cell:0,0 shape:box front-end:.2",
    "voxel-cell = cell:0,0 shape:taper front-end:.4 back-end:.3",
    "voxel-cell = cell:0,0 shape:curve back-end:nan",
    "voxel-cell = cell:0,0 front-art:2,0000,0000,0000,0000,0,0,16",
    "voxel-cell = cell:0,0 left-art:0,0000,0000,0000,0000,9,0,8",
    "voxel-cell = cell:0,0 right-art:0,0000,0000,0000,0000,0,0,9",
    "voxel-cell = cell:0,0 bottom-art:auto bottom-art:auto",
  };
  for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
    CHECK(!DioramaLayerOrder_ParseLine(&copy, invalid[i], NULL));
    CHECK(!memcmp(&room.voxel, &copy.voxel, sizeof(room.voxel)));
  }
  const uint64_t hash = DioramaLayerOrder_VoxelGeometryKey(&room, false);
#define CHECK_VOXEL_HASH_CHANGE(field, value) do { \
    copy.voxel = room.voxel; copy.voxel.cells[0].field = (value); \
    CHECK(DioramaLayerOrder_VoxelGeometryKey(&copy, false) != hash); \
  } while (0)
  CHECK_VOXEL_HASH_CHANGE(w, 31);
  CHECK_VOXEL_HASH_CHANGE(h, 23);
  CHECK_VOXEL_HASH_CHANGE(front_art.words[0], 0x30);
  CHECK_VOXEL_HASH_CHANGE(left_art.set, true);
  CHECK_VOXEL_HASH_CHANGE(right_art.words[0], 0x234);
  CHECK_VOXEL_HASH_CHANGE(bottom_art.set, true);
  CHECK_VOXEL_HASH_CHANGE(faces, kDioramaVoxelFaceMask_All);
  CHECK_VOXEL_HASH_CHANGE(shape, kDioramaVoxelShape_Taper);
  CHECK_VOXEL_HASH_CHANGE(shape_y, -48);
  CHECK_VOXEL_HASH_CHANGE(shape_h, 400);
  CHECK_VOXEL_HASH_CHANGE(front_end, .3f);
  CHECK_VOXEL_HASH_CHANGE(back_end, .7f);
#undef CHECK_VOXEL_HASH_CHANGE
  /* Partial overlays are complete records. A reset masks the older region;
   * a different-sized record at the same origin does not erase its remainder. */
  CHECK(DioramaLayerOrder_ParseLine(&room, "voxel-cell:all = cell:-8,-4 size:2,2 width:8", NULL));
  CHECK(room.voxel.cell_count == 2 && DioramaVoxelEdits_Cell(&room.voxel, -7, -3)->width == 8);
  CHECK(DioramaVoxelEdits_Cell(&room.voxel, -7, -3)->fields == kDioramaVoxelCell_Width);
  CHECK(DioramaVoxelEdits_Cell(&room.voxel, -6, -3)->shape == kDioramaVoxelShape_Curve);
  CHECK(DioramaLayerOrder_ParseLine(&room, "voxel-cell:jp = cell:-7,-3 auto:1", NULL));
  CHECK(DioramaLayerOrder_ForTerrain(&room, 1, &resolved));
  CHECK(resolved.voxel.cell_count == 3 && !DioramaVoxelEdits_Cell(&resolved.voxel, -7, -3)->fields);
  CHECK(DioramaVoxelEdits_Cell(&resolved.voxel, -8, -3)->width == 8);
  CHECK(DioramaLayerOrder_ForTerrain(&room, 0, &resolved));
  CHECK(resolved.voxel.cell_count == 2 &&
        DioramaVoxelEdits_Cell(&resolved.voxel, -7, -3)->width == 8);
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "voxel-cell:all = cell:-8,-4 size:32,24 shape:taper shape-span:-64,384 front-end:.6", NULL));
  CHECK(room.voxel.cell_count == 3);
  CHECK(DioramaVoxelEdits_Cell(&room.voxel, -7, -3)->shape == kDioramaVoxelShape_Taper);
  CHECK(DioramaLayerOrder_ForTerrain(&room, 1, &resolved));
  CHECK(DioramaVoxelEdits_Cell(&resolved.voxel, -7, -3)->shape == kDioramaVoxelShape_Taper);
  DioramaLayerOrder_ClearRoom(&room);
  CHECK(DioramaLayerOrder_ParseLine(&room, "voxel-cell = cell:-512,-512 size:1024,1024 auto:1",
                                    NULL));
  CHECK(DioramaVoxelEdits_Cell(&room.voxel, 511, 511) && room.voxel.cell_count == 1);
  DioramaLayerOrder_ClearRoom(&room);
  CHECK(DioramaLayerOrder_ParseLine(&room, "voxel-cell = cell:1,2 faces:none shape:box", NULL));
  CHECK(!room.voxel.cells[0].faces && !room.voxel.cells[0].shape);
  copy.voxel = room.voxel;
  copy.voxel.cells[0].w = copy.voxel.cells[0].h = 0;
  CHECK(DioramaLayerOrder_VoxelGeometryKey(&copy, false) ==
        DioramaLayerOrder_VoxelGeometryKey(&room, false));
  CHECK(DioramaLayerOrder_VoxelGeometryInputsEqual(&room, &copy, false));
  DioramaLayerOrder_ClearRoom(&room);
  DioramaLayerOrder_ClearRoom(&copy);
  DioramaLayerOrder_ClearRoom(&resolved);
}

static void TestVoxelAnchoredBendCodec(void) {
  DioramaRoomOverride room={.used=true,.map_group=1,.map_number=1},copy={0},regional={0};
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "voxel-cell:all = cell:2,3 size:4,2 bend:x,32,96,24,-12,-.3",NULL));
  CHECK(room.voxel.cells[0].fields==kDioramaVoxelCell_Bend);
  CHECK(room.voxel.cells[0].bend.axis==kDioramaVoxelBend_X);
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "voxel-cell:jp = cell:2,3 size:4,2 shape:curve shape-span:48,32 "
      "front:.1 back:.3 bend:y,8192,-8192,-256,256,1.2",NULL));
  char text[2048];
  CHECK(DioramaLayerOrder_FormatRoom(&room,text,sizeof(text))<sizeof(text));
  char *line=strtok(text,"\n");
  while(line) {
    if(line[0]!='[')CHECK(DioramaLayerOrder_ParseLine(&copy,line,NULL));
    line=strtok(NULL,"\n");
  }
  CHECK(!memcmp(&room.voxel,&copy.voxel,sizeof(room.voxel)));
  CHECK(DioramaLayerOrder_ForTerrain(&room,0,&regional));
  CHECK(regional.voxel.cell_count==1 && regional.voxel.cells[0].bend.anchor==32);
  CHECK(DioramaLayerOrder_ForTerrain(&room,1,&regional));
  CHECK(regional.voxel.cell_count==1 && regional.voxel.cells[0].bend.tip==-8192);
  const char *invalid[]={
    "bend:x,0,0,1,2,.3", "bend:z,0,16,1,2,.3", "bend:x,0,16,1,2",
    "bend:x,0,16,1,2,.3,4", "bend:x,0,16,1,2,", "bend:x,0,16,,2,.3",
    "bend:x,0.5,16,1,2,.3", "bend:x,-8193,16,1,2,.3", "bend:y,0,8193,1,2,.3",
    "bend:x,0,16,257,0,0", "bend:y,0,16,0,-257,0", "bend:y,0,16,0,0,1.201",
    "bend:x,0,16,nan,0,0", "bend:x,0,16,0,inf,0", "bend:y,0,16,0,0,nan",
    "bend:x,0,16,0,0,0 bend:y,0,16,0,0,0", "auto:1 bend:y,0,16,0,0,0"
  };
  for(unsigned i=0;i<sizeof(invalid)/sizeof(*invalid);++i) {
    snprintf(text,sizeof(text),"voxel-cell = cell:2,3 %s",invalid[i]);
    CHECK(!DioramaLayerOrder_ParseLine(&copy,text,NULL));
    CHECK(!memcmp(&room.voxel,&copy.voxel,sizeof(room.voxel)));
  }
  const uint64_t hash=DioramaLayerOrder_VoxelGeometryKey(&room, false);
#define CHECK_BEND_HASH(field, value)                                                              \
  do {                                                                                             \
    copy.voxel = room.voxel;                                                                       \
    copy.voxel.cells[0].bend.field = value;                                                        \
    CHECK(DioramaLayerOrder_VoxelGeometryKey(&copy, false) != hash);                               \
  } while (0)
  CHECK_BEND_HASH(axis, kDioramaVoxelBend_Y);
  CHECK_BEND_HASH(anchor, 31);
  CHECK_BEND_HASH(tip, 95);
  CHECK_BEND_HASH(dx, 23);
  CHECK_BEND_HASH(dy, -11);
  CHECK_BEND_HASH(dz, -.2f);
#undef CHECK_BEND_HASH
  copy.voxel = room.voxel;
  copy.voxel.cells[0].fields = 0;
  const uint64_t inactive=DioramaLayerOrder_VoxelGeometryKey(&copy, false);
  copy.voxel.cells[0].bend.dx = 200;
  CHECK(DioramaLayerOrder_VoxelGeometryKey(&copy, false) == inactive);
  DioramaLayerOrder_ClearRoom(&room);
  DioramaLayerOrder_ClearRoom(&copy);
  DioramaLayerOrder_ClearRoom(&regional);
}

static void TestVoxelGroupTransformCodec(void) {
  DioramaRoomOverride room={.used=true,.map_group=1,.map_number=1},copy={0},regional={0};
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "voxel-cell:all = cell:2,3 size:4,2 transform:64,64,.15,24,-12,-.3,.5,2,1.5",NULL));
  CHECK(room.voxel.cells[0].fields==kDioramaVoxelCell_Transform);
  CHECK(room.voxel.cells[0].transform.px==64 && room.voxel.cells[0].transform.sx==.5f);
  /* A carved face retains the shared source pivot, not its own tile center. */
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "voxel-cell:jp = cell:3,3 front-art:0,0001,0002,0003,0004,4,4,8 "
      "bend:y,48,80,0,8,.1 transform:64,64,.15,24,-12,-.3,.5,2,1.5",NULL));
  char text[2048];
  CHECK(DioramaLayerOrder_FormatRoom(&room, text, sizeof(text)) < sizeof(text));
  char *line=strtok(text,"\n");
  while (line) {
    if (line[0] != '[') CHECK(DioramaLayerOrder_ParseLine(&copy, line, NULL));
    line = strtok(NULL, "\n");
  }
  CHECK(!memcmp(&room.voxel,&copy.voxel,sizeof(room.voxel)));
  CHECK(DioramaLayerOrder_ForTerrain(&room,0,&regional));
  CHECK(regional.voxel.cell_count == 1 &&
        DioramaVoxelEdits_Cell(&regional.voxel, 3, 3)->transform.px == 64);
  CHECK(DioramaLayerOrder_ForTerrain(&room,1,&regional));
  CHECK(regional.voxel.cell_count == 2 &&
        DioramaVoxelEdits_Cell(&regional.voxel, 3, 3)->front_art.words[0] == 1);
  CHECK(DioramaVoxelEdits_Cell(&regional.voxel,3,3)->transform.py==64);
  const char *invalid[]={
    "transform:0,0,0,0,0,0,1,1", "transform:0,0,0,0,0,0,1,1,1,1",
    "transform:0,0,0,0,0,0,1,,1", "transform:8193,0,0,0,0,0,1,1,1",
    "transform:0,-8193,0,0,0,0,1,1,1", "transform:0,0,2.01,0,0,0,1,1,1",
    "transform:0,0,0,257,0,0,1,1,1", "transform:0,0,0,0,-257,0,1,1,1",
    "transform:0,0,0,0,0,-1.201,1,1,1", "transform:0,0,0,0,0,0,0,1,1",
    "transform:0,0,0,0,0,0,1,-1,1", "transform:0,0,0,0,0,0,1,1,4.01",
    "transform:0,0,0,0,0,0,.124,1,1", "transform:nan,0,0,0,0,0,1,1,1",
    "transform:0,0,0,0,inf,0,1,1,1", "transform:0,0,0,0,0,0,1,1,nan",
    "auto:1 transform:0,0,0,0,0,0,1,1,1",
    "transform:0,0,0,0,0,0,1,1,1 transform:0,0,0,0,0,0,1,1,1"
  };
  for(unsigned i=0;i<sizeof(invalid)/sizeof(*invalid);++i) {
    snprintf(text,sizeof(text),"voxel-cell = cell:2,3 %s",invalid[i]);
    CHECK(!DioramaLayerOrder_ParseLine(&copy,text,NULL));
    CHECK(!memcmp(&room.voxel,&copy.voxel,sizeof(room.voxel)));
  }
  const uint64_t hash=DioramaLayerOrder_VoxelGeometryKey(&room, false);
#define CHECK_TRANSFORM_HASH(field, value)                                                         \
  do {                                                                                             \
    copy.voxel = room.voxel;                                                                       \
    copy.voxel.cells[0].transform.field = value;                                                   \
    CHECK(DioramaLayerOrder_VoxelGeometryKey(&copy, false) != hash);                               \
  } while (0)
  CHECK_TRANSFORM_HASH(px, 63);
  CHECK_TRANSFORM_HASH(py, 63);
  CHECK_TRANSFORM_HASH(pz, .1f);
  CHECK_TRANSFORM_HASH(dx, 23);
  CHECK_TRANSFORM_HASH(dy, -11);
  CHECK_TRANSFORM_HASH(dz, -.2f);
  CHECK_TRANSFORM_HASH(sx, 1);
  CHECK_TRANSFORM_HASH(sy, 1);
  CHECK_TRANSFORM_HASH(sz, 1);
#undef CHECK_TRANSFORM_HASH
  copy.voxel = room.voxel;
  copy.voxel.cells[0].fields = 0;
  const uint64_t inactive=DioramaLayerOrder_VoxelGeometryKey(&copy, false);
  copy.voxel.cells[0].transform.dx = 200;
  CHECK(DioramaLayerOrder_VoxelGeometryKey(&copy, false) == inactive);
  CHECK(DioramaLayerOrder_ParseLine(&room,"voxel-cell:jp = cell:3,3 auto:1",NULL));
  CHECK(DioramaLayerOrder_ForTerrain(&room,1,&regional));
  CHECK(!DioramaVoxelEdits_Cell(&regional.voxel,3,3)->fields);
  CHECK(DioramaVoxelEdits_Cell(&regional.voxel,2,3)->transform.sx==.5f);
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "voxel-cell:all = cell:2,3 size:4,2 transform:-8192,8192,-2,-256,256,1.2,.125,4,1",NULL));
  CHECK(DioramaLayerOrder_ParseLine(&room,
      "voxel-cell:all = cell:2,3 size:4,2 transform:64,64,.15,0,0,0,1,1,1",NULL));
  CHECK(DioramaLayerOrder_ForTerrain(&room,1,&regional));
  CHECK(DioramaVoxelEdits_Cell(&regional.voxel,3,3)->fields==kDioramaVoxelCell_Transform);
  DioramaLayerOrder_ClearRoom(&room);
  DioramaLayerOrder_ClearRoom(&copy);
  DioramaLayerOrder_ClearRoom(&regional);
}

int main(void) {
  TestVoxelGroupTransformCodec();
  TestVoxelAnchoredBendCodec();
  TestVoxelAuthoringCodec();
  TestVoxelAuthoringRegionsAndLimits();
  TestVoxelCompactRegionsAndShapes();
  TestTrunkSettings();
  TestNativeBloom();
  TestSceneryGrade();
  TestDeathHeimIndependentScenes();
  TestCyclicPageExtendedRows();
  TestBackgroundPolicyPersistence();
  TestBlankTilesAndFraming();
  TestRegionalTileKeys();
  TestTileStampsRoundTrip();
  TestPixelMasksRoundTrip();
  TestTransparentPixelMasks();
  TestNoOverrideIsIdentity();
  TestOverrideIsScopedToItsRoom();
  TestOrderEditReordersPaint();
  TestSortIsStableForUnnamedPlanes();
  TestNonOrderEditDoesNotReorder();
  TestAlphaOverride();
  TestResetRoomRestoresDefaults();
  TestResetSlotIsRecycled();
  TestSectionParsing();
  TestScopedSourceInheritsBaseRoom();
  TestRomSourceCatalogue();
  TestLineParsing();
  TestFormatRoundTrips();
  TestRakeAndThicknessResolve();
  TestStackResolve();
  TestStackParseAndRoundTrip();
  TestStackDensityAndDirection();
  TestVoxelResolve();
  TestBowResolveAndRoundTrip();
  TestStrategyOf();
  TestRakeOnlyRoomIsActiveAndRoundTrips();
  TestRakeAndThicknessRejectBadValues();
  TestNonFiniteValuesAreRejected();
  TestZIsBounded();
  TestInactiveRoomEmitsNothing();
  TestFormatReportsTruncation();
  TestTokenRoundTrip();
  TestTableCapacity();
  TestMergePreservesUnownedContent();
  TestMergeRegeneratesManagedSectionInPlace();
  TestMergeAppendsNewRooms();
  TestMergeSeedsPreambleOnlyForANewFile();
  TestMergeKeepsAnInactiveSectionsText();
  TestMergeIsIdempotentAndRoundTrips();
  TestMergeSizingContract();
  TestMergeDropsStalePlaneLinesAfterAComment();
  TestVirtualLayerParseResolveAndRoundTrip();
  TestInGamePlaneResetPreservesVirtualLayers();
  TestDeathHeimHubFaceBandStopsBeforeWater();
  TestTransparentFillInheritsAndRefines();
  if (s_failures) {
    printf("diorama_layer_order_test: %d failure(s)\n", s_failures);
    return 1;
  }
  printf("diorama_layer_order_test: all checks passed\n");
  return 0;
}
