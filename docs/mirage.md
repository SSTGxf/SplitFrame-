# Mirage development scope

v0.1 implements enumeration, hardware selection, synthetic cross-device transport/FG verification and an external window-capture preview. No game hooks. Target first: RX 5700 XT rendering in chipset PCIe 2.0 x4 slot, GTX 570 interpolating in CPU-connected PCIe 2.0 x16 slot. These link widths are assumptions until measured. Stock 1.25 GB Fermi VRAM is sufficient for the small prototype buffers; real free memory is driver dependent.

The initial transport deliberately uses one source staging readback and one upload per sampled real frame. It may stall rendering, especially on the restricted Radeon link. An RGBA 1920x1080 frame is 8.29 MB; 30 captured frames/s requires about 249 MB/s before padding and other traffic. No generated frame is sent back to the source GPU by the application; the OS compositor may still copy.

The interpolator uses symmetric block matching and two inputs, so it waits for a future real frame. It is not a low-latency extrapolator. Large displacements, occlusion, HUD, disocclusion and camera cuts may cause artifacts. Current frame fallback is not counted as proof of genuine interpolation. No motion-vector access from games. The synthetic correctness check tests only a simple known motion case.

Next milestones: query/timestamp instrumentation, bounded asynchronous staging ring and present queue, measured frame pacing, better coarse-to-fine bidirectional motion/confidence, HUD and cut handling, source resize/device loss recovery, foreground game watch, and a clean control UI. Fabric and compute scheduling are future subsystems. Release requires reproducible physical results and no claimed gains from synthetic tests alone.
