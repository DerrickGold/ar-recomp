# Performance overlay

In **Settings → Video → General**, set **Performance overlay** to **Summary** or
**Detailed**. The setting changes live and is saved with your preferences.
It works in both authentic and enhanced modes.

On Steam, you can also use the launch option
`AR_PERFORMANCE_OVERLAY=Detailed %command%`. The overlay collects timings in
memory. To include pipeline timings in the run log, use `AR_PIPELINE_PERF=1`
with or without the overlay.

## Reading the panel

- **FPS / ms / p95 / max** measure how often the renderer finishes handing a
  frame to the display system, including repeated pictures. `ms` is the time
  between those handoffs; `p95` is the time that 95% of them meet or beat, and
  `max` is the longest. These numbers do not measure game speed or exactly when
  a frame reaches your screen. Higher FPS alone does not prove smoother motion.
- **Ticks / redraws** count game updates and draws of the retained scene per
  frame handed to the display system. A redraw can contain a new game update;
  it does not necessarily repeat the previous picture.
- **Source holds / skips** replace that row during native streamed playback.
  They count actual repeated source ticks and omitted ticks per second.
  At 90 Hz, a 60 Hz source naturally holds about 30 presentations per second;
  at 60 Hz, the 60.0988 Hz source naturally omits roughly one tick every ten
  seconds. Those counts alone do not prove judder. Interpolated endpoints are
  excluded because they do not identify the synthesized image on screen.
- **AVG / PEAK** show average and longest elapsed CPU times, including time
  spent waiting for a graphics driver. Some stages include others, so adding
  every row does not give the total frame time.
- **Present/wait** includes sending the frame and waiting inside the graphics
  API. **Pacing/sleep** is time deliberately spent waiting to meet the frame
  limit. High values can be
  normal with VSync or a limiter; they do not necessarily indicate a slow game.
- **GPU execution: unavailable** means GPU execution time is not measured,
  not that the GPU is doing no work.
- **Job owner / helpers / join wait** describe parallel rendering work. Helper
  durations overlap and must not be added as serial frame time. Zero jobs can
  simply mean a quiet scene reused cached content.
- **Batches, vertices, uploads, and Scan MiB** describe submitted geometry,
  uploads, and requested change-detection comparisons. They are not measurements
  of total device bandwidth or memory traffic.
  Texture calls include both ordinary texture updates and individual GPU atlas
  regions. Texture bytes count their requested pixel payload, including full
  uploads and failed attempts, once at the backend. They exclude staging-row
  padding and hidden driver copies. Skipped uploads count unchanged mirrors in
  both SIM and action modes; textures omitted because they have no consumer do
  not count as mirror skips.
- **Fallback / failed** count authentic-view fallbacks and rejected presents.
  **Opt / limit / reject** distinguish optimization opt-outs, draw-budget limits,
  and optional resource rejection; those counters alone do not mean the view
  fell back to authentic rendering.

Detailed mode breaks time down by rendering stage and adds scene-specific rows.
The panel refreshes once per second and starts a fresh sample when the scene,
output size, or pacing policy changes. Small outputs use Summary, and the
settings menu uses a compact panel to leave controls accessible.

## Reporting a slow scene

1. Let the view settle for about five seconds, then take a screenshot with
   **Detailed** selected. Include the full panel, not just the FPS counter.
2. Note your hardware, power limit, display refresh rate, frame limiter, output
   resolution, and graphics preset. On Steam Deck, include its power settings.
3. For a run with additional timing logs, launch with `AR_PIPELINE_PERF=1`,
   reproduce the slowdown, and share the run directory shown on exit.

If a slowdown only happens while entering a scene, capture that separately from
steady gameplay. When comparing settings, use the same location and camera.

## Frame-pacing diagnostics

`AR_PIPELINE_PERF=1` also reports these targeted stages in `[pipeline-stage]`
lines (not additional rows in the on-screen panel):

| Stage | What it measures |
| --- | --- |
| `settings write*` | Completed worker-owned settings writes, including durable flush/rename. Camera writes overlap frames; synchronous menu saves wait for this work. This is **not a separate main-thread stall measurement**. |
| `battery save` | Main-thread SRAM change check and, when changed, its durable save. |
| `music start` | Replacement decoder opening/session initialization, including audio-lock wait. Not steady-state decode time. |
| `terrain rebuild` | Cold world height preparation, including owner-side prior preparation and joined row workers. |
| `terrain samples` | Cold globe position/normal/height sampling, including worker join. |
| `globe grid bake` | SIM globe grid source construction and curved embedding, including worker join. |
| `BG resolve` | Background packet validation, comparison, staging and decode submission, including cache retention. CPU wall time, not shader execution time. |
| `BG validate` / `BG compare` | Packet bounds/offset validation and exact content change detection. |
| `BG transfer write` | Mapping, writing and unmapping the GPU upload buffer. No reads from upload memory. |
| `BG submit pending` | Submission of preceding renderer work before background decode. |
| `BG cache copy` | Retaining a changed packet in ordinary CPU memory; equal packets reuse the retained copy. |
| `BG coverage` | Conservative mesh coverage derived from GPU-owned background packets. |

Use `peak-call-ms` to find spikes. `mean-ms` is accumulated work divided by
presentations, not average duration per invocation. Background completions are
attributed to the reporting window in which the owner collects them; several
completed writes retain their individual maximum rather than creating one
artificially large peak. These stages overlap existing parent stages.

The existing per-scene window still resets on scene changes. It is not a
cross-transition hitch trace, and a short-lived scene may end before a report.


### Source cadence traces

`AR_FRAME_STREAM_LOG=1` enables frame-stream and producer-handoff messages.
Routine game and SDL logs use a bounded background writer. Periodic pipeline,
Action and SIM reports also format their snapshots on that writer. The
shutdown log reports any dropped records or write errors.
`AR_SYNC_RUNTIME_LOG=1` restores synchronous console output for comparison.

`AR_ACTION_PERF=1` and `AR_SIM3D_PERF=1` enable the detailed Action and SIM
profilers for targeted captures. `AR_PERF=1` also enables the legacy host
reports. Use `AR_GPU_COMPILE_TRACE=1` to list every late GPU build. By default,
slow or failed builds are reported as they occur and late-build totals are
reported on exit.

`AR_FRAME_PACING_TRACE=/path/to/pacing.csv` adds source tick/epoch, source
interval, playout target/sample time, and producer thread CPU time to the
existing stage trace. CPU sampling is off outside trace runs. CPU time and
wall time refer to uploaded endpoints; skipped packets are not separate CSV
rows. Unaccounted wall time includes blocking and descheduling, and cannot
establish that a thread was runnable throughout a stall.

Frame pacing, stream, synchronous, and GPU preparation traces format CSV records in
the background. Each capture is written to a `.partial` sibling while active
and published to the requested path after an orderly drain. If a queue
overflows or a write fails, the partial capture is retained for inspection.
The pacing analyzer rejects an incomplete capture.

Analyze a settled native run with, for example:

```sh
python3 tools/analyze_frame_pacing.py pacing.csv --refresh 90 \
  --start 1825 --end 3000 --warmup-seconds 10 --max-irregular-percent 2
```

The `presentation_fps` result reports completed presents over elapsed time,
including held source ticks and epoch transitions. Its `one_percent_low` is
the reciprocal of the average slowest 1% of frame intervals, rounded up to a
whole interval. These are render presentation rates measured at backend
present return; they are separate from the SNES update rate and physical
display scanout. Use **Unlimited** for throughput comparisons: **Uncapped**
still applies a soft limit at twice the nominal display refresh rate.

For live presentation comparisons, keep the displays awake, the desktop session
unlocked, and the game visible. Record those states alongside the power and
output settings. On macOS, waking the displays does not unlock the session;
presentation behind the login screen can behave differently even with VSync
disabled. Treat those runs as background diagnostics rather than normal-play
throughput or pacing results.

The trace's `backend_acquire_ns` includes command-buffer acquisition and the
swapchain wait. That wait can include both earlier GPU work completing and a
display image becoming available. A large acquisition scope alone does not
identify GPU execution time, compositor delay, or a driver fault. Separate those
boundaries before choosing a fix.

New traces split that scope into `backend_command_ns` (native texture lookup
and command-buffer setup) and `backend_swapchain_ns` (the swapchain acquisition
call). They also split `backend_submit_ns` into `backend_blit_ns` (encoding)
and `backend_queue_submit_ns` (the terminal submit/present API). These are
nested CPU scopes, not four additional costs; the analyzer checks their sums.
They add no timestamp calls when tracing is disabled. For actual Metal command
execution and OS-reported drawable presentation, see the separate, opt-in
[Metal diagnostic source and build instructions](https://github.com/DerrickGold/ar-recomp/blob/main/tools/profile_metal.m).

The analyzer's `intervals_by_upload` groups complete presentation intervals by
whether any upload occurred between their two completions, including uploads
staged during idle iterations. `worst_intervals` retains that total separately
from the final loop's `upload_ms`. It also separates completion spacing into
submission spacing plus the change in backend duration. A long completion
interval with ordinary submission spacing can therefore be distinguished from
a late submission. These are host timestamps; they do not establish physical
scanout timing or GPU execution time.

The opt-in `AR_GPU_EARLY_SUBMIT=1` prototype moves final offscreen submission
before the software deadline wait. Its `offscreen_submit_ns` trace is nested in
`draw_work_ns`; do not add it a second time. `offscreen_complete_ns` is when the
CPU submission call returned, not when the GPU finished. The analyzer reports
the available overlap window separately. VSync, unlimited presentation, menus,
synchronous/headless capture, and the editor retain their existing paths.

Native GPU interpolation now synthesizes images into their final layer
textures by default, avoiding atlas unpack copies and their intermediate
allocations. `AR_GPU_DIRECT_LAYERS=0` selects the reference path; unavailable
direct output falls back automatically.

The drawable-pool policy uses two drawables under Mac
VSync, three otherwise. `AR_METAL_DRAWABLE_COUNT=2|3|auto` overrides or restores
that policy for diagnosis. It accesses SDL's documented Cocoa view and the
public layer property; it does not intercept native methods or patch SDL.
Vulkan/DX12 retain their existing swapchain policy. The ordinary backend
presentation and frame limiter remain in charge of scheduling.

The optional threshold fails the command if source cadence exceeds the stated
percentage. The analyzer fits one constant source/display phase per epoch and
reports the fraction of presents inconsistent with it. This accommodates
normal 1/2 holds at 90 Hz, source/display drift, and low-refresh skips. It is a
lower bound on irregular selection based on present-return timestamps, not
physical scanout or input-to-photon latency. Hold histograms omit the truncated
first and last hold of each epoch. Interpolated traces have no native cadence
percentage, and requesting a native threshold on them fails explicitly.
Use `--native` only for older traces known to have interpolation disabled;
legacy files without a source interval assume NTSC timing.

`[pipeline-cadence]` logs actual native holds and skipped ticks per completed
present. `[pipeline-work] repre` remains a count of retained-frame draw calls.

Streamed action scenes with interpolation off use the newest completed capture
when hardware VSync or an explicit frame limit is within 1% of the native source
rate. This covers 59.94 and 60 Hz VSync and **Limit** at 60 fps against the
60.0988 Hz NTSC game clock. Other paced native streams select against the
completed VSync timeline or the software submission deadline with a
0.75-source-period delay (about 12.48 ms at NTSC). Interpolation schedules a pair
of captures on its own timeline. Unlimited presentation also selects the newest
completed capture. The game and audio clocks run at the source rate.

`AR_FRAME_STREAM_NATIVE_DELAY_US` overrides native playout with 0–33000 µs
for paced streams. Use `0` for newest-completed selection or `12479` to compare
the previous NTSC delay.
On macOS, `AR_FRAME_PRODUCER_QOS=default|initiated|interactive` compares scheduling
classes; production defaults to interactive. Linux and Windows scheduling
priorities are unchanged. These are diagnostic overrides, not saved settings.

## Input latency

Run the same 4:3 Fillmore Act 1 benchmark on macOS and Windows from a graphical
session. Pass the desktop game executable and the US ROM used to build it.
From the checkout on macOS, for example:

```sh
python3 tools/run_input_latency_probe.py ./build-release/ActRaiserRecomp ./ar.sfc
```

On Windows, use `py -3` and pass the path to `ActRaiserRecomp.exe`. Add
`--case flat`, `--case diorama-sync`, `--case diorama-stream`, or
`--case diorama-interpolation` to run a single case. The default runs all four
in sequence. Use the same build revision, display refresh, and window scale
when comparing results. Keep the game window visible and focused during the run.
The probe defaults to VSync. Select `--refresh limit60`, `--refresh uncapped`, or
`--refresh unlimited` to test those presentation modes. Add `--pacing-trace`
to capture renderer timings and frame delivery alongside latency.
On Windows, use `--gpu-backend direct3d12` or `--gpu-backend vulkan` to
request a specific backend. Check the game's graphics capabilities log entry
for the backend that actually ran.
Set `--gpu-frames-in-flight` to `Auto`, `1`, `2`, or `3` to compare the same
choices available under **Settings → Display → GPU frames in flight**. Auto
uses one pending GPU present in VSync and two otherwise. Changing the setting
in-game applies immediately and briefly drains the GPU queue.

Each case uses an isolated save and sets **Enable audio** to **Off**. It boots
to Fillmore with a short replay and returns control to live input. The probe
then queues 120 synthetic `A`-key presses (the default `Y` attack binding) at
varied intervals. The report shows
p50, p95 and maximum time from SDL event to input mapping, mapping to the first
runner tick with the new button state, and that exact tick to the first host
present return using its captured frame. By default the run requires 100 matches in room
`01:02` with the requested presentation path and interpolation mode. A missed
press or a latched tick that was skipped by presentation is counted separately.
Interpolated rows identify the source endpoint used by the renderer.
For a buffering comparison at 60 Hz, run `--case diorama-stream` once with its
default policy and again with `AR_FRAME_STREAM_NATIVE_DELAY_US=12479`. Use
`--refresh limit60` in both runs to compare the software cap.
For Uncapped at a 120 fps target, compare its default with
`AR_FRAME_STREAM_NATIVE_DELAY_US=6000` and check frame pacing alongside latency.

For a VSync comparison near 60 Hz, `AR_FRAME_VSYNC_LATE_SELECT_US=6000`
keeps polling input until six milliseconds before the next predicted VSync,
then selects the newest ready native action capture. This is a diagnostic
override for comparing latency and frame pacing.

On Windows, the native action stream keeps handling events while waiting for
the oldest GPU present in VSync with the Direct3D 12 or Vulkan backend and
GPU frames in flight set to **Auto** or **1**. Use
`AR_GPU_PRESENT_FENCE_POLL=0` for the control run. On Linux, use
`AR_GPU_PRESENT_FENCE_POLL=1` to test this policy explicitly.

To test true nonblocking image acquisition on Linux Vulkan, build the patched
SDL3 with `tools/build-linux-nonblocking-vulkan-sdl.sh` and use the printed
library directory in `LD_LIBRARY_PATH`. Run the native VSync action stream
with `AR_VULKAN_NONBLOCKING_ACQUIRE=1`, then compare with the same SDL build
and the override set to `0`. Keep the fence-polling setting the same in both
runs. The game log reports iterations that deferred rendering while no
swapchain image was available.

On macOS 14 or newer, the bundled Metal SDL3 build supplies a drawable through
the display link when the native action stream runs in VSync near the source
rate. Use `AR_METAL_DISPLAY_LINK=0` for the control run. A development build
can use the same SDL3 by running `tools/build-macos-display-link-sdl.sh` and
launching the game with `DYLD_LIBRARY_PATH` set to the SDK library directory
printed by the script.

Use `--hold-ms 5 --min-samples 1` to test taps shorter than a native tick.
The latch passes digital button-down edges to the next streamed action tick
even if the button was released in the meantime.
Use `AR_INPUT_LATCH_SHORT_PRESSES=0` for the control run.
Use the default 80 ms hold for comparisons of presentation latency.

For real input, launch with `AR_INPUT_LATENCY_TRACE` set to an absolute CSV path
and leave `AR_INPUT_LATENCY_PROBE_AT` unset. In a stable action room, tap the same
button at least 100 times and quit normally to publish the CSV. Analyze each
device separately. For example, for a controller's attack button:

```sh
python3 tools/analyze_input_latency.py input.csv --device gamepad --button Y --room 0102
```

Use `--device touch` for the on-screen controls. Touch samples start at the
SDL finger event, so they include routing through the virtual gamepad.

The trace starts at SDL's timestamp and ends when the backend returns from
present. Measuring a physical button press through the first visible change
also requires an external camera or sensor to capture device latency and display
scanout.
