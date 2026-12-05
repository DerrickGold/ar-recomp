#include "present/presentation_upload_mirror.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "app/performance_metrics.h"

enum { kArgb8888BytesPerPixel = (int)sizeof(uint32_t) };

/* Byte pointers can have arbitrary alignment and pitch. Let memcmp use the
 * platform's block implementation without introducing aliasing/alignment or
 * CPU-instruction requirements into this portable upload policy. */
static size_t EqualPrefix(const uint8_t *a, const uint8_t *b, size_t bytes, uint64_t *scanned) {
  size_t at = 0;
  while (bytes - at >= 32) {
    *scanned += 64;
    if (memcmp(a + at, b + at, 32)) break;
    at += 32;
  }
  while (at < bytes) {
    *scanned += 2;
    if (a[at] != b[at]) break;
    at++;
  }
  return at;
}

static size_t EqualSuffixStart(const uint8_t *a, const uint8_t *b,
                               size_t first, size_t end, uint64_t *scanned) {
  while (end - first >= 32) {
    *scanned += 64;
    if (memcmp(a + end - 32, b + end - 32, 32)) break;
    end -= 32;
  }
  while (end > first) {
    *scanned += 2;
    if (a[end - 1] != b[end - 1]) break;
    end--;
  }
  return end;
}

static bool SpanChanged(const uint8_t *current, const uint8_t *previous,
                        size_t bytes, uint64_t *scanned) {
  *scanned += (uint64_t)bytes * 2;
  return memcmp(current, previous, bytes) != 0;
}

void PresentationUploadMirror_Reset(PresentationUploadMirror *mirror) {
  if (!mirror) return;
  free(mirror->pixels);
  *mirror = (PresentationUploadMirror){0};
}

static bool ValidRegion(const uint8_t *pixels, int pitch,
                        int width, int height) {
  return pixels && width > 0 && height > 0 &&
      width <= INT_MAX / kArgb8888BytesPerPixel &&
      pitch >= width * kArgb8888BytesPerPixel &&
      (size_t)pitch <= SIZE_MAX / (size_t)height;
}

static bool FindDirtyRectRows(
    const uint8_t *current, int current_pitch,
    const uint8_t *previous, int previous_pitch,
    int width, int height, const uint8_t *changed_rows, ArRenderRectI *dirty) {
  if (!dirty) return false;
  *dirty = (ArRenderRectI){0, 0, width > 0 ? width : 0,
                          height > 0 ? height : 0};
  if (!ValidRegion(current, current_pitch, width, height) ||
      !ValidRegion(previous, previous_pitch, width, height))
    return width > 0 && height > 0;

  const size_t row_bytes =
      (size_t)width * (size_t)kArgb8888BytesPerPixel;
  /* Count BOTH comparison operands, including edge refinements, but not rows
   * skipped by the exact-bounds shortcut. This is requested comparison volume,
   * not DRAM traffic: libc may exit early and the CPU may reuse cached lines. */
  uint64_t scanned = 0;
  int y0 = 0;
  while (y0 < height) {
    if ((!changed_rows || changed_rows[y0]) && SpanChanged(
            current + (size_t)y0 * current_pitch,
            previous + (size_t)y0 * previous_pitch, row_bytes, &scanned)) break;
    ++y0;
  }
  if (y0 == height) {
    PerformanceMetrics_Add(kPerformanceCount_ScanBytes, scanned);
    *dirty = (ArRenderRectI){0};
    return false;
  }
  int bottom = height - 1;
  while (bottom > y0) {
    if ((!changed_rows || changed_rows[bottom]) && SpanChanged(
            current + (size_t)bottom * current_pitch,
            previous + (size_t)bottom * previous_pitch, row_bytes, &scanned)) break;
    --bottom;
  }

  /* The first and last dirty rows establish vertical bounds. The interior
   * only needs comparison to the left and right of the accumulated bounds. */
  const uint8_t *top_current = current + (size_t)y0 * current_pitch;
  const uint8_t *top_previous = previous + (size_t)y0 * previous_pitch;
  size_t first = EqualPrefix(top_current, top_previous, row_bytes, &scanned);
  int x0 = (int)(first / kArgb8888BytesPerPixel);
  size_t end = EqualSuffixStart(top_current, top_previous, first, row_bytes, &scanned);
  int x1 = (int)((end + kArgb8888BytesPerPixel - 1u) / kArgb8888BytesPerPixel);
  for (int y = bottom; y > y0 && (x0 || x1 < width); --y) {
    if (changed_rows && !changed_rows[y]) continue;
    const uint8_t *a = current + (size_t)y * current_pitch;
    const uint8_t *b = previous + (size_t)y * previous_pitch;
    const size_t left = (size_t)x0 * kArgb8888BytesPerPixel;
    const size_t right = (size_t)x1 * kArgb8888BytesPerPixel;
    if (left && SpanChanged(a, b, left, &scanned))
      x0 = (int)(EqualPrefix(a, b, left, &scanned) / kArgb8888BytesPerPixel);
    if (right < row_bytes && SpanChanged(a + right, b + right, row_bytes - right, &scanned)) {
      end = EqualSuffixStart(a, b, right, row_bytes, &scanned);
      x1 = (int)((end + kArgb8888BytesPerPixel - 1u) / kArgb8888BytesPerPixel);
    }
  }
  PerformanceMetrics_Add(kPerformanceCount_ScanBytes, scanned);
  *dirty = (ArRenderRectI){x0, y0, x1 - x0, bottom + 1 - y0};
  return true;
}

bool PresentationUploadMirror_FindDirtyRect(
    const uint8_t *current, int current_pitch,
    const uint8_t *previous, int previous_pitch,
    int width, int height, ArRenderRectI *dirty) {
  return FindDirtyRectRows(current, current_pitch, previous, previous_pitch,
      width, height, NULL, dirty);
}

/* Grow-only: a changed extent invalidates the CONTENTS but keeps the
 * allocation when it already fits. Freeing and reallocating made every
 * dimension change cost a full reallocation and a complete re-upload on every
 * mirror at once, which is a frame-time spike rather than a steady cost.
 * Capacity is tracked separately from extent so a shrink cannot later read
 * beyond what was allocated. */
static bool EnsureStorage(PresentationUploadMirror *mirror,
                          int width, int height) {
  const size_t row_bytes =
      (size_t)width * (size_t)kArgb8888BytesPerPixel;
  if (row_bytes > SIZE_MAX / (size_t)height) return false;
  const size_t needed = row_bytes * (size_t)height;
  if (mirror->width != width || mirror->height != height) {
    mirror->width = width;
    mirror->height = height;
    mirror->valid = false;
  }
  if (!mirror->pixels || mirror->capacity_bytes < needed) {
    free(mirror->pixels);
    mirror->pixels = malloc(needed);
    mirror->capacity_bytes = mirror->pixels ? needed : 0;
    mirror->valid = false;
    if (mirror->pixels)
      PerformanceMetrics_Add(kPerformanceCount_MirrorReallocs, 1);
  }
  return mirror->pixels != NULL;
}

bool PresentationUploadMirror_UploadArgb8888WithChanges(
    PresentationUploadMirror *mirror, ArRenderDevice *device,
    ArRenderTexture texture,
    const uint8_t *source, int width, int height, int source_pitch,
    int destination_x, int destination_y, const PresentationUploadChanges *changes,
    PresentationUploadResult *result) {
  if (result) *result = (PresentationUploadResult){0};
  if (!mirror || !ArRenderDevice_IsReady(device) ||
      !ArRenderTexture_IsValid(texture) ||
      !ValidRegion(source, source_pitch, width, height) ||
      destination_x < 0 || destination_y < 0 ||
      destination_x > INT_MAX - width || destination_y > INT_MAX - height)
    return false;

  if (!ArRenderTexture_Equals(mirror->texture, texture) ||
      mirror->destination_x != destination_x ||
      mirror->destination_y != destination_y) {
    mirror->texture = texture;
    mirror->destination_x = destination_x;
    mirror->destination_y = destination_y;
    mirror->valid = false;
  }

  const bool have_storage = EnsureStorage(mirror, width, height);
  ArRenderRectI dirty = {0, 0, width, height};
  const int mirror_pitch = width * kArgb8888BytesPerPixel;
  const uint64_t revision = changes ? changes->revision : 0;
  const bool known = have_storage && mirror->valid && revision &&
      changes->previous_revision && mirror->source_revision == changes->previous_revision;
  if (known && revision == changes->previous_revision) {
    PerformanceMetrics_Add(kPerformanceCount_UploadSkipped, 1);
    return true;
  }
  const uint8_t *rows = known && changes->changed_rows && changes->row_count == (unsigned)height
      ? changes->changed_rows : NULL;
  if (have_storage && mirror->valid &&
      !FindDirtyRectRows(
          source, source_pitch, mirror->pixels, mirror_pitch,
          width, height, rows, &dirty)) {
    mirror->source_revision = revision;
    PerformanceMetrics_Add(kPerformanceCount_UploadSkipped, 1);
    return true;
  }

  ArRenderRectI destination = {
    destination_x + dirty.x,
    destination_y + dirty.y,
    dirty.w,
    dirty.h,
  };
  const uint8_t *dirty_source =
      source + (size_t)dirty.y * (size_t)source_pitch +
      (size_t)dirty.x * (size_t)kArgb8888BytesPerPixel;
  if (result) {
    result->destination = destination;
    result->changed = true;
  }
  if (!ArRenderDevice_UpdateTexture(
          device, texture, &destination, dirty_source, source_pitch)) {
    mirror->valid = false;
    return false;
  }

  if (have_storage) {
    for (int y = dirty.y; y < dirty.y + dirty.h; y++) {
      memcpy(mirror->pixels + (size_t)y * (size_t)mirror_pitch +
                 (size_t)dirty.x * (size_t)kArgb8888BytesPerPixel,
             source + (size_t)y * (size_t)source_pitch +
                 (size_t)dirty.x * (size_t)kArgb8888BytesPerPixel,
             (size_t)dirty.w * (size_t)kArgb8888BytesPerPixel);
    }
    mirror->valid = true;
    mirror->source_revision = revision;
  }
  if (result) {
    result->uploaded_bytes =
        (uint64_t)dirty.w * (uint64_t)dirty.h *
        (uint64_t)kArgb8888BytesPerPixel;
  }
  return true;
}

bool PresentationUploadMirror_UploadArgb8888(
    PresentationUploadMirror *mirror, ArRenderDevice *device,
    ArRenderTexture texture, const uint8_t *source, int width, int height, int source_pitch,
    int destination_x, int destination_y, PresentationUploadResult *result) {
  return PresentationUploadMirror_UploadArgb8888WithChanges(mirror, device, texture,
      source, width, height, source_pitch, destination_x, destination_y, NULL, result);
}
