# ZERO Geometry RT — experimental foundation
See [Control Center instructions](START.txt) for live DX11 sampling. The game compositor remains unimplemented. Build the full package with geometry_rt\build.cmd center after checking out the ReShade SDK at the pinned CI revision into sdk/. The original build.cmd without arguments still runs standalone diagnostics.
Main ZERO currently contains standalone CPU/DirectCompute benchmarks. The previous ReShade package is not in this repository. No game files are changed.

## Test on Windows
Use a stable CPU configuration (AVX2/FMA required) and Visual Studio 2022 C++ Build Tools + Windows SDK.
From the repository root:
```powershell
.\geometry_rt\launch.ps1 -Mode Test
```
The build runs an off-camera reflection test, writes build/geometry-reflection.ppm, and creates actual D3D11 WARP vertex/index buffers to exercise staging readback, indexed triangle extraction and ZERO BVH traversal. Send build/geometry-validation.log. WARP is software D3D11, not GTX 570 hardware.
The test is not intended for an unstable overclock. The launcher does not install or uninstall DLLs. For a clean game launch supply a known-clean executable with -Mode Vanilla -GameExe.

## Implemented
- Explicit immediate-context indexed triangle-list capture adapter for float3 positions and 16/32-bit indices. Requires known vertex slot/position offset. Staging copies synchronize with the GPU, so use only for bounded diagnostic snapshots, not every draw.
- Mesh cache keyed by caller-provided stable ID, instance transforms, world-space snapshot rebuild using existing AVX2 BVH. Caller must invalidate mutated mesh IDs and supply current transforms; no persistent world tracking or incremental BVH refit.
- Geometry-based reflected rays with simple constant material colors and background; off-camera geometry is testable. No textures, light extraction, skeletal animation or game-space compositing.
- Material/depth/normal-aware spatial filtering (reference implementation, not a temporal denoiser).
- Bounded adaptive settings policy (Catalyst-compatible concept only; no live IPC or Catalyst connection).
- CPU test, generic SM5 ray query with explicit GTX 570 selection, Windows WARP capture/parity harness, CI build recipe.

## Next acceptance gates
1. Acquire an authorized Prey frame capture; identify position formats, camera and object matrices, draw pass, material channels and scene coverage. Use engine-specific adapter to call capture_indexed before selected draws. No blind reinterpretation of constant buffers.
2. Validate captured scene with a debug viewer against known objects, including transforms and off-camera coverage. Current code needs explicit adapter inputs, not automatic discovery.
3. Generic SM5 ray queries adapt the existing stackless BVH/DirectCompute technique to arbitrary geometry. Run build/zero-d3d-capture-test.exe --fermi on the GTX 570 to test basic intersection parity without software fallback. This does not yet run the full reflection pass on GPU; validate larger workloads and PCIe costs before hybrid scheduling.
4. Implement surface-buffer capture, camera reconstruction, reflection-only compositing in the game renderer, and motion-aware denoising. Compare against native frames and disable on unsupported passes.
5. Wire the adaptive settings policy to live frame telemetry, add rollback, and implement measured multi-GPU transfer scheduling. Existing benchmarks remain separate.
