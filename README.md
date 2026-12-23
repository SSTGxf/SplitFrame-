# SplitFrame Studio / Mirage v0.5.4 (display-delivery candidate)

## v1 Beta 5 — Less traffic on the second GPU's link

- With the display bridge, real frames now go from system memory straight to the display GPU. They used to be uploaded to the generating GPU, copied back and uploaded again. At 2x this halves the data returned over the generating GPU's PCIe link. Generated frames are unchanged. `--real-via-fg` restores the old route.
- `LIMIT` lines add `link570MBs=in/out`, the frame data sent to and returned from the generating GPU per second.
- A test checks that both routes give byte-identical images at native size, scaled and sharpened. Physical results are pending.

## v1 Beta 4 — Fast camera turns

- Fixes shredded in-between frames during fast turns. Motion search reached 96 pixels between two game frames; a recorded Prey flick moves the picture 220 to 420 pixels at 1728x1080. In dark scenes the false matches also passed the error check.
- CPU motion now fits one smooth camera motion to the whole picture (up to 448 pixels), then lets each block follow the camera, hold still (weapon, HUD) or move on its own, with neighbours voting. Weapon and HUD pixels are no longer dragged into the background or repeated at the border.
- A pair with too little in common repeats a real frame. `LIMIT` lines count these as `unmatched`.
- Checked offline with frames from a user-recorded Prey clip. Physical results for this build are pending.

## v1 Beta 3 — Mirage shows over the game on one monitor

- Explains the 30-32 displayed frames per second in the Beta 1 and Beta 2 ETW recordings. Mirage used an ordinary window on the game's monitor. In each recording's first second it displayed about 29 extra frames of its own; afterwards 0-2 per second. This is consistent with the focused game covering the window. The recordings do not contain window positions.
- A live session on a one-monitor PC now covers the game automatically. `--preview-window` keeps the separate window. `LIMIT` lines start with `HIDDEN` when the game covers Mirage.
- The cover window is layered so that clicks pass through to the game. It is excluded from screen capture, so screenshots and recordings show the game's own frames.
- The performance panel is now called Stats panel in Studio, to separate it from the output mode.
- Physical results for this build are pending.

## v1 Beta 2 — Display bridge

- Physical ETW evidence from an RX 5700 XT driving the monitor and a GTX 570 generating: about 61 submissions per second, about 31 displayed. Earlier sections that quote submitted or accepted frames did not establish displayed frames.
- When the monitor belongs to another GPU, finished images are now read back, uploaded to that GPU and presented there through a flip-model swap chain with VSync and a waitable frame-latency object. `--direct-present` restores presentation from the FG GPU.
- `LIMIT` lines separate `sent` from `SHOWN`. `SHOWN` counts advances of DXGI flip statistics and is -1 when unavailable. Use Verify displayed FPS for independent ETW evidence.
- Bridge payloads are tested on a second WARP device. The waitable flip path and physical display results are pending.

## v1 Beta 1 — Auto mode and delay near the refresh rate

- Studio's Auto multiplier (`--multiplier 0`) now turns generation off and shows the game directly once it holds 80% of the refresh rate for 1.5 seconds, and back on at 70%. Between those it uses 2x or 3x within the refresh budget. It applies to the overlay output only. Capture keeps running at transfer resolution to measure the game.
- Fixes a queue that never drained when the game ran at 45-55 FPS on a 60 Hz display. Real frames were spaced wider than their source period. Emulated 50 FPS input went from 51.4 to 60.0 displayed per second and from 94 to 45 ms mean delay.
- Physical results for this build are pending.

## v0.5.5-test5 — Edge-aware frames and lower delay

- Generated pixels near moving edges choose between their own motion block and three neighbours. Uniform areas skip the work. `--edge-motion 0` disables it. In the bundled synthetic scene, mean squared error fell from 107 to 31.
- CPU motion tries the previous pair's vectors and solved neighbours before a full search. Synthetic 960x540 scenes took about 45% less time with unchanged quality.
- The presenter's adaptive delay recovers faster, especially with Low Latency pacing. The process opts out of Windows background power and timer throttling, and motion threads run at highest thread priority within the normal priority class.
- Physical test4 result for reference (Prey capped at 30, RX 5700 XT and GTX 570, 59.97 Hz): 59.4 submitted frames per second, 29.6 generated, 56 ms mean capture-to-Present age. Test5 is not yet physically measured.

## v0.5.5-test4 — Refresh-aligned delivery

- Native delivery submits at most one image per desktop refresh, aligned to the DWM composition clock, with a sync interval of zero. A driver that blocks inside Present can no longer stall capture and generation. `--queued-present` restores the previous VSync queue. If DWM timing is unavailable it falls back automatically.
- Handles composition-quantized capture. A 30.0 FPS game on a 59.8 Hz display crosses a refresh boundary about every 5.5 seconds and briefly delivers one- and three-refresh intervals, which caused periodic drops. The cadence estimate is slower, the timeline tolerates a full source period, and Balanced allows three queued real frames.
- CPU motion runs off the presenting thread. `LIMIT` lines add mean/max Present time, the longest loop gap and the measured refresh period.
- Emulated chain only: 30 FPS into 59.82 Hz with quantized capture and blocking Present went from 58.2 to 59.5 displayed per second, and the worst second from 54 to 57 during warm-up and 59 afterwards. Physical results are pending.

## v0.5.5-test3 — Output pacing

- Fixes output capped near 54 FPS on a 60 Hz display. Software spacing waited a full refresh after each Present returned, so timer overhead alone kept it below the refresh rate. VSync now paces output and full-queue presents are retried until their deadline.
- Generated phases are no longer shed when the source cadence wobbles around an exact ratio such as 30 into 60.
- Frames are scheduled from smoothed source time plus a small adaptive delay instead of arrival time.
- In an emulated 59.95 Hz chain with 30 FPS input and 2 ms of jitter, displayed output rose from 52.1 to 60.0 per second and generated frames from 22.0 to 30.0. This is a simulation, not physical display evidence.
- Live sessions use Fermi Native delivery unless `--shared-delivery` or `--serial-delivery` is given. Low Latency pacing uses a one-frame display queue. `LIMIT` lines add real-frame delay, P95 submission gap and retries.

## v0.5.5-test2 — CPU motion search

- Motion is now estimated on the CPU by default, from frames that already pass through system memory. It follows up to about 96 pixels of travel per source frame at transfer resolution, against 16 for the Performance shader. The FG GPU still renders every generated frame. `--cpu-motion 0` restores the shader search.
- It uses the engine thread plus one helper. Synthetic 960x540 scenes took about 2-4 ms per source frame on a 2.8 GHz server core. Ryzen timings and in-game quality are unverified; the `LIMIT` line reports `cpuMotionMs`.
- The `LIMIT` line also counts pairs skipped because they were too old, queued behind an overdue frame, or a scene cut.

## v0.5.5-test1 — 4×, GPU priority and limit readout

- Fermi Native accepts `--multiplier 4`: phases at one-quarter, one-half and three-quarters from one motion estimate. The refresh budget still limits it, so 30 source FPS needs 120 Hz or more to show every phase. Other delivery modes fall back to 3×. Low Latency pacing keeps its 2× ceiling.
- Both GPU devices request thread priority 7 so short copies are scheduled ahead of queued game work. `--gpu-priority 0` turns it off for comparison. The log reports whether the driver accepted it.
- A `LIMIT` line once per second names the first saturated stage: source copy, FG GPU, late frames, monitor refresh, capture cap, multiplier or pacing. It is also written to `mirage-limit-log.txt` next to Mirage.exe, with the PCIe link sampled again after ten seconds. It is a heuristic based on accepted presents, not displayed frames.
- Live sessions read extra arguments from `mirage-options.txt` next to Mirage.exe, after Studio's own. `--show-options` prints the result.
- Physical throughput, latency and image quality remain unverified.

## v0.5.4 — Synchronized native delivery

Native interpolation requests synchronized presentation unless explicitly using fast legacy mode. Separate production and retirement events allow ordered same-context copies without a CPU production-fence wait. A drained queue rebases its schedule after stalls. The dashboard distinguishes accepted submissions from a completed 20-second ETW measurement; numeric ETW correlation is included in opted-in telemetry. Automatic display checks default on for new preferences; existing settings are retained. If an existing profile has automatic display verification disabled, enable it in Settings or use Verify displayed FPS while the game is focused. Successful Present calls do not establish displayed FPS. WARP tests are not physical display proof. Validate displayed midpoint counts, pacing, and distinct content on real hardware before calling the release stable.

## v0.5.3 — Native output and synchronization candidate

- Native unscaled output writes directly into per-phase UAV textures; postprocessing and shared delivery retain their existing route.
- Production fences prevent a queued phase from being copied before rendering completes. Retirement fences remain separate; rejected presents explicitly submit their pending copies.
- Shader bytecode is reused across pipeline reconstruction; only the selected motion estimator is compiled. Capture fingerprints use fixed-size writes and uploaded source timestamps detect discontinuities.
- Low-confidence first-third interpolation selects the preceding endpoint instead of jumping forward.
- Native scaled/sharpened phases write directly to their private output UAV as well. Source downsampling and postprocess use hardware bilinear filtering; numerical results may differ slightly from manual interpolation.
- Hidden/minimized game capture suppresses new GPU readbacks and discards old staging work before resuming. Shutdown progress is logged and Studio retains a bounded 4.5-second graceful stop before forced termination.
- Long-lived native GPU events suppress new generated phases while retaining real-frame admission; a bounded submission watchdog attempts recovery. Telemetry separates observed production readiness from retirement and records watchdog flushes.
- Hardware FPS, latency, stability, waste and visual quality remain unverified; WARP is not evidence of Fermi performance.

## v0.5.2 — Distinct input pacing

Select the RX 5700 XT for capture and the GTX 570 for generation. Enable Fermi Native for the new pacing controls. The existing profile is preserved. Balanced is the default. Restart capture after changing settings.

- Mirage compares full transferred pixels on matching fingerprints before uploading. Identical frames no longer replace a newer pending packet or occupy an output slot. The optional approximate dedupe switch can still remove sampled matches earlier. The cadence estimator uses timestamps of changed packets observed by the consumer. Changes lost before that point cannot be reconstructed. This is not the game's render FPS.
- Native output uses absolute deadlines and skips work when the next presentation opportunity is too far away. Low Latency (CLI --pacing 0) allows one queued real frame and at most 2×. Balanced (1) and Smoothness (2) allow two real frames, with more timing slack for Smoothness. Texture preparation uses the chosen phase count. GPU completion is required before reuse.
- Adaptive 540–1080p remains the default. Adaptive 360–1080p (--transfer-height -2) and fixed 360p trade detail for lower traffic. Enhanced processing refines near-ties and uses three-frame edge checks and color disagreement to reduce distortion. This is a heuristic, not HUD segmentation.
- Resize invalidates queued old-size output. Studio attempts one reconnect to a replacement window of the same process and executable. Exit 42 indicates window loss. Driver failures are reported, not automatically reset.
- Compare distinct_input_fps, exact_repeats_suppressed, generated_attempts, midpoint_accepted, native_delivery_pct and native_real_age_ms. Age ends at successful Present return and includes capture delay. The deadline counters distinguish real-frame priority from other expiration. P95/P99 submission intervals are separate from displayed intervals. Use Verify displayed FPS or Automatic display check for PresentMon evidence where available. Negative timing values indicate unavailable data.

Physical throughput, latency, visual quality and game stability remain unverified.

## v0.5.1 release notes

## v0.5.1 — Refresh-aware frame delivery

Use the RX 5700 XT as source and the GTX 570 for FG. Select Fermi Native and Adaptive. Start with Performance, 540p, enhancement off, and a borderless game. Preserve the same display routing and sync settings between runs.

- Native 2× and 3× now set ceilings. A fractional refresh budget reserves one real presentation per source and limits interpolation before dispatch. At 40 source FPS on 60 Hz the budget allows about 20 intermediate frames per second. Auto can use selected third phases at 21–29 FPS. A saturation band and the existing promotion/demotion delays limit oscillation. Pending real frames take precedence when overdue. Legacy VSync counts time spent in Present toward the spacing interval.
- Skipped texture events share a flush. Reuse still requires individual completion. Capture retains one latest packet. Under light pressure the readback throttle avoids narrowly missing slow source arrivals. Adaptive transfer uses observed cadence and actual stalls. The comparison script adds a 720p Auto pass alongside 540p.
- Restore minimized windows to resume. A stalled capture attempts one restart. A Windows fullscreen signal during a stall prompts a borderless retry. The signal is a hint, not a definitive test. Studio allows a longer graceful exit on target loss. A closed target alone cannot prove a crash.
- Settings → Automatic display check is optional and off by default. A 20-second PresentMon run starts four seconds after launch. ETW requires access and valid intervals. Enabled telemetry includes numeric displayed FPS and P95 interval summaries only for a single chain per process. Raw ETW files stay local. Engine errors use fixed categories or HRESULT codes. PCIe generation codes and lane counts are startup snapshots when available, zero means unknown.
- Native metrics add dispatch attempts, avoided phases, missed deadlines, rejected phases, wasted phases, delivery percentage and P95 intervals between successful Present returns. Efficiency uses accepted / (accepted + wasted) within each reporting interval. Use summed counts for a session. A negative value means unavailable. Present return intervals cannot establish display timing.

Validate with the same game scene for at least 60 seconds. Compare source-ready rate, game ETW rate, displayed Mirage rate, dropped frames, display P95 and wasted phases. WARP tests exercise scheduling and resource lifetimes. Physical improvements remain unverified.

## v0.5.0 — Fermi Native delivery and diagnostics

For the RX 5700 XT source and GTX 570 generation GPU, select Fermi Native and Auto multiplier. Existing profiles retain their saved choices. Native mode now reserves only the active phase count when a source packet is waiting. Auto can use 2× or real-only delivery immediately when the full packet will not fit. Explicit 2× and 3× keep their reservation sizes. Late intermediate frames expire after one phase interval, or half an interval with a newer packet waiting. A texture still needs a completed event before reuse.

Auto promotion uses the faster of ready and consumed source rates to check refresh headroom. Sustained mailbox replacement or phase shedding suppresses promotion. The active multiplier is the controller target. Check first_generated, second_generated, real_accepted and native_shed_pairs for actual work. The two new maxima native_max_poll_gap_ms and native_max_fence_age_ms distinguish gaps in CPU polling from observed fence age. Neither measures isolated GPU execution or scanout.

### Controlled comparison

Run tools/Compare-SplitFrame.ps1 from the repository with -Bin pointing to the extracted Windows build and -GameProcess azimuth. Keep the scene and monitor routing consistent. The script runs a native game baseline, capture alone, dual-GPU real-only, dual Auto, dual fixed 3× and same-adapter Auto. The last diagnostic keeps the CPU transfer path and uses two devices on the source adapter. These runs are windowed. PresentMon evidence requires ETW access. Inspect raw dropped/display events and compare the game separately. Studio's Verify displayed FPS remains available for an individual live run. Keep raw traces local as they may contain process names. No physical FPS improvement is claimed by the software tests.

For an isolated source test use Mirage.exe --source 0 --fg 1 --window Azimuth --capture-only --transfer-height 540 --base-fps 60 --duration 20. The test skips output creation and interpolation. The same-adapter diagnostic requires explicit --same-adapter-test and matching indices.

External dual-GPU frame interpolation without game modifications or injection. v0.2 was tested on RX 5700 XT + GTX 570 with 5 unique captures/s and 10 Present calls/s; the observed 262.6 ms capture-to-upload CPU wall time and 181.6 ms pair time motivated this update. These are not actual scanout FPS or input latency.

## Run
Download the successful Windows Actions artifact, extract the entire folder, and run `SplitFrameStudio.exe` (keep `Mirage.exe` alongside it). The original approved HTML/CSS interface is now hosted in WebView2 with live native controls and telemetry. The Microsoft Edge WebView2 Runtime is required for the full interface; a native fallback is retained. Windows 10 2004+ / Windows 11, compatible DX11 drivers.

1. Games: add the real Azimuth executable or select a detected running window.
2. Frame Generation: RX 5700 XT source, GTX 570 FG, Performance, 720p transfer, 30 FPS capture cap; try 540p if slow. Start with separate FG-connected display or windowed preview. VSync is optional; nonblocking Present is default.
3. Hardware: run physical compatibility test; benchmark or compare both GPU roles. Synthetic role/preset recommendations do not establish that a game can run on Fermi.
4. Launch FH2 in borderless/windowed SDR; Dashboard → Enable FG. Optional performance overlay. Ctrl+F10 toggles interpolation (real-frame presentation continues); F12 stops Mirage.
5. Export session CSV. Compare game-native FPS separately with FG off/on; use external presentation timing and visually inspect for artifacts.

## v0.3 implementation
- GPU downsampling on source before staging readback (540/720/1080/native, optional adaptive height). Aspect ratio preserved. Display stretches the lower-resolution result; no native-detail reconstruction.
- Reusable CPU frame buffers, three-slot source staging and two-packet newest-wins handoff, independent capture/presentation threads.
- Flip-sequential swap chain with legacy-discard fallback; optional nonblocking Present, drop accounting and pacing without additional half-frame sleep after blocking VSync.
- Timing: readback-ready wall time, CPU copy, handoff queue, upload call, GPU interpolation timestamps, Present call, actual transfer dimensions, raw WGC arrival rate, and source-ready unique frame rate (before FG handoff). The timing breakdown is approximate; copy readiness includes queueing.
- Experimental same-window topmost preview with no activation, best-effort hit-test passthrough, foreground tracking and capture exclusion. **Mouse passthrough across processes, occlusion behavior, input latency and same-monitor scanout remain unqualified.** No input forwarding/injection. If it interferes with gameplay, F12 and return to separate display.
- Driver sensors and PCIe PnP snapshots when supported, process VRAM budget guard, game profiles and tray, genuine hardware tests and CSV export.
- Restored approved HTML/CSS, real host bridge, no simulated data, clear stale metrics when stopped.

## Build
Visual Studio 2022 C++ Desktop workload, recent Windows SDK, CMake, .NET 8 SDK, Node.js for UI smoke test.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
node studio/test-ui.cjs
dotnet publish studio/SplitFrameStudio.csproj -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true -o out
Copy-Item build/Release/Mirage.exe out/
```

CLI: `--list`, `--self-test --source 0 --fg 1`, `--benchmark --source 0 --fg 1 --width 1280 --height 720`, `--compare --source 0 --fg 1`, `--window "Forza" --source 0 --fg 1 --transfer-height 720 --quality 0 --base-fps 30`. Use real indices. `--transfer-height -1` enables adaptive mode. `--overlay` is experimental same-window presentation; `--hud` enables performance counters; `--vsync` forces blocking VSync.

## Validation limits
CI verifies WARP motion, transfer, downsample color/order, benchmark, JavaScript bridge contract and Windows publication. It does not prove physical performance, scanout FPS, game compatibility, input passthrough or WebView2 rendering on the target PC. No claim of 40–48 FPS until measured. See docs/v0.3.md.

## v0.3.1 recovery
Studio hosts the approved HTML on a local virtual origin, requests software browser composition and requires a UI-ready handshake before replacing the recovery interface. Startup errors are recorded at %LOCALAPPDATA%\SplitFrame\ui-startup.log. Legacy DXGI presentation with VSync is now the Studio default; experimental flip/nonblocking presentation is opt-in. A sparse black-source diagnostic helps distinguish capture failures from presentation issues. These are defensive changes, not proof that the reported black screen is fixed on physical hardware.

## v0.3.2 WebView recovery
BrowserProcessExited closes the WebView control. Studio now recreates it with a separate temporary-session profile directory (up to two live recovery attempts), ignores self-recovering GPU/utility subprocess exits, and logs runtime version, failure reason, exit code and browser PID. Mirage is not restarted by UI recovery. If recovery fails, the native interface remains usable. The cause of the browser exit on physical hardware remains unknown; diagnostics and recovery are not a guaranteed cure. Profiles are retained in profiles.json independently of WebView data.

## v0.3.3 telemetry retention
Stopping Mirage, closing a game, or an engine exit retains the last valid telemetry sample, graph history, session name and adapter routing in Studio. Values are explicitly marked as stopped/last sample with a timestamp, not live. CSV export remains available. Starting a new capture resets the sample and history; diagnostics and WebView recovery do not discard them. Retention is in the running Studio process, not across application restarts. No engine or overlay changes in this patch.

## v0.4 gameplay overhaul — first implementation
Native Advanced HUD follows the approved graphite/purple 380×560 concept: capture, interpolation, Present rate and measured history; GPU names, optional sensors, process VRAM budget, PCIe PnP snapshots, pipeline timings and transfer size. Ctrl+F11 toggles it independently of Studio. Configure scale, opacity and corner per profile. Direct GPU source sampling when the capture texture permits it, contiguous readback memcpy, corrected capture-cap scheduling, optional approximate fingerprint filtering (off by default), stale-frame interpolation bypass, sensor polling on a separate thread, and experimental nonblocking legacy presentation. Existing legacy VSync behavior remains the default for compatibility. The capture FPS metric now counts frames consumed, including possible duplicates when filtering is off; it is not equivalent to game FPS. The overlay does not measure actual scanout, board VRAM usage or input latency. Same-monitor FG is experimental and physical results remain unverified. No claims of speedup or overlay overhead until measured.

## v0.4.1 — midpoint starvation correction
The v0.4 late-frame veto could suppress every midpoint when readback/transfer was slow. Remove that veto: interpolate each eligible pair even when late, while retaining bounded newest-frame queues, pause and scene-cut protection. FG STATUS reports attempted and rejected midpoint presents, warmup, pause, cuts and late frames when output is zero. This restores the intended scheduling path, not proof of physical output or performance. Mirage's output window is separate from the game swap chain; game RTSS FPS does not include its frames. Test using the visible Mirage preview first, then experimental same-window presentation.

## v0.4.2 — Capture recovery
Live capture drains the staging ring before submitting another copy, tries the newest ready staging copy without blocking, discards older superseded copies and counts ring-full drops separately in CAPTURE STATUS. FIFO remains available for synthetic diagnostics. The WARP motion self-test now also verifies a three-copy burst returns the newest payload and counts two superseded copies. These changes bound avoidable stale CPU handoff work; they cannot preempt an already queued GPU copy, and physical WGC contention/latency improvements remain unverified. No UI layout or METRIC schema changes.

## v0.4.4 — Fermi performance kernel
Includes v0.4.2 capture recovery. Performance preset now uses a specialized 32-pixel motion estimator with an 8x4 thread group, fixed search radius/stride, and unchanged candidate order and residual policy. All presets skip the redundant zero-motion candidate; interpolation uses power-of-two block indexing and avoids the unused next-frame fetch on confident motion. Added byte-exact specialized/generic output parity on the moving WARP fixture and real-frame BGRA-to-RGBA/alpha validation. Physical GTX 570 speedup is unverified; balanced and quality presets retain the generic estimator. v0.4.3 Fabric redesign is intentionally deferred. Presentation behavior and Studio layout are unchanged.

## v0.4.4.1 — Fabric transfer recovery (deferred v0.4.3 scope)
Uses reusable dynamic BGRA input textures with WRITE_DISCARD uploads when supported, and falls back to default textures/UpdateSubresource on creation failure. `--legacy-upload` selects the old live path. Driver renaming may reduce contention, but Map may still stall and no zero-copy claim is made. Opt-in fingerprint dedupe now avoids copying the full mapped readback payload on matching samples. Source staging admission drops from three to two pending copies after sustained readback pressure and recovers after sustained low age; CAPTURE STATUS reports the active limit. `Mirage.exe --fabric-benchmark --source 0 --fg 1 --width 1280 --height 720` (verify adapter indices) compares both upload requests, checks every transferred payload, reports CPU readback/copy/upload and verified round-trip timing, and probes legacy shared resource opening. Shared-open success does not establish cross-adapter data visibility or synchronization; CPU routing remains active. WARP tests cover payload parity, admission and duplicate-copy avoidance. No PCIe link configuration changes, true shared VRAM, direct peer transfers, or physical speedup claims. Studio layout and CSV schema remain unchanged.

## v0.4.5 — Presentation verification (experimental)
A bounded real-frame scheduler delays the next real frame after an accepted midpoint, prioritizes real frames after rejection, skips probable repeated captures for interpolation, and discards pending work when hidden. Experimental flip mode requests a waitable swap chain and falls back to ordinary flip or legacy. Ctrl+F9 toggles diagnostic green real / purple midpoint / yellow probable-repeat markers. `--present-trace PATH` records PID, frame sequence, source sequence, QPC call bounds, accepted status, HRESULT and marker state. PRESENT STATUS separates tracked midpoint GPU completions from accepted presents (query failures/overflow are reported). No accepted counter claims display. Pair wall telemetry now includes scheduled real-frame completion/abandonment and is approximate across sampling boundaries. Physical behavior unverified.

### Independent display verification
Studio packages checksum-pinned PresentMon 2.6.1. Start Mirage and use Dashboard → Verify displayed FPS (20s), keeping the intended scene focused. The tool scopes capture by executable names and analyzes the exact game and Mirage PIDs. It reports each swap chain separately, displayed FPS from positive ETW display-change intervals, drop counts, P95 display interval and present-to-display latency. A strict QPC call-window join counts matched real/midpoint/repeat submissions, rejects ambiguous/unmatched events and refuses mixed-chain correlation. This is ETW evidence, not physical scanout proof; shader fallback pixels can still make a midpoint identical to an endpoint. Raw ETW CSV, native trace and summary are retained under LocalAppData/SplitFrame/verification. The engine logs byte-identical repeats after checking the full copied payload, except optional approximate source dedupe may already have filtered frames. Trace cap: one million attempts. No elevation is automatic; ETW access failures remain unavailable. Markers are diagnostic only.

### Controlled source and content evidence
Run `MirageTestSource.exe --fps 20 --seconds 120` (or 30 FPS) and add its window in Studio. Ctrl+F9 enables visible markers and bounded nonblocking GPU readback sampling; the native trace companion `.content.csv` records per-present RGB differences from both endpoints excluding the marker. The verification summary joins sampled midpoint content to uniquely matched ETW displayed events, if available. This diagnostic copies extra data and can affect performance; use unmarked runs for timing. See docs/v0.4.5-validation.md for the full physical matrix and proposed release gates. Catalyst regression CI is WARP-only.

## v0.4.5.1 — Gameplay scheduler recovery
The physical log showed 44 captures, 19 accepted real frames, 25 abandoned real frames and zero midpoint attempts across four reporting intervals. Remove the previous-real acceptance gate entirely. Legacy blocking VSync restores the immediate midpoint/real pair path. Other modes retain one pending real frame, cache its rendered pixels across retries, retry at >=2 ms intervals, and make a final nonblocking real attempt at a cadence-dependent deadline before counting an abandonment. PRESENT STATUS now separates byte-identical repeat skips, unavailable presentation capacity, real rejections, retries and deadline attempts. Capture pressure restores depth three after a full ring and inhibits contraction for 60 completed readbacks. Compile-time scheduler and pressure regressions cover eligibility, retry timing and pressure recovery. Trace-open failure is nonfatal; same-window focus is explicitly logged. PresentMon, marker/content verification and existing UI/CSV contract are retained. Physical recovery remains unverified; accepted presents are not displayed FPS.

## v0.4.5.2 — Throughput and visible-content evidence
Default live Fabric uploads use UpdateSubresource into D3D11 DEFAULT shader inputs; optional `--dynamic-upload` uses WRITE_DISCARD into separate upload textures followed by ordered GPU copies into DEFAULT inputs. Both routes retain the Fabric color regression. No physical residency or speed improvement is assumed. All presentation modes use bounded midpoint/real pacing, VSync interval is independent from nonblocking submission, and an explicit blocking A/B control is available. The same immediate context remains single-owner; this is not a separate presentation worker. Actual attached output ownership is detected at startup and on monitor changes, with cross-adapter warnings; the user retains control over monitor routing. Periodic midpoint content evidence samples the actual result and area-weighted motion-confidence map (one sample every five seconds, one pending); optional low-confidence blend is explicitly not true motion. Shader endpoint fallback remains the default to avoid unverified ghosting. Timestamp query failures recover and are reported separately. Adaptive resolution can reduce workload even under five captures per interval. `mirage-present.csv.metrics.csv` is automatically saved with timing attribution and counters alongside trace and content evidence; Studio Dashboard opens the saved evidence folder. Source readback Flush remains required by the current polling strategy and is measured, not blindly removed. No physical throughput or displayed-FPS improvement is claimed until measured.

## v0.4.5.3 — Independent frame delivery
A second D3D11 device on the FG adapter owns presentation on its own thread; the compute device remains single-owner. Two keyed-mutex shared pair slots bound producer work. The worker copies into its private GPU texture and releases slot ownership before calling Present. Its own output event fence bounds further GPU submission. Stale midpoint work may be skipped when a newer complete pair is queued; real images have priority and bounded retries. Source readback tests event completion before nonblocking Map, with adaptive admission spacing based on measured readiness and ring pressure. Adaptive resolution starts at 540p and only grows after measured recovery; explicit saved resolutions are unchanged. Same-adapter shared resource initialization is preflighted, with serial compatibility fallback if unsupported; manual `--serial-delivery` or Studio Serial delivery provides A/B. `Mirage.exe --delivery-test --source 0 --fg 1` checks actual two-device keyed resource payloads on the selected FG GPU (verify indices with --list). It is not a scanout test. Worker metrics include bounded-queue pressure, published pairs, age, GPU fence wait and publication call time. PresentMon and content trace IDs are preserved. Driver calls may still block, especially on a shared physical GPU; the worker decouples CPU control flow, not hardware scheduling. Cross-adapter monitor routing remains a warning and manual selection. Physical validation is required.

Worker diagnostics also expose active Present duration even if the driver has not returned, and occupied slots. A queued newer pair by itself does not invalidate a midpoint; at least one source cadence (100 ms minimum) of queue age is required. Physical keyed-handoff test is explicit and never treated as a WARP gate.

## v0.4.5.4 — Bounded rotating output
Two independent private output textures with event fences replace the global output completion barrier. A pending fence only prevents reuse of its own texture; both pending still apply backpressure. Fence residence and actual all-buffer stall are reported separately. The shared two-slot queue is unchanged. A bounded midpoint capacity wait (1–6 ms) reduces immediate skips; real Present attempts are bounded to three, with the existing no-attempt deadline fallback. During backlog, accepted midpoint hold can shorten toward one nominal refresh interval. This is not scanout verification. Capture admission retains phase in healthy conditions, and resets under pressure; no extra readback slots are added. Studio shows the effective accepted multiplier, not displayed FPS. The temporal shader supports one-third and two-thirds sampling using the same motion field, with synthetic tests, and the physical shared resource diagnostic exercises two and three image planes. Live FG is still 2x only; the 3x scheduler and live three-plane wiring are deferred to v0.4.6. Catalyst compares against v0.4.5.3 (WARP only). Physical latency and throughput improvements remain unverified.

A WARP regression exercises the same two independent private output buffers and fence lifecycle used live. VSync pacing also spaces adjacent real-to-generated submissions by one nominal refresh interval. Buffer-stall telemetry counts waiting for a free buffer only when a published pair is queued.

## v0.4.6 — Multi-frame generation and FG post-processing
Studio multiplier Off/2x/3x/Adaptive; 3x produces two intermediate images at one-third and two-thirds using one estimate. Adaptive starts at 2x and uses measured capture rate, refresh, timing and pressure with hysteresis. Two shared slots and two private output atlases remain bounded; the presentation worker prefetches the next atlas while waiting for individual chronological frame deadlines. Each atlas has two or three planes and retires behind its own fence. Fixed 3x may still skip generated images under pressure. Three DEFAULT source history textures rotate; optional enhancement refines the motion search, uses conservative per-pixel occlusion/history heuristics, and applies bounded sharpening. Optional FG output height 720/1080 uses bilinear upscaling on the FG adapter, leaving capture transfer resolution independent. Output-size limits apply. Defaults retain 2x, no enhancements, match transfer. Serial fallback supports Off/2x only, no post-processing. Content CSV samples raw interpolated images before post-processing, and alternates first/second intermediates of 3x, not independent scanout or second-intermediate correctness. WARP synthetic phase, post and triple benchmark tests plus Catalyst baseline compare are included; physical performance, visual quality and displayed FPS require validation.

Additional review: output monitor refresh is polled once per second, due frames take priority over atlas prefetch, actual newer source IDs determine staleness, and zero timestamp deltas do not qualify as measured headroom. Content samples alternate intermediate positions in 3x. The enhancement regression includes a known three-frame constant-velocity translation.

Windows CI packages a multiplier-benchmark.csv with three measured samples each of 2x and 3x WARP compute/readback wall time after a warmup. Catalyst continues comparing the unchanged default 2x synthetic command against v0.4.5.4. Neither measures physical scanout. The output-buffer regression now checks distinct plane contents through 2/3/2-plane reallocation.

## v0.4.6.1 — Fermi execution pilot
Opt-in Fermi Native: single FG device/immediate-context owner, nine independently reusable image textures (lazy allocation, local budget preflight), maximum two queued real frames, individual copy-completion queries and no same-adapter keyed mutex. Standard dual-device worker remains the control; serial compatibility remains available. Native Present can still stall its owner, and the pool is bounded by observed completion. Source cadence comes from WGC SystemRelativeTime rather than throttled consumer intervals where available; capture admission time and source timestamp remain separate. Keep a latest-only CPU mailbox even when output is full. CSV and engine log add local/nonlocal process memory MiB, dedicated capacity, sampled texture residency, native pool logical bytes, WGC timestamp counts, stage loss and mutex call costs. Fermi Cache is opt-in for Performance preset with refinement disabled: 32-thread group, two 11x11 luminance lattices plus 25 candidate costs in groupshared memory, original candidate order. WARP checks parity and one/two/three-plane buffer lifetimes. Catalyst baseline remains default 2x WARP. Native backend, residency, physical GPU timings and image quality require real hardware testing. No claim of full board VRAM occupancy or physical display FPS. Fused dual-intermediate kernel, compact motion format and hardware sampler tuning remain separate follow-up experiments.

Native pool CTest verifies actual native reservation, all three individual image payloads, completion retirement and two-real-frame queue bound without a swap chain. Studio exposes the latest memory and stage log samples directly. CI also packages a cache estimator A/B WARP workload CSV; physical GTX 570 benchmarks are still needed.

## v0.4.6.2 — opt-in automatic session telemetry
Rendering code is unchanged from v0.4.6.1; this does not fix or validate the reported black screen. In Studio Settings, click Set up GitHub. Install GitHub CLI if prompted (`winget install --id GitHub.cli -e`), then run setup again and authorize GitHub in your browser. Setup creates the private `SSTGxf/SplitFrame-Telemetry` repository with a README if missing. Enable Automatic upload. On engine exit or Studio stop, Studio snapshots the numeric trace/metrics/content CSVs, selected engine diagnostic messages, GPU labels, game executable basename, settings and exit reason. No screenshots, executable paths, credentials or profile database are uploaded. Sessions are durable under `%LOCALAPPDATA%\\SplitFrame\\telemetry-queue`; full original evidence remains in `verification`. Upload runs while idle, retries every 60 seconds when enabled, uses the local `gh` CLI credentials and checks the destination is private. The manifest is committed last, marking complete sessions. Existing identical parts are recognized by Git blob SHA on retry. No CI or engine changes are triggered by uploads. If ChatGPT's GitHub connection cannot access the new private repo, grant it access through GitHub app installation settings. Ask ChatGPT to check the latest completed session; this version does not automatically notify ChatGPT. Upload transport requires real GitHub CLI authorization; local fixture only tests packaging and queue behavior.
