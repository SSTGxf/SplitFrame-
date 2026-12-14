# SplitFrame — Mirage v0.1 experimental

Cross-vendor GPU acceleration. Mirage is the first implementation: capture a window using Windows Graphics Capture, transfer completed BGRA frames via a CPU staging buffer, estimate block motion and synthesize an intermediate frame on a separately selected Direct3D 11 GPU. No game modification, DLL injection, Tensor cores or kernel driver. Fabric memory pooling and other SplitFrame modes are not implemented here.

## First hardware test (Windows 10 2004+ / Windows 11)

Download the Windows build artifact from Actions if available, or build with Visual Studio 2022 C++ Desktop workload, Windows SDK 10.0.26100 (or a compatible recent SDK with C++/WinRT headers) and CMake:

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\build\Release\Mirage.exe --list
```

With both cards installed and recognized by their drivers, use the indices printed by --list. Example only (replace indices with actual values):

```powershell
.\build\Release\Mirage.exe --self-test --source 0 --fg 1
.\build\Release\Mirage.exe --window "Forza" --source 0 --fg 1 --base-fps 30
```

Or launch with --auto instead of --window and focus the intended game within five seconds. If there is exactly one AMD and one NVIDIA hardware adapter, omitting both indices selects AMD as source and NVIDIA as FG. Never guesses among multiple matching adapters. --auto selects a window once; it does not yet watch game launches continuously.

The first live test uses a non-activating preview window. Prefer a second monitor physically connected to the FG GPU; --fullscreen uses the first attached FG output and refuses same-monitor capture unless --allow-same-monitor is given. Same-monitor presentation and input forwarding are not qualified. F12 stops the preview; close its window or Ctrl+C to exit. Set the game to borderless/windowed SDR, start at 720p/30, avoid HDR/exclusive fullscreen/protected content. Set the display refresh to at least twice the target base rate if testing 2x. Use offline games initially; no anti-cheat compatibility claims.

## What the implementation actually does

- Enumerates DXGI adapters and attached outputs; requires hardware feature level 11_0. WARP is only selected explicitly for the synthetic test.
- Windows Graphics Capture targets a single window, not the whole display.
- Copies each captured frame into a readback texture on the selected source GPU, then uploads it to the FG GPU; no cross-vendor shared-resource assumptions. This is deliberately a blocking reference path, not zero-copy.
- A bounded 16x16 block matcher searches integer half-displacements [-8,8] in steps of 4 using sparse luminance samples. A second compute shader warps the previous/current frames toward a midpoint and combines them; high matching error falls back to the current frame. Motion estimation is approximate, not optical-flow hardware, not neural FG. The first frame is presented unchanged. Later pairs present midpoint then current.
- Legacy DXGI windowed swap chain on FG adapter; VSync and approximate half-interval pacing. Presents are counted, not measured monitor scanouts. Captures may be dropped. Frame rate cap is a capture sampling cap, not a game limiter. One-frame lookahead and transfer latency remain.
- Synthetic test moves a patterned image eight pixels horizontally, performs real staging/upload across selected devices, checks interior midpoint pixels and exits nonzero on mismatch. --self-test --warp uses two independent WARP devices and only validates software logic.
- Reports measured source readback/upload CPU wall time, pair time and successful Present call rate, not an FPS improvement or input latency measurement.

## Hardware acceptance

1. --list identifies the Radeon RX 5700 XT and GTX 570, both using hardware devices.
2. --self-test passes with source=Radeon and FG=GeForce (WARP is not hardware proof).
3. Capture an offline window at 720p and observe the preview. Compare native gameplay frame times with and without Mirage.
4. Test 1080p only after 720p is stable; report artifacts, transfers, native FPS, PresentMon display timing and end-to-end latency.
5. Exit on device errors, unsupported capture, resize, or source closure; restart after changing resolution.

Known limitations: Windows Graphics Capture depends on OS/legacy-driver support; selected source adapter is not proof of the game's actual renderer. Desktop composition can still introduce copies. The old NVIDIA driver and mixed AMD/NVIDIA pairing have not been physically validated. Motion quality, scene transitions, UI/HUD handling, frame cadence, resize recovery and automatic activation require additional work. No measured speedup or universal game compatibility claim.

See [design notes](docs/mirage.md).
