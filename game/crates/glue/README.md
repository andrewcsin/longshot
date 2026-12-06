# Physics glue hooks

The [reference](../../../docs/dev/reference/native-glue/README.md) describes the behavioral kits and the
provenance of the kernels. The engine installs each piece from `GROUPS` in `src/lib.rs`.
The three geometry pieces are enabled. Damping installs no callbacks while its stack-residue finding
is open. The group stays buildable for offline tests.

- `HOS_NATIVE_GLUE=0` leaves the sites dormant and runs the lift.
- The default runs each kernel on calls it can answer exactly. HOS_AB can toggle this path between calls.
- `HOS_NATIVE_GLUE=check` runs both implementations and keeps the lifted result. It logs the first mismatch
  at each entry and counts all mismatches. The shutdown summary includes calls answered and declines by reason.

The builder refuses an ExeFS patch that touches a site's point, jump target, signature or guards. A patch elsewhere in a
replaced routine can still apply. Its instructions run when the lift reaches them. Set `HOS_NATIVE_GLUE=0` when a patch
needs every call to run.
