# Launcher design mockups

Eight unchanged PNG attachments from [LongshotLauncher issue #68](https://git.magicbean.dev/MagicBeanDev/LongshotLauncher/issues/68),
included at the user's request to illustrate the Launcher preview guide. `manifest.json` records the original
attachment URLs, SHA-256 hashes and 960 × 600 dimensions. The issue is the source and attribution for these designs.
Existing branding retains its provenance in `assets/branding/PROVENANCE.txt`; no new artwork license or authorship
is inferred by copying these renders.

These are **HTML design mockups**, not screenshots of a released launcher or a running game. Names, versions,
paths, storage sizes and progress are illustrative. Save pictures are grey placeholders. All eight images were
visually inspected before inclusion: no extracted game pictures, real saves, private paths or keys are present.
The original text and branding are preserved; the images have not been edited or generated again.

Keep these files separate from `../guide/manifest.json`, which tracks actual application UI captures and their
source-review hashes. A hash match here establishes byte integrity only, not implementation or release status.

`website/src/repo-docs/assets.ts` copies this manifest's files unchanged into the site. `docs/launcher.md` supplies
descriptive alt text, explanatory captions and full-size links beside each explanation; its opening preview notice
identifies all the pictures as design mockups. Do not replace
these files with game-derived screenshots. When the redesign ships, verify a named launcher release and follow
`../guide/README.md` for real UI-only captures, then update the guide and its status together.
