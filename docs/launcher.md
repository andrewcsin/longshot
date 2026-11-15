# Launcher

A home for every player. The proposed launcher starts with **who’s playing**, then shows the controls that person needs.

> **Preview guide — not yet a released feature tour.** This page explains the redesign proposed in
> [LongshotLauncher issue #68](https://git.magicbean.dev/MagicBeanDev/LongshotLauncher/issues/68).
> Its pictures are design mockups, not screenshots of a released launcher. Features and labels may change.
> For the launcher you can download today, follow [Install](getting-started.md).

<ol class="launcher-tour" aria-label="Proposed launcher flow">
<li><span class="launcher-tour-step" aria-hidden="true">01</span><a href="#whos-playing">Choose a player</a><p>A name, an avatar, a place for their saves.</p></li>
<li><span class="launcher-tour-step" aria-hidden="true">02</span><a href="#your-home-screen">Find your home</a><p>Simple play or the full set of build tools.</p></li>
<li><span class="launcher-tour-step" aria-hidden="true">03</span><a href="#channels-and-updates">Choose your pace</a><p>Understand the version and who updates it.</p></li>
</ol>

## Who’s playing?

**Who’s playing?** is the proposed starting screen for a shared PC. Each player gets a name and avatar so it is easier
to tell whose saves you are opening. The design also separates each player’s settings; that part is still planned.

- **New player** introduces a name, avatar and player kind. The bean picker in the mock shows five avatars at a time.
- **Skip next time** would take you straight to your usual player’s home.
- **Reuse a save…** would start the new player from a copy of another player’s progress, rather than sharing the original.
- The **player menu** would let you switch people without setting the game up again.

<figure class="launcher-mock">
<a href="images/launcher-preview/players.png"><img src="images/launcher-preview/players.png" alt="Proposed player picker with four named bean avatars, player-kind labels, Add player and Manage players." width="960" height="600" loading="lazy" decoding="async" /></a>
<figcaption><strong>Design mockup · issue #68.</strong> Choose who is playing; the names and progress are illustrative. <a href="images/launcher-preview/players.png">View full size</a>.</figcaption>
</figure>

## Your home screen

The proposal has three player kinds. These change the launcher’s controls, not the game’s difficulty.

<div class="launcher-homes">

### Kid · ready to play

A large **Play** button and a save card keep the main action easy to find. The proposed **Edit** control is held for
two seconds to reveal version and default settings. This is a proposed safeguard against accidental edits, not a
password or a parental-control guarantee.

**Updates:** automatic before Play in this design. A shared build can therefore change for other players too.

<figure class="launcher-mock">
<a href="images/launcher-preview/kid-home.png"><img src="images/launcher-preview/kid-home.png" alt="Proposed Kid home with a save card, a large Play button, Not me and Edit (grown-ups)." width="960" height="600" loading="lazy" decoding="async" /></a>
<figcaption><strong>Design mockup · issue #68.</strong> A focused home with one main Play action. <a href="images/launcher-preview/kid-home.png">View full size</a>.</figcaption>
</figure>

### Normal · choose when to update

The last-played save, **Play**, and **Stable / Release candidate / Nightly** choices sit together. The save card provides
context; the separate **Saves** page is intended for browsing and managing progress.

**Updates:** you choose when to press **Update**. The proposal does not force an update every time you play.

<figure class="launcher-mock">
<a href="images/launcher-preview/normal-home.png"><img src="images/launcher-preview/normal-home.png" alt="Proposed Normal home with a last-played save, Play, Stable, Release candidate and Nightly choices, and shared-build details." width="960" height="600" loading="lazy" decoding="async" /></a>
<figcaption><strong>Design mockup · issue #68.</strong> The channel choices and shared-build information sit beside Play. <a href="images/launcher-preview/normal-home.png">View full size</a>.</figcaption>
</figure>

### Advanced · all the build tools

Installed versions, pull request builds and build settings stay within reach. **Where things go** would show a build’s
folder and the saves it uses, so you can check the destination before changing anything.

**Updates:** an explicit **Check for updates** control. Experimental builds need their own review and save-isolation
checks before this guide can recommend them for everyday play.

<figure class="launcher-mock">
<a href="images/launcher-preview/advanced-home.png"><img src="images/launcher-preview/advanced-home.png" alt="Proposed Advanced home showing installed nightly, release-candidate and pull-request builds, plus build and update controls." width="960" height="600" loading="lazy" decoding="async" /></a>
<figcaption><strong>Design mockup · issue #68.</strong> Version numbers, storage sizes and pull requests are examples, not current recommendations. <a href="images/launcher-preview/advanced-home.png">View full size</a>.</figcaption>
</figure>

</div>


## Channels and updates

The three choices describe how early you want game changes:

- **Stable:** the released version for everyday play, when one is available.
- **Release candidate (RC):** the next version being checked before a stable release.
- **Nightly:** the newest development changes, with a greater chance of regressions.

These are the proposed home screen’s **game-build channels**. The channel used to download the launcher itself is a
separate choice. A channel label does not guarantee that a build is available yet.

> **Shared build, separate saves.** In the proposal, players on the same channel normally use one game build.
> Updating it changes the version for everyone using it, including when a Kid player triggers an automatic update.
> **Own copy for [player]** is a proposed option for keeping that player’s build separate, at the cost of extra storage.
> These sharing and update policies are still being designed.

For instructions that apply today, see [Updates & saves](updates-and-saves.md).

## Saves and storage

The proposed **Saves** page lists a player’s progress; opening a save would show its details. Save-card pictures in the
design are grey placeholders. Game-derived pictures must come from the player’s own local files; this guide includes none.

**A save card is not a promise of direct loading.** Starting the game straight into a chosen save still needs game support.
The design issue says the game currently opens its own file-selection screen.

<figure class="launcher-mock">
<a href="images/launcher-preview/saves.png"><img src="images/launcher-preview/saves.png" alt="Proposed Saves screen with selectable save cards, import choices on the right, Export saves and Done." width="960" height="600" loading="lazy" decoding="async" /></a>
<figcaption><strong>Design mockup · issue #68.</strong> The grey save pictures and progress values are placeholders; direct slot loading is still planned. <a href="images/launcher-preview/saves.png">View full size</a>.</figcaption>
</figure>

The first-start design would show the destinations for game files, builds, saves and settings before writing them.
**Portable** would keep them together under a chosen folder. **Where things go** would make those locations visible later.
Folder locations, migration and per-build save isolation still need implementation and verification; do not use the
mockups as instructions for moving or deleting your files.

<figure class="launcher-mock">
<a href="images/launcher-preview/storage.png"><img src="images/launcher-preview/storage.png" alt="Proposed Where things go screen showing a build folder, separate save and settings paths, and copy-save controls." width="960" height="600" loading="lazy" decoding="async" /></a>
<figcaption><strong>Design mockup · issue #68.</strong> Illustrative paths and proposed save isolation. This is not a file-migration or deletion procedure. <a href="images/launcher-preview/storage.png">View full size</a>.</figcaption>
</figure>

Need to move a save now? Follow the existing [Transfer a save](saves.md) guide.

## Privacy on this PC

The proposed **Telemetry · this PC** panel has two separate choices: **Always send crash reports** and
**Send performance statistics**. The design makes these PC-wide choices, both off by default.

In that design, turning automatic crash reports off still allows a crash window to appear. Nothing is sent from it
unless you choose **Send**. This describes the proposed controls, not a verified privacy setting in your installed version.

<figure class="launcher-mock">
<a href="images/launcher-preview/telemetry.png"><img src="images/launcher-preview/telemetry.png" alt="Proposed Normal home with Telemetry expanded, showing separate unchecked crash-report and performance-statistics controls." width="960" height="600" loading="lazy" decoding="async" /></a>
<figcaption><strong>Design mockup · issue #68.</strong> The proposal shows two PC-wide choices. This does not establish your installed version’s privacy settings. <a href="images/launcher-preview/telemetry.png">View full size</a>.</figcaption>
</figure>

## Steam Deck and shortcuts

The proposed RecompLauncher and Steam-shortcut flow opens a small **splash** with a countdown to play. **Options** would
open **Saves**, **Game**, and **Where things go** without visiting the full launcher home.

Button hints would follow the input you last used: controller, keyboard or mouse. A storage hint would appear when the
game folder is detected on a microSD card. The splash is designed not to force updates; its integration and update
ownership still need to be settled before these become setup instructions.

<figure class="launcher-mock">
<a href="images/launcher-preview/splash.png"><img src="images/launcher-preview/splash.png" alt="Proposed launch splash with a countdown, optional Update, Play now, Options and Quit, plus controller button hints." width="960" height="600" loading="lazy" decoding="async" /></a>
<figcaption><strong>Design mockup · issue #68.</strong> A quick route into play, with Options within reach. Versions and controller hints are illustrative. <a href="images/launcher-preview/splash.png">View full size</a>.</figcaption>
</figure>

## What is still being built?

The redesign brings several pieces together. [Player profiles and save previews (Launcher PR #55)](https://git.magicbean.dev/MagicBeanDev/LongshotLauncher/pulls/55)
and [the advanced Home screen (Launcher PR #59)](https://git.magicbean.dev/MagicBeanDev/LongshotLauncher/pulls/59)
are implementation work to follow, not evidence that the whole proposal is released.

Player-kind policies, per-player settings, avatar packs, direct save loading, isolated PR-build saves and the splash
still need work. The **Launcher / Menu / Blossom** looks in the issue are visual alternatives, not three themes you can
select in today’s launcher. The optional **I want to help** testing flow also depends on a maintainer-controlled gate.

Follow [the design and its implementation discussion](https://git.magicbean.dev/MagicBeanDev/LongshotLauncher/issues/68)
for changes. This guide should become a released-feature walkthrough only after the relevant controls are available
and checked against a named launcher version.
