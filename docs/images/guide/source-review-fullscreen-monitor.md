# Fullscreen monitor guide-image review

The canonical first-view Graphics illustration is recaptured from clean fullscreen-monitor topic
`54d25c79ead4d07e22cdcf5f07e481e19f90f78c`, based on main `e335bd5cb3f0b95cedbfa00ccc407621d333fabb`.
The maintained UI-only helper compiles the real menu, translations and bundled ImGui, renders through SDL2 software
geometry, and loads only bundled Libertinus fonts. The image is 1280×720, English, Medium scale, keyboard prompts,
illustrative Custom defaults and a synthetic 16:9 display. No game, Vulkan device, monitor probe, settings file,
save, private path or game-derived asset is used. This is not an official-binary or gameplay screenshot.

The old a06f7e2e image and new first-view illustration were visually compared. The current Quality preset help
omits the older extra hint; current version text and scrollbar reflect the newer source. The first Graphics
view remains the guide's Quality-preset illustration. The Custom values are examples rather than recommendations.
The PNG is copied unchanged from the helper output. Its caption, compiler-discovered source dependencies and actual
compiler/SDL2/libpng versions are recorded in the manifest. New monitor_choice.h is included in the captured inputs.
The content-derived reviewed revision hashes the sorted path=hash pairs with final newlines, separately from the
exact capture commit. Launcher images, original capture identities and historical reviews are otherwise unchanged.

The PR also carries a matched Screen-section pair: before e335bd5c and after 54d25c79. Both use the helper from
54d25c79, identical defaults and display geometry, with Fullscreen selected and settled scroll at the Screen heading.
The after image shows Fullscreen monitor below Fullscreen, defaulting to Auto (current monitor). All displayed labels
and help come from the maintained source; no text is overpainted. No named monitors are simulated or claimed by these
captures. Actual Windows multi-monitor and Linux single-display behavior is documented separately in the PR.

The original first focused-capture attempt selected Fullscreen without settling its scroll position, leaving that
row offscreen. It is retained only as private failed evidence and is not published. The fixture-only correction
does not change game behavior or the standard first-view Graphics capture.

Offline source/asset checks and rendered website review are recorded in the PR. A successful image hash check
does not establish runtime monitor behavior. Website build failures also present on matching main remain explicitly
separate from guide-image integrity and source review; no unavailable backend or display coverage is claimed.
