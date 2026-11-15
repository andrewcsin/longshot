# A justfile for the repository's commands

Status: implemented. This page records the case for `justfile` at the root, the file itself, how it stays honest, and
what it must not become. The rest of the repository's tooling gap is in
[developer-tooling.md](developer-tooling.md).

## The case

The commands exist and are documented; what does not exist is an index of them. The docs hold 285 `python -I ...`
invocations, `scripts/` has 32 Python files (plus the entry points in `nx2/` and `builder/`), each of which documents
its own command line in its docstring, and `ls scripts` gives them in no order at all. The closest thing to a map is the
Layout table in [`docs/development.md:1045`](development.md#layout), which says what each folder is for, not what to run.

A recipe list is that index. The index itself costs one new file and no new runtime code, and `just --list` turns the
repository into something a new contributor can read in one screen.

## The rules

- every recipe is one line and calls a script or a module the docs already name, with the arguments in the docs' order;
- no logic in the justfile: no conditionals, no defaults that change behaviour, and the one variable (`PYTHON`) exists
  only for a PC where the interpreter is not `python`;
- it is never the only path. Each recipe repeats the command the guide gives, so a contributor without `just` types it,
  and a guide that went stale is visible in the diff rather than hidden behind an alias;
- a recipe whose command line is not portable says so in one line instead of guessing at the shell: `build-fast` is
  POSIX only, and the guide's own PowerShell form stays in the guide.

`just` is not on every machine (a Windows tester, a Test Farm agent, a CI image) and uses `sh` on POSIX systems and
`cmd.exe /c` on Windows, which needs no separate `sh` installation. The shell boundary is why recipe logic stays in
scripts. `build` uses `just` 1.59.0's
opt-in list support to double-quote each argument, preserving whitespace and brackets. Its other generic passthroughs do
not preserve the caller's original argument quoting, and values containing double quotes or shell substitutions belong
in the plain documented command rather than any shell recipe.

## The file

```just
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
```

## What CI calls

The workflow-lint job installs pinned copies of `just` and actionlint and runs `just lint --check`, so its formatting and
lint failures reproduce locally. Other jobs keep their direct commands rather than each downloading `just`; their local
recipe equivalents are:

| Job | CI command | Local equivalent |
|---|---|---|
| [`ci.yml:163`](../.forgejo/workflows/ci.yml) | `python -I -B tests/run_all.py --strict --shard $SHARD` | `just checks-strict --shard "$SHARD"`, or with pytest, `just checks` |
| [`third-party.yml:30`](../.forgejo/workflows/third-party.yml) | `python3 -I scripts/check_third_party.py` | `just third-party` |
| [`guide-screenshots.yml:24`](../.forgejo/workflows/guide-screenshots.yml) | `python3 -I -B scripts/check_guide_screenshots.py --review-sources` | `just guide-screenshots --review-sources` |
| [`ci.yml`](../.forgejo/workflows/ci.yml), workflow lint | `PATH="$RUNNER_TEMP:$PATH" just lint --check` | `just lint --check` |

The steps around them in a job (the pinned headers, glslang, spirv-tools, the ccache wiring) stay CI-only: they are
setup, not commands.

## Keeping it honest

The one real risk is a second place that names commands. `just` 1.59.0 can print its manifest as JSON
(`just --dump --dump-format json`, where `recipes` is keyed by name), so a check in the corpus's own style holds it
down: `tests/test_justfile.py` reads the manifest and fails on a recipe whose command line no longer appears in
[`CONTRIBUTING.md`](../CONTRIBUTING.md) or [`docs/development.md`](development.md). Without that check, treat the
justfile as convenience and expect it to lag.

## Adopted shape

1. The block above is `justfile` at the root, formatted by `just --fmt --unstable`.
2. [`CONTRIBUTING.md`](../CONTRIBUTING.md) (Get started) presents `just --list` as a convenience and keeps the plain
   commands as the documented form.
3. `tests/test_justfile.py` holds the block, the recipe list and the documented commands together. The workflow-lint CI
   job uses `just lint --check`; every other CI job keeps its direct command, so `just` stays optional elsewhere.
4. No dependency file, install step or script change. The invoked scripts all contain real argument handling, safety
   guards, packaging or build logic, so none is a reasonable recipe to inline.

## What it must not become

- a task with logic of its own: a build script with a justfile interface is a build script to debug twice;
- the only documented way to run something: a contributor without `just` is not a second-class one, and a Test Farm agent
  runs the scripts directly;
- a hiding place for a command the docs stopped mentioning. If a recipe has no line in the docs, the docs lost it.

## Verification

Run against this checkout with `just 1.59.0`:

- `just` and `just --list` — the same 29 recipes, each with its one-line description; bare `just` runs only the listing recipe;
- `--dry-run` on the recipes that take arguments (`check`, `build`, `build-fast`, `checks-part`, `ctl`, `actionlint`) —
  each expands to the command the docs give;
- `just check alt_enter` run for real — 1 passed;
- the block above extracted from this page and parsed again, so the copy in the doc is the copy that was tested.
