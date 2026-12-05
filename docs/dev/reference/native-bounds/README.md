# Native model bounds

Three entry hooks compute a model's bounds from the same inputs as the translated routines. Each routine returns through memory. The hooks leave the guest registers and FPSR as they arrived. The model box includes the work of putting a mesh box under a matrix. The standalone matrix routine still runs translated.

| Site | Output | Provenance |
|---|---|---|
| `bounds.modelBox` | Six binary32 coordinates | The speed pass used the November behavioural kit and its independently implemented starting kernel. Codex session `01a246c4-556b-77e2-9ada-0867616d18c7` wrote the shipped kernel. [Spec](box/SPEC.md) Â· [Interface](box/INTERFACE.md) Â· [Speed-pass brief](box/BRIEF.md) |
| `bounds.boundingSphere` | A centre and radius. A whole replacement also copies the record's twelve trailing bytes from the caller's stack. A missing record is a completed no-op. | Opus session `p1-kit-bsphere` wrote the kit. Codex session `01a246df-19e3-7661-8cd0-3e22e1782c15` implemented it. NotRexed's Hookshot and Sacrappy's HeyListen had an earlier native version. [Spec](bsphere/SPEC.md) Â· [Interface](bsphere/INTERFACE.md) Â· [Brief](bsphere/BRIEF.md) |
| `bounds.sphereMerge` | A containing sphere copied whole, or a merged centre and radius. Overlapping records retain the routine's copy order. | Separate kit-writing and implementation sessions in November. The surviving work notes identify the bounds session by name. Individual session IDs for that run and for the original model-box kit are unavailable. [Spec](sphere/SPEC.md) Â· [Interface](sphere/INTERFACE.md) Â· [Brief](sphere/BRIEF.md) |

The implementers received behavioural kits and pass/fail feedback. The speed-pass brief also supplied the spec-written model-box kernel. Checks against a developer's own dump stay local. The repository tests use synthetic inputs and the stand-in host.

## Callers and checks

The two sphere routines each have eight direct calls in four functions. No caller consumes a scratch value or the condition flags produced by either routine. On paths that carry the first argument through a caller's own return, the hook preserves it. The model-box caller uses its output box. Other virtual calls at the same slot that consume a scalar result have a different interface.

`HOS_NATIVE_BOUNDS=0` leaves every callback uninstalled. The default enables the three entry hooks. A decline leaves the original inputs in place and resumes translation. `check` computes a private answer and runs the translated function on the real context. It compares the destination bytes, the callee-saved registers and FPSR, logs each difference, and keeps the translated answer. The A/B reader can switch the native path off between calls. The final counters include workers that exited before shutdown.

Each call uses the guest FPCR with FZ in either state. As with cloth, the lift leaves cumulative FPSR flags unchanged. Where the model-box interface takes incoming flags, the hook supplies all cumulative flags already set. The sphere kernels have no status result.

The offline Rust-callback proof uses the kit generators and Unicorn, including partially overlapping sphere records and 64-bit guest addresses. It compares the full observable result for answered calls and checks the original state on declines. Run `cargo test -p bounds` for the game-free hook and planted-fault tests, and `cargo test -p sites` for table ownership.
