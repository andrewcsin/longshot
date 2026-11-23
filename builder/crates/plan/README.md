# plan

The lift plan: what discovery (`cfg`) decided about the game's code, which the function builder (`lift`) and the
hook sites (`sites`) build from. It is plain data, made by `cfg::discover` and read by the later steps of the lift.

## Main parts

All of it is [`src/lib.rs`](src/lib.rs):

- `Plan`: the image it was found in, the code ranges, the entries, the host's hooks, the `functions` by entry, the
  `jump_tables` by BR address, the `plt` stubs, the `setjmp_owners` and the devirtualised calls (`devirt`).
  `Plan::callee` follows PLT stubs to the function they jump to; `holders` and `function_at` say which functions hold
  an address.
- `Function`: an entry's instructions as runs of consecutive addresses (`runs`) and its labels, the branch targets
  inside it. `Function::from_pcs` makes the runs; `pcs`, `contains`, `len` read them.
- `Plt`: a stub's target and the GOT slot it reads.

## Used by / uses

Used by `cfg` (which makes it), `sites`, `edits`, `lift` and `longshot-builder`. Uses thiserror.

## Rules it keeps

- A function is an entry and every instruction reachable from it without crossing another entry (a64-kit's model).
  Code two functions share is in both.
- It is in the lifter's key (`lift/key_crates.rs`): a change here is a new lift.

## Tests

```
cargo test -p plan
```

`from_pcs` makes the runs from scattered addresses; an address belongs to the function that holds it.

See [the parts](../../../docs/dev/reference/builder.md#the-parts) and
[the whole lift](../../../docs/dev/reference/builder.md#the-whole-lift) (discovery, its first step).
