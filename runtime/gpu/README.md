# runtime/gpu

Xenos GPU emulation. All backend calls go through a thin RHI defined here.

- **D3D12 is the first and primary backend.**
- Vulkan is an optional later backend behind the same RHI.
