#include "app/performance_metrics.h"
#include "app/performance_report.h"
#include "app/runtime_log.h"

#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

enum { kIntervalCapacity = 512, kReportNs = 1000000000 };
static atomic_uint s_epoch;
static uint32_t s_generation;
static bool s_log;
static struct {
  atomic_uint_fast64_t elapsed, maximum, calls;
} s_pending[kPerformanceStage_Count];
static atomic_uint_fast64_t s_counts[kPerformanceCount_Count];
static struct {
  PerformanceSnapshot snapshot;
  PerformanceContext context;
  uint64_t started, previous, frames, revision, maximum_interval;
  uint64_t intervals[kIntervalCapacity], interval_count;
  uint64_t elapsed[kPerformanceStage_Count], maximum[kPerformanceStage_Count],
      calls[kPerformanceStage_Count];
  uint64_t counts[kPerformanceCount_Count];
} s_window;

static const char *const kNames[kPerformanceStage_Count] = {
  "events/input", "emulation", "PPU + capture", "world map build", "SIM metadata", "town canvas",
  "frame snapshot", "upload", "presentation", "CRT/resolve", "host UI", "settings UI",
  "perf overlay", "present/wait", "pacing/sleep", "housekeeping",
  "PPU setup", "PPU scanout", "PPU finish", "SIM color math", "SIM HUD restore", "SIM diagnostics",
  "canvas raster", "canvas enhance", "job owner", "job helpers*", "job join wait",
  "SIM upload", "SIM backdrop", "SIM underlay", "SIM terrain", "SIM depth pass",
  "SIM depth cull", "SIM mountains", "SIM model project", "SIM depth submit",
  "SIM shadows", "SIM billboards", "SIM effects", "SIM clouds", "SIM HUD",
  "world animation", "world transfer", "world prepare", "world atmosphere", "world ocean",
  "action total", "action upload", "action analysis", "action setup", "action scanout",
  "action finish", "action host-post", "action synthesis", "action mesh", "action layer x4",
  "action DOF", "action submit", "action callback",
  "settings write*", "battery save", "music start",
  "terrain rebuild", "terrain samples", "globe grid bake",
  "globe surface", "globe water", "voxel atlas upload", "voxel palettes",
  "shadow actors", "shadow voxels", "shadow blur", "shadow target", "shadow hulls",
  "SDL texture update", "diorama upload prepare",
  "BG resolve", "BG validate", "BG compare", "BG transfer write",
  "BG submit pending", "BG cache copy", "BG coverage",
};

const char *PerformanceMetrics_StageName(PerformanceStage stage) {
  return stage >= 0 && stage < kPerformanceStage_Count ? kNames[stage] : "unknown";
}

void PerformanceMetrics_AddTextureUpload(uint64_t calls, uint64_t bytes) {
  PerformanceMetrics_Add(kPerformanceCount_UploadCalls, calls);
  PerformanceMetrics_Add(kPerformanceCount_UploadBytes, bytes);
}
const char *PerformanceMetrics_SceneName(PerformanceScene scene) {
  static const char *const names[kPerformanceScene_Count] = {
    "Native/menu", "Action 3D", "Town 3D", "World 3D", "Sky Palace", "Action 2D", "Loading",
  };
  return scene >= 0 && scene < kPerformanceScene_Count ? names[scene] : "unknown";
}
uint32_t PerformanceMetrics_Epoch(void) {
  return atomic_load_explicit(&s_epoch, memory_order_relaxed);
}
bool PerformanceMetrics_Enabled(void) { return PerformanceMetrics_Epoch() != 0; }

void PerformanceMetrics_Configure(bool enabled, bool log_reports) {
  s_log = log_reports;
  if (enabled == PerformanceMetrics_Enabled()) return;
  atomic_store_explicit(&s_epoch, 0, memory_order_release);
  for (int i = 0; i < kPerformanceStage_Count; i++) {
    atomic_store(&s_pending[i].elapsed, 0);
    atomic_store(&s_pending[i].maximum, 0);
    atomic_store(&s_pending[i].calls, 0);
  }
  for (int i = 0; i < kPerformanceCount_Count; i++) atomic_store(&s_counts[i], 0);
  memset(&s_window, 0, sizeof(s_window));
  if (enabled) {
    if (!++s_generation) ++s_generation;
    atomic_store_explicit(&s_epoch, s_generation, memory_order_release);
  }
}

void PerformanceMetrics_Record(uint32_t epoch, PerformanceStage stage, uint64_t elapsed_ns) {
  PerformanceMetrics_RecordBatch(epoch, stage, elapsed_ns, elapsed_ns, 1);
}
void PerformanceMetrics_RecordBatch(uint32_t epoch, PerformanceStage stage,
    uint64_t elapsed_ns, uint64_t maximum_ns, uint64_t calls) {
  if (!epoch || epoch != PerformanceMetrics_Epoch() || stage < 0 ||
      stage >= kPerformanceStage_Count)
    return;
  if (!calls) return;
  atomic_fetch_add_explicit(&s_pending[stage].elapsed, elapsed_ns, memory_order_relaxed);
  atomic_fetch_add_explicit(&s_pending[stage].calls, calls, memory_order_relaxed);
  uint_fast64_t maximum = atomic_load_explicit(&s_pending[stage].maximum, memory_order_relaxed);
  while (maximum < maximum_ns &&
         !atomic_compare_exchange_weak_explicit(&s_pending[stage].maximum, &maximum, maximum_ns,
                                                memory_order_relaxed, memory_order_relaxed)) {}
}
void PerformanceMetrics_Add(PerformanceCount counter, uint64_t value) {
  if (PerformanceMetrics_Enabled() && counter >= 0 && counter < kPerformanceCount_Count)
    atomic_fetch_add_explicit(&s_counts[counter], value, memory_order_relaxed);
}

static bool SameContext(const PerformanceContext *a, const PerformanceContext *b) {
  return a->scene == b->scene && a->host_mode == b->host_mode &&
      a->map_group == b->map_group && a->map_number == b->map_number &&
      a->width == b->width && a->height == b->height &&
      a->refresh_mode == b->refresh_mode && a->limit_fps == b->limit_fps && a->vsync == b->vsync &&
      a->pacing_source == b->pacing_source;
}
void PerformanceMetrics_SetContext(const PerformanceContext *context) {
  if (!PerformanceMetrics_Enabled() || !context || SameContext(context, &s_window.context)) return;
  const uint64_t revision = s_window.revision + 1;
  memset(&s_window, 0, sizeof(s_window));
  s_window.context = *context;
  s_window.revision = revision;
  s_window.snapshot.context = *context;
  s_window.snapshot.revision = revision;
}

static int CompareIntervals(const void *a, const void *b) {
  const uint64_t aa = *(const uint64_t *)a, bb = *(const uint64_t *)b;
  return (aa > bb) - (aa < bb);
}
void PerformanceReport_Flush(PerformanceReport *report) {
  if (report->used) fwrite(report->text, 1, report->used, report->output);
  report->used = 0;
}

void PerformanceReport_Append(PerformanceReport *report, const char *format, ...) {
  va_list args, retry;
  va_start(args, format);
  va_copy(retry, args);
  int length = vsnprintf(report->text + report->used,
      sizeof(report->text) - report->used, format, args);
  va_end(args);
  if (length >= 0 && (size_t)length >= sizeof(report->text) - report->used) {
    /* Preserve an oversized field without truncating or reordering it. */
    PerformanceReport_Flush(report);
    if ((size_t)length >= sizeof(report->text)) {
      vfprintf(report->output, format, retry);
      length = 0;
    } else {
      length = vsnprintf(report->text, sizeof(report->text), format, retry);
    }
  }
  va_end(retry);
  if (length > 0) report->used += (size_t)length;
}

static void WritePipelineReport(FILE *output, const void *record, size_t size) {
  (void)size;
  const PerformanceSnapshot *out = record;
  PerformanceReport report = {.output = output};
  if (out->counts[kPerformanceCount_NativePresents] > 0)
    PerformanceReport_Append(&report,
                             "[pipeline-cadence] native=%.3f holds=%.3f skipped-ticks=%.3f "
                             "(per-present; holds depend on refresh)\n",
                             out->counts[kPerformanceCount_NativePresents],
                             out->counts[kPerformanceCount_SourceHolds],
                             out->counts[kPerformanceCount_SourceSkips]);
  PerformanceReport_Append(
      &report,
      "[pipeline-perf] scene=%s host=%d map=%02x/%02x output=%dx%d frames=%" PRIu64
      " fps=%.1f cadence-ms=%.3f p95=%.3f max=%.3f refresh=%d vsync=%d cap=%d pacing-source=%d "
      "gpu-ms=unavailable\n",
      PerformanceMetrics_SceneName(out->context.scene), out->context.host_mode,
      out->context.map_group, out->context.map_number, out->context.width, out->context.height,
      out->presents, out->fps, out->frame_mean_ms, out->frame_p95_ms, out->frame_max_ms,
      out->context.refresh_mode, (int)out->context.vsync, out->context.limit_fps,
      out->context.pacing_source);
  for (int i = 0; i < kPerformanceStage_Count; i++) if (out->stages[i].calls)
      PerformanceReport_Append(
          &report, "[pipeline-stage] %s mean-ms=%.4f peak-call-ms=%.4f calls=%" PRIu64 "\n",
          kNames[i], out->stages[i].mean_ms, out->stages[i].maximum_ms, out->stages[i].calls);
  PerformanceReport_Append(
      &report,
      "[pipeline-work] ticks=%.2f repre=%.2f draws=%.1f vertices=%.0f upload-MiB=%.3f "
      "depth-MiB=%.3f depth-copy-MiB=%.3f depth-copy-calls=%.2f jobs=%.2f helpers=%.2f "
      "fallback=%.2f failed=%.2f (per-present)\n",
      out->counts[kPerformanceCount_Ticks], out->counts[kPerformanceCount_Represents],
      out->counts[kPerformanceCount_Draws], out->counts[kPerformanceCount_Vertices],
      out->counts[kPerformanceCount_UploadBytes] / 1048576,
      out->counts[kPerformanceCount_DepthUploadBytes] / 1048576,
      out->counts[kPerformanceCount_DepthCopyBytes] / 1048576,
      out->counts[kPerformanceCount_DepthCopyCalls], out->counts[kPerformanceCount_WorkJobs],
      out->counts[kPerformanceCount_HelperJobs], out->counts[kPerformanceCount_Fallbacks],
      out->counts[kPerformanceCount_FailedPresents]);
  PerformanceReport_Append(&report,
                           "[pipeline-traffic] upload-calls=%.2f skipped=%.2f scan-MiB=%.3f "
                           "upload-MiB=%.3f mirror-realloc=%.2f (per-present)\n",
                           out->counts[kPerformanceCount_UploadCalls],
                           out->counts[kPerformanceCount_UploadSkipped],
                           out->counts[kPerformanceCount_ScanBytes] / 1048576,
                           out->counts[kPerformanceCount_UploadBytes] / 1048576,
                           out->counts[kPerformanceCount_MirrorReallocs]);
  PerformanceReport_Append(&report,
                           "[pipeline-atlas] reuse=%.2f copy-MiB=%.3f copy-calls=%.2f "
                           "(per-present; copies are GPU-only)\n",
                           out->counts[kPerformanceCount_AtlasReuse],
                           out->counts[kPerformanceCount_AtlasCopyBytes] / 1048576,
                           out->counts[kPerformanceCount_AtlasCopyCalls]);
  PerformanceReport_Append(
      &report,
      "[pipeline-path] cpu-project=%.2f cpu-stage=%.2f gpu-reuse=%.2f publish=%.2f opt-out=%.2f "
      "limit=%.2f rejected=%.2f (events/present, not view fallbacks)\n",
      out->counts[kPerformanceCount_CpuProject], out->counts[kPerformanceCount_CpuStage],
      out->counts[kPerformanceCount_GpuReuse], out->counts[kPerformanceCount_GeometryPublish],
      out->counts[kPerformanceCount_GeometryOptOut], out->counts[kPerformanceCount_GeometryLimit],
      out->counts[kPerformanceCount_GeometryRejected]);
  PerformanceReport_Append(&report,
                           "[effect-projection] fallback-events=%.3f fallback-frames=%.3f "
                           "(per-present; exceptional failures only)\n",
                           out->counts[kPerformanceCount_EffectProjectionFallbacks],
                           out->counts[kPerformanceCount_EffectProjectionFallbackFrames]);
  PerformanceReport_Flush(&report);
}

static void Publish(uint64_t now) {
  PerformanceSnapshot *out = &s_window.snapshot;
  *out = (PerformanceSnapshot){.context = s_window.context, .revision = ++s_window.revision,
      .presents = s_window.frames, .seconds = (now - s_window.started) / 1e9, .ready = true};
  out->fps = (s_window.frames - 1) / out->seconds;
  out->frame_mean_ms = out->seconds * 1000 / (s_window.frames - 1);
  size_t count = s_window.interval_count < kIntervalCapacity ? (size_t)s_window.interval_count
                                                             : kIntervalCapacity;
  uint64_t sorted[kIntervalCapacity];
  memcpy(sorted, s_window.intervals, count * sizeof(*sorted));
  qsort(sorted, count, sizeof(*sorted), CompareIntervals);
  if (count) {
    out->frame_p95_ms = sorted[(count * 95 + 99) / 100 - 1] / 1e6;
    out->frame_max_ms = s_window.maximum_interval / 1e6;
  }
  for (int i = 0; i < kPerformanceStage_Count; i++) {
    out->stages[i] = (PerformanceValue){s_window.elapsed[i] / 1e6 / s_window.frames,
        s_window.maximum[i] / 1e6, s_window.calls[i]};
  }
  for (int i = 0; i < kPerformanceCount_Count; i++)
    out->counts[i] = (double)s_window.counts[i] / s_window.frames;
  if (s_log) RuntimeLog_Record(WritePipelineReport, out, sizeof(*out));
  memset(s_window.elapsed, 0, sizeof(s_window.elapsed));
  memset(s_window.maximum, 0, sizeof(s_window.maximum));
  memset(s_window.calls, 0, sizeof(s_window.calls));
  memset(s_window.counts, 0, sizeof(s_window.counts));
  s_window.frames = s_window.interval_count = 0;
  s_window.maximum_interval = 0;
  s_window.started = s_window.previous = 0;
}

void PerformanceMetrics_PresentCompleted(uint64_t now_ns) {
  if (!PerformanceMetrics_Enabled()) return;
  for (int i = 0; i < kPerformanceStage_Count; i++) {
    s_window.elapsed[i] += atomic_exchange_explicit(&s_pending[i].elapsed, 0, memory_order_relaxed);
    s_window.calls[i] += atomic_exchange_explicit(&s_pending[i].calls, 0, memory_order_relaxed);
    const uint64_t maximum =
        atomic_exchange_explicit(&s_pending[i].maximum, 0, memory_order_relaxed);
    if (maximum > s_window.maximum[i]) s_window.maximum[i] = maximum;
  }
  for (int i = 0; i < kPerformanceCount_Count; i++)
    s_window.counts[i] += atomic_exchange_explicit(&s_counts[i], 0, memory_order_relaxed);
  if (!s_window.frames) s_window.started = now_ns;
  else if (now_ns >= s_window.previous) {
    const uint64_t interval = now_ns - s_window.previous;
    s_window.intervals[s_window.interval_count++ % kIntervalCapacity] = interval;
    if (interval > s_window.maximum_interval) s_window.maximum_interval = interval;
  }
  s_window.previous = now_ns;
  s_window.frames++;
  if (s_window.frames > 1 && now_ns >= s_window.started && now_ns - s_window.started >= kReportNs)
    Publish(now_ns);
}
void PerformanceMetrics_Snapshot(PerformanceSnapshot *snapshot) {
  if (snapshot) *snapshot = s_window.snapshot;
}
