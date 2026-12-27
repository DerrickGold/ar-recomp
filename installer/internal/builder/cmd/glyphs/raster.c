//go:build ignore

#include <stdio.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include "render/button_glyph_pixels.h"

int main(void) {
#ifdef _WIN32
  _setmode(_fileno(stdout), _O_BINARY);
#endif
  enum { size = kButtonGlyphExtent, columns = kArButtonGlyphSymbol_Count };
  static uint32_t row[columns][size * size];
  for (int f = 0; f < kArButtonGlyphFamily_Count; ++f) printf("%s ", kArButtonGlyphFamilies[f]);
  putchar('\n');
  for (int s = 0; s < columns; ++s) printf("%s ", kArButtonGlyphSymbols[s]);
  printf("\n%d\n", size);
  for (int f = 0; f < kArButtonGlyphFamily_Count; ++f) {
    for (int s = 0; s < columns; ++s)
      ArButtonGlyph_Rasterize((ArButtonGlyph){f, s}, row[s]);
    for (int y = 0; y < size; ++y)
      for (int s = 0; s < columns; ++s)
        for (int x = 0; x < size; ++x) {
          uint32_t p = row[s][y * size + x];
          putchar((p >> 16) & 255);
          putchar((p >> 8) & 255);
          putchar(p & 255);
          putchar(p >> 24);
        }
  }
  return ferror(stdout);
}
