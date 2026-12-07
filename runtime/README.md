# runtime

Host-side runtime that the recompiled code links against.

- `kernel/`: xboxkrnl.exe and xam.xex exports (HLE)
- `gpu/`: Xenos emulation over a thin RHI. **D3D12 first**, Vulkan optional later.
- `rt/`: guest memory map, PPC context, threads, startup
- `audio/`: XAudio/XACT, XMA decode
- `input/`: XInput, keyboard/mouse
