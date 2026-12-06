# RenHDrum

RenHDrum is the HD Rumble and DualSense haptics core the game's fine haptics come from: it turns the console's own
vibration values (a low and a high band, an amplitude and a frequency each, per side) into the four-channel 48 kHz audio
a DualSense's voice coils play on a USB cable. Copyright (c) 2026 Three-Dola, MIT OR Apache-2.0 (`LICENSE-MIT`,
`LICENSE-APACHE`, `NOTICE`).

These are the files of <https://github.com/trzz1214/RenHDrum> at the **v0.7.2** tag (commit
`923d65c8559ba0e4ef14555c0b03b032430fe293`) that the library is built from, unmodified: `Cargo.toml`, `Cargo.lock` (no
dependency the library links; one build dependency, the `cc` crate, with the two it needs), `build.rs`, `src/`,
`include/renhdrum.h` (the C ABI `host/rumble_renhdrum.c` calls; `RENHDRUM_VERSION 0x000702`), the licences and the notice. Its tests, examples, documentation and integrations are left out, and so are the
repository's GPL-3.0-or-later parts (`integrations/brontide`, `integrations/recomp-c/reference`).

`vendor/opus/` (libopus 1.5.2, BSD 3-clause, which `build.rs` compiles for the DualSense's Bluetooth speaker) is left
out: the game already compiles the same release from `third_party/opus` (licence `third_party/opus/COPYING`), and its
link serves RenHDrum's encoder too.

upstream: https://github.com/trzz1214/RenHDrum/archive/refs/tags/v0.7.2.tar.gz
upstream-sha256: 81fd00e435e479a1795ff3979aae3b24143704c3e29c0b62283b5ebae22b6622
upstream-root: RenHDrum-0.7.2

**How it reaches the game.** `game/crates/renhdrum/Cargo.toml` builds `src/` into the game's Rust (`longshot-rs`, so
`liblongshot_rs.a`), with no build script: upstream's `Cargo.toml`, `Cargo.lock` and `build.rs` are kept for reference
and are not used. `host/rumble_renhdrum.c` calls its C ABI directly. A release carries it inside the game's prebuilt
Rust, so a player's PC compiles none of it.

**A newer RenHDrum.** Replace these files with the new tag's, change the commit and the three `upstream` lines, run
`python -I scripts/check_third_party.py --update renhdrum` and `--upstream renhdrum`, set the version in
`game/crates/renhdrum/Cargo.toml` (and add there any dependency its own gained), and check what
`host/rumble_renhdrum.c` binds against the new `include/renhdrum.h` (a new major version changes the ABI). If its
`vendor/opus` is a new libopus, `third_party/opus` moves to it first.

tree-sha256: 3847d3f9e34ae23c43a80b9f4dc4563d515d50fe28e2e8129d8344a637107141
