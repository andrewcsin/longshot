# image

The game's image as the lift reads it: every module at the address Eden loads it to, from the image's base up. It
loads what `image-build` writes in the work folder (`image.bin`, the memory; `image.json`, its modules, segments,
exports and HLE hooks) and gives the lift's crates the words and data at an address.

## Main parts

All of it is [`src/lib.rs`](src/lib.rs):

- `Image`: `Image::load(dir)` reads `image.bin` and `image.json`; `Image::new` and `with_tables` build one in memory (the
  tests'); `word`, `insn`, `u64`, `read` read at an address; `in_code`, `code`, `modules`, `module`, `hooks`,
  `exports`, `inits`, `base`, `end` say what is where.
- `Module` and `Segment`: a module's name, its segments and its `.text` (`Module::text`).
- `Hook`: an address the image binds to the host (an HLE function).
- `Error`: a file that does not read, or a layout that does not hold.

## Used by / uses

Used by `cfg`, `sites`, `edits`, `lift` and `longshot-builder` (and `image-build`'s tests, which load what it writes).
Uses serde, serde_json and thiserror.

## Rules it keeps

- Instructions are read from here, and only from code: an address is code when it is 4-aligned and inside a module's
  `.text`. `insn` gives nothing for any other address.
- A read outside the memory is `None`, never a panic. Modules are kept in address order; code outside the memory, or
  a segment that runs past 2^64, is refused when an image is made (`Error::Layout`).
- It is in the lifter's key (`lift/key_crates.rs`): a change here is a new lift.

## Tests

```
cargo test -p image
```

On images made in memory: code and words read back, code outside the memory and ranges past the address space are
refused, modules come in address order.

See [the parts](../../../docs/dev/reference/builder.md#the-parts) and
[the stores and the work folder](../../../docs/dev/reference/builder.md#the-stores-and-the-work-folder) (`image/`).
