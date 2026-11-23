# image-build

The game's image, built once at build time from its code modules: laid out where the emulator (Eden) loads them, the
mods' ExeFS patches written into main, every relocation applied and every symbol import bound. It is the end of the
read stage: it takes the exefs (through `game-files`) and writes `image.bin` and `image.json`, which the lift reads
(through `image`) and the game loads whole at run time.

## Main parts

All of it is [`src/lib.rs`](src/lib.rs):

- `build_from_exefs(exefs, patch files, &Options) -> Image`: the whole build.
- `Options` (the ASLR offset, whether rtld takes room for program arguments, the HLE set the host implements),
  `Image` (the memory and its metadata), `Placed` (a module where it is loaded).
- `eden_size` (a module's size as Eden's loader takes it), `c_ident`, and the layout's constants: `CODE_39BIT` (the
  code base before the ASLR offset), `TRAMP_BASE` (the unresolved imports' trampolines), `ARGS_SIZE`.

## Used by / uses

Used by `build-driver` (its read stage). Uses `build-core` and `game-files`; its tests use `image` and serde_json.

## Rules it keeps

- **Eden's layout**: the modules (rtld, main, subsdk0..9, sdk, those the exefs has) back to back from the code base
  plus the ASLR offset, each taking its `.data` end plus its bss, page aligned; rtld more when program arguments are
  set.
- Symbols resolve in that order, the first definition winning. A symbol of the HLE set a module defines is hooked at
  its definition; an undefined weak one is 0 unless it is in the set; any other unresolved symbol binds to a
  trampoline, so a call to it stops with its name instead of jumping to 0.
- Relocations: RELATIVE and RELR, ABS64, GLOB_DAT, JUMP_SLOT. Any other type stops the build.
- Patches go into main before it is relocated, as emulators apply them before the dynamic linker. A change of the
  image's data alone (a data-only patch) needs no compile: only `image.bin` is written again.
- The image is made from the dump: it never leaves the PC.

## Tests

```
cargo test -p image-build
```

The modules laid out, relocated and bound on synthetic modules; HLE changing a weak import and an ASLR offset moving
everything; `image.json` written as the Python builder wrote it. `cargo run --release -p image-build --example image --
<exefs> <out dir> [--like <old image.json>]` makes the image of an exefs for a parity check.

See [a build](../../../docs/dev/reference/builder.md#a-build) (step 2, read), [the game folder](../../../docs/dev/reference/builder.md#the-game-folder)
(`image.bin`) and [ExeFS patch mods](../../../docs/dev/reference/hooks.md#exefs-patch-mods).
