# Native model bounds

The engine registers whole-function entries for model box and bounding sphere, and jump sites for transform-history rotation. The C kernels in `kernels/` were written from the [behavioural kits](../../../docs/dev/reference/native-bounds/README.md). `HOS_NATIVE_BOUNDS` selects native execution, translation (`0`), or comparison (`check`).

An ExeFS patch that touches a signature, guard or site point can prevent placement. At game initialization the build's patch manifest identifies affected routines. Each hook leaves its work to translation if the manifest is unavailable or a patch intersects its code. The model-box check also covers the shape-of-mesh class function, the mesh-box class function and the matrix transform. Other bounds hooks can continue to answer.

## Guarded production hooks

Each callback reads its guest inputs with `native_hook::mem::hook_read`. On Windows the helper holds its shared lock during the copy and probes unfamiliar pages. The copy can be used after the lock is released. The helper exposes no lease that would let the kernel dereference the guest pages afterward.

Model box gathers the selected shape, entry and mesh tables by level. When related tables share a page, a fresh snapshot supplies their links. Bounding sphere reads its descriptor, indices and contiguous sphere array. Both copy the selected matrices into a private palette. If a broad copy fails on padding, the hook retries the fields required by the call. Guest coordinates determine image, range and alias declines. The hook publishes its output and stack residue after the inputs and destinations pass their checks.

Rotation reads both matrices and the control word in a single snapshot, then reads the separate frame word and run-time threshold. The callback writes the full scalar registers, including cleared upper halves, the three spills, and the comparison flags. The two jump sites select the continuation. In check mode the two exit observers compare the full state and the frame.

Median nanoseconds per ordinary call on one core, with total CPU below 10% in every retained run. Each measurement interleaves pinned main, the disabled branch site and the native callback. Rotation includes its continuation through return.

| Piece | Main | Off | Native | Decision |
|---|---:|---:|---:|---|
| Model box | 2,737.48 | 2,824.74 | 896.41 | Enabled |
| Bounding sphere | 825.40 | 820.48 | 486.13 | Enabled |
| Rotation through return | 404.16 | 418.17 | 398.90 | Enabled |
| Sphere merge | 19.61 | 19.85 | 67.92 | slower (67.92 against 19.61), left unwired |

All three enabled hooks beat main in every run. The earlier direct-read timings were 403.62 ns for model box, 346.31 ns for bounding sphere, 395.64 ns for rotation and 48.52 ns for sphere merge. Guarded reads still cost time on each piece.

## Working stack and bounding-sphere padding

The model-box speed pass handles pairs of bones and repeats just the meshes that need exact software arithmetic. Before guarded reads, the production hook measured 394 ns per call on the ordinary kit models and 16,720 ns on the mixed replay, against 2,720 and 2,144 ns respectively for pinned main. [Model-box measurements](../../../docs/dev/reference/native-bounds/README.md#model-box-measurements)

When a later bone sphere replaces the record, its last twelve bytes come from the incoming guest stack. A previous model-box call can supply those bytes, even if the two calls have different stack depths. Every answered model box writes its caller’s 96-byte save area. For populated models the kernel supplies the holder, last mesh key, entry and local box addresses, and finished mesh box. The hook also leaves the model, output and frame-local addresses at their specified offsets. A call that transformed a box leaves the last pair of four-lane corners. All gaps keep their incoming bytes.

A bounding-sphere call with a record saves the incoming frame pointer and return address. With two or more spheres, the kernel supplies the last individually placed centre and radius, including the fourth centre lane. The hook writes these twenty bytes and preserves the twelve adjacent bytes. Check mode compares the frame destinations and the output record. Both kernels decline the FZ round-up class.
