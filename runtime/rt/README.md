# runtime/rt

Ray tracing / path tracing pipeline: BLAS/TLAS, G-buffer, ReSTIR, NRD / DLSS RR denoising,
PBR material overrides. It must stay decoupled from the baseline rasterizer in `runtime/gpu/`
(CLAUDE.md §2), so the game can always fall back to plain rasterization.
