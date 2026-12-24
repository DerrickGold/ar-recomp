/* World-map underlay: ROM residency, the town window table, publication of an
 * owned complete tilemap, dirty tracking, and baking/downsampling. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sim/sim_world_map.h"
#include "sim/sim_world_map_compose.h"

static int s_failures;
#define CHECK(expression)                                                                          \
  do {                                                                                             \
    if (!(expression)) {                                                                           \
      fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #expression);               \
      s_failures++;                                                                                \
    }                                                                                              \
  } while (0)

enum {
  /* Must cover kPaletteOffset + 512, not just the tile art. */
  kRomSize = 0x100000,
  kTilemapOffset = 0x033341,
  kWaterFramesOffset = 0x053000,
  kTilesOffset = 0x070000,
  kPaletteOffset = 0x0E3F93,
  kOrdinaryTranslationOffset = 0x010000,
  kSpecialTranslationOffset = 0x010100,
  kTownDestinationOffset = 0x0107A5,
  kTownMapsWramOffset = 0x12000,
  kTownEnabledWramOffset = 0x16B18,
  kWorldFlagsWramOffset = 0x19101,
  kWorldShadowWramOffset = 0x0C000,
  kWramBytes = 0x20000,
};

static const uint16_t kTownDestinations[kSimWorldMapTownCount] = {
    0x1850, 0x1830, 0x2010, 0x1010, 0x3040, 0x0020,
};

/* Tile t is painted entirely with colour index t, and palette entry i is a
 * pure blue ramp, so a baked pixel names the tile it came from. */
static uint8_t *BuildRom(void) {
  uint8_t *rom = calloc(1, kRomSize);
  for (int frame = 0; frame < 4; frame++)
    memset(rom + kWaterFramesOffset + frame * 64, 0x11 + frame, 64);
  for (int tile = 0; tile < 256; tile++)
    memset(rom + kTilesOffset + tile * 64, (uint8_t)tile, 64);
  for (int i = 0; i < 256; i++) {
    uint16_t bgr555 = (uint16_t)((i & 0x1F) << 10);
    rom[kPaletteOffset + i * 2] = (uint8_t)(bgr555 & 0xFF);
    rom[kPaletteOffset + i * 2 + 1] = (uint8_t)(bgr555 >> 8);
  }
  for (int i = 0; i < kSimWorldMapBytes; i++)
    rom[kTilemapOffset + i] = (uint8_t)(i & 0x7F);
  return rom;
}

static uint32_t ColorForTile(uint8_t tile) {
  uint32_t blue = (uint32_t)((tile & 0x1F) << 3) | ((tile & 0x1F) >> 2);
  return 0xFF000000u | blue;
}

static void ReferenceFullBake(const uint8_t *tilemap, uint32_t *out) {
  for (int tile_y = 0; tile_y < kSimWorldMapTiles; tile_y++)
    for (int tile_x = 0; tile_x < kSimWorldMapTiles; tile_x++) {
      uint32_t color = ColorForTile(tilemap[tile_y * kSimWorldMapTiles + tile_x]);
      for (int row = 0; row < kSimWorldMapTilePixels; row++) {
        uint32_t *p = out + (size_t)(tile_y * kSimWorldMapTilePixels + row) * kSimWorldMapPixels +
                      tile_x * kSimWorldMapTilePixels;
        for (int col = 0; col < kSimWorldMapTilePixels; col++)
          p[col] = color;
      }
    }
}

static size_t FirstPixelForTile(size_t tile) {
  return (tile / kSimWorldMapTiles) * kSimWorldMapTilePixels * kSimWorldMapPixels +
         (tile % kSimWorldMapTiles) * kSimWorldMapTilePixels;
}

static void TestOpenWaterMaterial(void) {
  uint8_t *rom = BuildRom();
  memset(rom + kTilesOffset, 0x10, 64);
  memset(rom + kTilesOffset + 0xAA * 64, 0x11, 64);
  memset(rom + kWaterFramesOffset, 0x10, 4 * 64);
  for (int f = 0; f < 4; f++)
    rom[kWaterFramesOffset + f * 64 + f] = 0x11;
  memset(rom + kTilesOffset + 64, 0x10, 64);
  rom[kTilesOffset + 127] = 0x20; /* Just one land texel protects a shore. */
  CHECK(SimWorldMap_Init(rom, kRomSize));
  CHECK(SimWorldMap_CellIsOpenWater(0, 0));
  uint8_t mask[64];
  CHECK(SimWorldMap_OpenWaterMask(1, 0, mask));
  for (int p = 0; p < 64; ++p)
    CHECK(mask[p] == (p != 63));
  CHECK(!SimWorldMap_CellIsOpenWater(1, 0));
  CHECK(SimWorldMap_CellIsOpenWater(0x10, 0));
  CHECK(!SimWorldMap_CellIsOpenWater(0x12, 0)); /* Also blue in this fake palette. */
  CHECK(!SimWorldMap_CellIsOpenWater(-1, 0) && !SimWorldMap_CellIsOpenWater(128, 0));
  CHECK(!SimWorldMap_CellIsOpenWater(0, -1) && !SimWorldMap_CellIsOpenWater(0, 128));
  const uint32_t geography = SimWorldMap_GeographySerial();
  for (int f = 0; f < 4; f++) {
    SimWorldMap_SetWaterAnimationSource(0xB000 + f * 64);
    CHECK(SimWorldMap_CellIsOpenWater(0, 0));
    CHECK(SimWorldMap_GeographySerial() == geography);
    CHECK(SimWorldMap_OpenWaterMask(0, 0, mask));
    for (int p = 0; p < 64; ++p)
      CHECK(mask[p] == 1);
  }
  uint8_t map[kSimWorldMapBytes];
  memcpy(map, SimWorldMap_Baseline(), sizeof(map));
  map[0] = 1;
  map[1] = 0xAA;
  CHECK(SimWorldMap_PublishBuiltTilemap(map) == 2);
  CHECK(!SimWorldMap_CellIsOpenWater(0, 0) && SimWorldMap_CellIsOpenWater(1, 0));
  CHECK(SimWorldMap_OpenWaterMask(0, 0, mask));
  for (int p = 0; p < 64; ++p)
    CHECK(mask[p] == (p != 63));
  /* A changed/custom animation cannot make the opacity pulse by phase. */
  rom[kWaterFramesOffset + 3 * 64] = 0x20;
  CHECK(SimWorldMap_Init(rom, kRomSize));
  CHECK(!SimWorldMap_CellIsOpenWater(0, 0));
  SimWorldMap_SetWaterAnimationSource(0xB000);
  CHECK(!SimWorldMap_CellIsOpenWater(0, 0));
  CHECK(SimWorldMap_OpenWaterMask(0, 0, mask));
  for (int p = 0; p < 64; ++p)
    CHECK(mask[p] == (p != 0));
  uint8_t original[64];
  memset(mask, 0x5a, sizeof(mask));
  memcpy(original, mask, sizeof(mask));
  CHECK(!SimWorldMap_OpenWaterMask(-1, 0, mask));
  CHECK(!SimWorldMap_OpenWaterMask(0, -1, mask));
  CHECK(!SimWorldMap_OpenWaterMask(128, 0, mask));
  CHECK(!SimWorldMap_OpenWaterMask(0, 128, mask));
  CHECK(!SimWorldMap_OpenWaterMask(0, 0, NULL));
  CHECK(!memcmp(mask, original, sizeof(mask)));
  SimWorldMap_Shutdown();
  CHECK(!SimWorldMap_CellIsOpenWater(0, 0));
  CHECK(!SimWorldMap_OpenWaterMask(0, 0, mask));
  CHECK(!memcmp(mask, original, sizeof(mask)));
  free(rom);
}

static void TestWaterAnimation(void) {
  uint8_t *rom = BuildRom();
  /* Exercise both upload destinations. The baseline already contains tile
   * $00; add tile $AA explicitly because the synthetic map stops at $7F. */
  rom[kTilemapOffset + 1] = 0xAA;
  CHECK(SimWorldMap_Init(rom, kRomSize));

  uint32_t *pixels = calloc((size_t)kSimWorldMapPixels * kSimWorldMapPixels, 4);
  CHECK(SimWorldMap_Bake(pixels, kSimWorldMapPixels));
  CHECK(pixels[FirstPixelForTile(0)] == ColorForTile(0x00));
  CHECK(pixels[FirstPixelForTile(1)] == ColorForTile(0xAA));
  uint8_t phase = 99;
  CHECK(!SimWorldMap_WaterAnimationFrame(&phase) && phase == 99);
  CHECK(!SimWorldMap_WaterAnimationFrame(NULL));

  uint32_t serial = SimWorldMap_Serial();
  const uint32_t geography_serial = SimWorldMap_GeographySerial();
  uint32_t frames[4][64];
  CHECK(SimWorldMap_CopyWaterFrames(frames));
  CHECK(!SimWorldMap_CopyWaterFrames(NULL));
  for (unsigned i = 0; i < 4; i++)
    CHECK(frames[i][0] == ColorForTile(0x11 + i));
  CHECK(SimWorldMap_Serial() == serial && SimWorldMap_GeographySerial() == geography_serial);
  CHECK(!SimWorldMap_WaterAnimationFrame(&phase)); /* copying does not advance water */
  const int water_cells = 129; /* 128 synthetic tile-$00 cells plus tile 1. */
  CHECK(SimWorldMap_SetWaterAnimationSource(0xB000) == water_cells);
  CHECK(SimWorldMap_WaterAnimationFrame(&phase) && phase == 0);
  CHECK(SimWorldMap_Serial() != serial);
  CHECK(SimWorldMap_GeographySerial() == geography_serial);
  CHECK(SimWorldMap_Bake(pixels, kSimWorldMapPixels));
  CHECK(pixels[FirstPixelForTile(0)] == ColorForTile(0x11));
  CHECK(pixels[FirstPixelForTile(1)] == ColorForTile(0x11));

  serial = SimWorldMap_Serial();
  CHECK(SimWorldMap_SetWaterAnimationSource(0xB000) == 0);
  CHECK(SimWorldMap_SetWaterAnimationSource(0xAFC0) == 0);
  CHECK(SimWorldMap_SetWaterAnimationSource(0xB001) == 0);
  CHECK(SimWorldMap_SetWaterAnimationSource(0xB100) == 0);
  CHECK(SimWorldMap_WaterAnimationFrame(&phase) && phase == 0);
  CHECK(SimWorldMap_Serial() == serial);

  CHECK(SimWorldMap_SetWaterAnimationSource(0xB0C0) == water_cells);
  CHECK(SimWorldMap_WaterAnimationFrame(&phase) && phase == 3);
  CHECK(SimWorldMap_Bake(pixels, kSimWorldMapPixels));
  CHECK(pixels[FirstPixelForTile(0)] == ColorForTile(0x14));
  CHECK(pixels[FirstPixelForTile(1)] == ColorForTile(0x14));

  uint8_t affected[kSimWorldMapBytes], before[kSimWorldMapBytes], map[kSimWorldMapBytes];
  CHECK(SimWorldMap_WaterAnimationCells(affected));
  memcpy(before, affected, sizeof(before));
  CHECK(affected[0] && affected[1] && affected[2] && !affected[3]);
  /* A developed cell can cease being water while its baseline still affects
   * the feather. Conversely newly developed water must join the mask. */
  memcpy(map, SimWorldMap_Baseline(), sizeof(map));
  map[1] = 3;
  map[10] = 0xAA;
  CHECK(SimWorldMap_PublishBuiltTilemap(map) == 2);
  CHECK(SimWorldMap_WaterAnimationCells(affected));
  for (int i = 0; i < kSimWorldMapBytes; i++)
    CHECK(!before[i] || affected[i]);
  CHECK(affected[9] && affected[10] && affected[11] && affected[138]);
  CHECK(!affected[8] && !affected[12]);
  CHECK(!SimWorldMap_WaterAnimationCells(NULL));

  free(pixels);
  free(rom);
}

static void TestUnavailableRom(void) {
  uint8_t tiny[16] = {0};
  CHECK(!SimWorldMap_Init(tiny, sizeof(tiny)));
  CHECK(!SimWorldMap_Available());
  CHECK(!SimWorldMap_DevelopedAvailable());
  CHECK(SimWorldMap_Serial() == 0);
  CHECK(SimWorldMap_GeographySerial() == 0);
  uint8_t phase = 99;
  CHECK(!SimWorldMap_WaterAnimationFrame(&phase) && phase == 99);
  CHECK(SimWorldMap_MountainCoverage(0, 0) == 0.0f);
  CHECK(SimWorldMap_Baseline() == NULL);
  CHECK(SimWorldMap_BakedPixels() == NULL);
  CHECK(SimWorldMap_PublishBuiltTilemap(tiny) == 0);
  uint32_t art[64] = {0x12345678};
  uint8_t indices[64] = {0xA5};
  CHECK(!SimWorldMap_CopyTileArt(0xA6, art, indices));
  CHECK(art[0] == 0x12345678 && indices[0] == 0xA5);
  int x = -1, y = -1;
  /* The window table is static data, so it still answers without a ROM. */
  CHECK(SimWorldMap_OriginForTown(1, &x, &y));
  uint32_t *pixels = calloc(kSimWorldMapPixels * kSimWorldMapPixels, 4);
  CHECK(!SimWorldMap_Bake(pixels, kSimWorldMapPixels));
  CHECK(!SimWorldMap_BakeBaseline(pixels, kSimWorldMapPixels));
  free(pixels);
}

static void TestCopyTileArt(void) {
  uint8_t *rom = BuildRom();
  CHECK(SimWorldMap_Init(rom, kRomSize));
  const uint32_t serial = SimWorldMap_Serial(), geography = SimWorldMap_GeographySerial();
  uint32_t art[64], without_indices[64];
  uint8_t indices[64];
  for (int tile = 0; tile < 256; tile++) {
    CHECK(SimWorldMap_CopyTileArt((uint8_t)tile, art, indices));
    CHECK(SimWorldMap_CopyTileArt((uint8_t)tile, without_indices, NULL));
    for (int p = 0; p < 64; p++) {
      CHECK(indices[p] == tile && art[p] == ColorForTile((uint8_t)tile));
      CHECK(without_indices[p] == art[p]);
    }
  }
  memset(indices, 0xA5, sizeof(indices));
  CHECK(!SimWorldMap_CopyTileArt(0xA6, NULL, indices));
  for (int p = 0; p < 64; p++)
    CHECK(indices[p] == 0xA5);
  CHECK(SimWorldMap_Serial() == serial && SimWorldMap_GeographySerial() == geography);
  /* Owned copies survive subsequent animation/provider lifetime changes. */
  CHECK(SimWorldMap_SetWaterAnimationSource(0xB000) > 0);
  CHECK(SimWorldMap_CopyTileArt(0, art, indices));
  SimWorldMap_Shutdown();
  for (int p = 0; p < 64; p++)
    CHECK(indices[p] == 0x11 && art[p] == ColorForTile(0x11));
  free(rom);
}

/* Independent byte/palette oracle: unlike the uniform-tile fixture, every
 * row and column differs. Exercise both full-output contracts, dirty live
 * tiles, both water destinations, and invalidation on a palette reload. */
static void TestDecodedTileParity(void) {
  uint8_t *rom = BuildRom();
  CHECK(rom);
  for (int i = 0; i < kSimWorldMapBytes; ++i)
    rom[kTilemapOffset + i] = (uint8_t)(i * 13 + i / 128);
  for (int i = 0; i < 256 * 64; ++i)
    rom[kTilesOffset + i] = (uint8_t)(i * 17 + i / 64);
  for (int i = 0; i < 4 * 64; ++i)
    rom[kWaterFramesOffset + i] = (uint8_t)(i * 19 + i / 64);
  enum { kPitch = kSimWorldMapPixels + 7 };
  const size_t bytes = (size_t)kPitch * kSimWorldMapPixels * sizeof(uint32_t);
  uint32_t *baseline = malloc(bytes), *live = malloc(bytes);
  CHECK(baseline && live);
  for (int reload = 0; reload < 2; ++reload) {
    uint32_t palette[256];
    for (int i = 0; i < 256; ++i) {
      const unsigned packed = (i * 137 + reload * 7103) & 0x7fff;
      rom[kPaletteOffset + 2 * i] = (uint8_t)packed;
      rom[kPaletteOffset + 2 * i + 1] = (uint8_t)(packed >> 8);
      const unsigned r = packed & 31, g = (packed >> 5) & 31, b = packed >> 10;
      palette[i] = 0xff000000u | ((r * 8 + r / 4) << 16) | ((g * 8 + g / 4) << 8) | (b * 8 + b / 4);
    }
    CHECK(SimWorldMap_Init(rom, kRomSize));
    uint8_t map[kSimWorldMapBytes];
    memcpy(map, rom + kTilemapOffset, sizeof(map));
    map[7] = 0xaa;
    map[800] = 0;
    map[1324] = 79;
    CHECK(SimWorldMap_PublishBuiltTilemap(map) > 0);
    for (int phase = -1; phase < 4; ++phase) {
      if (phase >= 0) CHECK(SimWorldMap_SetWaterAnimationSource(0xb000 + phase * 64) > 0);
      for (int tile = 0; tile < 256; ++tile) {
        const uint8_t *source = phase >= 0 && (tile == 0 || tile == 0xaa)
                                    ? rom + kWaterFramesOffset + phase * 64
                                    : rom + kTilesOffset + tile * 64;
        uint32_t pixels[64];
        uint8_t indices[64];
        CHECK(SimWorldMap_CopyTileArt((uint8_t)tile, pixels, indices));
        CHECK(!memcmp(indices, source, sizeof(indices)));
        for (int p = 0; p < 64; ++p)
          CHECK(pixels[p] == palette[source[p]]);
      }
      /* Neither output may assume that the destination retained old pixels. */
      memset(baseline, 0xa5, bytes);
      memset(live, 0xa5, bytes);
      CHECK(SimWorldMap_BakeBaseline(baseline, kPitch));
      CHECK(SimWorldMap_Bake(live, kPitch));
      const uint32_t *borrowed = SimWorldMap_BakedPixels();
      CHECK(borrowed);
      for (int y = 0; y < kSimWorldMapPixels; ++y) {
        for (int x = 0; x < kPitch; ++x) {
          const size_t at = (size_t)y * kPitch + x;
          if (x >= kSimWorldMapPixels) {
            CHECK(baseline[at] == 0xa5a5a5a5u && live[at] == 0xa5a5a5a5u);
            continue;
          }
          const size_t cell = (size_t)(y / 8) * 128 + x / 8;
          for (int kind = 0; kind < 2; ++kind) {
            const uint8_t tile = kind ? map[cell] : rom[kTilemapOffset + cell];
            const uint8_t *source = phase >= 0 && (tile == 0 || tile == 0xaa)
                                        ? rom + kWaterFramesOffset + phase * 64
                                        : rom + kTilesOffset + tile * 64;
            CHECK((kind ? live : baseline)[at] == palette[source[(y % 8) * 8 + x % 8]]);
          }
          CHECK(live[at] == borrowed[(size_t)y * kSimWorldMapPixels + x]);
        }
      }
    }
  }
  free(live);
  free(baseline);
  free(rom);
  SimWorldMap_Shutdown();
}

static void TestMountainMaterialCoverage(void) {
  uint8_t *rom = BuildRom();
  /* No RGB heuristic: sand and snow remain flat despite their contrast. */
  memset(rom + kTilesOffset + 1 * 64, 0x2F, 64);
  memset(rom + kTilesOffset + 2 * 64, 0x1D, 64);
  memset(rom + kTilesOffset + 3 * 64, 0x44, 64);
  memset(rom + kTilesOffset + 4 * 64, 0x44, 32);
  memset(rom + kTilesOffset + 4 * 64 + 32, 0x1D, 32);
  CHECK(SimWorldMap_Init(rom, kRomSize));
  CHECK(SimWorldMap_MountainCoverage(1, 0) == 0.0f);
  CHECK(SimWorldMap_MountainCoverage(2, 0) == 0.0f);
  CHECK(SimWorldMap_MountainCoverage(3, 0) == 1.0f);
  CHECK(SimWorldMap_MountainCoverage(4, 0) == 0.5f);
  uint8_t shades[64];
  CHECK(SimWorldMap_MountainShades(4, 0, shades));
  for (int i = 0; i < 64; i++)
    CHECK(i < 32 ? shades[i] >= 1 && shades[i] <= 6 : shades[i] == 0);
  CHECK(SimWorldMap_MountainShades(1, 0, shades));
  for (int i = 0; i < 64; i++)
    CHECK(shades[i] == 0);
  CHECK(!SimWorldMap_MountainShades(-1, 0, shades));
  CHECK(!SimWorldMap_MountainShades(128, 0, shades));
  CHECK(!SimWorldMap_MountainShades(0, 0, NULL));
  CHECK(SimWorldMap_MountainCoverage(-1, 0) == 0.0f);
  CHECK(SimWorldMap_MountainCoverage(0, 128) == 0.0f);
  const uint32_t geography = SimWorldMap_GeographySerial();
  uint8_t map[kSimWorldMapBytes];
  memcpy(map, SimWorldMap_Baseline(), sizeof(map));
  map[3] = 1;
  CHECK(SimWorldMap_PublishBuiltTilemap(map) == 1);
  CHECK(SimWorldMap_GeographySerial() != geography);
  CHECK(SimWorldMap_MountainCoverage(3, 0) == 0.0f);
  const uint32_t unchanged = SimWorldMap_GeographySerial();
  CHECK(SimWorldMap_PublishBuiltTilemap(map) == 0);
  CHECK(SimWorldMap_GeographySerial() == unchanged);
  free(rom);
}

/* Every origin lands on a multiple of 16, the six windows fit inside the map
 * and never overlap. No other assignment of towns to the world map's six
 * cathedral icons has those properties. */
static void TestTownWindows(void) {
  int x[6], y[6];
  for (int town = 1; town <= 6; town++) {
    CHECK(SimWorldMap_OriginForTown((uint8_t)town, &x[town - 1], &y[town - 1]));
    CHECK(x[town - 1] % 16 == 0 && y[town - 1] % 16 == 0);
    CHECK(x[town - 1] >= 0 && x[town - 1] + kSimTownCells <= kSimWorldMapTiles);
    CHECK(y[town - 1] >= 0 && y[town - 1] + kSimTownCells <= kSimWorldMapTiles);
  }
  for (int a = 0; a < 6; a++)
    for (int b = a + 1; b < 6; b++) {
      bool disjoint_x = x[a] + kSimTownCells <= x[b] || x[b] + kSimTownCells <= x[a];
      bool disjoint_y = y[a] + kSimTownCells <= y[b] || y[b] + kSimTownCells <= y[a];
      CHECK(disjoint_x || disjoint_y);
    }
  CHECK(!SimWorldMap_OriginForTown(0, NULL, NULL));
  CHECK(!SimWorldMap_OriginForTown(7, NULL, NULL));
  CHECK(x[0] == 80 && y[0] == 48);
  CHECK(x[1] + kSimTownCells == x[0] && y[1] == y[0]);
}

static void TestBuiltTilemapPublication(void) {
  uint8_t *rom = BuildRom();
  CHECK(SimWorldMap_Init(rom, kRomSize));
  CHECK(!SimWorldMap_DevelopedAvailable());
  const uint8_t *baseline = SimWorldMap_Baseline();
  CHECK(baseline != NULL);

  uint8_t *built = malloc(kSimWorldMapBytes);
  memcpy(built, baseline, kSimWorldMapBytes);
  const size_t first = 5;
  const size_t second = 4000;
  built[first] = 0x33;
  built[second] = 0x71;

  uint32_t serial = SimWorldMap_Serial();
  CHECK(SimWorldMap_PublishBuiltTilemap(built) == 2);
  CHECK(SimWorldMap_DevelopedAvailable());
  CHECK(SimWorldMap_Serial() != serial);
  /* Publishing never mutates the retained base used by future builds. */
  CHECK(baseline[first] == (uint8_t)(first & 0x7F));
  CHECK(baseline[second] == (uint8_t)(second & 0x7F));

  uint32_t *pixels = calloc(kSimWorldMapPixels * kSimWorldMapPixels, 4);
  uint32_t *baseline_pixels = calloc(kSimWorldMapPixels * kSimWorldMapPixels, 4);
  CHECK(SimWorldMap_Bake(pixels, kSimWorldMapPixels));
  CHECK(SimWorldMap_BakeBaseline(baseline_pixels, kSimWorldMapPixels));
  CHECK(pixels[FirstPixelForTile(first)] == ColorForTile(0x33));
  CHECK(pixels[FirstPixelForTile(second)] == ColorForTile(0x71));
  CHECK(baseline_pixels[FirstPixelForTile(first)] == ColorForTile((uint8_t)(first & 0x7F)));
  CHECK(baseline_pixels[FirstPixelForTile(second)] == ColorForTile((uint8_t)(second & 0x7F)));

  serial = SimWorldMap_Serial();
  CHECK(SimWorldMap_PublishBuiltTilemap(built) == 0);
  CHECK(SimWorldMap_Serial() == serial);
  CHECK(SimWorldMap_PublishBuiltTilemap(NULL) == 0);

  free(baseline_pixels);
  free(pixels);
  free(built);
  free(rom);
}

/* The bake is fully opaque everywhere. There is deliberately no hole for the
 * town being played; overlap is handled by draw order. */
static void TestBakeIsFullyCovered(void) {
  uint8_t *rom = BuildRom();
  CHECK(SimWorldMap_Init(rom, kRomSize));
  size_t count = (size_t)kSimWorldMapPixels * kSimWorldMapPixels;
  uint32_t *pixels = malloc(count * 4);
  memset(pixels, 0, count * 4);
  CHECK(SimWorldMap_Bake(pixels, kSimWorldMapPixels));

  size_t transparent = 0;
  for (size_t i = 0; i < count; i++)
    if ((pixels[i] >> 24) != 0xFF) transparent++;
  CHECK(transparent == 0);

  for (int town = 1; town <= 6; town++) {
    int origin_x = 0, origin_y = 0;
    CHECK(SimWorldMap_OriginForTown((uint8_t)town, &origin_x, &origin_y));
    uint32_t pixel = pixels[(size_t)origin_y * kSimWorldMapTilePixels * kSimWorldMapPixels +
                            origin_x * kSimWorldMapTilePixels];
    int tile = (origin_y * kSimWorldMapTiles + origin_x) & 0x7F;
    CHECK(pixel == ColorForTile((uint8_t)tile));
  }
  free(pixels);
  free(rom);
}

/* Per-tile dirty tracking must never change what a bake produces, only how
 * much work it does. The caller buffer is deliberately pre-filled with garbage
 * because a streaming-texture lock has undefined prior contents. */
static void TestDirtyTrackingMatchesFullBake(void) {
  uint8_t *rom = BuildRom();
  CHECK(SimWorldMap_Init(rom, kRomSize));

  size_t count = (size_t)kSimWorldMapPixels * kSimWorldMapPixels;
  uint32_t *baked = malloc(count * 4);
  uint32_t *reference = malloc(count * 4);
  uint8_t *expected = malloc(kSimWorldMapBytes);
  memcpy(expected, SimWorldMap_Baseline(), kSimWorldMapBytes);

  memset(baked, 0xAA, count * 4);
  CHECK(SimWorldMap_Bake(baked, kSimWorldMapPixels));
  const uint32_t *persistent = SimWorldMap_BakedPixels();
  CHECK(persistent != NULL);
  CHECK(persistent && memcmp(persistent, baked, (size_t)count * sizeof(uint32_t)) == 0);
  ReferenceFullBake(expected, reference);
  CHECK(memcmp(baked, reference, count * 4) == 0);

  const size_t edited = 1029;
  expected[edited] = 0x33;
  CHECK(SimWorldMap_PublishBuiltTilemap(expected) == 1);
  memset(baked, 0xAA, count * 4);
  CHECK(SimWorldMap_Bake(baked, kSimWorldMapPixels));
  ReferenceFullBake(expected, reference);
  CHECK(memcmp(baked, reference, count * 4) == 0);
  CHECK(baked[FirstPixelForTile(edited)] == ColorForTile(0x33));

  /* Several complete builder publications before one bake. */
  memset(expected, 0xAB, kSimWorldMapBytes);
  CHECK(SimWorldMap_PublishBuiltTilemap(expected) > 0);
  expected[100] = 0x07;
  expected[4000] = 0x71;
  CHECK(SimWorldMap_PublishBuiltTilemap(expected) == 2);
  memset(expected, 0x5C, kSimWorldMapBytes);
  CHECK(SimWorldMap_PublishBuiltTilemap(expected) > 0);

  memset(baked, 0xAA, count * 4);
  CHECK(SimWorldMap_Bake(baked, kSimWorldMapPixels));
  ReferenceFullBake(expected, reference);
  CHECK(memcmp(baked, reference, count * 4) == 0);

  /* Nothing dirty still emits the full image into a fresh caller buffer. */
  memset(baked, 0xAA, count * 4);
  CHECK(SimWorldMap_Bake(baked, kSimWorldMapPixels));
  CHECK(memcmp(baked, reference, count * 4) == 0);

  free(expected);
  free(reference);
  free(baked);
  free(rom);
}

/* The blur mip must be a box average of the SAME persistent image Bake emits,
 * never a readback from its write-only destination. Also assert pitch handling
 * and invalid-argument rejection. */
static void TestDownsampleMatchesBake(void) {
  uint8_t *rom = BuildRom();
  CHECK(SimWorldMap_Init(rom, kRomSize));

  const int count = kSimWorldMapPixels * kSimWorldMapPixels;
  uint32_t *baked = malloc((size_t)count * 4);
  const int divisor = 4;
  const int extent = kSimWorldMapPixels / divisor;
  const int pitch = extent + 7;
  uint32_t *mip = malloc((size_t)pitch * extent * 4);
  uint32_t *reference = malloc((size_t)extent * extent * 4);

  CHECK(SimWorldMap_Bake(baked, kSimWorldMapPixels));
  for (int y = 0; y < extent; y++) {
    for (int x = 0; x < extent; x++) {
      uint32_t a = 0, r = 0, g = 0, b = 0;
      for (int sy = 0; sy < divisor; sy++) {
        for (int sx = 0; sx < divisor; sx++) {
          uint32_t texel =
              baked[(size_t)(y * divisor + sy) * kSimWorldMapPixels + (size_t)x * divisor + sx];
          a += (texel >> 24) & 0xFF;
          r += (texel >> 16) & 0xFF;
          g += (texel >> 8) & 0xFF;
          b += texel & 0xFF;
        }
      }
      const uint32_t taps = (uint32_t)(divisor * divisor);
      reference[(size_t)y * extent + x] =
          ((a / taps) << 24) | ((r / taps) << 16) | ((g / taps) << 8) | (b / taps);
    }
  }

  memset(mip, 0xAA, (size_t)pitch * extent * 4);
  CHECK(SimWorldMap_Downsample(mip, pitch, divisor));
  for (int y = 0; y < extent; y++)
    CHECK(memcmp(mip + (size_t)y * pitch, reference + (size_t)y * extent, (size_t)extent * 4) == 0);

  memset(mip, 0x5C, (size_t)pitch * extent * 4);
  CHECK(SimWorldMap_Downsample(mip, pitch, divisor));
  for (int y = 0; y < extent; y++)
    CHECK(memcmp(mip + (size_t)y * pitch, reference + (size_t)y * extent, (size_t)extent * 4) == 0);

  CHECK(!SimWorldMap_Downsample(mip, pitch, 3));
  CHECK(!SimWorldMap_Downsample(mip, pitch, 0));
  CHECK(!SimWorldMap_Downsample(mip, extent - 1, divisor));
  CHECK(!SimWorldMap_Downsample(NULL, pitch, divisor));

  free(reference);
  free(mip);
  free(baked);
  free(rom);
}

static size_t TestTownCellIndex(int x, int y) {
  const int page = (y / 16) * 2 + x / 16;
  return (size_t)page * 256 + (size_t)(y % 16) * 16 + x % 16;
}

static void BuildSyntheticTables(SimWorldMapRomTables *tables) {
  memset(tables, 0, sizeof(*tables));
  for (int i = 1; i < 0xE3; i++)
    tables->ordinary[i] = (uint8_t)i;
  for (int special = 0; special < kSimWorldMapSpecialTranslationCount; special++)
    for (int tile = 0; tile < kSimWorldMapSpecialTilesPerCell; tile++)
      tables->special[special][tile] = (uint8_t)(0x20 + special * 4 + tile);
  memcpy(tables->town_destination, kTownDestinations, sizeof(kTownDestinations));
}

static void TestRomTableLoading(void) {
  uint8_t *rom = BuildRom();
  for (int i = 0; i < kSimWorldMapOrdinaryTranslationCount; i++)
    rom[kOrdinaryTranslationOffset + i] = (uint8_t)(i ^ 0x5A);
  for (int i = 0; i < kSimWorldMapSpecialTranslationCount * kSimWorldMapSpecialTilesPerCell; i++)
    rom[kSpecialTranslationOffset + i] = (uint8_t)(0x80 + i);
  for (int town = 0; town < kSimWorldMapTownCount; town++) {
    rom[kTownDestinationOffset + town * 2] = (uint8_t)kTownDestinations[town];
    rom[kTownDestinationOffset + town * 2 + 1] = (uint8_t)(kTownDestinations[town] >> 8);
  }

  SimWorldMapRomTables tables;
  memset(&tables, 0xCC, sizeof(tables));
  CHECK(SimWorldMap_LoadRomTables(&tables, rom, kRomSize));
  for (int i = 0; i < kSimWorldMapOrdinaryTranslationCount; i++)
    CHECK(tables.ordinary[i] == (uint8_t)(i ^ 0x5A));
  for (int i = 0; i < kSimWorldMapSpecialTranslationCount * kSimWorldMapSpecialTilesPerCell; i++)
    CHECK(((const uint8_t *)tables.special)[i] == (uint8_t)(0x80 + i));
  for (int town = 0; town < kSimWorldMapTownCount; town++)
    CHECK(tables.town_destination[town] == kTownDestinations[town]);

  SimWorldMapRomTables unchanged = tables;
  CHECK(!SimWorldMap_LoadRomTables(&tables, rom,
                                   kTownDestinationOffset + kSimWorldMapTownCount * 2 - 1));
  CHECK(memcmp(&tables, &unchanged, sizeof(tables)) == 0);
  CHECK(!SimWorldMap_LoadRomTables(NULL, rom, kRomSize));
  CHECK(!SimWorldMap_LoadRomTables(&tables, NULL, kRomSize));
  free(rom);
}

static void TestComposeQuadrantPagingAndPurity(void) {
  uint8_t baseline[kSimWorldMapBytes];
  uint8_t out[kSimWorldMapBytes];
  uint8_t expected[kSimWorldMapBytes];
  uint8_t town_maps[kSimWorldMapTownCount][kSimWorldMapTownCells] = {{0}};
  uint16_t enabled[kSimWorldMapTownCount] = {1, 0, 0, 0, 0, 0};
  SimWorldMapRomTables tables;
  BuildSyntheticTables(&tables);
  memset(baseline, 0xA5, sizeof(baseline));

  for (int y = 0; y < 32; y++)
    for (int x = 0; x < 32; x++)
      town_maps[0][TestTownCellIndex(x, y)] = (uint8_t)(1 + ((y * 32 + x) % 0xD0));
  /* A zero translation preserves the pristine base at this one cell. */
  town_maps[0][TestTownCellIndex(7, 9)] = 0xD2;
  tables.ordinary[0xD2] = 0;

  uint8_t baseline_before[kSimWorldMapBytes];
  uint8_t maps_before[sizeof(town_maps)];
  uint16_t enabled_before[kSimWorldMapTownCount];
  SimWorldMapRomTables tables_before;
  memcpy(baseline_before, baseline, sizeof(baseline));
  memcpy(maps_before, town_maps, sizeof(town_maps));
  memcpy(enabled_before, enabled, sizeof(enabled));
  tables_before = tables;

  memset(out, 0xCD, sizeof(out));
  CHECK(SimWorldMap_ComposeDeveloped(out, baseline, town_maps, enabled, 1, &tables));
  memcpy(expected, out, sizeof(expected));
  const size_t destination = tables.town_destination[0];
  for (int y = 0; y < 32; y++) {
    for (int x = 0; x < 32; x++) {
      const uint8_t cell = town_maps[0][TestTownCellIndex(x, y)];
      const uint8_t tile = tables.ordinary[cell];
      const uint8_t want = tile ? tile : 0xA5;
      CHECK(out[destination + (size_t)y * 128 + x] == want);
    }
  }
  CHECK(out[0] == 0xA5);

  /* Composition is repeatable into dirty memory and reads no mutable global
   * state. Its explicit inputs are byte-identical afterward. */
  memset(out, 0x71, sizeof(out));
  CHECK(SimWorldMap_ComposeDeveloped(out, baseline, town_maps, enabled, 1, &tables));
  CHECK(memcmp(out, expected, sizeof(out)) == 0);
  CHECK(memcmp(baseline, baseline_before, sizeof(baseline)) == 0);
  CHECK(memcmp(town_maps, maps_before, sizeof(town_maps)) == 0);
  CHECK(memcmp(enabled, enabled_before, sizeof(enabled)) == 0);
  CHECK(memcmp(&tables, &tables_before, sizeof(tables)) == 0);

  /* The ROM tests an enable word only for zero/nonzero. */
  enabled[0] = 0xBEEF;
  memset(out, 0, sizeof(out));
  CHECK(SimWorldMap_ComposeDeveloped(out, baseline, town_maps, enabled, 1, &tables));
  CHECK(memcmp(out, expected, sizeof(out)) == 0);
  enabled[0] = 0;
  CHECK(SimWorldMap_ComposeDeveloped(out, baseline, town_maps, enabled, 1, &tables));
  CHECK(memcmp(out, baseline, sizeof(out)) == 0);
}

static void TestComposeSpecialExpansions(void) {
  uint8_t baseline[kSimWorldMapBytes];
  uint8_t out[kSimWorldMapBytes];
  uint8_t town_maps[kSimWorldMapTownCount][kSimWorldMapTownCells] = {{0}};
  uint16_t enabled[kSimWorldMapTownCount] = {1, 0, 0, 0, 0, 0};
  SimWorldMapRomTables tables;
  BuildSyntheticTables(&tables);
  memset(baseline, 0xA5, sizeof(baseline));

  for (int special = 0; special < kSimWorldMapSpecialTranslationCount; special++) {
    const int x = (special % 8) * 2;
    const int y = (special / 8) * 2;
    town_maps[0][TestTownCellIndex(x, y)] = (uint8_t)(0xE3 + special);
  }
  /* $02:8726 samples aligned even cells only. */
  town_maps[0][TestTownCellIndex(1, 10)] = 0xE3;

  CHECK(SimWorldMap_ComposeDeveloped(out, baseline, town_maps, enabled, 1, &tables));
  const size_t destination = tables.town_destination[0];
  for (int special = 0; special < kSimWorldMapSpecialTranslationCount; special++) {
    const int x = (special % 8) * 2;
    const int y = (special / 8) * 2;
    const size_t at = destination + (size_t)y * 128 + x;
    CHECK(out[at] == tables.special[special][0]);
    CHECK(out[at + 1] == tables.special[special][1]);
    CHECK(out[at + 128] == tables.special[special][2]);
    CHECK(out[at + 129] == tables.special[special][3]);
  }
  CHECK(out[destination + (size_t)10 * 128 + 1] == 0xA5);
}

static void TestComposeWorldFlagClear(void) {
  uint8_t baseline[kSimWorldMapBytes];
  uint8_t out[kSimWorldMapBytes];
  uint8_t town_maps[kSimWorldMapTownCount][kSimWorldMapTownCells] = {{0}};
  uint16_t enabled[kSimWorldMapTownCount] = {0};
  SimWorldMapRomTables tables;
  BuildSyntheticTables(&tables);
  memset(baseline, 0x7B, sizeof(baseline));

  CHECK(SimWorldMap_ComposeDeveloped(out, baseline, town_maps, enabled, 1, &tables));
  CHECK(memcmp(out, baseline, sizeof(out)) == 0);

  CHECK(SimWorldMap_ComposeDeveloped(out, baseline, town_maps, enabled, 0, &tables));
  int cleared = 0;
  for (size_t i = 0; i < sizeof(out); i++) {
    const int y = (int)(i / 128);
    const int x = (int)(i % 128);
    const bool in_clear = y >= 12 && y < 20 && x >= 96 && x < 104;
    CHECK(out[i] == (in_clear ? 0 : 0x7B));
    if (out[i] == 0) cleared++;
  }
  CHECK(cleared == 64);
}

static void TestComposeIndividualTownEnables(void) {
  uint8_t baseline[kSimWorldMapBytes];
  uint8_t out[kSimWorldMapBytes];
  uint8_t town_maps[kSimWorldMapTownCount][kSimWorldMapTownCells] = {{0}};
  uint16_t enabled[kSimWorldMapTownCount] = {0};
  SimWorldMapRomTables tables;
  BuildSyntheticTables(&tables);
  memset(baseline, 0xA5, sizeof(baseline));
  for (int town = 0; town < kSimWorldMapTownCount; town++) {
    memset(town_maps[town], town + 1, kSimWorldMapTownCells);
    tables.ordinary[town + 1] = (uint8_t)(0x70 + town);
  }

  for (int active = 0; active < kSimWorldMapTownCount; active++) {
    memset(enabled, 0, sizeof(enabled));
    enabled[active] = 1;
    CHECK(SimWorldMap_ComposeDeveloped(out, baseline, town_maps, enabled, 1, &tables));
    for (int town = 0; town < kSimWorldMapTownCount; town++) {
      const size_t at = tables.town_destination[town];
      CHECK(out[at] == (town == active ? (uint8_t)(0x70 + town) : 0xA5));
      CHECK(out[at + 31 * 128 + 31] == (town == active ? (uint8_t)(0x70 + town) : 0xA5));
    }
  }

  SimWorldMapRomTables bad = tables;
  bad.town_destination[0] = kSimWorldMapBytes - 1;
  memset(out, 0xCC, sizeof(out));
  memset(enabled, 0, sizeof(enabled));
  enabled[0] = 1;
  CHECK(!SimWorldMap_ComposeDeveloped(out, baseline, town_maps, enabled, 1, &bad));
  for (size_t i = 0; i < sizeof(out); i++)
    CHECK(out[i] == 0xCC);
  CHECK(!SimWorldMap_ComposeDeveloped(NULL, baseline, town_maps, enabled, 1, &tables));
  CHECK(!SimWorldMap_ComposeDeveloped(out, NULL, town_maps, enabled, 1, &tables));
  CHECK(!SimWorldMap_ComposeDeveloped(out, baseline, NULL, enabled, 1, &tables));
  CHECK(!SimWorldMap_ComposeDeveloped(out, baseline, town_maps, NULL, 1, &tables));
  CHECK(!SimWorldMap_ComposeDeveloped(out, baseline, town_maps, enabled, 1, NULL));
}

static uint8_t *ReadExactFile(const char *path, size_t expected_size) {
  FILE *file = fopen(path, "rb");
  if (!file) {
    fprintf(stderr, "could not open fixture: %s\n", path);
    return NULL;
  }
  uint8_t *data = (uint8_t *)malloc(expected_size);
  const size_t got = data ? fread(data, 1, expected_size, file) : 0;
  const int extra = fgetc(file);
  fclose(file);
  if (!data || got != expected_size || extra != EOF) {
    fprintf(stderr, "fixture has wrong size: %s\n", path);
    free(data);
    return NULL;
  }
  return data;
}

static bool ComposeFixture(uint8_t out[kSimWorldMapBytes], const uint8_t *baseline,
                           const uint8_t *wram, const SimWorldMapRomTables *tables) {
  uint16_t enabled[kSimWorldMapTownCount];
  for (int town = 0; town < kSimWorldMapTownCount; town++) {
    const uint8_t *word = wram + kTownEnabledWramOffset + town * 2;
    enabled[town] = (uint16_t)(word[0] | ((uint16_t)word[1] << 8));
  }
  const uint8_t (*town_maps)[kSimWorldMapTownCells] =
      (const uint8_t (*)[kSimWorldMapTownCells])(wram + kTownMapsWramOffset);
  return SimWorldMap_ComposeDeveloped(out, baseline, town_maps, enabled,
                                      wram[kWorldFlagsWramOffset], tables);
}

static int CountByteDifferences(const uint8_t *a, const uint8_t *b, size_t size) {
  int differences = 0;
  for (size_t i = 0; i < size; i++)
    if (a[i] != b[i]) differences++;
  return differences;
}

static void TestCapturedFixtures(const char *rom_path, const char *act_path,
                                 const char *navigation_path, const char *animation_path) {
  uint8_t *rom = ReadExactFile(rom_path, kRomSize);
  uint8_t *act = ReadExactFile(act_path, kWramBytes);
  uint8_t *navigation = ReadExactFile(navigation_path, kWramBytes);
  uint8_t *animation = ReadExactFile(animation_path, kWramBytes);
  if (!rom || !act || !navigation || !animation) {
    s_failures++;
    free(animation);
    free(navigation);
    free(act);
    free(rom);
    return;
  }

  SimWorldMapRomTables tables;
  uint8_t act_out[kSimWorldMapBytes];
  uint8_t navigation_out[kSimWorldMapBytes];
  uint8_t animation_out[kSimWorldMapBytes];
  const uint8_t *baseline = rom + kTilemapOffset;
  const uint8_t *authentic = navigation + kWorldShadowWramOffset;
  CHECK(SimWorldMap_LoadRomTables(&tables, rom, kRomSize));
  CHECK(ComposeFixture(act_out, baseline, act, &tables));
  CHECK(ComposeFixture(navigation_out, baseline, navigation, &tables));
  CHECK(ComposeFixture(animation_out, baseline, animation, &tables));

  /* The direct act->town shadow is corrupt, so its HLE result is checked
   * against the authentic $09 build. Both $09 fixtures retain that same map. */
  CHECK(memcmp(act_out, authentic, kSimWorldMapBytes) == 0);
  CHECK(memcmp(navigation_out, authentic, kSimWorldMapBytes) == 0);
  CHECK(memcmp(animation_out, authentic, kSimWorldMapBytes) == 0);
  CHECK(CountByteDifferences(act_out, baseline, kSimWorldMapBytes) == 447);
  CHECK(CountByteDifferences(navigation_out, baseline, kSimWorldMapBytes) == 447);
  CHECK(CountByteDifferences(animation_out, baseline, kSimWorldMapBytes) == 447);
  printf("sim world map fixture parity: 16384/16384 bytes, 447 developed\n");

  free(animation);
  free(navigation);
  free(act);
  free(rom);
}

static void TestIndependentMaterialRevisions(void) {
  uint8_t *rom = BuildRom(), map[kSimWorldMapBytes], copy[kSimWorldMapBytes];
  CHECK(SimWorldMap_Init(rom, kRomSize));
  CHECK(SimWorldMap_CopyTilemap(map));
  uint32_t mountains = SimWorldMap_MountainSerial(), terrain = SimWorldMap_TerrainSerial();
  map[0] = 0x60; /* Non-rock art with unchanged terrain coverage. */
  CHECK(SimWorldMap_PublishBuiltTilemap(map) == 1);
  CHECK(SimWorldMap_MountainSerial() == mountains && SimWorldMap_TerrainSerial() == terrain);
  map[0] = 0x40;
  CHECK(SimWorldMap_PublishBuiltTilemap(map) == 1);
  CHECK(SimWorldMap_MountainSerial() == ++mountains && SimWorldMap_TerrainSerial() == ++terrain);
  map[0] = 0x41; /* Same coverage, different mountain shades. */
  CHECK(SimWorldMap_PublishBuiltTilemap(map) == 1);
  CHECK(SimWorldMap_MountainSerial() == ++mountains && SimWorldMap_TerrainSerial() == terrain);
  const uint32_t geography = SimWorldMap_GeographySerial();
  CHECK(SimWorldMap_VegetationCoverage(1, 0) == 1);
  map[1] = 0x60; /* Construction replaces vegetation art, not the terrain. */
  CHECK(SimWorldMap_PublishBuiltTilemap(map) == 1);
  CHECK(SimWorldMap_GeographySerial() != geography);
  CHECK(SimWorldMap_VegetationCoverage(1, 0) == 1);
  CHECK(SimWorldMap_MountainSerial() == mountains && SimWorldMap_TerrainSerial() == terrain);
  map[1] = 0x10; /* Actual water/land transitions still invalidate geometry. */
  CHECK(SimWorldMap_PublishBuiltTilemap(map) == 1);
  CHECK(SimWorldMap_CellIsOpenWater(1, 0) && SimWorldMap_TerrainSerial() == ++terrain);
  map[1] = 0x60;
  CHECK(SimWorldMap_PublishBuiltTilemap(map) == 1);
  CHECK(!SimWorldMap_CellIsOpenWater(1, 0) && SimWorldMap_TerrainSerial() == ++terrain);
  for (int phase = 0; phase < 4; ++phase) SimWorldMap_SetWaterAnimationSource(0xB000 + phase * 64);
  CHECK(SimWorldMap_MountainSerial() == mountains && SimWorldMap_TerrainSerial() == terrain);
  CHECK(SimWorldMap_BakedPixels() && SimWorldMap_CopyTilemap(copy));
  CHECK(!memcmp(copy, map, sizeof(map))); /* Baking does not consume snapshots. */
  SimWorldMap_Shutdown();
  CHECK(!SimWorldMap_CopyTilemap(copy) && !SimWorldMap_MountainSerial() &&
        !SimWorldMap_TerrainSerial());
  free(rom);
}

int main(int argc, char **argv) {
  TestIndependentMaterialRevisions();
  TestUnavailableRom();
  TestCopyTileArt();
  TestDecodedTileParity();
  TestTownWindows();
  TestBuiltTilemapPublication();
  TestWaterAnimation();
  TestOpenWaterMaterial();
  TestMountainMaterialCoverage();
  TestBakeIsFullyCovered();
  TestDirtyTrackingMatchesFullBake();
  TestDownsampleMatchesBake();
  TestRomTableLoading();
  TestComposeQuadrantPagingAndPurity();
  TestComposeSpecialExpansions();
  TestComposeWorldFlagClear();
  TestComposeIndividualTownEnables();
  if (argc == 6 && strcmp(argv[1], "--fixtures") == 0)
    TestCapturedFixtures(argv[2], argv[3], argv[4], argv[5]);
  else if (argc != 1) {
    fprintf(stderr, "usage: %s [--fixtures ROM ACT_WRAM NAV_WRAM ANIMATION_WRAM]\n", argv[0]);
    s_failures++;
  }
  SimWorldMap_Shutdown();
  printf("sim world map tests: %s\n", s_failures ? "FAIL" : "pass");
  return s_failures ? 1 : 0;
}
