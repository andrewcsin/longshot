# Physics glue hooks

The [reference](../../../docs/dev/reference/native-glue/README.md) describes the behavioral kits and the
provenance of the kernels. The engine installs each piece from `GROUPS` in `src/lib.rs`.

- `HOS_NATIVE_GLUE=0` leaves the sites dormant and runs the lift.
- The default runs each kernel on calls it can answer exactly. HOS_AB can toggle this path between calls.
- `HOS_NATIVE_GLUE=check` runs both implementations and keeps the lifted result. It logs the first mismatch
  at each entry and counts all mismatches. The shutdown summary includes calls answered and declines by reason.

The builder refuses an ExeFS patch that touches a site's point, signature or guards. A patch elsewhere in a
replaced routine can still apply. Its instructions run for lifted calls and are bypassed when the native
kernel answers. Set `HOS_NATIVE_GLUE=0` to run such a patch for every call.
