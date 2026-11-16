# Graphics capture source review: ca70a6b8

Reviewed on 2026-11-15. The canonical Graphics PNG was replaced with a fresh UI-only capture of audio topic
`ca70a6b82831f78c8147e558b1d59fd55e94b827`, based on main `3dec76818058c2c3eb66b4aca302962b79d96305`.
The helper also rendered main with identical fixture inputs. Source, fixture, image hashes and dimensions were
verified. The topic capture records 63 compiler-derived UI source inputs; the main capture records 62. Their
different dependencies are the menu, API, translation header and added playback-device header.

The Graphics view was inspected for current section headings, labels, help, navigation, spacing and privacy.
It shows compiled Custom values and a first unscrolled page, not recommended settings or a live GPU configuration.
The Audio pair separately shows three main rows versus five topic rows: Output device is added, Audio output becomes
Speaker layout, and Microphone moves to Audio. No game assets, game fonts, saves, private paths or device names appear.

Capture conditions: Linux x86-64 in WSL2 Ubuntu 24.04, SDL2 software renderer, English, Medium menu size, 1280x720,
solid RGB 16/18/21 background, bundled Libertinus fonts and explicit 16:9 synthetic state. Compiler: G++ 13.3.0;
SDL2 2.30.0; libpng 1.6.43. The compiler adapter adds `-D_Static_assert=static_assert` and otherwise forwards
arguments, preserving shared-header assertions. Its hash remains recorded in the manifest.

The same fixture rendered both revisions. It retains the null host, zero-initialized GPU capabilities, empty GPU-card
metadata and aborting settings-path lookup. Three stand-ins were added to satisfy newer menu dependencies:
`present_native_pq=false`, `xess_built()=false`, and `xess_why()=XESS_NOT_BUILT`. These explicitly model SDR with
XeSS unavailable. The fixture is a working-tree update on ca70a6b8, not part of that named commit; both fixture-file
hashes are recorded separately in the manifest. The real menu source was not rewritten, and capture-input checks
were not bypassed.

The menu/image source review is distinct from live playback testing, screenshot integrity checks and website layout
validation. This capture does not prove live Vulkan rendering or endpoint switching. External Launcher source review
is unchanged and remains NOT CHECKED when its checkout is not supplied. Newer upstream revisions require another
source review; these images do not claim to depict an unreviewed moving main branch.
