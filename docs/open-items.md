# Open items from Phases 4 to 6, worked on after Phase 7

Each section names the item and where it was left open, what changed, and how it was checked.
Every commit was built with clang-cl (RelWithDebInfo), with no new warnings and ctest green.

## True 16:10 (Steam Deck)

Left open in docs/phase6-wrapup.md: the Deck preset kept the 16:9 picture with bars.

`AspectRatio = 16:10` (or `auto` on a 16:10 display) now gives a **1280x800** picture.
It keeps the same width of view as 16:9 and shows more above and below (Vert+). Narrower than
16:10 is kept at 16:10. 16:9 and wider are unchanged.

* **Size** (`runtime/kernel/port_config.cpp`).
  * Below 16:9, `ResolveRenderSize` keeps 1280 wide and makes the height `1280 / aspect`,
    rounded to 16 lines (800 at most).
  * The video-mode and display-information shims report that height
    (`kernel_video_info.cpp`).
  * The device-mode hook writes it with the width (`patches/widescreen.cpp`). Log: "device
    mode 1280 x 720 -> 1280 x 800".
* **Field of view** (`patches/widescreen.cpp`, hook on `sub_828F8DE0`).
  * The title stores the vertical FOV and derives the horizontal one from the viewport
    rectangle: `fov_x = 2 atan(tan(fov_y / 2) * w / h)`. The instructions are quoted at the
    hook.
  * At 1280x800 that would narrow the view (Hor-). For rectangles taller than 16:9 the hook
    widens `fov_y` so that `fov_x` stays the 16:9 value. Log: "Vert+: rect 1280 x 800, fov_y
    1.3090 -> 1.4120 rad".
* **Bloom.** The bloom passes' hard-coded `(1280, 720)` screen size (vertex constant c255)
  becomes the back buffer's size in both axes. Before, only the width was replaced, for Hor+.
* **Menus** (`patches/xui_center.cpp`). XUI scenes authored at 1280x720 are moved down by
  `(height - 720) / 2`, as wide frames move them right. The HUD lays itself out on the canvas:
  the health bar is in the same place.
* **Settings.** PC Settings > Aspect ratio gains "16:10", and the graphics.ini comment explains
  it. The Steam Deck preset's `AspectRatio = auto` gives 1280x800 on the Deck.

**Verified** (same save and settings, New Game into the level 1 alley):

* 16:9 and 16:10 frames: the left wall and the right bin are at the same places, so the
  horizontal view is the same. 16:10 shows more sky above the far building and more of the
  ground below, with no stretching. The health bar is in the same place.
* The main menu is centred, with 40 lines above and below. The pause menu and the title
  cards are drawn correctly.
* Checked on this PC's window (D3D12). The Vulkan backend uses the same sizes, but the Deck
  itself was not available.

## Photo Mode pauses sound

Left open in docs/phase5-wrapup.md: Photo Mode froze the world (its clocks stop,
`Kernel::SetClocksStopped`), but its sound kept playing.

`kernel_audio.cpp`'s render-driver thread now makes no callbacks into the title while the
clocks are stopped, so the title's voices hold where they are. The output plays silence, the
same way Pause on Focus Loss already stops sound. Only the audio thread waits: the game keeps
drawing the frozen world for the free camera. When Photo Mode closes, the callbacks resume
from the same point. It is logged both ways.

**Verified** in level 1: F9 at 90 s, then again at 100 s. The log shows "Game clocks
stopped (Photo Mode on)", then "render-driver client 0 holds at callback #23294", then
"resumes at callback #23294 after 10.0 s". No title audio frame was made during Photo
Mode. ctest passes 14 of 14.
