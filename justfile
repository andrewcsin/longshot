# Longshot's commands, one recipe each: the ones CONTRIBUTING.md and docs/development.md tell you to type.
#
# Every recipe is a thin wrapper over a script the docs already name, so the script stays the source of
# truth and the recipe list is a map of the repository. Nothing here is required: the command inside a
# recipe is the command the guide gives, and you can always type it yourself.
#
# just is not on every machine (a Windows tester, a Test Farm agent, a CI image), so it must never
# become the only way to run a check: keep every recipe a one-line call, with no logic in the justfile.
#
# The recipes after "the game" need your own dump; everything above them needs no game data at all.

set unstable
set lists
# just otherwise asks for sh on Windows; cmd.exe is always available there
set windows-shell := ["cmd.exe", "/c"]

py := env_var_or_default("PYTHON", "python")

# List every available recipe; bare just never runs a build or a check
@default:
    just --list

# ---- checks (no dump, no GPU): what a pull request's Testing section reports ----

# Every game-free check, each in its own process (CONTRIBUTING.md, Game-free checks)
@checks *args:
    {{ py }} -I -B tests/run_all.py {{ args }}

# Every game-free test, each in its own process (same as checks)
@test *args:
    {{ py }} -I -B tests/run_all.py {{ args }}

# The checks whose path contains the word: just check menu_upload
@check word *args:
    {{ py }} -I -B tests/run_all.py {{ args }} {{ word }}

# Fail instead of skipping the checks whose tool this PC lacks
@checks-strict *args:
    {{ py }} -I -B tests/run_all.py --strict {{ args }}

# One part of the checks as CI splits them, by tests/run_all_times.json: just checks-part 1 2
@checks-part k n *args:
    {{ py }} -I -B tests/run_all.py --shard {{ k }}/{{ n }} {{ args }}

# Write this run's slow checks to tests/run_all_times.json, so the parts stay even
@checks-times:
    {{ py }} -I -B tests/run_all.py --write-times

# ---- the repository's own rules ----

# The pipeline's build-time packages (lz4, numpy, capstone, unicorn, zstandard)
@deps:
    {{ py }} -m pip install -r requirements.txt

# Every third_party part against the tree-sha256 its PROVENANCE.md ends with
@third-party *args:
    {{ py }} -I scripts/check_third_party.py {{ args }}

# The guide's shared PNGs, and optionally their UI-source fingerprints
@guide-screenshots *args:
    {{ py }} -I -B scripts/check_guide_screenshots.py {{ args }}

# The Windows builder's zip, checked as Windows files (under Wine or with llvm-readobj)
@windows-files *args:
    {{ py }} -I scripts/check_windows_files.py {{ args }}

# A pull request's description against .forgejo/pull_request_template.md (what pr ready runs)
@pr-description *args:
    {{ py }} -I scripts/check_pr_description.py {{ args }}

# The workflows themselves, as CI lints them (actionlint 1.7.12 and .forgejo/actionlint.yaml); POSIX only
@actionlint:
    actionlint -color -config-file .forgejo/actionlint.yaml .forgejo/workflows/*.yml

# Format the justfile and lint the workflows; --check makes formatting read-only; POSIX only
@lint *args:
    just --fmt {{ args }} --unstable && actionlint -color -config-file .forgejo/actionlint.yaml .forgejo/workflows/*.yml

# ---- the team's server: one sign-in for git, the chat and test requests ----

# Sign in with Discord; the first time creates your account
@login:
    {{ py }} -I scripts/forge.py login

# Your fork and the forge-fork remote, so you can push
@fork:
    {{ py }} -I scripts/forge.py fork

# forge.py pr <create|update|status|view|ready|wip|comment|checkout|edit> ...
@pr *args:
    {{ py }} -I scripts/forge.py pr {{ args }}

# scripts/team_chat.py <read|post|status> ... (the team's Matrix room)
@chat *args:
    {{ py }} -I scripts/team_chat.py {{ args }}

# scripts/test_requests.py <list|show|claim|renew|done|request> ... (a test on someone else's hardware)
@test-requests *args:
    {{ py }} -I scripts/test_requests.py {{ args }}

# ---- the game: your own dump, a build, a run ----

# A game folder from a dump: just build --nup /path/game.nup --out /games/Longshot
@build *args:
    {{ py }} -I nx2/make_game.py {{ prepend('"', append('"', args)) }}

# Check the dump and its version, building nothing
@check-dump nup:
    {{ py }} -I nx2/make_game.py --check --nup {{ nup }}

# The standalone development build (work/sa/build/longshot.exe)
@build-dev jobs="4":
    {{ py }} -I nx2/build.py --standalone --jobs {{ jobs }}

# A faster build for development, never for numbers (docs/development.md: RX_HOT_OPT=O1); POSIX only
@build-fast jobs="8":
    RX_HOT_OPT=O1 {{ py }} -I nx2/build.py --standalone --jobs {{ jobs }}

# The standalone build, running with screenshots and the flash detector (Windows)
@run *args:
    powershell -File scripts/run-vk.ps1 -Window {{ args }}

# Build once, then only what a change touches (docs/development.md, Testing a change against a base)
@packs *args:
    {{ py }} -I scripts/dev_packs.py {{ args }}

# A scripted run through the game's control bridge (docs/control.md)
@ctl *args:
    {{ py }} -I scripts/longshot_ctl.py {{ args }}

# ---- the Linux environment (Ubuntu 22.04; scripts/linux/docker.sh on another distribution) ----

# The AppImage's Python and packer; just linux-deps tools also builds the locked build tools
@linux-deps *args:
    scripts/linux/deps.sh {{ args }}

# The AppImage, in build-linux/
@linux-appimage:
    scripts/linux/appimage.sh

# Both of the above inside scripts/linux/Dockerfile: docker.sh [shell]
@linux-docker *args:
    scripts/linux/docker.sh {{ args }}
