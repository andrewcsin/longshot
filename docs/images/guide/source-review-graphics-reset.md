# Reset to defaults guide-image review

The canonical first-view Graphics illustration is recaptured from the Reset to defaults topic (#1117)
`49cca71fb3a0c289baf4bca4ef55cbf5a301ec5d`, based on main `544229a2`. The maintained UI-only helper
(`scripts/screenshots/capture_menu.py`) compiles the real menu, translations and bundled ImGui, renders through SDL2
software geometry, and loads only bundled Libertinus fonts. The image is 1280×720, English, Medium scale, keyboard
prompts, illustrative Custom defaults and a synthetic 16:9 display. No game, Vulkan device, monitor probe, settings file,
save, private path or game-derived asset is used. This is not an official-binary or gameplay screenshot.

The previous 54d25c79 image and the new first view were compared. The one visible change is the new **Reset to
defaults** row above the Quality preset, its value cell reading Apply. The view still opens on the Quality preset: its
help, the other rows' labels and values, the section titles and the navigation prompts are unchanged. The version text
reflects the newer source. The PNG is copied unchanged from the helper output; its compiler-discovered source
dependencies and the compiler, SDL2 and libpng versions are recorded in the manifest. The reviewed revision hashes
the sorted path=hash pairs with final newlines, so it stays verifiable after a squash merge.

The guide's written steps (docs/graphics-and-controls.md) gain a paragraph on the row. The website build and its
rendered pages were not checked for this change.
