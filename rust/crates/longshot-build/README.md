# longshot-build

The builder's command: a player's own dump to a game folder. The Longshot Launcher runs `longshot-build build --json`;
a release ships this program as one self-contained file per platform, carrying the tree and the build tools it builds
with. It parses the command line and hands the work to `build-driver`.

## Main parts

- [`src/main.rs`](src/main.rs): the commands:

  ```
  longshot-build build --game <file.nup | dump folder> --out <folder> [options]
  longshot-build update <folder> [options]
  longshot-build check --game <file.nup | dump folder>
  longshot-build image | index | lift | compile ...        (developers: one stage at a time)
  longshot-build share <folder> [--out <dir>]              (the pipeline list's zip)
  longshot-build sources | perf-report | stamps
  ```

- [`build.rs`](build.rs): embeds the pack the file `LONGSHOT_SOURCES` names (made by `scripts/longshot_build.py
  sources`); a developer's build, with it unset, carries none and builds from `--root` or its checkout.

## Used by / uses

Used by nothing in the workspace (it is the program). Uses `build-driver`, `build-core` and `build-assets` (`share`).

## Rules it keeps

- **Its output is a launcher's contract**: with `--json`, stdout carries the versioned JSON Lines events and nothing
  else ([build-events.md](../../../docs/dev/reference/build-events.md)).
- **Exit status**: 0 done (`check`: the supported build), 1 stopped (the `error` event says why; `check`: another
  build), 2 a command line it does not take.
- A bug's panic, on any thread, is said as an `error` event and the process ends with status 1.
- No player's build runs Python.

## Tests

```
cargo test -p longshot-build
```

[`tests/panic.rs`](tests/panic.rs) runs the program's `panic-test` command (a debug build's, which panics on a worker
thread) and checks the `error` event and status 1. The stages are tested in their crates, and the build that
`longshot-build build` runs (`build_driver::build::build`) end to end in `synthetic-game`.

See [the build](../../../docs/dev/reference/build.md) (how to run it, its switches and its errors),
[one stage at a time](../../../docs/dev/reference/build.md#one-stage-at-a-time),
[what a release carries](../../../docs/dev/reference/builder.md#what-a-release-carries) and
[the events](../../../docs/dev/reference/build-events.md#the-events).
