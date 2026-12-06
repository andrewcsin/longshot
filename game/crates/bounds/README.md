# Native model bounds

The engine registers two whole-function entries, model box and bounding sphere. The C kernels in `kernels/` were written from the [behavioural kits](../../../docs/dev/reference/native-bounds/README.md). `HOS_NATIVE_BOUNDS` selects native execution, translation (`0`), or comparison (`check`).

An ExeFS patch that touches a signature, guard or site point can prevent placement. At game initialization the build's patch manifest identifies affected routines. Each hook leaves its work to translation if the manifest is unavailable or a patch intersects its code. The model-box check also covers the shape-of-mesh class function, the mesh-box class function and the matrix transform. Other bounds hooks can continue to answer.

## Guarded production hooks

The callbacks read selected guest fields with `native_hook::mem::hook_read`. They collect the selected bone indices and copy each contiguous run of matrices once into per-thread scratch. The kernels consume those private bytes through their original flat-memory interfaces. An inaccessible input leaves the call to translation before either output or frame data is written.

The table gives median nanoseconds per ordinary call for the production callback and pinned main.

| Piece | Main | Native | Decision |
|---|---:|---:|---|
| Model box | 2,747.02 | 1,314.23 | Enabled |
| Bounding sphere | 822.77 | 655.21 | Enabled |
| Sphere merge | 19.27 | 70.51 | slower (70.51 against 19.27), left unwired |
| Transform-history rotation | 401.69 | 623.74 | slower (623.74 against 401.69), left unwired |

The rotation measurement includes the enclosing return. Both retired candidates kept their state and memory checks during timing. Their kernels and behavioural kits remain available for comparison.

## Working stack and bounding-sphere padding

The model-box speed pass handles pairs of bones and repeats just the meshes that need exact software arithmetic. Before guarded reads, the production hook measured 394 ns per call on the ordinary kit models and 16,720 ns on the mixed replay, against 2,720 and 2,144 ns respectively for pinned main. [Model-box measurements](../../../docs/dev/reference/native-bounds/README.md#model-box-measurements)

When a later bone sphere replaces the record, its last twelve bytes come from the incoming guest stack. A previous model-box call can supply those bytes, even if the two calls have different stack depths. Every answered model box writes its caller’s 96-byte save area. For populated models the kernel supplies the holder, last mesh key, entry and local box addresses, and finished mesh box. The hook also leaves the model, output and frame-local addresses at their specified offsets. A call that transformed a box leaves the last pair of four-lane corners. All gaps keep their incoming bytes.

A bounding-sphere call with a record saves the incoming frame pointer and return address. With two or more spheres, the kernel supplies the last individually placed centre and radius, including the fourth centre lane. The hook writes these twenty bytes and preserves the twelve adjacent bytes. Check mode compares the frame destinations and the output record. Both kernels decline the FZ round-up class.
