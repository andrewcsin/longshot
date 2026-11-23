# longshot-lift

The lifter's own command, for developers: the lift and its parts run alone, over a work folder's image, without the
rest of a build. Players never run it (`longshot-build lift --work <dir>` is the lift as a build runs it).

## Main parts

- [`src/main.rs`](src/main.rs): the usage (`longshot-lift` with no arguments prints it) and `decode <hex word> ...`,
  each word as the decoder sees it.
- [`src/discover.rs`](src/discover.rs): `discover --image <dir>`: the image's discovery, its counts and time.
- [`src/sites_cmd.rs`](src/sites_cmd.rs): `sites --image <dir> --tables <host/game>`: the build's hook sites read,
  resolved and placed over the image's discovery, a line each; exit 1 naming a site that does not resolve or fit.
- [`src/lift_cmd.rs`](src/lift_cmd.rs): `lift`: the whole lift, from the image to gen/ (`lift::whole`), with its
  switches: `--profile-generate`, `--profile`, the IR's (`--no-polls`, `--no-mark-bitmap`, `--sync-all-at-calls`,
  `--reg-calls`, `--mark-each`, `--no-simplify`), the units' costs, `--jobs`, `--store`, `--force`, `--json`. It writes
  the units' texts.
- [`src/profile_cmd.rs`](src/profile_cmd.rs): `profile --map <profile_map.txt> --raw <counts> ... [--into <profile>]
  --out <profile>`: a run's raw counts made a guest profile.
- [`src/words.rs`](src/words.rs): `words --in <file> --pc <hex> --out <file.ll> --list <file> [--count-checks]`: each
  word as a function of its own, for `tests/test_lifter_semantics.py`.

## Used by / uses

Used by nothing in the workspace (it is a program); `tests/test_lifter_semantics.py` runs `words`. Uses `a64`,
`build-core`, `cfg`, `edits`, `image`, `lift`, `llvm`, `mir`, `passes`, `plan`, `profile` and `sites`.

## Rules it keeps

- It runs the same code a build does (`lift::whole`, `cfg`, `sites`), so what it finds is what a build finds; `sites`
  stops where the lift would.
- Its inputs and outputs (an image, gen/, a profile's raw counts) are made from the game: they stay on the PC. A guest
  profile it writes holds addresses, hashes and counts only.

## Tests

It has no tests of its own: what it runs is tested in its crates. `tests/test_lifter_semantics.py` exercises `words`;
on a work folder, `longshot-lift discover` and `longshot-lift sites` are checks that need the player's dump
([run the checks](../../../docs/dev/developing.md#run-the-checks)).

See [the whole lift](../../../docs/dev/reference/builder.md#the-whole-lift),
[record the guest profile](../../../docs/dev/reference/build.md#record-the-guest-profile) and
[building and checking the builder](../../../docs/dev/reference/builder.md#building-and-checking-the-builder).
