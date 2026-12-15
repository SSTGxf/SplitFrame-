# SplitFrame Studio / Mirage v0.4.5.1 (experimental)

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
