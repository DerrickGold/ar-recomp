#include "render/button_glyph_pixels.h"

static ArRenderTexture s_button_textures[kArButtonGlyphFamily_Count][kArButtonGlyphSymbol_Count];

bool ArLocalizedTextArtwork_PrepareButton(ArRenderDevice *device, ArButtonGlyph glyph,
                                          ArRenderTexture *texture) {
  if (!texture || !ArRenderDevice_IsReady(device) || !ArButtonGlyph_IsValid(glyph)) return false;
  ArRenderTexture *cached=&s_button_textures[glyph.family][glyph.symbol];
  if (!ArRenderTexture_IsValid(*cached)) {
    uint32_t pixels[kButtonGlyphExtent*kButtonGlyphExtent];
    ArButtonGlyph_Rasterize(glyph, pixels);
    const ArRenderTextureDesc desc={.width=kButtonGlyphExtent,.height=kButtonGlyphExtent,
      .format=kArRenderPixelFormat_Argb8888,.usage=kArRenderTextureUsage_Static,
      .filter=kArRenderFilter_Linear,.blend=kArRenderBlendMode_Alpha};
    if (!ArRenderDevice_CreateTexture(device,&desc,cached)) return false;
    if (!ArRenderDevice_UpdateTexture(device, *cached, NULL, pixels,
                                      kButtonGlyphExtent * sizeof(uint32_t))) {
      ArRenderDevice_DestroyTexture(device, *cached);
      *cached = ArRenderTexture_Invalid();
      return false;
    }
  }
  *texture=*cached; return true;
}
