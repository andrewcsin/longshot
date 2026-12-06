# Native visibility

The [box-against-view test](box-test/SPEC.md) checks whether a model's world box is visible through the view's culling
volume. The native hook is [unwired](../../../../game/crates/visibility/README.md): this is reference material, and the game
never runs it. The [port notes](box-test/PORT.md)
describe what the callers read and how the offline hook compares with the lift.

## Provenance

The kit came from the November visibility work. The kit writer described the geometry, float operations and observable
result, and prepared an offline check against the game's routine. The November writer's session ID is absent from the
run ledger. Codex Astra session `01a24718-cce4-7e12-a12b-343e003b21f9` clarified the kit text. The [first brief](box-test/BRIEF.md),
[first spec](box-test/SPEC-as-given.md), and [first interface](box-test/INTERFACE-as-given.md) record what Codex Astra
session `01a24666-97ff-7fd0-b60c-92ea6b6d26ae` received for the earlier kernel.

The kit was amended to require a decline at the flush-to-zero rounding boundary. Codex Sol session
`01a2484d-35b4-7ad3-a580-604fe32c5e3c` wrote the current C kernel on December 5, 2026. The separate session received
the [fresh brief](box-test/BRIEF-fresh.md), [amended spec](box-test/SPEC-as-given-fresh.md),
[amended interface](box-test/INTERFACE-as-given-fresh.md), the header and feedback from the check. It worked from the
kit and check output. The kernel is unchanged from the file that passed the independent gate. The current
[spec](box-test/SPEC.md) and [interface](box-test/INTERFACE.md) also document the hook's FPSR policy. The kernel's
`VIS_BOX_BOUNDARY` decline leaves those calls to the lift. Its header and C source are in
[`game/crates/visibility/kernels/`](../../../../game/crates/visibility/kernels/).

The independent kernel gate found zero mismatches in each of four builds on 20,000 cases per seed across four seeds.
Its Unicorn check runs locally against the developer's dump. `HARNESS.md`, which the spec and the interface name,
describes that local check and stays with the kit, outside this repository. The crate's unit tests use made-up inputs and a
stand-in host, including a deliberately flipped result that check mode detects.
