# Starting as a Longshot developer

From a fresh clone to your first pull request, in order. Each step links to the page that has the detail; this one
only puts them in order. **The rule with no exceptions applies throughout: no game files, keys or anything made from
them leave your PC** ([CONTRIBUTING.md](../CONTRIBUTING.md#the-rule-with-no-exceptions)).

## 1. Clone and run the setup

```
git clone --depth 1 https://git.magicbean.dev/MagicBeanDev/Longshot.git
cd Longshot
python -I scripts/dev_setup.py
```

`dev_setup.py` checks each step below, says what is missing, and offers to do it; it installs nothing without
asking. `--check` only reports (and changes nothing), `--yes` does every missing step, `--skip graphify,checks`
leaves steps out. Run it again at any time: what is done shows `ok`.

| Step | What it checks | Where the detail is |
|---|---|---|
| `python` | Python 3.10+ and `requirements.txt`'s packages | [CONTRIBUTING.md](../CONTRIBUTING.md#development-setup) |
| `hooks` | the pre-commit and commit-msg hooks (`mise run setup`) | [CONTRIBUTING.md](../CONTRIBUTING.md#development-setup) |
| `compiler` | llvm-mingw on Windows, clang and lld on Linux | [CONTRIBUTING.md](../CONTRIBUTING.md#development-setup) |
| `headers` | the Vulkan headers some checks compile against (`mise run deps` on Linux; skipped without them, not failed) | [development.md](development.md#use) |
| `tooling` | [MagicBeanDev/Tooling](https://git.magicbean.dev/MagicBeanDev/Tooling) cloned beside this checkout: `forge.py`, the team chat and the sign-in | [AGENTS.md](../AGENTS.md#first-the-teams-tooling) |
| `signin` | the team's one sign-in with Discord: git.magicbean.dev and the team chat | [Tooling's forge.md](https://git.magicbean.dev/MagicBeanDev/Tooling/src/branch/main/docs/forge.md) |
| `fork` | your fork and its remote `forge-fork`, where your branches go | [Tooling's forge.md](https://git.magicbean.dev/MagicBeanDev/Tooling/src/branch/main/docs/forge.md#set-up-pushing) |
| `graphify` | the code graph (below) | this page |
| `checks` | `python -I -B tests/run_all.py`, the game-free checks | [AGENTS.md](../AGENTS.md#make-the-change) |

A check that fails on your PC may fail on `main` too: run the same check on a clean `main` before you look for the
cause in your setup.

To build and play the game you also need your own dump and a first build:
[CONTRIBUTING.md](../CONTRIBUTING.md#development-setup).

## 2. The code graph (graphify)

[graphify](https://github.com/Graphify-Labs/graphify) (PyPI `graphifyy`, Apache-2.0) builds a graph of the code's
functions, classes and files and how they call and include each other. It answers what grep answers badly, for you
and for an agent:

```
graphify explain "ini_path()"                       what calls it, what it calls
graphify path "menu_init()" "game_module_path()"    how one reaches the other
graphify affected "gpu/vk/vk_menu.cpp"              what a change there touches
graphify query "pipeline cache" --budget 1500       the code around a subject
graphify god-nodes                                  the most connected code: the hubs
```

A name in several files (`save()`) lists them with their ids: ask again with the id. `graphify-out/graph.html` shows
the graph in a browser.

- **It reads the code only, on your PC.** `graphify update` parses the source (no LLM, no network), and git hooks
  rebuild it after each commit, checkout and merge.
- **It never reads the game.** [.graphifyignore](../.graphifyignore) leaves out everything `.gitignore` lists as the
  game's (`work/`, `romfs/`, `*.nso`, ...), as well as `third_party/` and the generated shader headers;
  `tests/test_dev_setup.py` keeps the two lists the same. Don't build a graph with the ignore file changed or
  bypassed, and don't give graphify an LLM key for `extract` or `label` on this repository.
- **It stays on your PC.** `graphify-out/` is in `.gitignore`. It is only code, but share the branch, not the graph:
  anyone can build their own in a minute.
- It is static structure: it misses data flow, function pointers and the GPU replay's tables. Confirm in the source
  before you edit or report something.

## 3. Pick something and claim it

- The open work, scored and sorted, is in [worklist.md](worklist.md): take from the top what fits your hardware.
  How to weigh it is in [workflow.md](workflow.md).
- **Read before claiming** (`python -I ../Tooling/scripts/team_chat.py read`) so two people don't fix the same thing,
  then post the claim. The team chat is the Matrix room `#agent-updates:magicbean.dev`, mirrored to Discord
  `#dev-agents` ([the team-updates skill](https://git.magicbean.dev/MagicBeanDev/Tooling/src/branch/main/skills/team-updates/SKILL.md)).

## 4. Make the change, and test it against a base

- What trips people up (checks that read the source, the renderer's versioned interface, generated files, two
  platforms) is in [AGENTS.md](../AGENTS.md#make-the-change).
- **Test in the game without a new full build:** `scripts/dev_packs.py` builds `main` once as a base, then each change
  as a small pack over it, in seconds for a renderer change
  ([development.md](development.md#testing-a-change-against-a-base)). Bases, packs and runtimes are built from the
  game: they never leave your PC. Builds and game runs go through the PC's job queue
  ([development.md](development.md#sharing-a-pc-the-job-queue)) when others share it.

## 5. Open the pull request

```
git push forge-fork <branch>
python -I ../Tooling/scripts/forge.py pr create <branch> --title "fix(vk): ..." --body-file <file>    opens as WIP
python -I ../Tooling/scripts/forge.py pr ready <n>                                          once tested and measured
```

The title is a Conventional Commit, the description follows the template and opens with why the PR is needed, and a
PR stays work in progress until it is tested and measured ([Tooling's forge.md](https://git.magicbean.dev/MagicBeanDev/Tooling/src/branch/main/docs/forge.md),
[CONTRIBUTING.md](../CONTRIBUTING.md#commits-and-pull-requests)).

## 6. Testing on hardware you don't have

A PR that needs a run on another GPU maker, OS, VRAM size or a Steam Deck asks the Test Farm on the pull request:
`@Beanstalk <what to test, in words>` (a BigBean approves it). How it works:
[Beanstalk's How it works](https://beanstalk.magicbean.dev/how).

## With an AI agent

Cursor and Claude Code read [AGENTS.md](../AGENTS.md), Longshot's skills in `.claude/skills/` (prior-work,
fix-with-test, measure) and the team's in Tooling (the Claude Code plugin `magicbean`). With the code graph built, an
agent can use `graphify query`, `explain`, `path` and `affected` to find its way before it reads widely.
