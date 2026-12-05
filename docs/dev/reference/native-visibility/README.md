# Native visibility

The [box-against-view test](box-test/SPEC.md) checks whether a model's world box is visible through the view's culling
volume. The engine installs `visibility.boxTest` at the entry. The hook can return the Boolean directly. See the
[port notes](box-test/PORT.md) for what the callers read and how the hook compares with the lift.

## Provenance

The kit came from the November visibility work. The kit writer described the geometry, float operations and observable
result, and prepared an offline check against the game's routine. The November writer's session ID is absent from the
run ledger. Codex Astra session `01a24718-cce4-7e12-a12b-343e003b21f9` clarified the kit text after implementation.

Codex Astra session `01a24666-97ff-7fd0-b60c-92ea6b6d26ae` wrote the selected C kernel on December 5, 2026. The
[implementer's brief](box-test/BRIEF.md) gave it the [original spec](box-test/SPEC-as-given.md),
[original interface](box-test/INTERFACE-as-given.md), the header and feedback from the check. That session had access
only to the kit files and check output. The kernel is unchanged from the file that passed the independent gate.
The current [spec](box-test/SPEC.md) and [interface](box-test/INTERFACE.md) describe the same kernel and document the
hook's FPSR policy alongside the implementer's wording. The hook preserves the guest's FPSR and uses the kernel's
underflow report to identify calls to leave to the lift. Its header and C source are in
[`game/crates/visibility/kernels/`](../../../../game/crates/visibility/kernels/).

The independent kernel gate found zero mismatches in each of four builds on 20,000 cases per seed across four seeds.
Its Unicorn check runs locally against the developer's dump. The crate's unit tests use made-up inputs and a
stand-in host, including a deliberately flipped result that check mode detects.
