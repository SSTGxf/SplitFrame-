# ZERO Link

The AMD GPU rasterizes the courtyard at full resolution. The NVIDIA GPU traces sun shadows and one reflection bounce at 360p and returns one RGBA8 image. The AMD GPU blends that light onto matching surfaces.

- `ZeroLink.exe` opens the live view. Keys: 1 no tracing, 2 NVIDIA traces, 3 AMD traces, C cap at 30 FPS, V VSync, Space stops the automatic camera, WASD, arrows, Q/E, Esc.
- `ZeroLink.exe --bench` runs each mode twice in mirrored order and writes `zero-link-log.txt`.
- `ZeroLink.exe --warp --test` compares both paths with ZERO's CPU renderer.

Both GPUs hold their own copy of the static scene. The displayed frame uses the camera that was traced, which adds a frame of delay. `rt_geometry.h` and `rt_scene.h` are copied from ZERO RT 0.1.0. This is not a game integration: tracing needs a game's geometry, which window capture does not provide.
