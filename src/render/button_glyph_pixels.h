#ifndef AR_BUTTON_GLYPH_PIXELS_H
#define AR_BUTTON_GLYPH_PIXELS_H

/* Shared by the in-game texture cache and the offline Builder atlas generator.
 * Keep this independent of the render device, SDL, and ROM data. */
#include <math.h>
#include <stdint.h>

#include "localization/button_prompt.h"

enum { kButtonGlyphExtent = 64 };

static float SquaredDistanceToSegment(float px, float py, float ax, float ay,
                                      float bx, float by) {
  const float dx = bx - ax, dy = by - ay;
  const float length = dx * dx + dy * dy;
  float t = length > 0.0f ? ((px - ax) * dx + (py - ay) * dy) / length : 0.0f;
  if (t < 0.0f) t = 0.0f;
  if (t > 1.0f) t = 1.0f;
  const float ex = px - (ax + t * dx), ey = py - (ay + t * dy);
  return ex * ex + ey * ey;
}

static float ButtonStroke(float x,float y,float ax,float ay,float bx,float by) {
  return SquaredDistanceToSegment(x,y,ax,ay,bx,by);
}
/* Continuous strokes survive downsampling to small inline prompts. Each
 * path is a series of points on an 8 x 12 grid. An x of -1 lifts the pen
 * and -2 ends the path. */
enum { kButtonPathCapacity = 16 };
typedef struct ButtonPoint { int8_t x, y; } ButtonPoint;
static const ButtonPoint *ButtonLetter(char c) {
  static const ButtonPoint letters[][kButtonPathCapacity] = {
      /* A */ {{0,12},{4,0},{8,12},{-1,0},{2,8},{6,8},{-2,0}},
      /* B */ {{0,6},{6,6},{8,4},{8,2},{6,0},{0,0},{0,12},{6,12},{8,10},{8,8},{6,6},{-2,0}},
      /* X */ {{0,0},{8,12},{-1,0},{8,0},{0,12},{-2,0}},
      /* Y */ {{0,0},{4,6},{8,0},{-1,0},{4,6},{4,12},{-2,0}},
      /* L */ {{0,0},{0,12},{8,12},{-2,0}},
      /* R */ {{0,12},{0,0},{6,0},{8,2},{8,4},{6,6},{0,6},{-1,0},{3,6},{8,12},{-2,0}},
      /* Z */ {{0,0},{8,0},{0,12},{8,12},{-2,0}},
      /* T */ {{0,0},{8,0},{-1,0},{4,0},{4,12},{-2,0}},
      /* 1 */ {{1,3},{4,0},{4,12},{-1,0},{1,12},{7,12},{-2,0}},
      /* 2 */ {{0,2},{2,0},{6,0},{8,2},{8,4},{0,12},{8,12},{-2,0}},
      /* 3 */ {{0,0},{6,0},{8,2},{8,4},{6,6},{2,6},{-1,0},{6,6},{8,8},{8,10},{6,12},{0,12},{-2,0}},
  };
  const char *order = "ABXYLRZT123";
  const char *at = strchr(order, c);
  return at ? letters[at - order] : NULL;
}

static bool ButtonTextInk(const char *text, float x, float y, bool face, bool stick) {
  const float width = face ? .33f : stick ? .19f : .22f;
  const float height = face ? .48f : .34f;
  const float radius = face ? .046f : .035f;
  const float advance = stick ? .33f : .36f;
  float left = .5f - width / 2 - (text[1] ? advance / 2 : 0);
  for (; *text; ++text, left += advance) {
    const ButtonPoint *path = ButtonLetter(*text);
    if (!path || x < left - radius || x > left + width + radius) continue;
    for (const ButtonPoint *p = path + 1; p < path + kButtonPathCapacity && p->x != -2; ++p) {
      if (p->x < 0 || p[-1].x < 0) continue;
      if (ButtonStroke(x - left, y - .5f + height / 2,
                       p[-1].x * width / 8, p[-1].y * height / 12,
                       p->x * width / 8, p->y * height / 12) < radius * radius) return true;
    }
  }
  return false;
}
static uint32_t ButtonPixel(ArButtonGlyph glyph,float x,float y) {
  const unsigned symbol=glyph.symbol;
  const float dx=x-0.5f,dy=y-0.5f;
  const bool face=symbol<=kArButtonGlyphSymbol_Triangle;
  const bool shoulder=symbol>=kArButtonGlyphSymbol_LB && symbol<=kArButtonGlyphSymbol_ZR;
  const bool stick = symbol == kArButtonGlyphSymbol_LeftStick ||
                     symbol == kArButtonGlyphSymbol_RightStick;
  const float radius = stick ? .48f : face ? .46f : .44f;
  bool inside;
  if (shoulder) {
    const float ax=fabsf(dx)-0.35f,ay=fabsf(dy)-0.20f;
    const float cx=fmaxf(ax,0),cy=fmaxf(ay,0);
    inside=cx*cx+cy*cy<0.10f*0.10f;
  } else inside=dx*dx+dy*dy<radius*radius;
  if (!inside) return 0;
  uint32_t colour=0xff30343a;
  if (glyph.family==kArButtonGlyphFamily_Nintendo) colour=0xffdedfe3;
  if ((face && dx*dx+dy*dy>(radius-0.035f)*(radius-0.035f)) ||
      (shoulder && (fabsf(dx)>0.415f || fabsf(dy)>0.265f))) colour=0xff8b9098;
  uint32_t ink=glyph.family==kArButtonGlyphFamily_Nintendo ? 0xff252930 : 0xfff7f7fa;
  if (glyph.family==kArButtonGlyphFamily_Xbox && symbol<=kArButtonGlyphSymbol_Y) {
    static const uint32_t colours[] = {0xff83d85a, 0xffff655f, 0xff6fb5ff, 0xffffd95a};
    ink = colours[symbol];
  }
  bool mark=false;
  if (symbol==kArButtonGlyphSymbol_Cross) {
    ink=0xff82baff;
    mark = ButtonStroke(x, y, .32f, .32f, .68f, .68f) < .0016f ||
           ButtonStroke(x, y, .68f, .32f, .32f, .68f) < .0016f;
  } else if (symbol==kArButtonGlyphSymbol_Circle) {
    ink = 0xffff817d;
    const float r = sqrtf(dx * dx + dy * dy);
    mark = fabsf(r - .235f) < .036f;
  } else if (symbol==kArButtonGlyphSymbol_Square) {
    ink = 0xffe7a0dc;
    mark = fabsf(fmaxf(fabsf(dx), fabsf(dy)) - .22f) < .032f;
  } else if (symbol==kArButtonGlyphSymbol_Triangle) {
    ink=0xff79debd;
    mark = ButtonStroke(x, y, .5f, .25f, .24f, .70f) < .0013f ||
           ButtonStroke(x, y, .24f, .70f, .76f, .70f) < .0013f ||
           ButtonStroke(x, y, .76f, .70f, .5f, .25f) < .0013f;
  } else if (stick) {
    const char *word = symbol == kArButtonGlyphSymbol_LeftStick ? "L3" : "R3";
    mark = dx * dx + dy * dy > .425f * .425f || ButtonTextInk(word, x, y, false, true);
  } else if (symbol <= kArButtonGlyphSymbol_Y || shoulder) {
    static const char *const words[] = {"A",  "B",  "X",  "Y",  "",   "",   "",  "",  "LB", "RB",
                                        "LT", "RT", "L1", "R1", "L2", "R2", "L", "R", "ZL", "ZR"};
    mark = ButtonTextInk(words[symbol], x, y, face, false);
  } else if (symbol>=kArButtonGlyphSymbol_Up && symbol<=kArButtonGlyphSymbol_Right) {
    if (symbol==kArButtonGlyphSymbol_Down) { x=1-x; y=1-y; }
    else if (symbol==kArButtonGlyphSymbol_Left) { float old=x; x=y; y=old; }
    else if (symbol==kArButtonGlyphSymbol_Right) { float old=x; x=y; y=1-old; }
    mark = ButtonStroke(x, y, .5f, .28f, .5f, .73f) < .0016f ||
           ButtonStroke(x, y, .5f, .28f, .3f, .48f) < .0016f ||
           ButtonStroke(x, y, .5f, .28f, .7f, .48f) < .0016f;
  } else if (glyph.family == kArButtonGlyphFamily_Nintendo &&
             (symbol == kArButtonGlyphSymbol_Start || symbol == kArButtonGlyphSymbol_Back)) {
    mark = (fabsf(dx) < .22f && fabsf(dy) < .045f) ||
           (symbol == kArButtonGlyphSymbol_Start && fabsf(dx) < .045f && fabsf(dy) < .22f);
  } else if (symbol==kArButtonGlyphSymbol_Start) {
    mark=x>.29f && x<.71f && (fabsf(y-.34f)<.032f || fabsf(y-.5f)<.032f || fabsf(y-.66f)<.032f);
  } else if (symbol==kArButtonGlyphSymbol_Back) {
    mark=(x>.27f && x<.59f && y>.27f && y<.59f && (x<.325f || y<.325f || x>.535f || y>.535f)) ||
         (x>.42f && x<.74f && y>.42f && y<.74f && (x<.475f || y<.475f || x>.685f || y>.685f));
  } else {
    mark = ButtonStroke(x, y, .25f, .48f, .5f, .27f) < .0013f ||
           ButtonStroke(x, y, .5f, .27f, .75f, .48f) < .0013f ||
           (x > .34f && x < .66f && y > .45f && y < .73f && (x < .395f || x > .605f || y > .675f));
  }
  return mark ? ink : colour;
}

static void ArButtonGlyph_Rasterize(ArButtonGlyph glyph, uint32_t *pixels) {
  for (unsigned y=0;y<kButtonGlyphExtent;++y) for (unsigned x=0;x<kButtonGlyphExtent;++x) {
    unsigned alpha=0,red=0,green=0,blue=0;
    for (unsigned sy=0;sy<2;++sy) for (unsigned sx=0;sx<2;++sx) {
        const uint32_t p = ButtonPixel(glyph, (x + (sx + .5f) / 2) / kButtonGlyphExtent,
                                       (y + (sy + .5f) / 2) / kButtonGlyphExtent);
        if (p >> 24) {
          ++alpha;
          red += (p >> 16) & 255;
          green += (p >> 8) & 255;
          blue += p & 255;
        }
    }
    pixels[y * kButtonGlyphExtent + x] = alpha ? ((alpha * 255 / 4) << 24) | (red / alpha << 16) |
                                                     (green / alpha << 8) | (blue / alpha)
                                               : 0;
  }
}

#endif
