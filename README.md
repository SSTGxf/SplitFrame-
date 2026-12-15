# SplitFrame Studio / Mirage v0.2 (experimental)

External, cross-vendor frame generation with a separate Direct3D 11 GPU. No game modifications, injection, Tensor cores or custom driver. **Not a hardware-qualified release.**

## Run

Download the successful Windows Actions artifact, extract the complete folder, and run `SplitFrameStudio.exe`. Keep `Mirage.exe` beside it. Windows 10 2004+ or Windows 11 with compatible graphics drivers. Offline operation.

1. Open Games, add your actual game/emulator executable, and select the profile.
2. Open Frame Generation, choose the source and FG GPU, choose a motion preset, save configuration. Start with Performance.
3. Hardware → GPU compatibility test, then benchmark 720p.
4. Start your game in borderless/windowed SDR. Dashboard → Start frame generation. A separate preview window presents the real and interpolated frames. Prefer a second monitor connected to the FG card; full-screen preview is only permitted on a separate attached FG output.
5. F12 or Stop Mirage ends capture. Auto-start is opt-in globally and per profile. Settings and profiles are stored in %LOCALAPPDATA%\SplitFrame. Export CSV on Dashboard.

UI features: five pages, actual DXGI enumeration, source/FG assignment, executable profiles, running-window selection, launch, start/stop, opt-in process matching, tray, optional Windows startup, real engine telemetry and diagnostic logs. Adapter identity uses DXGI description/vendor/device, not a permanent PCIe location; identical GPUs need additional disambiguation. PCIe current/max PnP link snapshots are reported when uniquely matched and available; optional read-only NVAPI/ADL driver temperature/utilization sensors (unavailable when driver or adapter mapping does not support them).

## Build from source

Visual Studio 2022 Desktop C++ workload, recent Windows SDK with C++/WinRT, CMake, .NET 8 SDK.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
dotnet publish studio/SplitFrameStudio.csproj -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true -p:IncludeNativeLibrariesForSelfExtract=true -o out
Copy-Item build/Release/Mirage.exe out/
.\out\SplitFrameStudio.exe
```

CLI: `Mirage.exe --list`, `--self-test --source 0 --fg 1`, `--benchmark --source 0 --fg 1 --width 1280 --height 720`, `--window "Forza" --source 0 --fg 1 --quality 0 --base-fps 60`. Use actual adapter indices. `--warp` is diagnostic only.

## Engine

Dedicated source capture thread, three-slot source readback staging ring with nonblocking Map polling, two-packet newest-wins CPU handoff, and independent FG/presentation thread. Upload and Present may still block the FG worker but do not block the capture worker; cross-vendor transport is CPU staging, not peer-to-peer. Three real motion-search presets (native output resolution, 2× fixed, reduced 32px motion map on Performance and adaptive 16/32px Balanced). Sparse duplicate and scene-cut heuristics; capture resolution recovery; separate preview swap chain, VSync and smoothed source-cadence pacing. Captures are source-driven up to the configured sampling cap. No accurate game-native FPS, display scanout rate or input-latency claims.

METRIC reports unique captured frames/s, interpolation Present calls/s, total Present calls/s, skips, probable duplicates, probable cuts, capture-to-upload CPU wall ms, pair wall ms, captured frame payload MB/s, and asynchronous FG GPU timestamp ms, optional source/FG driver utilization and temperatures, and local process video memory budget utilization (negative values unavailable). BENCH reports CPU transfer wall time and synchronized interpolation plus readback, not pure GPU time or negotiated PCIe bandwidth. WARP tests check all three motion presets, asynchronous staging round-trip and benchmark execution, not physical GPU performance.

Known limits: experimental old-driver WGC support; blocking upload/presentation; coarse interpolation, missed duplicates/cuts, UI artifacts; no supported same-monitor fullscreen gameplay/input routing, HDR or exclusive fullscreen; DXGI budget preflight and sustained over-budget stop where supported, not a full VRAM manager; adaptive motion-map resolution, not full image downscaling. Actual device/driver compatibility and smooth gameplay on RX 5700 XT + GTX 570 must be tested. See docs/v0.2.md.
