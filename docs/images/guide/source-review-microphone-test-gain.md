# Graphics illustration and microphone test review

The Graphics illustration is recaptured from clean microphone-test topic
`bc0997d444f951445653a7d7aa49f78471a18a7e` using `scripts/screenshots/capture_menu.py`.
It renders the maintained menu, translations, ImGui and bundled Libertinus fonts through SDL's software renderer.
No game, Vulkan device, microphone, saved settings, game assets or private paths are used. Capture size is
1280×720, English, Medium menu scale, keyboard prompts, explicit synthetic capabilities and default options.
This is a source-built UI example, not an official-binary or gameplay screenshot.

The previous upstream illustration retained older Quality preset help about memory limits. The current help
names scaling and Shadow resolution. The new image preserves the guide's first unscrolled Graphics view while
showing current labels, help and navigation. Its illustrative Custom values are not recommendations. The PNG
and both versions were visually reviewed; capture metadata records the actual compiler, SDL/libpng versions,
complete compiler-discovered source dependencies and fixture hashes. Original capture provenance is retained
in repository history; other launcher images and their source reviews are unchanged.

The microphone feature adds Test microphone and Microphone gain in Audio, with the live read-only meter in
their help boxes. Separate same-view before/after Audio captures and synthetic active/stopped Test/Gain views
accompany its pull request. Synthetic levels demonstrate layout only; actual Windows/Linux play-tests establish
capture behavior separately. A 960×720 German fixture exposed clipped help; the topic includes a bounded-font
layout fix and a native rendered-line regression. The corrected German and English Test/Gain images were
visually reviewed for the explanation, percentage bullets, clipping note and non-adjustable meter.

The manifest review revision is a SHA-256 of sorted `path=hash` pairs with final newlines. This identifies the
reviewed source content after squash merging. Captured-source revision and capture conditions identify the
new rendering; neither is silently relabeled as a main or release capture. Launcher source review and live GPU
capability equivalence are not claimed by this menu-only review. Website verification is recorded separately.
