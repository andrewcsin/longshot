# Interface for the whole model pass

Implement `int anim_model_pass(const AnimPassCall *call, uint32_t *run_count, int *reason)` in one C file named `anim_pass.c`. The header is `anim_pass.h`; its three included headers declare functions supplied by the checker and by the hook. The translation returns no application value. A native return of 1 means the complete pass is ready to publish with reason `ANIM_PASS_DONE`, its writes listed in `call->runs` (`*run_count` runs). Return 0 with a nonzero reason to discard the entire proposal and run the translated pass.

Use GNU C11 for x86-64. The two builds use `-O2 -ffp-contract=off -fno-strict-aliasing`, with either plain x86-64 or x86-64-v3. Do not contract separately rounded operations. The frame can be evaluated by several independent worker threads at once. Keep temporary storage local to the invocation (the call's `store`, the stack) or save and restore any thread-local binding needed to pass a resolver to a library function.

## The shape: fetch in bulk, compute privately, return a list

A request to the caller is a crossing to the host and costs several nanoseconds in production. The interface is built so that a pass needs **a few dozen crossings, not thousands**: the kernel asks for memory in whole spans (a page, an array), keeps its own copy of what it changes, sees its own changes through its own bookkeeping, and returns the bytes it writes as one list that the caller checks and publishes after the return. Nothing the kernel does before it returns can reach the game.

| Field | Meaning |
|---|---|
| `model`, `bindings` | Guest addresses of the model and its binding source. They can be the same. |
| `passes` | Unsigned mask. Its three low bits request primary groups, secondary bindings and materials, respectively. |
| `fz` | One for flush-to-zero, zero otherwise. The caller has checked round-to-nearest, default NaN disabled, exceptions masked and other arithmetic controls in their supported state. |
| `library` | The immutable host description of guest library cells and supported callable identities, detailed below. |
| `view(at, n)` | Read only: a host pointer to the guest bytes `[at, at + n)` **as they were when the call began**, contiguous, valid until the call returns. NULL means the caller cannot supply the whole span (unmapped, in a guest stack, out of the window). It never shows the kernel's own writes. Each request is one crossing. |
| `image`, `image_base`, `image_bytes` | The game image `[image_base, image_base + image_bytes)`, readable in place at `image + (address - image_base)` without a request: the library cells, method tables and coefficient tables live there. The kernel never writes it. |
| `store` | `ANIM_PASS_STORE_BYTES` (1 MiB) of private storage, 4096-aligned, contents undefined at entry, the kernel's alone for this call. The bytes of the answer's runs live here. |
| `runs` | Room for `ANIM_PASS_MAX_RUNS` (8192) runs, filled by the kernel on an answer. |

Never cast a guest address to a host pointer. Keep scalar loads and stores valid at unaligned addresses. Ask for nonempty spans of known size. A pointer `view` returned may cover live guest memory served in place: read it, never write it, and do not hold it as a copy of something the kernel later changes.

## Reads: views in bulk, under the page rule

On an answered call, every span `view` returns must lie on 4 KiB guest pages that the pass **reads or writes** on that call (outside the image, which is always readable). A view may cover bytes the pass skips: what matters is the pages it touches, never the bytes. So:

- **A whole page is a valid view** whenever the pass reads or writes any byte of it on that call. A pass touches a few dozen pages, so a kernel that views each page at most once makes a few dozen views.
- **A span across pages** (an array, a record that straddles a boundary) is valid when every page it touches is one the pass reads or writes. A wide span over an array is safe only when the pass reads each of its pages: where a whole page of an array holds only records the pass skips on that call (results of suppressed bones, records past the last one the pass visits, outputs no result names), split the span there or view page by page.
- **A page the pass only writes** may be viewed (for example, to start a private copy of it): the read rule counts it with the pages the pass reads.
- Data the pass reaches through pointers it reads (keys, tables, curve headers) are read by the pass only when it follows those pointers on that call: view their pages when you follow them, not ahead.

The caller cannot know in advance which pages the routine reads; the kernel does, from the specification. Where it cannot be sure a page will be read, it views no wider than the bytes it is about to read.

## The kernel sees its own writes

`view` always shows entry bytes. Later layers, later bones and the bone matrices must see earlier changes of the same pass (SPEC.md, "Entry decision and publication"): keep a private copy of whatever the pass changes, in `store` or on the stack, and read from the copy once a byte has been written. How the kernel keeps it, and how it knows at the end which bytes it wrote, is its own choice.

## Writes: the run list

On an answer, `call->runs[0 .. *run_count)` lists **exactly the bytes the pass writes on that call**, with their final values:

- each run is a guest address, a length of at least 1 and a pointer to its bytes inside `store`;
- runs are disjoint (adjacent runs are allowed; the order is free);
- every byte the pass stores is in some run, also when the stored value equals the old one (a store of an unchanged value is still a write of the pass); no byte the pass does not store is in any run, not even with its old value: on the game's worker threads a same-value write can undo another thread's change.

So the list follows the pass's stores, not the bytes that changed: a field the pass rewrites with its own value is listed; padding between written fields, bytes of a record the pass skips and output bytes the pass leaves alone are not. A run never crosses a gap of unwritten bytes. Appending to the list is the kernel's own code, not a request. More than `ANIM_PASS_MAX_RUNS` runs, or a private copy that does not fit `store`, is a decline (`ANIM_PASS_ROOM`).

The caller validates the whole list before it publishes anything (every run inside the guest window, outside the image and the guest stacks, writable, its bytes inside `store`) and then copies the runs to the guest. A list that fails validation publishes nothing and runs the translated pass, like a decline. A decline (return 0) publishes nothing.

The check compares both on every answered call: the union of the runs against the bytes the routine stores, byte for byte, both ways (`write set`, which also fails overlapping runs and runs the caller cannot publish), and the pages of the views against the pages the routine reads or writes (`read pages`). A difference fails the case like a wrong value.

Private storage and the run list must be sufficient for an ordinary 256-bone model and at least 512 active layer occurrences when their ranges can be supplied. The supported traversal limits are 512 groups, 512 requested secondary or material records, 256 clip results, 256 pose bones, and direct scatter indices below 256. A call may decline when a primary ID in a multilayer list is 512 or larger. Check the disjointness of simultaneously interpreted typed allocations. A call needing more than 128 such ranges may decline. Exact sharing of a typed allocation in the same role (including shared clips, mappings and repeated destinations) is meaningful; a partial overlap or incompatible role can decline. A single absent mapping or missing page at the far end of a span must decline.

## Library descriptors

The fields ending in `_cell`, and each `rotation_cells` element, name guest locations holding one current 64-bit value. Read the appropriate cell when its meaning is needed (in the image, in place). The callable fields are identities for comparisons, never native or guest function pointers to invoke. The up-to-date dispatch identity is a condition of acceptance. A patched or replaced operation is translated.

- `ready_cell` holds the ready-byte address. `primary_class_cell` holds the primary class-query method identity.
- `sample_table_cell` and `blend_table_cell` point to the sampling and blending method tables. `rotation_cells` directly hold the three candidate rotation-row method identities. Selection and byte strides are specified in the whole-pass sections.
- `sine_table_cell` holds the address of the 256-entry sine/cosine table. `sine_polynomial_cell` and `cosine_polynomial_cell` hold the addresses of five binary32 coefficients each. Read data from the guest.
- `sample_if_changed`, `sample_cached`, `rotation_rows`, `blend_angles` and `blend_quaternions` are the recognized method identities. A case requiring any other method takes a whole-entry decline.
- `curves` describes the curve search and evaluator tables. The four table fields are guest cells holding table addresses. The other fields identify the three key-search methods and the nine cubic, linear and step evaluators. See Appendix A for the accepted dispatch combinations.

## Calling the supplied operations

The supplied operations make no crossing of their own. The blends and the rotation rows take host pointers: hand them spans the kernel already holds. The curve and bone-matrix operations take a resolver: hand them **the kernel's own resolver**, a function of the kernel that answers from the views and private copies it holds (viewing a page on its first use, under the page rule), so that they read the pass's current state, including its own earlier writes. Those resolvers have no context argument: bind the call's state in a thread-local for the duration of the operation and restore it after. A resolver must return NULL rather than unwind; the operation then declines.

The kernel may instead compute any of these steps itself from Appendices A to C, with the same results; the check compares results, not calls.

| Operation | Inputs, outputs and declines |
|---|---|
| `anim_bone_curves` | Supply the kernel's resolver, library curve descriptor, guest header/result/cache addresses, frame and a private plan. On success the plan describes each changed cache record and each output offset and value. Apply them in curve order to the private pass. The plan's `changed` flag says whether a record's bytes differ, not which bytes the pass stores: the pass stores the record fields listed in Appendix A, section 5.5, also when their values are unchanged, and no other byte of the record. No output from a failed plan is valid. The operation declines unsupported curve forms, dispatch or conversions, invalid indices and spans, unsafe overlap, unsupported arithmetic values and builds without fused arithmetic. The curve appendix gives exact criteria. |
| `anim_blend_euler`, `anim_blend_quat` | Supply a readable 48-byte result, an editable 80-byte accumulator (private), the 4096-byte guest table when needed, and the float layer weight. The three ranges used by the operation must be disjoint. Success updates only the first 72 accumulator bytes; the pass writes all 72 of them. The quaternion form can take the angle route depending on the result flags. A zero return rejects the whole pass, including the numeric class, overflow of the angle conversion or a build without the necessary arithmetic. |
| `anim_rot_rows` | Supply the 48-byte result, a writable 48-byte row destination (private), and the two readable 20-byte coefficient arrays for the angle path. The quaternion path ignores the coefficient pointers. The three rows use the entry values of the inputs, with the exact order in Appendix B. A decline has no row output. |
| `anim_bone_matrices` | Supply the guest pose and output-base addresses, the flush bit, the kernel's resolver and a writable-range predicate. Give it a separate byte buffer of at least 96 times the pose count. It copies old output bytes that survive, including every skipped record. Upon success its returned span holds the new bytes of every output record, including the bytes the pass does not write (each record's +0x04 to +0x0f and every skipped record, Appendix C); list from it only the bytes the pass writes. Its writable-range predicate is a question the kernel answers itself (the caller validates the list later). Missing mappings, forbidden output, overlap, insufficient room, unsupported values and a build without the fused cross products can decline. Zero bones require no output span. |

Any nested failure discards the *entire model pass*, even when earlier calls succeeded. An ordinary current frame, repeated mapping, signed zero, empty pass or skipped record is still a valid case. The plain build can answer paths that need none of its unavailable operations.

## Reasons and status

| Reason | Condition |
|---|---|
| `ANIM_PASS_RANGE` | Unavailable complete view, unrepresentable range, a write into the image, or data in the guest stack. |
| `ANIM_PASS_ALIAS` | Incompatible typed ranges, an output outside its containing record, or a blend destination outside the pose. |
| `ANIM_PASS_ROOM` | Counts, private range inventory, private storage or the run list exceed the supported capacity. A resolver allocation failure can also appear as range. |
| `ANIM_PASS_INITIALIZATION` | A required class initialization has not finished. |
| `ANIM_PASS_CALLBACK` | An observer, unknown dispatch target, alternate sampler for an active bone, pending operation, or nonempty secondary/material target needs the translation. |
| `ANIM_PASS_BINDING` | A primary layer needs rebinding. |
| `ANIM_PASS_MODE` | Unsupported rotation selector, paired mode, multiplicative blending, pose conversion or float control. |
| `ANIM_PASS_VALUE` | A value or intermediate fails an arithmetic/leaf admission rule, including the required flush boundary. A library operation with a single failure result may combine unsupported forms or input spans under this reason. |
| `ANIM_PASS_BUILD` | The selected build cannot answer the required arithmetic operation. |

When several tests fail, any applicable reason suffices. There is no guest status result. Main's lift raises none of the cumulative arithmetic exceptions. Treat all as already set for decisions involving status and leave the incoming status untouched, including the saturation bit. The caller establishes the host default floating-point environment for the computation and restores the original environment on either answer.
