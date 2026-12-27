#include "settings_overlay/touch/touch_menu.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/settings.h"
#include "constants.h"
#include "host/host_clock.h"
#include "localization/unicode_grapheme.h"
#include "settings_overlay/save_slots/save_slot_menu.h"
#include "settings_overlay/settings_overlay_internal.h"
#include "settings_overlay/touch/touch_model.h"

/* A phone-settings-style menu: a home list of sections, a page per section
 * with tab chips and rows, bottom sheets for choosing values, and dialogs.
 * Everything is immediate mode: each frame draws from the shell's state and
 * records the rectangles a finger can hit, and the next pointer event is
 * matched against them. Sizes are in density-independent pixels (dp) so the
 * menu is the same physical size on every phone, in both orientations. */

enum {
  kMaxRows = 160,
  kMaxHits = 320,
  kMaxRegions = 8,
  kMaxOptions = 64,
  kWrapCacheSize = 512,
  kWrapMaxLines = 4,
  kLongTextLines = 1024,
  kLongPressMs = 450,
  kEnumCapacity = 64,
};

/* Palette: the game's gold as the accent on a dark slate, like the classic
 * menu's steel and gold but in a phone's flat style. */
static const uint32_t kBg = ARGB(255, 12, 16, 24);
static const uint32_t kSurface = ARGB(255, 26, 34, 48);
static const uint32_t kSurfaceHigh = ARGB(255, 40, 52, 70);
static const uint32_t kDivider = ARGB(255, 36, 47, 62);
static const uint32_t kText = ARGB(255, 234, 239, 245);
static const uint32_t kTextDim = ARGB(255, 152, 168, 184);
static const uint32_t kTextOff = ARGB(255, 92, 106, 120);
static const uint32_t kAccent = ARGB(255, 255, 180, 65);
static const uint32_t kAccentOff = ARGB(255, 96, 76, 44);
static const uint32_t kOnAccent = ARGB(255, 28, 20, 6);
static const uint32_t kFocus = ARGB(255, 30, 56, 82);
static const uint32_t kPressed = ARGB(40, 255, 255, 255);
static const uint32_t kScrim = ARGB(160, 0, 0, 0);
static const uint32_t kDanger = ARGB(255, 242, 124, 104);

typedef enum HitKind {
  kHit_None,
  kHit_Block,          /* absorbs a tap (a sheet's body) */
  kHit_Close,
  kHit_Back,
  kHit_Section,        /* a: visible section position */
  kHit_Tab,            /* a: visible tab position */
  kHit_Row,            /* a: row index */
  kHit_Scrim,
  kHit_Option,         /* value */
  kHit_SheetDefault,
  kHit_SheetDone,
  kHit_SheetMore,
  kHit_BindingChange,
  kHit_Step,           /* value: -1 or +1, held */
  kHit_Slider,
  kHit_DialogAccept,
  kHit_DialogCancel,
  kHit_StickTesterDone,
  kHit_EditField,
  kHit_EditDone,
  kHit_EditCancel,
  kHit_CaptureCancel,
  kHit_ManualPage,     /* the reader itself: the finger is forwarded */
  kHit_ManualClose,
  kHit_ManualZoom,     /* value: -1 or +1 */
  kHit_Slot,           /* a: slot index */
  kHit_SlotAdvanced,
  kHit_SlotPrimary,
  kHit_SeedKey,        /* value: a digit, or kSeedClear / kSeedErase */
  kHit_SeedDone,
} HitKind;

enum { kSeedClear = 10, kSeedErase = 11, kSeedDigits = 9 };

typedef struct Hit {
  HitKind kind;
  ArRenderRectI rect;
  int a;
  long value;
  const SettingDesc *desc;
  int layer;
} Hit;

typedef struct ScrollRegion {
  ArRenderRectI rect;
  float *offset;
  float maximum;
  bool horizontal;
  int layer;
} ScrollRegion;

typedef enum SheetKind {
  kSheet_None,
  kSheet_Choice,        /* Bool and Enum rows: one radio list */
  kSheet_Number,        /* Int rows: slider and steps */
  kSheet_Regional,      /* a campaign rule's sources or difficulty */
  kSheet_Binding,       /* change or restore a binding/text row */
  kSheet_ResetSection,  /* a dialog, not a sheet, but it pops the same way */
} SheetKind;

typedef struct Sheet {
  SheetKind kind;
  const SettingDesc *desc;
  int row;
  char title[192];
  char help[1024];
  float scroll;
  bool dragging;
} Sheet;

/* Line breaks for one text at one size and width, cached by content. */
typedef struct TextLines {
  uint64_t key;
  int count;
  int start[kWrapMaxLines], end[kWrapMaxLines];
  bool ellipsis;
} TextLines;

/* Incrementally wrapped long text (details, dialog bodies). */
typedef struct LongText {
  uint64_t key;
  int count, position;
  bool done;
  int start[kLongTextLines], end[kLongTextLines];
} LongText;

static const SettingsOverlayWindowLayer *s_layer_hooks;
static float s_test_density;
static float s_dp = 1.0f;
static int s_window_w, s_window_h;     /* pointer mapping, window pixels */
static ArRenderRectI s_safe;           /* drawable area clear of system UI */

static Hit s_hits[kMaxHits];
static int s_hit_count;
static ScrollRegion s_regions[kMaxRegions];
static int s_region_count;
static int s_layer;                    /* modal depth while drawing */
static const ArRenderRectI *s_hit_clip; /* a scrolled list's visible part */

static OverlayTouchRow s_rows[kMaxRows];
static int s_row_count;

static Sheet s_sheet;
static float s_scroll_home, s_scroll_rows, s_scroll_tabs, s_scroll_long;
static int s_last_tab = -1;
static const char *s_last_title;
static bool s_nav_input;               /* a key or pad moved the focus */
static bool s_keyboard_shown;

static struct {
  bool down;
  float x0, y0, x, y;
  uint64_t t0;
  Hit pressed;
  int region;                          /* -1: none */
  bool dragging, long_fired, stepping, sliding, manual;
  float last_x, last_y;
  uint64_t last_t;
  float velocity;                      /* px per second along the region */
} s_ptr = {.region = -1};
/* A second finger, only while the first is on the manual's page: a pinch. */
static struct {
  bool down;
  float x, y;
} s_second;

static struct {
  float *offset;
  float maximum;
  float velocity;
} s_fling;
static uint64_t s_last_frame_ms;

static TextLines s_wrap_cache[kWrapCacheSize];
static LongText s_long;

/* ── Public switches ────────────────────────────────────────────────────── */

void SettingsOverlay_SetWindowLayer(const SettingsOverlayWindowLayer *layer) {
  s_layer_hooks = layer;
}

void SettingsOverlay_SetTouchDensityForTest(float pixels_per_dp) {
  s_test_density = pixels_per_dp;
}

static void CloseSheet(void) {
  if (s_sheet.kind == kSheet_Number) OverlayTouch_EndDrag();
  memset(&s_sheet, 0, sizeof(s_sheet));
}

void TouchMenu_Reset(bool focus_selection) {
  if (s_ptr.stepping) OverlayTouch_EndStep();
  CloseSheet();
  memset(&s_ptr, 0, sizeof(s_ptr));
  memset(&s_second, 0, sizeof(s_second));
  s_ptr.region = -1;
  memset(&s_fling, 0, sizeof(s_fling));
  s_hit_count = s_region_count = 0;
  s_scroll_home = s_scroll_rows = s_scroll_tabs = s_scroll_long = 0.0f;
  s_last_tab = -1;
  s_last_title = NULL;
  s_nav_input = focus_selection;
  s_keyboard_shown = false;
}

/* ── Metrics and drawing ────────────────────────────────────────────────── */

static int Dp(float value) { return (int)lroundf(value * s_dp); }
static int Sp(float value) { return Dp(value); }
static int LineHeight(int font_pixels) { return (font_pixels * 7 + 3) / 5; }

static ArRenderDevice *Device(void) { return SettingsOverlayWidgets_RenderDevice(); }

static void Fill(ArRenderRectI rect, uint32_t color) { SettingsOverlay_FillPixelRect(rect, color); }

static ArRenderColorF Color(uint32_t color) {
  return (ArRenderColorF){(float)((color >> 16) & 0xff) / 255.0f,
                          (float)((color >> 8) & 0xff) / 255.0f,
                          (float)(color & 0xff) / 255.0f, (float)(color >> 24) / 255.0f};
}

/* A filled rectangle with round corners: one fan around its centre. */
static void FillRound(ArRenderRectI rect, float radius, uint32_t color) {
  enum { kCornerSegments = 6, kPoints = 4 * (kCornerSegments + 1) };
  if (rect.w <= 0 || rect.h <= 0) return;
  if (radius > rect.w * 0.5f) radius = rect.w * 0.5f;
  if (radius > rect.h * 0.5f) radius = rect.h * 0.5f;
  if (radius < 1.0f) {
    Fill(rect, color);
    return;
  }
  ArRenderVertex2D vertices[kPoints + 1];
  int32_t indices[kPoints * 3];
  const ArRenderColorF c = Color(color);
  vertices[0] = (ArRenderVertex2D){{rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f}, c, {0, 0}};
  const float cx[4] = {rect.x + rect.w - radius, rect.x + radius, rect.x + radius,
                       rect.x + rect.w - radius};
  const float cy[4] = {rect.y + rect.h - radius, rect.y + rect.h - radius, rect.y + radius,
                       rect.y + radius};
  int n = 1;
  for (int corner = 0; corner < 4; corner++)
    for (int i = 0; i <= kCornerSegments; i++) {
      const float angle = (float)M_PI * 0.5f * ((float)corner + (float)i / kCornerSegments);
      vertices[n++] = (ArRenderVertex2D){
          {cx[corner] + cosf(angle) * radius, cy[corner] + sinf(angle) * radius}, c, {0, 0}};
    }
  for (int i = 0; i < kPoints; i++) {
    indices[i * 3] = 0;
    indices[i * 3 + 1] = i + 1;
    indices[i * 3 + 2] = (i + 1) % kPoints + 1;
  }
  const ArRenderDrawState blend = {.flags = kArRenderDrawState_Blend,
                                   .blend = kArRenderBlendMode_Alpha};
  (void)ArRenderDevice_DrawGeometryWithState(Device(), ArRenderTexture_Invalid(), vertices,
                                             kPoints + 1, indices, kPoints * 3, &blend);
}

static void Circle(float x, float y, float radius, uint32_t color) {
  FillRound((ArRenderRectI){(int)lroundf(x - radius), (int)lroundf(y - radius),
                            (int)lroundf(radius * 2), (int)lroundf(radius * 2)},
            radius, color);
}

static void Line(float x0, float y0, float x1, float y1, float thickness, uint32_t color) {
  (void)ArRenderDevice_DrawLine(Device(), (ArRenderPointF){x0, y0}, (ArRenderPointF){x1, y1},
                                thickness, Color(color), kArRenderBlendMode_Alpha);
}

/* Clips drawing and, so a row scrolled under the app bar never takes its
 * taps, hit targets too. */
static void Clip(const ArRenderRectI *rect) {
  (void)ArRenderDevice_SetClipRect(Device(), rect);
  s_hit_clip = rect;
}

static ArRenderRectI Intersect(ArRenderRectI a, ArRenderRectI b) {
  const int x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
  const int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
  const int y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
  return (ArRenderRectI){x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0};
}

static void Text(ArRenderRectI bounds, int font_pixels, uint32_t color,
                 ArUiTextAlignment alignment, const char *text, size_t bytes) {
  SettingsOverlay_DrawUiText(bounds, font_pixels, color, alignment, text, bytes);
}

static int Measure(int font_pixels, const char *text, size_t bytes) {
  return SettingsOverlay_MeasureUiText(font_pixels, text, bytes);
}

static bool Contains(ArRenderRectI rect, float x, float y) {
  return x >= rect.x && y >= rect.y && x < rect.x + rect.w && y < rect.y + rect.h;
}

static bool SameTarget(const Hit *a, const Hit *b) {
  return a->kind == b->kind && a->a == b->a && a->value == b->value && a->desc == b->desc &&
         a->layer == b->layer;
}

/* Record a target; while it is pressed, light it. */
static void AddHit(HitKind kind, ArRenderRectI rect, int a, long value, const SettingDesc *desc) {
  if (s_hit_clip) rect = Intersect(rect, *s_hit_clip);
  if (s_hit_count >= kMaxHits || rect.w <= 0 || rect.h <= 0) return;
  Hit *hit = &s_hits[s_hit_count++];
  *hit = (Hit){kind, rect, a, value, desc, s_layer};
  if (s_ptr.down && !s_ptr.dragging && !s_ptr.long_fired && kind != kHit_Block &&
      kind != kHit_Scrim && kind != kHit_ManualPage && SameTarget(hit, &s_ptr.pressed))
    Fill(rect, kPressed);
}

static int AddRegion(ArRenderRectI rect, float *offset, float content, bool horizontal) {
  const float visible = horizontal ? (float)rect.w : (float)rect.h;
  float maximum = content - visible;
  if (maximum < 0.0f) maximum = 0.0f;
  if (*offset > maximum) *offset = maximum;
  if (*offset < 0.0f) *offset = 0.0f;
  if (s_region_count >= kMaxRegions) return -1;
  s_regions[s_region_count] = (ScrollRegion){rect, offset, maximum, horizontal, s_layer};
  return s_region_count++;
}

/* ── Text layout ────────────────────────────────────────────────────────── */

static uint64_t Hash(const char *text, size_t bytes, uint64_t seed) {
  uint64_t hash = UINT64_C(1469598103934665603) ^ seed;
  for (size_t i = 0; i < bytes; i++) {
    hash ^= (unsigned char)text[i];
    hash *= UINT64_C(1099511628211);
  }
  return hash ? hash : 1;
}

static bool BreaksAround(uint32_t scalar) {
  /* Scripts written without spaces break between any two characters. */
  return scalar >= 0x2E80;
}

/* The longest prefix of [start, limit) at a break that fits `width`. */
static int FitLine(const char *text, int start, int limit, int font_pixels, int width,
                   bool any_grapheme) {
  enum { kMaxCandidates = 512 };
  int candidates[kMaxCandidates];
  int count = 0;
  /* No glyph is narrower than about a fifth of the size: past that many
   * graphemes nothing can fit, so never measure further. */
  const int window = width / (font_pixels / 5 > 0 ? font_pixels / 5 : 1) + 2;
  int offset = start, graphemes = 0;
  uint32_t previous = 0;
  while (offset < limit && graphemes < window && count < kMaxCandidates) {
    uint32_t scalar = 0;
    size_t next = 0;
    if (!ArUnicodeGrapheme_Next(text, (size_t)limit, (size_t)offset, &scalar, &next) ||
        next <= (size_t)offset)
      next = (size_t)offset + 1;
    if (offset > start &&
        (any_grapheme || scalar == ' ' || BreaksAround(scalar) || BreaksAround(previous)))
      candidates[count++] = offset;
    previous = scalar;
    offset = (int)next;
    graphemes++;
  }
  if (offset >= limit && count < kMaxCandidates) candidates[count++] = limit;
  int low = 0, high = count - 1, best = -1;
  while (low <= high) {
    const int middle = (low + high) / 2;
    int end = candidates[middle];
    while (end > start && text[end - 1] == ' ') end--;
    if (Measure(font_pixels, text + start, (size_t)(end - start)) <= width) {
      best = middle;
      low = middle + 1;
    } else {
      high = middle - 1;
    }
  }
  if (best >= 0) return candidates[best];
  if (!any_grapheme) return FitLine(text, start, limit, font_pixels, width, true);
  /* Not even one grapheme fits: take it anyway rather than loop. */
  return count > 0 ? candidates[0] : limit;
}

static int TrimEnd(const char *text, int start, int end) {
  while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\n')) end--;
  return end;
}

static const char kEllipsis[] = "\xE2\x80\xA6";

/* Wrap into at most `max_lines`; the last line ends in an ellipsis when text
 * remains. Cached by content, size, width and interface language. */
static const TextLines *Wrap(const char *text, int font_pixels, int width, int max_lines) {
  static TextLines scratch;
  if (!text) text = "";
  if (max_lines > kWrapMaxLines) max_lines = kWrapMaxLines;
  const size_t length = strlen(text);
  const uint64_t key = Hash(text, length,
      (uint64_t)font_pixels * 1000003u ^ (uint64_t)width * 7919u ^ (uint64_t)max_lines * 131u ^
      (uint64_t)SettingsOverlay_InterfaceLocale() << 40);
  TextLines *lines = &s_wrap_cache[key % kWrapCacheSize];
  if (lines->key == key) return lines;
  if (width <= 0) {
    memset(&scratch, 0, sizeof(scratch));
    return &scratch;
  }
  memset(lines, 0, sizeof(*lines));
  int position = 0;
  while (lines->count < max_lines && position < (int)length) {
    while (position < (int)length && text[position] == ' ') position++;
    if (position >= (int)length) break;
    const char *newline = memchr(text + position, '\n', length - (size_t)position);
    const int paragraph_end = newline ? (int)(newline - text) : (int)length;
    int end = FitLine(text, position, paragraph_end, font_pixels, width, false);
    const bool last = lines->count == max_lines - 1;
    int resume = end;
    if (resume < (int)length && text[resume] == '\n') resume++;
    if (last && TrimEnd(text, resume, (int)length) > resume) {
      /* Shorten until the ellipsis fits too. */
      const int ellipsis = Measure(font_pixels, kEllipsis, sizeof(kEllipsis) - 1);
      end = FitLine(text, position, end, font_pixels, width - ellipsis, true);
      lines->ellipsis = true;
    }
    lines->start[lines->count] = position;
    lines->end[lines->count] = TrimEnd(text, position, end);
    lines->count++;
    position = end;
    if (position < (int)length && text[position] == '\n') position++;
  }
  lines->key = key;
  return lines;
}

static void DrawLine(ArRenderRectI bounds, int font_pixels, uint32_t color,
                     ArUiTextAlignment alignment, const char *text, int start, int end,
                     bool ellipsis) {
  if (!ellipsis) {
    Text(bounds, font_pixels, color, alignment, text + start, (size_t)(end - start));
    return;
  }
  char buffer[1200];
  int bytes = end - start;
  if (bytes > (int)sizeof(buffer) - 4) bytes = (int)sizeof(buffer) - 4;
  memcpy(buffer, text + start, (size_t)bytes);
  /* "updates." + "…" reads as a typo: the ellipsis replaces the stop. */
  while (bytes > 0 && (buffer[bytes - 1] == '.' || buffer[bytes - 1] == ' ')) bytes--;
  memcpy(buffer + bytes, kEllipsis, sizeof(kEllipsis));
  Text(bounds, font_pixels, color, alignment, buffer, strlen(buffer));
}

/* Draws wrapped text from its top edge; returns its height. */
static int DrawWrapped(int x, int y, int width, int font_pixels, uint32_t color,
                       ArUiTextAlignment alignment, const char *text, int max_lines) {
  const TextLines *lines = Wrap(text, font_pixels, width, max_lines);
  const int line_height = LineHeight(font_pixels);
  for (int i = 0; i < lines->count; i++)
    DrawLine((ArRenderRectI){x, y + i * line_height, width, line_height}, font_pixels, color,
             alignment, text, lines->start[i], lines->end[i],
             lines->ellipsis && i == lines->count - 1);
  return lines->count * line_height;
}

static int WrappedHeight(const char *text, int font_pixels, int width, int max_lines) {
  if (!text || !text[0]) return 0;
  return Wrap(text, font_pixels, width, max_lines)->count * LineHeight(font_pixels);
}

/* One line, cut with an ellipsis when it is too wide. */
static void DrawFitted(ArRenderRectI bounds, int font_pixels, uint32_t color,
                       ArUiTextAlignment alignment, const char *text) {
  if (!text || !text[0] || bounds.w <= 0) return;
  const TextLines *lines = Wrap(text, font_pixels, bounds.w, 1);
  if (lines->count)
    DrawLine(bounds, font_pixels, color, alignment, text, lines->start[0], lines->end[0],
             lines->ellipsis);
}

/* Long text wraps a few dozen lines per frame, so opening a long page never
 * stalls; the page grows as it is wrapped. */
static void AdvanceLongText(LongText *wrap, const char *text, int font_pixels, int width,
                            int budget) {
  const size_t length = strlen(text);
  const uint64_t key = Hash(text, length, (uint64_t)font_pixels * 31u ^ (uint64_t)width << 20);
  if (wrap->key != key) {
    wrap->key = key;
    s_scroll_long = 0.0f;
    wrap->count = wrap->position = 0;
    wrap->done = false;
  }
  while (!wrap->done && budget-- > 0) {
    int position = wrap->position;
    if (position >= (int)length || wrap->count >= kLongTextLines) {
      wrap->done = true;
      break;
    }
    const char *newline = memchr(text + position, '\n', length - (size_t)position);
    const int paragraph_end = newline ? (int)(newline - text) : (int)length;
    int end = paragraph_end;
    if (paragraph_end > position)
      end = FitLine(text, position, paragraph_end, font_pixels, width, false);
    wrap->start[wrap->count] = position;
    wrap->end[wrap->count] = TrimEnd(text, position, end);
    wrap->count++;
    position = end;
    while (position < paragraph_end && text[position] == ' ') position++;
    if (position == paragraph_end && position < (int)length) position++;
    wrap->position = position;
  }
}

/* ── Chrome pieces ──────────────────────────────────────────────────────── */

static void DrawBackGlyph(ArRenderRectI box, uint32_t color) {
  const float cx = box.x + box.w * 0.5f, cy = box.y + box.h * 0.5f, s = (float)Dp(7);
  const float t = (float)Dp(2.2f);
  Line(cx + s * 0.5f, cy - s, cx - s * 0.5f, cy, t, color);
  Line(cx - s * 0.5f, cy, cx + s * 0.5f, cy + s, t, color);
}

static void DrawCloseGlyph(ArRenderRectI box, uint32_t color) {
  const float cx = box.x + box.w * 0.5f, cy = box.y + box.h * 0.5f, s = (float)Dp(7);
  const float t = (float)Dp(2.2f);
  Line(cx - s, cy - s, cx + s, cy + s, t, color);
  Line(cx - s, cy + s, cx + s, cy - s, t, color);
}

static void DrawChevron(int right, int cy, uint32_t color) {
  const float s = (float)Dp(5), t = (float)Dp(1.8f);
  const float x = (float)right - s;
  Line(x - s * 0.5f, cy - s, x + s * 0.5f, (float)cy, t, color);
  Line(x + s * 0.5f, (float)cy, x - s * 0.5f, cy + s, t, color);
}

static void DrawIcon(int x, int y, int size, SettingsOverlayIcon icon) {
  /* Authored at 16x16; whole multiples stay crisp. */
  int scaled = size / kIconSize * kIconSize;
  if (scaled < kIconSize) scaled = kIconSize;
  const MenuLayout identity = {.scale_percent = kPercentScale};
  DrawOverlayIcon(&identity, x + (size - scaled) / 2, y + (size - scaled) / 2, scaled, icon,
                  true, 255);
}

/* The content column: full width in portrait, a centred column in landscape. */
static ArRenderRectI Column(int max_dp) {
  ArRenderRectI column = s_safe;
  const int maximum = Dp((float)max_dp);
  if (column.w > maximum) {
    column.x += (column.w - maximum) / 2;
    column.w = maximum;
  }
  return column;
}

static int DrawAppBar(const char *title, bool back, SettingsOverlayIcon icon, bool has_icon) {
  const int height = Dp(56);
  Fill((ArRenderRectI){0, s_safe.y, s_window_w, height}, kBg);
  const ArRenderRectI column = Column(720);
  const ArRenderRectI button = {column.x + Dp(4), s_safe.y + Dp(4), Dp(48), Dp(48)};
  AddHit(back ? kHit_Back : kHit_Close, button, 0, 0, NULL);
  if (back) DrawBackGlyph(button, kText);
  else DrawCloseGlyph(button, kText);
  int x = button.x + button.w + Dp(8);
  if (has_icon) {
    DrawIcon(x, s_safe.y + (height - Dp(32)) / 2, Dp(32), icon);
    x += Dp(32) + Dp(12);
  }
  int right = column.x + column.w - Dp(16);
  if (Settings_RestartPending()) {
    const char *notice = OverlayTouch_Text(Settings_RelaunchPending() ?
        "overlay.restart.app" : "overlay.touch.restart");
    const int width = (right - x) / 2;
    DrawFitted((ArRenderRectI){right - width, s_safe.y, width, height}, Sp(13),
               kAccent, kArUiTextAlignment_Right, notice);
    right -= width + Dp(6);
  }
  DrawFitted((ArRenderRectI){x, s_safe.y, right - x, height}, Sp(21),
             kText, kArUiTextAlignment_Left, title);
  return s_safe.y + height;
}

static void DrawButton(ArRenderRectI rect, const char *label, uint32_t color, HitKind kind,
                       bool filled) {
  AddHit(kind, rect, 0, 0, NULL);
  if (filled) FillRound(rect, (float)Dp(20), color);
  DrawFitted(rect, Sp(15), filled ? kOnAccent : color, kArUiTextAlignment_Center, label);
}

static int ButtonWidth(const char *label) {
  return Measure(Sp(15), label, strlen(label)) + Dp(32);
}

static void DrawScrim(void) {
  s_layer++;
  Fill((ArRenderRectI){0, 0, s_window_w, s_window_h}, kScrim);
  AddHit(kHit_Scrim, (ArRenderRectI){0, 0, s_window_w, s_window_h}, 0, 0, NULL);
}

/* Statuses the touch screens already say another way: routine results the
 * row itself shows, and key or button prompts that the editor, capture card
 * and dialogs replace. */
static bool QuietStatus(const char *status) {
  static const char *const kQuiet[] = {
      "overlay.status.applied",     "overlay.status.unchanged",     "overlay.status.type_value",
      "overlay.status.press_key",   "overlay.status.press_button",  "overlay.status.activate",
      "overlay.status.reset_room",  "overlay.status.reset_section",
  };
  for (size_t i = 0; i < sizeof kQuiet / sizeof kQuiet[0]; i++)
    if (!strcmp(status, OverlayTouch_Text(kQuiet[i]))) return true;
  return false;
}

/* A message box along the bottom; returns its top edge. */
static int DrawToast(const char *text, uint32_t color, int bottom) {
  const ArRenderRectI column = Column(560);
  const int font = Sp(14);
  const int width = column.w - Dp(32);
  const int text_height = WrappedHeight(text, font, width - Dp(32), 3);
  const ArRenderRectI box = {column.x + Dp(16), bottom - Dp(16) - text_height - Dp(28), width,
                             text_height + Dp(28)};
  FillRound(box, (float)Dp(8), kSurfaceHigh);
  DrawWrapped(box.x + Dp(16), box.y + Dp(14), box.w - Dp(32), font, color,
              kArUiTextAlignment_Left, text, 3);
  return box.y;
}

static void DrawSnackbar(void) {
  int bottom = s_safe.y + s_safe.h;
  /* A save-slot failure stays until the next action clears it. */
  const char *error = OverlayTouch_Screen() == kOverlayTouchScreen_Slots ? SaveSlotMenu_TouchError()
                                                                          : NULL;
  if (error && error[0]) bottom = DrawToast(error, kDanger, bottom);
  const char *status = OverlayTouch_Status();
  if (!status || !status[0] || QuietStatus(status)) return;
  DrawToast(status, kText, bottom);
}

/* ── Rows ───────────────────────────────────────────────────────────────── */

static void LoadRows(void) {
  s_row_count = 0;
  const int count = OverlayTouch_RowCount();
  for (int i = 0; i < count && s_row_count < kMaxRows; i++) {
    OverlayTouchRow *row = &s_rows[s_row_count];
    if (!OverlayTouch_RowAt(i, row)) continue;
    /* A binding's help explains the keyboard flow (confirm, Reset shortcut);
     * here a tap starts the capture and a long-press offers Default. */
    if (row->kind == kOverlayTouchRow_Setting && row->desc &&
        row->desc->type == kSettingType_Binding)
      row->help[0] = '\0';
    s_row_count++;
  }
}

static const OverlayTouchRow *FindRow(int index) {
  for (int i = 0; i < s_row_count; i++)
    if (s_rows[i].index == index) return &s_rows[i];
  return NULL;
}

static bool RowHasDesc(const SettingDesc *desc) {
  for (int i = 0; i < s_row_count; i++)
    if (s_rows[i].desc == desc) return true;
  return false;
}

typedef struct RowGeometry {
  int height, label_width, value_width;
  bool switch_widget, chevron;
} RowGeometry;

static RowGeometry MeasureRow(const OverlayTouchRow *row, int width) {
  RowGeometry g = {0};
  const int padding = Dp(16);
  if (row->kind == kOverlayTouchRow_Heading) {
    g.height = Dp(44);
    g.label_width = width - 2 * padding;
    return g;
  }
  if (row->kind == kOverlayTouchRow_SectionReset || row->primary) {
    g.height = row->primary ? Dp(80) : Dp(64);
    g.label_width = width - 2 * padding;
    return g;
  }
  const SettingType type = row->desc ? row->desc->type : kSettingType_Enum;
  int right = 0;
  if (row->kind == kOverlayTouchRow_Setting && type == kSettingType_Bool) {
    g.switch_widget = true;
    right = Dp(52) + Dp(16);
  } else if (row->kind == kOverlayTouchRow_Setting && type == kSettingType_Action) {
    g.chevron = true;
    right = Dp(24);
  } else if (row->value[0]) {
    int value = Measure(Sp(15), row->value, strlen(row->value));
    const int maximum = width * 2 / 5;
    if (value > maximum) value = maximum;
    g.value_width = value;
    right = value + Dp(16);
  }
  if (row->chevron) {
    g.chevron = true;
    right += Dp(24);
  }
  g.label_width = width - 2 * padding - right;
  const int label = LineHeight(Sp(16)) *
      (Wrap(row->label, Sp(16), g.label_width, 2)->count > 1 ? 2 : 1);
  const int help = row->help[0] ? Dp(2) + WrappedHeight(row->help, Sp(13), width - 2 * padding, 2)
                                : 0;
  g.height = Dp(14) + label + help + Dp(14);
  if (g.height < Dp(56)) g.height = Dp(56);
  return g;
}

static void DrawSwitch(int right, int cy, bool on, const OverlayTouchRow *row) {
  const ArRenderRectI track = {right - Dp(52), cy - Dp(16), Dp(52), Dp(32)};
  const uint32_t active = row->preset_match ? kTextDim : kAccent;
  const uint32_t track_color = on ? (row->available ? active : kAccentOff)
                                  : (row->available ? kSurfaceHigh : kDivider);
  FillRound(track, (float)Dp(16), track_color);
  const float radius = (float)Dp(on ? 12 : 9);
  const float x = on ? (float)(track.x + track.w - Dp(16)) : (float)(track.x + Dp(16));
  const uint32_t thumb = !row->available ? kTextOff : on ? kOnAccent : kTextDim;
  Circle(x, (float)cy, radius, thumb);
}

static void DrawRow(const OverlayTouchRow *row, const RowGeometry *g, ArRenderRectI rect) {
  const int padding = Dp(16);
  if (row->kind == kOverlayTouchRow_Heading) {
    DrawFitted((ArRenderRectI){rect.x + padding, rect.y + Dp(14), g->label_width, rect.h - Dp(14)},
               Sp(13), kAccent, kArUiTextAlignment_Left, row->label);
    return;
  }
  AddHit(kHit_Row, rect, row->index, 0, row->desc);
  if (row->focused && s_nav_input) Fill(rect, kFocus);
  if (row->kind == kOverlayTouchRow_SectionReset) {
    const ArRenderRectI button = {rect.x + padding, rect.y + Dp(8), rect.w - 2 * padding,
                                  rect.h - Dp(16)};
    FillRound(button, (float)Dp(8), kSurface);
    DrawFitted(button, Sp(15), kDanger, kArUiTextAlignment_Center, row->label);
    return;
  }
  if (row->primary) {
    const ArRenderRectI button = {rect.x + padding, rect.y + Dp(14), rect.w - 2 * padding,
                                  rect.h - Dp(28)};
    FillRound(button, (float)Dp(26), kAccent);
    DrawFitted(button, Sp(16), kOnAccent, kArUiTextAlignment_Center, row->label);
    return;
  }
  if (row->divider_before)
    Fill((ArRenderRectI){rect.x + padding, rect.y,
                         rect.w - 2 * padding, Dp(2)}, kTextDim);
  const uint32_t label_color = !row->available ? kTextOff : row->preset_match ? kTextDim : kText;
  const uint32_t help_color = row->available ? kTextDim : kTextOff;
  const int label_font = Sp(16), help_font = Sp(13);
  int y = rect.y + Dp(14);
  const TextLines *label = Wrap(row->label, label_font, g->label_width, 2);
  const int label_height = (label->count > 1 ? 2 : 1) * LineHeight(label_font);
  const int help_height =
      row->help[0] ? Dp(2) + WrappedHeight(row->help, help_font, rect.w - 2 * padding, 2) : 0;
  /* Short rows centre their text block. */
  const int block = label_height + help_height;
  if (Dp(28) + block < rect.h) y = rect.y + (rect.h - block) / 2;
  DrawWrapped(rect.x + padding, y, g->label_width, label_font, label_color,
              kArUiTextAlignment_Left, row->label, 2);
  const int label_cy = y + LineHeight(label_font) / 2;
  if (row->help[0])
    DrawWrapped(rect.x + padding, y + label_height + Dp(2), rect.w - 2 * padding, help_font,
                help_color, kArUiTextAlignment_Left, row->help, 2);
  int right = rect.x + rect.w - padding;
  if (g->switch_widget) {
    long value = 0;
    (void)Settings_GetLong(row->desc, &value);
    DrawSwitch(right, label_cy, value != 0, row);
    return;
  }
  if (g->chevron) {
    DrawChevron(right, label_cy, help_color);
    right -= Dp(24);
  }
  if (g->value_width > 0)
    DrawFitted((ArRenderRectI){right - g->value_width, label_cy - LineHeight(Sp(15)) / 2,
                               g->value_width, LineHeight(Sp(15))},
               Sp(15), !row->available ? kTextOff : row->preset_match ? kTextDim : kAccent,
               kArUiTextAlignment_Right,
               row->value);
}

/* ── Sheets ─────────────────────────────────────────────────────────────── */

static void OpenSheet(SheetKind kind, const OverlayTouchRow *row) {
  CloseSheet();
  s_sheet.kind = kind;
  s_sheet.desc = row ? row->desc : NULL;
  s_sheet.row = row ? row->index : -1;
  if (row) {
    snprintf(s_sheet.title, sizeof(s_sheet.title), "%s", row->label);
    snprintf(s_sheet.help, sizeof(s_sheet.help), "%s", row->help);
  }
}

typedef struct Option {
  long value;
  char label[160];
  bool selected;
} Option;

static int SheetOptions(Option *options, int capacity) {
  int count = 0;
  if (s_sheet.kind == kSheet_Choice && s_sheet.desc) {
    long current = 0;
    (void)Settings_GetLong(s_sheet.desc, &current);
    long values[kEnumCapacity];
    int n;
    if (s_sheet.desc->type == kSettingType_Bool) {
      values[0] = 0;
      values[1] = 1;
      n = 2;
    } else {
      n = OverlayTouch_EnumValues(s_sheet.desc, values, kEnumCapacity);
    }
    for (int i = 0; i < n && count < capacity; i++) {
      options[count].value = values[i];
      OverlayTouch_FormatValue(s_sheet.desc, values[i], options[count].label,
                               sizeof(options[count].label));
      options[count].selected = values[i] == current;
      count++;
    }
  } else if (s_sheet.kind == kSheet_Regional) {
    int values[16];
    const char *labels[16];
    int current = -1;
    const int n = OverlayTouch_RegionalOptions(s_sheet.row, values, labels, 16, &current);
    for (int i = 0; i < n && count < capacity; i++) {
      options[count].value = values[i];
      snprintf(options[count].label, sizeof(options[count].label), "%s", labels[i]);
      options[count].selected = values[i] == current;
      count++;
    }
  }
  return count;
}

static long SliderValue(const SettingDesc *desc, ArRenderRectI track, float x) {
  const long minimum = desc->minval, maximum = Settings_Maximum(desc);
  const long step = desc->step > 0 ? desc->step : 1;
  float t = (x - (float)track.x) / (float)(track.w > 0 ? track.w : 1);
  if (t < 0.0f) t = 0.0f;
  if (t > 1.0f) t = 1.0f;
  const long steps = (maximum - minimum) / step;
  return minimum + (long)lroundf(t * (float)steps) * step;
}

static ArRenderRectI s_slider_track;

static void DrawSheet(void) {
  if (s_sheet.kind == kSheet_None || s_sheet.kind == kSheet_ResetSection) return;
  DrawScrim();
  const ArRenderRectI column = Column(560);
  const int padding = Dp(24);
  const int inner = column.w - 2 * padding;
  Option options[kMaxOptions];
  const int option_count = SheetOptions(options, kMaxOptions);
  const bool presets = s_sheet.kind == kSheet_Choice && s_sheet.desc &&
      s_sheet.desc->field == &g_settings.graphics_preset;
  const int option_height = presets ? Dp(18) + LineHeight(Sp(16)) + 3 * LineHeight(Sp(13))
                                    : Dp(52);
  const int title_height = WrappedHeight(s_sheet.title, Sp(18), inner, 2);
  int body = 0;
  switch (s_sheet.kind) {
    case kSheet_Choice:
    case kSheet_Regional: body = option_count * option_height; break;
    case kSheet_Number: body = Dp(64) + Dp(56); break;
    default: break;
  }
  const int maximum = s_safe.h * 85 / 100;
  /* The controls come first: on a short (landscape) screen the help gives
   * up lines, then goes, before the list shrinks below three options. The
   * full text stays a tap away (More, or the row's own help). */
  const int keep_body = s_sheet.kind == kSheet_Number ? body
                        : body < 3 * option_height ? body : 3 * option_height;
  int help_lines = 4, help_height = 0, chrome = 0;
  for (;; help_lines--) {
    help_height = help_lines > 0 ? WrappedHeight(s_sheet.help, Sp(14), inner, help_lines) : 0;
    chrome = Dp(28) + title_height + (help_height ? Dp(8) + help_height : 0) + Dp(16) + Dp(16) +
             Dp(56) + Dp(8);
    if (help_lines == 0 || chrome + keep_body <= maximum) break;
  }
  int visible_body = body;
  if (chrome + visible_body > maximum) visible_body = maximum - chrome;
  if (visible_body < option_height && body > 0)
    visible_body = body < option_height ? body : option_height;
  const int height = chrome + visible_body;
  const ArRenderRectI sheet = {column.x, s_safe.y + s_safe.h - height, column.w,
                               height + Dp(16)};
  FillRound(sheet, (float)Dp(16), kSurface);
  AddHit(kHit_Block, sheet, 0, 0, NULL);
  Fill((ArRenderRectI){sheet.x + sheet.w / 2 - Dp(16), sheet.y + Dp(10), Dp(32), Dp(4)},
       kSurfaceHigh);
  int y = sheet.y + Dp(28);
  y += DrawWrapped(sheet.x + padding, y, inner, Sp(18), kText, kArUiTextAlignment_Left,
                   s_sheet.title, 2);
  if (help_height) {
    y += Dp(8);
    y += DrawWrapped(sheet.x + padding, y, inner, Sp(14), kTextDim, kArUiTextAlignment_Left,
                     s_sheet.help, help_lines);
  }
  y += Dp(16);
  const ArRenderRectI body_rect = {sheet.x, y, sheet.w, visible_body};
  if (s_sheet.kind == kSheet_Choice || s_sheet.kind == kSheet_Regional) {
    AddRegion(body_rect, &s_sheet.scroll, (float)body, false);
    Clip(&body_rect);
    for (int i = 0; i < option_count; i++) {
      const ArRenderRectI rect = {sheet.x, y + i * option_height - (int)s_sheet.scroll,
                                  sheet.w, option_height};
      if (rect.y + rect.h < body_rect.y || rect.y > body_rect.y + body_rect.h) continue;
      AddHit(kHit_Option, rect, 0, options[i].value, NULL);
      const float cx = (float)(rect.x + padding + Dp(10)), cy = rect.y + rect.h * 0.5f;
      Circle(cx, cy, (float)Dp(10), options[i].selected ? kAccent : kTextDim);
      Circle(cx, cy, (float)Dp(8), kSurface);
      if (options[i].selected) Circle(cx, cy, (float)Dp(5), kAccent);
      int label_x = rect.x + padding + Dp(36), label_w = rect.w - 2 * padding - Dp(36);
      DrawFitted((ArRenderRectI){label_x, rect.y + (presets ? Dp(6) : 0),
                                 label_w, presets ? LineHeight(Sp(16)) : rect.h},
                 Sp(16), kText, kArUiTextAlignment_Left, options[i].label);
      if (presets)
        DrawWrapped(label_x, rect.y + Dp(10) + LineHeight(Sp(16)), label_w,
                    Sp(13), kTextDim, kArUiTextAlignment_Left,
                    OverlayTouch_PresetDescription((int)options[i].value), 3);
    }
    Clip(NULL);
  } else if (s_sheet.kind == kSheet_Number && s_sheet.desc) {
    long value = 0;
    (void)Settings_GetLong(s_sheet.desc, &value);
    char text[192];
    OverlayTouch_FormatValue(s_sheet.desc, value, text, sizeof(text));
    const ArRenderRectI minus = {sheet.x + padding, y + Dp(8), Dp(48), Dp(48)};
    const ArRenderRectI plus = {sheet.x + sheet.w - padding - Dp(48), y + Dp(8), Dp(48), Dp(48)};
    AddHit(kHit_Step, minus, 0, -1, s_sheet.desc);
    AddHit(kHit_Step, plus, 0, 1, s_sheet.desc);
    Circle(minus.x + minus.w * 0.5f, minus.y + minus.h * 0.5f, (float)Dp(22), kSurfaceHigh);
    Circle(plus.x + plus.w * 0.5f, plus.y + plus.h * 0.5f, (float)Dp(22), kSurfaceHigh);
    const float t = (float)Dp(2.2f), s = (float)Dp(8);
    Line(minus.x + minus.w * 0.5f - s, minus.y + minus.h * 0.5f, minus.x + minus.w * 0.5f + s,
         minus.y + minus.h * 0.5f, t, kText);
    Line(plus.x + plus.w * 0.5f - s, plus.y + plus.h * 0.5f, plus.x + plus.w * 0.5f + s,
         plus.y + plus.h * 0.5f, t, kText);
    Line(plus.x + plus.w * 0.5f, plus.y + plus.h * 0.5f - s, plus.x + plus.w * 0.5f,
         plus.y + plus.h * 0.5f + s, t, kText);
    DrawFitted((ArRenderRectI){minus.x + minus.w, y, plus.x - minus.x - minus.w, Dp(64)},
               Sp(26), kAccent, kArUiTextAlignment_Center, text);
    const ArRenderRectI track = {sheet.x + padding + Dp(12), y + Dp(64) + Dp(26),
                                 inner - Dp(24), Dp(4)};
    s_slider_track = track;
    AddHit(kHit_Slider, (ArRenderRectI){sheet.x, y + Dp(64), sheet.w, Dp(56)}, 0, 0,
           s_sheet.desc);
    const long minimum = s_sheet.desc->minval, maximum = Settings_Maximum(s_sheet.desc);
    float fraction = maximum > minimum ? (float)(value - minimum) / (float)(maximum - minimum)
                                       : 0.0f;
    if (fraction < 0.0f) fraction = 0.0f;
    if (fraction > 1.0f) fraction = 1.0f;
    const int filled = (int)(fraction * (float)track.w);
    FillRound(track, (float)Dp(2), kSurfaceHigh);
    FillRound((ArRenderRectI){track.x, track.y, filled, track.h}, (float)Dp(2), kAccent);
    Circle((float)(track.x + filled), track.y + track.h * 0.5f, (float)Dp(s_ptr.sliding ? 13 : 10),
           kAccent);
  }
  /* Actions along the bottom. */
  const int buttons_y = sheet.y + height - Dp(56) - Dp(8);
  const char *done = OverlayTouch_Text(s_sheet.kind == kSheet_Number ? "overlay.touch.done"
                                                                     : "common.cancel");
  const int done_width = ButtonWidth(done);
  DrawButton((ArRenderRectI){sheet.x + sheet.w - padding - done_width + Dp(16), buttons_y,
                             done_width, Dp(48)},
             done, kAccent, kHit_SheetDone, false);
  int left = sheet.x + padding - Dp(16);
  if (s_sheet.kind == kSheet_Regional) {
    const char *more = OverlayTouch_Text("overlay.touch.more");
    DrawButton((ArRenderRectI){left, buttons_y, ButtonWidth(more), Dp(48)}, more, kAccent,
               kHit_SheetMore, false);
  } else {
    const char *reset = OverlayTouch_Text("overlay.touch.default");
    DrawButton((ArRenderRectI){left, buttons_y, ButtonWidth(reset), Dp(48)}, reset, kAccent,
               kHit_SheetDefault, false);
    left += ButtonWidth(reset);
    if (s_sheet.kind == kSheet_Binding && s_sheet.desc) {
      const char *change = OverlayTouch_Text("overlay.hint.change");
      DrawButton((ArRenderRectI){left, buttons_y, ButtonWidth(change), Dp(48)}, change, kAccent,
                 kHit_BindingChange, false);
    }
  }
}

/* ── Dialogs ────────────────────────────────────────────────────────────── */

static void DrawStickTester(void) {
  InputStickSample samples[2];
  InputMap_GetStickSamples(&samples[0], &samples[1]);
  const char *help = !samples[0].available && !samples[1].available
      ? OverlayTouch_Text("overlay.stick_tester.connect")
      : samples[0].radial && samples[0].available
          ? OverlayTouch_Text("overlay.stick_tester.angel_ring") : "";
  const int gap = Dp(12);
  const int padding = Dp(16);
  const int width = SDL_min(s_safe.w - gap * 2, Dp(424));
  const int inner = width - padding * 2;
  const int cell = (inner - gap) / 2;
  const int help_height = *help ? WrappedHeight(help, Sp(14), inner, 2) + Dp(8) : 0;
  const int chrome_height = Dp(142) + help_height;
  const int room = s_safe.h - gap * 2 - chrome_height;
  const int plot_size = SDL_max(0, SDL_min(SDL_min(Dp(144), cell), room));
  const int height = chrome_height + plot_size;
  const ArRenderRectI card = {s_safe.x + (s_safe.w - width) / 2,
                            s_safe.y + (s_safe.h - height) / 2, width, height};
  DrawScrim();
  FillRound(card, (float)Dp(20), kSurface);
  AddHit(kHit_Block, card, 0, 0, NULL);
  const int left = card.x + padding;
  const int title_y = card.y + Dp(6);
  DrawFitted((ArRenderRectI){left, title_y, inner, Dp(34)}, Sp(20), kText,
             kArUiTextAlignment_Left, OverlayTouch_Text("setting.input_test_sticks.label"));
  const int label_y = card.y + Dp(42);
  const int plot_y = label_y + Dp(24);
  const int position_y = plot_y + plot_size;
  for (int i = 0; i < 2; ++i) {
    const InputStickSample *sample = &samples[i];
    const int x = left + i * (cell + gap);
    char label[96], position[32];
    snprintf(label, sizeof(label), "%s  %d%%", OverlayTouch_Text(
                 i == 0 ? "overlay.stick_tester.left" : "overlay.stick_tester.right"),
             sample->deadzone_percent);
    DrawFitted((ArRenderRectI){x, label_y, cell, Dp(24)}, Sp(15), kText,
               kArUiTextAlignment_Center, label);
    SettingsOverlay_DrawStickPlot((ArRenderRectI){x + (cell - plot_size) / 2, plot_y,
                                                 plot_size, plot_size},
                                  sample, kAccent);
    SettingsOverlay_FormatStickPosition(position, sizeof(position), sample);
    DrawFitted(
        (ArRenderRectI){x, position_y, cell, Dp(24)}, Sp(14), kTextDim, kArUiTextAlignment_Center,
        sample->available ? position : OverlayTouch_Text("overlay.stick_tester.unavailable"));
  }
  if (*help)
    DrawWrapped(left, position_y + Dp(26), inner, Sp(14), kTextDim, kArUiTextAlignment_Left,
                help, 2);
  const char *done = OverlayTouch_Text("overlay.touch.done");
  const int button = ButtonWidth(done);
  DrawButton((ArRenderRectI){left + inner - button, card.y + height - Dp(50), button, Dp(44)},
             done, kAccent, kHit_StickTesterDone, s_nav_input);
}

static void DrawDialog(const char *title, const char *body, const char *accept,
                       const char *cancel, bool danger, HitKind focus) {
  DrawScrim();
  const int width = s_safe.w - Dp(48) < Dp(440) ? s_safe.w - Dp(48) : Dp(440);
  const int padding = Dp(24);
  const int inner = width - 2 * padding;
  const int title_height = WrappedHeight(title, Sp(20), inner, 3);
  AdvanceLongText(&s_long, body ? body : "", Sp(15), inner, 64);
  const int line = LineHeight(Sp(15));
  const int body_height = s_long.count * line;
  const int chrome = padding + title_height + Dp(16) + Dp(24) + Dp(48) + Dp(12);
  int visible = body_height;
  if (chrome + visible > s_safe.h - Dp(48)) visible = s_safe.h - Dp(48) - chrome;
  if (visible < line) visible = line;
  const int height = chrome + visible;
  const ArRenderRectI card = {s_safe.x + (s_safe.w - width) / 2,
                              s_safe.y + (s_safe.h - height) / 2, width, height};
  FillRound(card, (float)Dp(20), kSurface);
  AddHit(kHit_Block, card, 0, 0, NULL);
  int y = card.y + padding;
  y += DrawWrapped(card.x + padding, y, inner, Sp(20), kText, kArUiTextAlignment_Left, title, 3);
  y += Dp(16);
  const ArRenderRectI body_rect = {card.x, y, card.w, visible};
  AddRegion(body_rect, &s_scroll_long, (float)body_height, false);
  Clip(&body_rect);
  const int first = (int)(s_scroll_long / (float)line);
  for (int i = first; i < s_long.count; i++) {
    const int line_y = y + i * line - (int)s_scroll_long;
    if (line_y > body_rect.y + body_rect.h) break;
    Text((ArRenderRectI){card.x + padding, line_y, inner, line}, Sp(15), kTextDim,
         kArUiTextAlignment_Left, body + s_long.start[i],
         (size_t)(s_long.end[i] - s_long.start[i]));
  }
  Clip(NULL);
  const int buttons_y = card.y + card.h - Dp(12) - Dp(48);
  int right = card.x + card.w - Dp(12);
  const int accept_width = ButtonWidth(accept);
  DrawButton((ArRenderRectI){right - accept_width, buttons_y, accept_width, Dp(48)}, accept,
             danger ? kDanger : kAccent, kHit_DialogAccept, focus == kHit_DialogAccept);
  right -= accept_width;
  if (cancel) {
    const int cancel_width = ButtonWidth(cancel);
    DrawButton((ArRenderRectI){right - cancel_width, buttons_y, cancel_width, Dp(48)}, cancel,
               kAccent, kHit_DialogCancel, focus == kHit_DialogCancel);
  }
}

/* ── Pages ──────────────────────────────────────────────────────────────── */

static void DrawHome(void) {
  const int top = DrawAppBar(OverlayTouch_Text("overlay.touch.title"),
                             OverlayTouch_SaveSetupRequired(), 0, false);
  const ArRenderRectI column = Column(720);
  const ArRenderRectI list = {s_safe.x, top, s_safe.w, s_safe.y + s_safe.h - top};
  const int item = Dp(76);
  const int count = OverlayTouch_SectionCount();
  const int active = s_nav_input ? OverlayTouch_ActiveSection() : -1;
  if (active >= 0) {
    const int row_top = active * item;
    const int row_bottom = row_top + item;
    if (row_top < s_scroll_home) s_scroll_home = (float)row_top;
    if (row_bottom > s_scroll_home + list.h)
      s_scroll_home = (float)(row_bottom - list.h);
  }
  AddRegion(list, &s_scroll_home, (float)(count * item + Dp(16)), false);
  Clip(&list);
  for (int i = 0; i < count; i++) {
    OverlayTouchSection section;
    if (!OverlayTouch_SectionAt(i, &section)) continue;
    const ArRenderRectI rect = {column.x, top + i * item - (int)s_scroll_home, column.w, item};
    if (rect.y + rect.h < list.y || rect.y > list.y + list.h) continue;
    if (i == active) Fill(rect, kFocus);
    AddHit(kHit_Section, rect, i, 0, NULL);
    DrawIcon(rect.x + Dp(16), rect.y + (item - Dp(40)) / 2, Dp(40), section.icon);
    const int x = rect.x + Dp(16) + Dp(40) + Dp(16);
    const int width = rect.x + rect.w - Dp(16) - x;
    const int label = LineHeight(Sp(17)), blurb = LineHeight(Sp(13));
    const int y = rect.y + (item - label - blurb) / 2;
    DrawFitted((ArRenderRectI){x, y, width, label}, Sp(17), kText, kArUiTextAlignment_Left,
               section.label);
    DrawFitted((ArRenderRectI){x, y + label, width, blurb}, Sp(13), kTextDim,
               kArUiTextAlignment_Left, section.blurb);
    if (i + 1 < count)
      Fill((ArRenderRectI){x, rect.y + item - 1, rect.x + rect.w - x, 1}, kDivider);
  }
  Clip(NULL);
}

static int DrawTabs(int top) {
  const int count = OverlayTouch_TabCount();
  if (count <= 1) return top;
  const int height = Dp(52);
  const ArRenderRectI strip = {s_safe.x, top, s_safe.w, height};
  const ArRenderRectI column = Column(720);
  const int font = Sp(14);
  int widths[32];
  int total = 0;
  for (int i = 0; i < count && i < 32; i++) {
    const char *label = OverlayTouch_TabLabel(i);
    widths[i] = Measure(font, label, strlen(label)) + Dp(32);
    total += widths[i] + Dp(8);
  }
  const int active = OverlayTouch_ActiveTab();
  /* A tab chosen with a key or pad scrolls into view. */
  if (active != s_last_tab) {
    int x = 0;
    for (int i = 0; i < active && i < 32; i++) x += widths[i] + Dp(8);
    const int view = column.w - Dp(32);
    if (x < s_scroll_tabs) s_scroll_tabs = (float)x;
    if (active >= 0 && active < 32 && x + widths[active] > s_scroll_tabs + view)
      s_scroll_tabs = (float)(x + widths[active] - view);
    if (s_last_tab >= 0) s_scroll_rows = 0.0f;
    s_last_tab = active;
  }
  const ArRenderRectI view = {column.x + Dp(16), top, column.w - Dp(32), height};
  AddRegion(view, &s_scroll_tabs, (float)(total - Dp(8)), true);
  Clip(&strip);
  int x = view.x - (int)s_scroll_tabs;
  for (int i = 0; i < count && i < 32; i++) {
    const ArRenderRectI chip = {x, top + (height - Dp(34)) / 2, widths[i], Dp(34)};
    if (chip.x + chip.w >= strip.x && chip.x <= strip.x + strip.w) {
      AddHit(kHit_Tab, (ArRenderRectI){chip.x, top, chip.w, height}, i, 0, NULL);
      FillRound(chip, (float)Dp(17), i == active ? kAccent : kSurface);
      DrawFitted(chip, font, i == active ? kOnAccent : kText, kArUiTextAlignment_Center,
                 OverlayTouch_TabLabel(i));
    }
    x += widths[i] + Dp(8);
  }
  Clip(NULL);
  return top + height;
}

static void DrawSection(void) {
  const char *title = OverlayTouch_SectionTitle();
  if (title != s_last_title) {
    s_last_title = title;
    s_scroll_rows = s_scroll_tabs = 0.0f;
    s_last_tab = -1;
  }
  int top = DrawAppBar(title, true, OverlayTouch_SectionIcon(), true);
  top = DrawTabs(top);
  Fill((ArRenderRectI){s_safe.x, top, s_safe.w, 1}, kDivider);
  const ArRenderRectI column = Column(720);
  const ArRenderRectI list = {s_safe.x, top + 1, s_safe.w, s_safe.y + s_safe.h - top - 1};
  RowGeometry geometry[kMaxRows];
  int content = 0, focus_top = -1, focus_bottom = -1;
  for (int i = 0; i < s_row_count; i++) {
    geometry[i] = MeasureRow(&s_rows[i], column.w);
    if (s_rows[i].focused) {
      focus_top = content;
      focus_bottom = content + geometry[i].height;
    }
    content += geometry[i].height;
  }
  content += Dp(88);  /* room above the snackbar */
  if (s_nav_input && focus_top >= 0) {
    if (focus_top < s_scroll_rows) s_scroll_rows = (float)focus_top;
    if (focus_bottom > s_scroll_rows + list.h - Dp(24))
      s_scroll_rows = (float)(focus_bottom - list.h + Dp(24));
  }
  AddRegion(list, &s_scroll_rows, (float)content, false);
  Clip(&list);
  int y = list.y - (int)s_scroll_rows;
  for (int i = 0; i < s_row_count; i++) {
    const ArRenderRectI rect = {column.x, y, column.w, geometry[i].height};
    if (rect.y + rect.h >= list.y && rect.y <= list.y + list.h)
      DrawRow(&s_rows[i], &geometry[i], rect);
    y += geometry[i].height;
  }
  Clip(NULL);
}

static void DrawDetails(void) {
  const char *title = "", *body = "";
  (void)OverlayTouch_Details(&title, &body);
  const int top = DrawAppBar(title, true, 0, false);
  const ArRenderRectI column = Column(720);
  const int padding = Dp(20);
  const int inner = column.w - 2 * padding;
  AdvanceLongText(&s_long, body, Sp(15), inner, 64);
  const int line = LineHeight(Sp(15));
  const ArRenderRectI list = {s_safe.x, top, s_safe.w, s_safe.y + s_safe.h - top};
  AddRegion(list, &s_scroll_long, (float)(s_long.count * line + Dp(48)), false);
  Clip(&list);
  const int first = (int)(s_scroll_long / (float)line);
  for (int i = first > 0 ? first - 1 : 0; i < s_long.count; i++) {
    const int line_y = top + Dp(8) + i * line - (int)s_scroll_long;
    if (line_y > list.y + list.h) break;
    Text((ArRenderRectI){column.x + padding, line_y, inner, line}, Sp(15), kText,
         kArUiTextAlignment_Left, body + s_long.start[i],
         (size_t)(s_long.end[i] - s_long.start[i]));
  }
  Clip(NULL);
}

/* Text entry sits near the top so the soft keyboard never covers it. */
static void DrawEditor(void) {
  const SettingDesc *desc = NULL;
  const char *buffer = "";
  if (!OverlayTouch_Editing(&desc, &buffer)) {
    s_keyboard_shown = false;
    return;
  }
  DrawScrim();
  const ArRenderRectI column = Column(560);
  const int padding = Dp(20);
  const OverlayTouchRow *row = NULL;
  for (int i = 0; i < s_row_count; i++)
    if (s_rows[i].desc == desc) row = &s_rows[i];
  const char *title = row ? row->label : "";
  const int title_height = WrappedHeight(title, Sp(18), column.w - 2 * Dp(16) - 2 * padding, 2);
  const ArRenderRectI card = {column.x + Dp(16), s_safe.y + Dp(16), column.w - Dp(32),
                              padding + title_height + Dp(12) + Dp(52) + Dp(8) + Dp(48) + Dp(8)};
  FillRound(card, (float)Dp(16), kSurface);
  AddHit(kHit_Block, card, 0, 0, NULL);
  int y = card.y + padding;
  y += DrawWrapped(card.x + padding, y, card.w - 2 * padding, Sp(18), kText,
                   kArUiTextAlignment_Left, title, 2);
  y += Dp(12);
  const ArRenderRectI field = {card.x + padding, y, card.w - 2 * padding, Dp(52)};
  AddHit(kHit_EditField, field, 0, 0, NULL);
  FillRound(field, (float)Dp(8), kBg);
  Fill((ArRenderRectI){field.x, field.y + field.h - Dp(2), field.w, Dp(2)}, kAccent);
  /* Show the end of a long value, where typing happens. */
  const size_t length = strlen(buffer);
  size_t start = 0;
  const int text_width = field.w - Dp(32);
  while (start < length &&
         Measure(Sp(17), buffer + start, length - start) > text_width - Dp(4)) {
    size_t next = 0;
    if (!ArUnicodeGrapheme_Next(buffer, length, start, NULL, &next) || next <= start) break;
    start = next;
  }
  const int typed = Measure(Sp(17), buffer + start, length - start);
  Text((ArRenderRectI){field.x + Dp(12), field.y, text_width, field.h}, Sp(17), kText,
       kArUiTextAlignment_Left, buffer + start, length - start);
  if ((HostClock_Milliseconds() / 530) % 2 == 0)
    Fill((ArRenderRectI){field.x + Dp(12) + typed + Dp(1), field.y + Dp(12), Dp(2),
                         field.h - Dp(24)},
         kAccent);
  y += field.h + Dp(8);
  const char *done = OverlayTouch_Text("overlay.touch.done");
  const char *cancel = OverlayTouch_Text("common.cancel");
  const int done_width = ButtonWidth(done), cancel_width = ButtonWidth(cancel);
  const int right = card.x + card.w - Dp(8);
  DrawButton((ArRenderRectI){right - done_width, y, done_width, Dp(48)}, done, kAccent,
             kHit_EditDone, false);
  DrawButton((ArRenderRectI){right - done_width - cancel_width, y, cancel_width, Dp(48)}, cancel,
             kAccent, kHit_EditCancel, false);
  if (!s_keyboard_shown) {
    s_keyboard_shown = true;
    OverlayTouch_ShowKeyboard(field.x, field.y, field.w, field.h);
  }
}

/* Waiting for the control to bind. A gamepad row leaves the on-screen
 * controls up, so this card goes in the game's own output beside them. */
static void DrawCapture(void) {
  const SettingDesc *desc = OverlayTouch_CaptureDesc();
  if (!desc) return;
  const bool pad = OverlayTouch_CaptureIsGamepad();
  if (!pad) DrawScrim();
  const OverlayTouchRow *row = NULL;
  for (int i = 0; i < s_row_count; i++)
    if (s_rows[i].desc == desc) row = &s_rows[i];
  const char *title = row ? row->label : "";
  const char *prompt = OverlayTouch_Text(pad ? "overlay.touch.press_button"
                                             : "overlay.touch.press_key");
  int width = s_safe.w - Dp(32);
  if (width > Dp(420)) width = Dp(420);
  if (pad && s_safe.w > s_safe.h && width > s_safe.w / 2) width = s_safe.w / 2;
  const int padding = Dp(20);
  const int inner = width - 2 * padding;
  const int title_height = WrappedHeight(title, Sp(18), inner, 2);
  const int prompt_height = WrappedHeight(prompt, Sp(15), inner, 3);
  const int height = padding + title_height + Dp(8) + prompt_height + Dp(12) + Dp(48) + Dp(8);
  /* Over a landscape game the controls fill the lower screen: stay up top. */
  const int y0 = pad && s_safe.w > s_safe.h ? s_safe.y + Dp(16)
                                             : s_safe.y + (s_safe.h - height) / 2;
  const ArRenderRectI card = {s_safe.x + (s_safe.w - width) / 2, y0, width, height};
  FillRound(card, (float)Dp(16), kSurface);
  AddHit(kHit_Block, card, 0, 0, NULL);
  int y = card.y + padding;
  y += DrawWrapped(card.x + padding, y, inner, Sp(18), kText, kArUiTextAlignment_Center, title,
                   2);
  y += Dp(8);
  /* Pulse the prompt so the wait is unmistakable. */
  const bool bright = (HostClock_Milliseconds() / 500) % 2 == 0;
  y += DrawWrapped(card.x + padding, y, inner, Sp(15), bright ? kAccent : kTextDim,
                   kArUiTextAlignment_Center, prompt, 3);
  y += Dp(12);
  const char *cancel = OverlayTouch_Text("common.cancel");
  const int cancel_width = ButtonWidth(cancel);
  DrawButton((ArRenderRectI){card.x + (card.w - cancel_width) / 2, y, cancel_width, Dp(48)},
             cancel, kAccent, kHit_CaptureCancel, false);
}

/* ── Save slots ─────────────────────────────────────────────────────────── */

static SaveSlotTouchPage s_slot_page;
static char s_seed_text[kSeedDigits + 1];

/* Every slot as a card, then the Advanced tools for the active campaign. */
static void DrawSlotList(void) {
  const int top = DrawAppBar(SaveSlotMenu_TouchTitle(), true, kOverlayIcon_Save, true);
  Fill((ArRenderRectI){s_safe.x, top, s_safe.w, 1}, kDivider);
  const ArRenderRectI column = Column(720);
  const ArRenderRectI list = {s_safe.x, top + 1, s_safe.w, s_safe.y + s_safe.h - top - 1};
  const int item = Dp(72), footer = Dp(64);
  const int focus = s_nav_input ? 1 : 0;
  int focused = -1;
  for (int i = 0; i < kSaveSlotCount; i++) {
    SaveSlotTouchCard card;
    if (SaveSlotMenu_TouchCard(i, &card) && card.selected) focused = i;
  }
  if (focus && focused >= 0) {
    const int y0 = focused * item, y1 = y0 + item;
    if (y0 < s_scroll_rows) s_scroll_rows = (float)y0;
    if (y1 > s_scroll_rows + list.h - Dp(24)) s_scroll_rows = (float)(y1 - list.h + Dp(24));
  }
  AddRegion(list, &s_scroll_rows, (float)(kSaveSlotCount * item + footer + Dp(88)), false);
  Clip(&list);
  int y = list.y - (int)s_scroll_rows;
  for (int i = 0; i < kSaveSlotCount; i++, y += item) {
    SaveSlotTouchCard card;
    const ArRenderRectI rect = {column.x, y, column.w, item};
    if (rect.y + rect.h < list.y || rect.y > list.y + list.h || !SaveSlotMenu_TouchCard(i, &card))
      continue;
    AddHit(kHit_Slot, rect, i, 0, NULL);
    if (focus && card.selected) Fill(rect, kFocus);
    /* The slot number in a badge, gold for the campaign being played. */
    const ArRenderRectI badge = {rect.x + Dp(16), rect.y + (item - Dp(40)) / 2, Dp(40), Dp(40)};
    FillRound(badge, (float)Dp(20), card.active ? kAccent : kSurface);
    char number[8];
    snprintf(number, sizeof(number), "%02d", i + 1);
    DrawFitted(badge, Sp(15), card.active ? kOnAccent : kText, kArUiTextAlignment_Center, number);
    const int x = badge.x + badge.w + Dp(16);
    int right = rect.x + rect.w - Dp(16);
    if (card.active) {
      const char *tag = OverlayTouch_Text("slots.active");
      const int tag_width = Measure(Sp(12), tag, strlen(tag)) + Dp(20);
      const ArRenderRectI chip = {right - tag_width, rect.y + (item - Dp(24)) / 2, tag_width,
                                  Dp(24)};
      FillRound(chip, (float)Dp(12), kFocus);
      DrawFitted(chip, Sp(12), kAccent, kArUiTextAlignment_Center, tag);
      right = chip.x - Dp(12);
    }
    const int name = LineHeight(Sp(17)), note = LineHeight(Sp(13));
    const int text_y = rect.y + (item - name - note) / 2;
    DrawFitted((ArRenderRectI){x, text_y, right - x, name}, Sp(17), kText,
               kArUiTextAlignment_Left, card.name);
    DrawFitted((ArRenderRectI){x, text_y + name, right - x, note}, Sp(13), kTextDim,
               kArUiTextAlignment_Left, card.note);
    Fill((ArRenderRectI){x, rect.y + item - 1, rect.x + rect.w - x, 1}, kDivider);
  }
  const ArRenderRectI advanced = {column.x, y, column.w, footer};
  AddHit(kHit_SlotAdvanced, advanced, 0, 0, NULL);
  DrawFitted((ArRenderRectI){advanced.x + Dp(16), advanced.y, advanced.w - Dp(56), advanced.h},
             Sp(16), kText, kArUiTextAlignment_Left, OverlayTouch_Text("slots.advanced"));
  DrawChevron(advanced.x + advanced.w - Dp(16), advanced.y + advanced.h / 2, kTextDim);
  Clip(NULL);
}

/* One slot: its details by tab, and the button that uses it. */
static void DrawSlotPage(void) {
  int top = DrawAppBar(SaveSlotMenu_TouchTitle(), true, kOverlayIcon_Save, true);
  top = DrawTabs(top);
  Fill((ArRenderRectI){s_safe.x, top, s_safe.w, 1}, kDivider);
  const ArRenderRectI column = Column(720);
  const int padding = Dp(16), inner = column.w - 2 * padding;
  const int bar = Dp(80);
  const int bottom = s_safe.y + s_safe.h - bar;
  const ArRenderRectI list = {s_safe.x, top + 1, s_safe.w, bottom - top - 1};
  static SaveSlotTouchLine lines[96];
  const int count = SaveSlotMenu_TouchLines(lines, 96);
  const char *message = SaveSlotMenu_TouchMessage();
  const char *note = SaveSlotMenu_TouchNote();
  /* A value that does not fit beside its label goes under it. */
  const int label_font = Sp(15), value_font = Sp(15);
  const int one = Dp(44), two = Dp(16) + LineHeight(label_font) + LineHeight(value_font);
  int heights[96];
  int content = Dp(8);
  if (note) content += WrappedHeight(note, Sp(13), inner, 2) + Dp(8);
  if (message) content += WrappedHeight(message, Sp(15), inner, kWrapMaxLines) + Dp(16);
  for (int i = 0; i < count; i++) {
    const int label = Measure(label_font, lines[i].label, strlen(lines[i].label));
    const int value = Measure(value_font, lines[i].value, strlen(lines[i].value));
    heights[i] = label + value + Dp(24) <= inner ? one : two;
    content += heights[i];
  }
  AddRegion(list, &s_scroll_rows, (float)(content + Dp(88)), false);
  Clip(&list);
  int y = list.y + Dp(8) - (int)s_scroll_rows;
  if (note)
    y += DrawWrapped(column.x + padding, y, inner, Sp(13), kTextDim, kArUiTextAlignment_Left,
                     note, 2) + Dp(8);
  if (message)
    y += DrawWrapped(column.x + padding, y, inner, Sp(15), kTextDim, kArUiTextAlignment_Left,
                     message, kWrapMaxLines) + Dp(16);
  for (int i = 0; i < count; y += heights[i], i++) {
    if (y + heights[i] < list.y || y > list.y + list.h) continue;
    if (heights[i] == one) {
      const ArRenderRectI row = {column.x + padding, y, inner, one};
      DrawFitted(row, label_font, kTextDim, kArUiTextAlignment_Left, lines[i].label);
      DrawFitted(row, value_font, kText, kArUiTextAlignment_Right, lines[i].value);
    } else {
      DrawFitted((ArRenderRectI){column.x + padding, y + Dp(8), inner, LineHeight(label_font)},
                 label_font, kTextDim, kArUiTextAlignment_Left, lines[i].label);
      DrawFitted((ArRenderRectI){column.x + padding, y + Dp(8) + LineHeight(label_font), inner,
                                 LineHeight(value_font)},
                 value_font, kText, kArUiTextAlignment_Left, lines[i].value);
    }
    Fill((ArRenderRectI){column.x + padding, y + heights[i] - 1, inner, 1}, kDivider);
  }
  Clip(NULL);
  /* The action, pinned under the details. */
  Fill((ArRenderRectI){s_safe.x, bottom, s_safe.w, 1}, kDivider);
  bool enabled = false;
  const char *action = SaveSlotMenu_TouchAction(&enabled);
  const ArRenderRectI button = {column.x + padding, bottom + Dp(14), inner, bar - Dp(28)};
  if (enabled) AddHit(kHit_SlotPrimary, button, 0, 0, NULL);
  FillRound(button, (float)Dp(26), enabled ? kAccent : kSurface);
  DrawFitted(button, Sp(16), enabled ? kOnAccent : kTextOff, kArUiTextAlignment_Center, action);
}

static void DrawEraseGlyph(ArRenderRectI box, uint32_t color) {
  const float cx = box.x + box.w * 0.5f, cy = box.y + box.h * 0.5f;
  const float w = (float)Dp(12), h = (float)Dp(8), t = (float)Dp(2);
  Line(cx - w, cy, cx - w * 0.4f, cy - h, t, color);
  Line(cx - w, cy, cx - w * 0.4f, cy + h, t, color);
  Line(cx - w * 0.4f, cy - h, cx + w, cy - h, t, color);
  Line(cx - w * 0.4f, cy + h, cx + w, cy + h, t, color);
  Line(cx + w, cy - h, cx + w, cy + h, t, color);
  const float s = (float)Dp(3.5f), ox = cx + w * 0.25f;
  Line(ox - s, cy - s, ox + s, cy + s, t, color);
  Line(ox - s, cy + s, ox + s, cy - s, t, color);
}

/* The randomizer seed on a number pad: the classic menu's digit-by-digit
 * editor is a keyboard idiom. Side by side in landscape. */
static void DrawSeed(void) {
  const int top = DrawAppBar(SaveSlotMenu_TouchTitle(), true, kOverlayIcon_Save, true);
  const bool wide = s_safe.w > s_safe.h;
  const ArRenderRectI column = Column(wide ? 860 : 480);
  const int gap = Dp(12), padding = Dp(16);
  const int area_h = s_safe.y + s_safe.h - top - Dp(8);
  ArRenderRectI info = {column.x + padding, top + Dp(8), column.w - 2 * padding, 0};
  ArRenderRectI pad = info;
  if (wide) {
    info.w = (column.w - 3 * padding) / 2;
    pad = (ArRenderRectI){info.x + info.w + padding, top + Dp(8), info.w, area_h};
  }
  /* The number, the help and Done. */
  int y = info.y;
  const ArRenderRectI field = {info.x, y, info.w, Dp(64)};
  FillRound(field, (float)Dp(8), kSurface);
  Fill((ArRenderRectI){field.x, field.y + field.h - Dp(2), field.w, Dp(2)}, kAccent);
  const size_t length = strlen(s_seed_text);
  const int typed = Measure(Sp(30), s_seed_text, length);
  Text(field, Sp(30), kText, kArUiTextAlignment_Center, s_seed_text, length);
  if ((HostClock_Milliseconds() / 530) % 2 == 0)
    Fill((ArRenderRectI){field.x + (field.w + typed) / 2 + Dp(2), field.y + Dp(14), Dp(2),
                         field.h - Dp(28)},
         kAccent);
  y += field.h + Dp(12);
  y += DrawWrapped(info.x, y, info.w, Sp(14), kTextDim, kArUiTextAlignment_Left,
                   OverlayTouch_Text("slots.seed.help.touch"), 3);
  y += Dp(16);
  const ArRenderRectI done = {info.x, y, info.w, Dp(52)};
  if (!wide) y += done.h + Dp(20);
  AddHit(kHit_SeedDone, done, 0, 0, NULL);
  FillRound(done, (float)Dp(26), kAccent);
  DrawFitted(done, Sp(16), kOnAccent, kArUiTextAlignment_Center,
             OverlayTouch_Text("overlay.touch.done"));
  /* The keys, four rows of three. */
  if (!wide) pad = (ArRenderRectI){info.x, y, info.w, s_safe.y + s_safe.h - y - Dp(8)};
  int key_h = (pad.h - 3 * gap) / 4;
  if (key_h > Dp(64)) key_h = Dp(64);
  if (key_h < Dp(40)) key_h = Dp(40);
  const int key_w = (pad.w - 2 * gap) / 3;
  static const int kKeys[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, kSeedClear, 0, kSeedErase};
  for (int i = 0; i < 12; i++) {
    const ArRenderRectI key = {pad.x + (i % 3) * (key_w + gap), pad.y + (i / 3) * (key_h + gap),
                               key_w, key_h};
    AddHit(kHit_SeedKey, key, 0, kKeys[i], NULL);
    FillRound(key, (float)Dp(12), kSurface);
    if (kKeys[i] == kSeedErase) {
      DrawEraseGlyph(key, kText);
    } else if (kKeys[i] == kSeedClear) {
      DrawFitted(key, Sp(15), kAccent, kArUiTextAlignment_Center,
                 OverlayTouch_Text("overlay.touch.clear"));
    } else {
      char digit[2] = {(char)('0' + kKeys[i]), 0};
      DrawFitted(key, Sp(24), kText, kArUiTextAlignment_Center, digit);
    }
  }
}

static void SeedKey(int key) {
  size_t length = strlen(s_seed_text);
  if (key == kSeedClear) {
    s_seed_text[0] = 0;
  } else if (key == kSeedErase) {
    if (length) s_seed_text[length - 1] = 0;
  } else if (key >= 0 && key <= 9 && length < kSeedDigits) {
    /* No leading zeros: the seed is a number. */
    if (length == 1 && s_seed_text[0] == '0') length = 0;
    s_seed_text[length] = (char)('0' + key);
    s_seed_text[length + 1] = 0;
  }
}

static void DrawSlots(void) {
  const SaveSlotTouchPage page = SaveSlotMenu_TouchPage();
  if (page != s_slot_page) {
    s_slot_page = page;
    s_scroll_rows = s_scroll_tabs = 0.0f;
    s_last_tab = -1;
    s_last_title = NULL;
    if (page == kSaveSlotTouch_Seed)
      snprintf(s_seed_text, sizeof(s_seed_text), "%u", SaveSlotMenu_TouchSeed());
  }
  switch (page) {
    case kSaveSlotTouch_List: DrawSlotList(); break;
    case kSaveSlotTouch_Slot: DrawSlotPage(); break;
    case kSaveSlotTouch_Seed: DrawSeed(); break;
    case kSaveSlotTouch_Setup:
    case kSaveSlotTouch_Options:
    case kSaveSlotTouch_Regions:
      DrawSection();
      DrawSheet();
      break;
    case kSaveSlotTouch_None: break;
  }
}

/* ── Frame ──────────────────────────────────────────────────────────────── */

static void UpdateMetrics(SDL_Window *window, int width, int height) {
  float density = s_test_density;
  if (density <= 0.0f && window) density = SDL_GetWindowDisplayScale(window);
  if (density <= 0.0f) {
    const int short_side = width < height ? width : height;
    density = (float)short_side / 400.0f;
  }
  if (density < 1.0f) density = 1.0f;
  s_dp = density;
  s_window_w = width;
  s_window_h = height;
  if (window) {
    int pixel_w = 0, pixel_h = 0;
    if (SDL_GetWindowSizeInPixels(window, &pixel_w, &pixel_h) && pixel_w > 0 && pixel_h > 0) {
      s_window_w = pixel_w;
      s_window_h = pixel_h;
    }
  }
  s_safe = (ArRenderRectI){0, 0, width, height};
  SDL_Rect safe;
  int window_w = 0, window_h = 0;
  if (window && SDL_GetWindowSafeArea(window, &safe) &&
      SDL_GetWindowSize(window, &window_w, &window_h) && window_w > 0 && window_h > 0) {
    const float sx = (float)s_window_w / (float)window_w, sy = (float)s_window_h / (float)window_h;
    ArRenderRectI rect = {(int)(safe.x * sx), (int)(safe.y * sy), (int)(safe.w * sx),
                          (int)(safe.h * sy)};
    /* Keep it inside what this frame draws (the game half, for a card). */
    if (rect.x + rect.w > width) rect.w = width - rect.x;
    if (rect.y + rect.h > height) rect.h = height - rect.y;
    if (rect.w > width / 2 && rect.h > height / 2) s_safe = rect;
  }
}

static void UpdateFling(void) {
  const uint64_t now = HostClock_Milliseconds();
  float dt = s_last_frame_ms ? (float)(now - s_last_frame_ms) / 1000.0f : 0.0f;
  s_last_frame_ms = now;
  if (dt > 0.1f) dt = 0.1f;
  if (!s_fling.offset || s_ptr.down) return;
  *s_fling.offset += s_fling.velocity * dt;
  s_fling.velocity *= expf(-dt * 3.5f);
  if (*s_fling.offset < 0.0f || *s_fling.offset > s_fling.maximum || fabsf(s_fling.velocity) <
      (float)Dp(20)) {
    if (*s_fling.offset < 0.0f) *s_fling.offset = 0.0f;
    if (*s_fling.offset > s_fling.maximum) *s_fling.offset = s_fling.maximum;
    s_fling.offset = NULL;
  }
}

static void RowTap(int index, bool long_press);

static void CheckLongPress(void) {
  if (!s_ptr.down || s_ptr.dragging || s_ptr.long_fired || s_ptr.pressed.kind != kHit_Row)
    return;
  if (HostClock_Milliseconds() - s_ptr.t0 < kLongPressMs) return;
  s_ptr.long_fired = true;
  RowTap(s_ptr.pressed.a, true);
  s_hit_count = 0;
}

/* The manual, full screen inside the safe area, with a close button and the
 * zoom buttons floating in its top corners. The page takes every other
 * touch; the reader turns, swipes and pans it. */
static void DrawRoundButton(ArRenderRectI box, HitKind kind, long value) {
  AddHit(kind, box, 0, value, NULL);
  Circle(box.x + box.w * 0.5f, box.y + box.h * 0.5f, (float)Dp(22), ARGB(170, 16, 20, 28));
  const float cx = box.x + box.w * 0.5f, cy = box.y + box.h * 0.5f, s = (float)Dp(8);
  const float t = (float)Dp(2.2f);
  if (kind == kHit_ManualClose) {
    DrawCloseGlyph(box, kText);
    return;
  }
  Line(cx - s, cy, cx + s, cy, t, kText);
  if (value > 0) Line(cx, cy - s, cx, cy + s, t, kText);
}

static void DrawManual(void) {
  OverlayTouch_ManualRender(s_safe);
  AddHit(kHit_ManualPage, s_safe, 0, 0, NULL);
  const int top = s_safe.y + Dp(8), size = Dp(48);
  DrawRoundButton((ArRenderRectI){s_safe.x + Dp(8), top, size, size}, kHit_ManualClose, 0);
  const int right = s_safe.x + s_safe.w - Dp(8);
  DrawRoundButton((ArRenderRectI){right - size, top, size, size}, kHit_ManualZoom, 1);
  DrawRoundButton((ArRenderRectI){right - 2 * size - Dp(8), top, size, size}, kHit_ManualZoom,
                  -1);
}

bool TouchMenu_Render(SDL_Window *window, int output_width, int output_height) {
  const OverlayTouchScreen screen = OverlayTouch_Screen();
  if (screen == kOverlayTouchScreen_Closed || screen == kOverlayTouchScreen_Classic) {
    if (s_sheet.kind != kSheet_None) CloseSheet();
    s_hit_count = s_region_count = 0;
    return false;
  }
  if (screen == kOverlayTouchScreen_Section || screen == kOverlayTouchScreen_Slots ||
      screen == kOverlayTouchScreen_StickTester) LoadRows();
  else s_row_count = 0;
  if (screen != kOverlayTouchScreen_Slots) s_slot_page = kSaveSlotTouch_None;
  /* A sheet outlives nothing it was opened for. */
  if (s_sheet.kind != kSheet_None &&
      ((screen != kOverlayTouchScreen_Section && screen != kOverlayTouchScreen_Slots) ||
       (s_sheet.desc && !RowHasDesc(s_sheet.desc)) ||
       (s_sheet.kind == kSheet_Regional && !FindRow(s_sheet.row))))
    CloseSheet();
  if (screen != kOverlayTouchScreen_Details && screen != kOverlayTouchScreen_Decision &&
      s_sheet.kind != kSheet_ResetSection)
    s_long.key = 0;

  const bool pad_capture = OverlayTouch_CaptureDesc() && OverlayTouch_CaptureIsGamepad();
  bool layer = false;
  int width = output_width, height = output_height;
  ArRenderExtentI size = {0};
  if (!pad_capture && s_layer_hooks && s_layer_hooks->begin && s_layer_hooks->begin(&size) &&
      size.width > 0 && size.height > 0) {
    layer = true;
    width = size.width;
    height = size.height;
  }
  UpdateMetrics(window, width, height);
  UpdateFling();
  CheckLongPress();
  s_hit_count = s_region_count = 0;
  s_layer = 0;
  s_hit_clip = NULL;
  Fill((ArRenderRectI){0, 0, width, height}, kBg);

  if (pad_capture) {
    DrawCapture();
  } else {
    switch (screen) {
      case kOverlayTouchScreen_Home: DrawHome(); break;
      case kOverlayTouchScreen_Section:
        DrawSection();
        DrawSheet();
        if (s_sheet.kind == kSheet_ResetSection)
          DrawDialog(s_sheet.title, s_sheet.help, OverlayTouch_Text("overlay.touch.reset"),
                     OverlayTouch_Text("common.cancel"), true, kHit_None);
        DrawEditor();
        DrawCapture();
        break;
      case kOverlayTouchScreen_Details: DrawDetails(); break;
      case kOverlayTouchScreen_StickTester:
        DrawSection();
        DrawStickTester();
        break;
      case kOverlayTouchScreen_Manual: DrawManual(); break;
      case kOverlayTouchScreen_Slots: DrawSlots(); break;
      case kOverlayTouchScreen_Decision: {
        const char *title = "", *body = "", *accept = "";
        bool notice = false, accept_selected = false;
        if (OverlayTouch_Decision(&title, &body, &accept, &notice, &accept_selected)) {
          const HitKind focus = !s_nav_input ? kHit_None :
              accept_selected ? kHit_DialogAccept : kHit_DialogCancel;
          DrawDialog(title, body, accept,
                     notice ? NULL : OverlayTouch_Text("overlay.decision.cancel"), false, focus);
        }
        break;
      }
      default: break;
    }
    DrawSnackbar();
  }
  if (layer && s_layer_hooks->end) s_layer_hooks->end();
  s_nav_input = s_nav_input && !s_ptr.down;
  return true;
}

/* ── Gestures ───────────────────────────────────────────────────────────── */

static void RowTap(int index, bool long_press) {
  const OverlayTouchRow *row = FindRow(index);
  if (!row) return;
  switch (row->kind) {
    case kOverlayTouchRow_Heading:
      return;
    case kOverlayTouchRow_SectionReset:
      OpenSheet(kSheet_ResetSection, row);
      return;
    case kOverlayTouchRow_Slot:
      if (!long_press) OverlayTouch_SlotActivate(index);
      return;
    case kOverlayTouchRow_Regional:
      if (!row->available) {
        if (OverlayTouch_FocusRow(index)) OverlayTouch_Activate();
      } else if (long_press) {
        OverlayTouch_RegionalDetails(index);
      } else {
        (void)OverlayTouch_FocusRow(index);
        OpenSheet(kSheet_Regional, row);
      }
      return;
    case kOverlayTouchRow_Setting:
      break;
  }
  const SettingDesc *desc = row->desc;
  if (!desc || !OverlayTouch_FocusDesc(desc)) return;
  if (!row->available) {
    OverlayTouch_Activate();  /* reports why */
    return;
  }
  switch (desc->type) {
    case kSettingType_Bool:
      if (long_press) OpenSheet(kSheet_Choice, row);
      else OverlayTouch_Activate();
      break;
    case kSettingType_Enum: OpenSheet(kSheet_Choice, row); break;
    case kSettingType_Int: OpenSheet(kSheet_Number, row); break;
    case kSettingType_Mask:
    case kSettingType_Custom:
    case kSettingType_Binding:
      if (long_press) OpenSheet(kSheet_Binding, row);
      else OverlayTouch_Activate();
      break;
    case kSettingType_Action:
      if (!long_press) OverlayTouch_Activate();
      break;
  }
}

static void Tap(const Hit *hit) {
  switch (hit->kind) {
    case kHit_StickTesterDone: OverlayTouch_Back(); break;
    case kHit_Close: OverlayTouch_Close(); break;
    case kHit_ManualClose: OverlayTouch_ManualClose(); break;
    case kHit_ManualZoom: OverlayTouch_ManualZoom((int)hit->value); break;
    case kHit_Back:
      if (OverlayTouch_Screen() == kOverlayTouchScreen_Details) OverlayTouch_CloseDetails();
      else OverlayTouch_Back();
      break;
    case kHit_Section:
      s_scroll_rows = s_scroll_tabs = 0.0f;
      OverlayTouch_OpenSection(hit->a);
      break;
    case kHit_Tab:
      s_scroll_rows = 0.0f;
      OverlayTouch_SelectTab(hit->a);
      break;
    case kHit_Row: RowTap(hit->a, false); break;
    case kHit_Scrim:
    case kHit_SheetDone:
      CloseSheet();
      break;
    case kHit_Option:
      if (s_sheet.kind == kSheet_Choice && s_sheet.desc)
        OverlayTouch_SetValue(s_sheet.desc, hit->value);
      else if (s_sheet.kind == kSheet_Regional)
        OverlayTouch_RegionalChoose(s_sheet.row, (int)hit->value);
      CloseSheet();
      break;
    case kHit_SheetDefault:
      if (s_sheet.desc ? OverlayTouch_FocusDesc(s_sheet.desc) : OverlayTouch_FocusRow(s_sheet.row))
        OverlayTouch_Reset();
      CloseSheet();
      break;
    case kHit_SheetMore: {
      const int row = s_sheet.row;
      CloseSheet();
      OverlayTouch_RegionalDetails(row);
      break;
    }
    case kHit_BindingChange: {
      const SettingDesc *desc = s_sheet.desc;
      CloseSheet();
      if (OverlayTouch_FocusDesc(desc)) OverlayTouch_Activate();
      break;
    }
    case kHit_DialogAccept:
    case kHit_DialogCancel:
      if (s_sheet.kind == kSheet_ResetSection) {
        CloseSheet();
        if (hit->kind == kHit_DialogAccept) OverlayTouch_ResetSection();
      } else {
        OverlayTouch_AnswerDecision(hit->kind == kHit_DialogAccept);
      }
      s_scroll_long = 0.0f;
      break;
    case kHit_EditField:
      OverlayTouch_ShowKeyboard(hit->rect.x, hit->rect.y, hit->rect.w, hit->rect.h);
      break;
    case kHit_EditDone: OverlayTouch_CommitEdit(); break;
    case kHit_EditCancel: OverlayTouch_CancelEdit(); break;
    case kHit_CaptureCancel: OverlayTouch_CancelCapture(); break;
    case kHit_Slot: SaveSlotMenu_TouchChooseSlot(hit->a); break;
    case kHit_SlotAdvanced: OverlayTouch_SlotAdvanced(); break;
    case kHit_SlotPrimary: SaveSlotMenu_TouchPrimary(); break;
    case kHit_SeedKey: SeedKey((int)hit->value); break;
    case kHit_SeedDone:
      SaveSlotMenu_TouchSetSeed((unsigned)strtoul(s_seed_text, NULL, 10));
      break;
    default: break;
  }
}

static int TopLayer(void) {
  int top = 0;
  for (int i = 0; i < s_hit_count; i++)
    if (s_hits[i].layer > top) top = s_hits[i].layer;
  return top;
}

static const Hit *HitAt(float x, float y) {
  const int top = TopLayer();
  for (int i = s_hit_count - 1; i >= 0; i--)
    if (s_hits[i].layer == top && Contains(s_hits[i].rect, x, y)) return &s_hits[i];
  return NULL;
}

static int RegionAt(float x, float y) {
  const int top = TopLayer();
  for (int i = s_region_count - 1; i >= 0; i--)
    if (s_regions[i].layer == top && Contains(s_regions[i].rect, x, y)) return i;
  return -1;
}

static void Slide(float x) {
  if (!s_sheet.desc) return;
  OverlayTouch_DragValue(s_sheet.desc, SliderValue(s_sheet.desc, s_slider_track, x));
}

static void Pinch(SettingsOverlayPointerPhase phase) {
  OverlayTouch_ManualPinch(phase, (int)s_ptr.x, (int)s_ptr.y, (int)s_second.x, (int)s_second.y);
}

/* Lifting either finger ends a pinch; a second finger left down after the
 * first lifts is ignored until it lifts too. */
static void EndPinch(bool cancelled) {
  if (!s_second.down) return;
  Pinch(cancelled ? kOverlayPointer_Cancel : kOverlayPointer_Up);
  s_second.down = false;
}

static void EndPointer(bool cancelled) {
  EndPinch(cancelled);
  if (cancelled && s_ptr.manual) OverlayTouch_ManualPointer(kOverlayPointer_Cancel, 0, 0);
  if (s_ptr.stepping) OverlayTouch_EndStep();
  if (s_ptr.sliding) OverlayTouch_EndDrag();
  if (!cancelled && s_ptr.dragging && s_ptr.region >= 0 && s_ptr.region < s_region_count) {
    const ScrollRegion *region = &s_regions[s_ptr.region];
    s_fling.offset = region->offset;
    s_fling.maximum = region->maximum;
    s_fling.velocity = -s_ptr.velocity;
  }
  memset(&s_ptr, 0, sizeof(s_ptr));
  s_ptr.region = -1;
}

void SettingsOverlay_TouchPointer(SettingsOverlayPointerPhase phase, float nx, float ny) {
  const OverlayTouchScreen screen = OverlayTouch_Screen();
  if (!SettingsOverlay_TouchMode() || screen == kOverlayTouchScreen_Closed ||
      screen == kOverlayTouchScreen_Classic) {
    if (s_ptr.down) EndPointer(true);
    return;
  }
  const float x = nx * (float)s_window_w, y = ny * (float)s_window_h;
  const uint64_t now = HostClock_Milliseconds();
  s_nav_input = false;
  switch (phase) {
    case kOverlayPointer_Down: {
      if (s_ptr.down) EndPointer(true);
      s_fling.offset = NULL;
      s_ptr.down = true;
      s_ptr.x0 = s_ptr.x = s_ptr.last_x = x;
      s_ptr.y0 = s_ptr.y = s_ptr.last_y = y;
      s_ptr.t0 = s_ptr.last_t = now;
      const Hit *hit = HitAt(x, y);
      s_ptr.pressed = hit ? *hit : (Hit){0};
      s_ptr.region = RegionAt(x, y);
      if (hit && hit->kind == kHit_ManualPage) {
        s_ptr.manual = true;
        OverlayTouch_ManualPointer(kOverlayPointer_Down, (int)x, (int)y);
      } else if (hit && hit->kind == kHit_Step && OverlayTouch_FocusDesc(hit->desc)) {
        s_ptr.stepping = true;
        OverlayTouch_Step((int)hit->value);
      } else if (hit && hit->kind == kHit_Slider) {
        s_ptr.sliding = true;
        Slide(x);
      }
      break;
    }
    case kOverlayPointer_Move: {
      if (!s_ptr.down) break;
      s_ptr.x = x;
      s_ptr.y = y;
      if (s_ptr.manual) {
        if (s_second.down) Pinch(kOverlayPointer_Move);
        else OverlayTouch_ManualPointer(kOverlayPointer_Move, (int)x, (int)y);
        break;
      }
      if (s_ptr.sliding) {
        Slide(x);
        break;
      }
      if (s_ptr.stepping || s_ptr.long_fired) break;
      const ScrollRegion *region =
          s_ptr.region >= 0 && s_ptr.region < s_region_count ? &s_regions[s_ptr.region] : NULL;
      if (!s_ptr.dragging) {
        const float dx = x - s_ptr.x0, dy = y - s_ptr.y0;
        if (dx * dx + dy * dy < (float)(Dp(8) * Dp(8))) break;
        /* A press that moves is no longer a tap. */
        if (!region || (region->horizontal ? fabsf(dx) < fabsf(dy) : fabsf(dy) < fabsf(dx))) {
          s_ptr.pressed.kind = kHit_None;
          break;
        }
        s_ptr.dragging = true;
        s_ptr.pressed.kind = kHit_None;
      }
      if (!region) break;
      const float delta = region->horizontal ? x - s_ptr.last_x : y - s_ptr.last_y;
      float offset = *region->offset - delta;
      if (offset < 0.0f) offset = 0.0f;
      if (offset > region->maximum) offset = region->maximum;
      *region->offset = offset;
      const float dt = (float)(now - s_ptr.last_t) / 1000.0f;
      if (dt > 0.0f) {
        const float instant = delta / dt;
        s_ptr.velocity = s_ptr.velocity * 0.6f + instant * 0.4f;
      }
      s_ptr.last_x = x;
      s_ptr.last_y = y;
      s_ptr.last_t = now;
      break;
    }
    case kOverlayPointer_Up: {
      if (!s_ptr.down) break;
      if (s_ptr.manual) {
        EndPointer(false);
        OverlayTouch_ManualPointer(kOverlayPointer_Up, (int)x, (int)y);
        break;
      }
      Hit pressed = s_ptr.pressed;
      const bool tap = !s_ptr.dragging && !s_ptr.long_fired && !s_ptr.stepping &&
                       !s_ptr.sliding && pressed.kind != kHit_None;
      /* A finger resting before lifting does not fling. */
      if (now - s_ptr.last_t > 80) s_ptr.velocity = 0.0f;
      EndPointer(false);
      if (tap) {
        const Hit *hit = HitAt(x, y);
        if (hit && SameTarget(hit, &pressed)) {
          Tap(&pressed);
          s_hit_count = 0;  /* the page may have changed under the next press */
        }
      }
      break;
    }
    case kOverlayPointer_Cancel:
      if (s_ptr.down) EndPointer(true);
      break;
  }
}

void SettingsOverlay_TouchSecondPointer(SettingsOverlayPointerPhase phase, float nx, float ny) {
  const float x = nx * (float)s_window_w, y = ny * (float)s_window_h;
  switch (phase) {
    case kOverlayPointer_Down:
      if (s_second.down || !s_ptr.down || !s_ptr.manual ||
          OverlayTouch_Screen() != kOverlayTouchScreen_Manual)
        break;
      s_second.down = true;
      s_second.x = x;
      s_second.y = y;
      Pinch(kOverlayPointer_Down);
      break;
    case kOverlayPointer_Move:
      if (!s_second.down) break;
      s_second.x = x;
      s_second.y = y;
      Pinch(kOverlayPointer_Move);
      break;
    case kOverlayPointer_Up:
    case kOverlayPointer_Cancel:
      EndPinch(phase == kOverlayPointer_Cancel);
      break;
  }
}

bool TouchMenu_TargetForTest(const char *what, int index, float *x, float *y) {
  static const struct { const char *name; HitKind kind; } kNames[] = {
      {"close", kHit_Close}, {"back", kHit_Back}, {"section", kHit_Section},
      {"tab", kHit_Tab}, {"row", kHit_Row}, {"scrim", kHit_Scrim}, {"option", kHit_Option},
      {"default", kHit_SheetDefault}, {"done", kHit_SheetDone}, {"more", kHit_SheetMore},
      {"change", kHit_BindingChange}, {"step", kHit_Step}, {"slider", kHit_Slider},
      {"accept", kHit_DialogAccept}, {"cancel", kHit_DialogCancel},
      {"stick-done", kHit_StickTesterDone},
      {"field", kHit_EditField}, {"edit-done", kHit_EditDone},
      {"edit-cancel", kHit_EditCancel}, {"capture-cancel", kHit_CaptureCancel},
      {"manual-page", kHit_ManualPage}, {"manual-close", kHit_ManualClose},
      {"zoom", kHit_ManualZoom}, {"slot", kHit_Slot}, {"slot-advanced", kHit_SlotAdvanced},
      {"slot-primary", kHit_SlotPrimary}, {"seed-key", kHit_SeedKey},
      {"seed-done", kHit_SeedDone},
  };
  HitKind kind = kHit_None;
  for (size_t i = 0; i < sizeof(kNames) / sizeof(kNames[0]); i++)
    if (!strcmp(kNames[i].name, what)) kind = kNames[i].kind;
  const int top = TopLayer();
  int seen = 0;
  for (int i = 0; i < s_hit_count; i++) {
    const Hit *hit = &s_hits[i];
    if (hit->kind != kind || hit->layer != top) continue;
    bool match;
    switch (kind) {
      case kHit_Section:
      case kHit_Tab:
      case kHit_Slot:
      case kHit_Row: match = hit->a == index; break;
      case kHit_SeedKey: match = hit->value == index; break;
      case kHit_Step:
      case kHit_ManualZoom: match = (hit->value > 0) == (index > 0); break;
      case kHit_Option: match = seen++ == index; break;
      default: match = true; break;
    }
    if (!match) continue;
    if (x) *x = (hit->rect.x + hit->rect.w * 0.5f) / (float)s_window_w;
    if (y) *y = (hit->rect.y + hit->rect.h * 0.5f) / (float)s_window_h;
    return true;
  }
  return false;
}

/* ── Ownership ──────────────────────────────────────────────────────────── */

bool SettingsOverlay_TouchOwnsScreen(void) {
  const OverlayTouchScreen screen = OverlayTouch_Screen();
  return SettingsOverlay_TouchMode() && screen != kOverlayTouchScreen_Closed &&
         screen != kOverlayTouchScreen_Classic;
}

bool SettingsOverlay_TouchWantsControls(void) {
  if (!SettingsOverlay_IsOpen()) return false;
  if (!SettingsOverlay_TouchMode() || OverlayTouch_Screen() == kOverlayTouchScreen_Classic)
    return true;
  return OverlayTouch_CaptureDesc() && OverlayTouch_CaptureIsGamepad();
}

bool TouchMenu_BeginNavInput(void) {
  if (!SettingsOverlay_TouchOwnsScreen()) return false;
  if (s_ptr.down) EndPointer(true);
  s_nav_input = true;
  if (s_sheet.kind == kSheet_None) return false;
  CloseSheet();
  return true;
}

bool SettingsOverlay_TouchBack(void) {
  if (!SettingsOverlay_TouchOwnsScreen()) return false;
  if (s_ptr.down) EndPointer(true);
  s_hit_count = 0;
  if (OverlayTouch_CaptureDesc()) {
    OverlayTouch_CancelCapture();
    return true;
  }
  if (OverlayTouch_Editing(NULL, NULL)) {
    OverlayTouch_CancelEdit();
    return true;
  }
  if (s_sheet.kind != kSheet_None) {
    CloseSheet();
    return true;
  }
  switch (OverlayTouch_Screen()) {
    case kOverlayTouchScreen_Decision: OverlayTouch_AnswerDecision(false); break;
    case kOverlayTouchScreen_Details: OverlayTouch_CloseDetails(); break;
    case kOverlayTouchScreen_Manual: OverlayTouch_ManualClose(); break;
    case kOverlayTouchScreen_StickTester:
    case kOverlayTouchScreen_Section:
    case kOverlayTouchScreen_Slots: OverlayTouch_Back(); break;
    default: OverlayTouch_Close(); break;
  }
  s_scroll_long = 0.0f;
  return true;
}
