# Mirror mode

**Gameplay → Mirror mode** plays the game's world mirrored, left for right, as a mirrored second quest does. The HUD,
the text, the menus and the movies stay as they are, and the sticks and the mouse turn the same way on screen as
before. It's off by default and applies at once.

## How it works

**The picture, not the camera.** The world is mirrored in the finished picture, not in the game's camera:

- `gpu/vk/vk_mirror.cpp` `mirror_picture` turns the gameplay picture over just after the scene was upscaled into it
  and before the game draws its HUD over it.
- Culling, depth, shadows, the temporal upscalers and frame generation all run on the picture as the game made it.
- Mirroring the camera's projection instead would have mirrored the culling too: sead's perspective projection keeps
  the aspect ratio at +0xb0, and the culling reads it there (`nx2/oot_wide.py`). It would also have reversed every
  triangle's winding for the scene's passes only.

**One point for every path.** The upscale has several paths:

- the game's own network, at any Render resolution, 100% included;
- the stand-ins for NVIDIA DLSS, AMD FSR 3.1 and FSR 4;
- the TAAU stand-in;
- the fallback for a network that did not translate.

They all end at `vk_draw.cpp`'s `picture_written`, which mirrors first and then hands the picture to frame
generation's HUD copy (`framegen_hud_before`). So that copy is of the picture the player sees.

**The flip.** It's a blit into a scratch image of the picture's size, with the source's x reversed, then a copy back.
The scratch is made GENERAL, its contents dropped, at every use. Its commands go through the recorder like the
replay's own (`vk_work.h`).

**The input.** `host/nn_hid.c` `hos_mirror_input` swaps the sticks' x where the game reads them (every pad, the
keyboard's movement keys, the mouse as the right stick). It does that only while Link is being updated and the Insert
menu is closed, so the pause menu, the item wheel, the title and the file select keep their own left and right.
`host/mouse_native.c` swaps the mouse camera's horizontal inversion by the same rule.

## Seen in the game (2026-11-18)

Linux, RTX 4070 Ti, NVIDIA 595.99.02, a 100% save in Link's house, Mirror mode turned on while playing:

- The house, the cow, Link's sword and shield are on the other side; the hearts, the item buttons, the minimap's place
  and the "Talk" prompt are where they were and read normally.
- The same push of the stick to the left: Link went towards +z with Mirror mode off, -z with it on, the camera the
  same; on the screen, left both times.
- The pause menu (Items) is not mirrored.

## Known limits

- **The minimap and the map screens** show the world as it was, not mirrored.
- **Pre-rendered movies** are not mirrored. The game's cutscenes are drawn in real time and are.
- **Motion aiming:** the gyroscope's left and right are not swapped yet.
- **Not checked yet:**
  - Anything the HUD places from a point of the world (a lock-on marker, a lens flare) may be on the unmirrored
    side.
  - Nothing has been seen with DLSS, FSR or frame generation on.
  - A GPU whose picture format takes no blits leaves the world unmirrored and says so in the log once.
