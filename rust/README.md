# rust/: the builder

Longshot's builder: `longshot-build`, which turns a player's own dump into a game folder, and `longshot-lift`, the
lifter's own command for developers. Its crates are listed, and how it works is written, in
[docs/dev/reference/builder.md](../docs/dev/reference/builder.md); how to run it, its switches, its times and its errors
in [docs/dev/reference/build.md](../docs/dev/reference/build.md); what it tells a launcher in
[docs/dev/reference/build-events.md](../docs/dev/reference/build-events.md).

```
cargo build --release                  # target/release/longshot-build, longshot-lift
```

Its checks: [building and checking the builder](../docs/dev/reference/builder.md#building-and-checking-the-builder).

Nothing in `rust/` holds or is made from the game.
