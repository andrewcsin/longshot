# Native model bounds

The engine registers three whole-function entries and the transform-history rotation step. The C kernels in `kernels/` were written from the [behavioural kits](../../../docs/dev/reference/native-bounds/README.md). `HOS_NATIVE_BOUNDS` selects native execution, translation (`0`), or comparison (`check`).

An ExeFS patch that touches a signature, guard or site point can prevent placement. At game initialization the build's patch manifest identifies affected routines. Each hook leaves its work to translation if the manifest is unavailable or a patch intersects its code. The model-box check also covers the shape-of-mesh class function, the mesh-box class function and the matrix transform. Other bounds hooks can continue to answer.

## Transform-history rotation

The default Cargo feature `rotation` builds the kernel and installs its sites. Removing it from the default feature list leaves the three entry hooks available.

The rotation kernel computes a relative quaternion from the two matrices in the object. Both exits receive the complete register state, including the cleared upper lanes of scalar destinations, zero-extended threshold words and the final floating-point comparison flags. The hook saves three frame words and preserves incoming FPSR. Check mode compares all integer and vector register bits, flags, FPSR and the twelve saved bytes.

The kernel’s seven intermediate fields (`x`, `y`, `z`, `axis_len`, `axis_inv`, `q_scaled` and `axis_scaled`) also determine architectural scratch results. The installed callback measured 115.74 ns per call against 164.04 ns for the pinned lift on a busy PC. Rotation stays enabled. [Proof and measurement](../../../docs/dev/reference/native-bounds/README.md#transform-history-rotation)

The engine supports one destination per jump. The rotation entry jumps to the arc cosine on that answer. For a zero angle it holds the answer on the current guest thread until the following site, reached through the existing error test. That site writes the answer and jumps to the zero-angle continuation. A decline leaves both registers and memory intact. In check mode, two exit observers compare the translated continuation with the private prediction and retain the translated result. The final counts include predictions that never reached either observer.

## Working stack and bounding-sphere padding

The model-box speed pass handles pairs of bones and repeats just the meshes that need exact software arithmetic. The production hook measured 394 ns per call on the ordinary kit models and 16,720 ns on the mixed replay, against 2,720 and 2,144 ns respectively for pinned main. [Model-box measurements](../../../docs/dev/reference/native-bounds/README.md#model-box-measurements)

When a later bone sphere replaces the record, its last twelve bytes come from the incoming guest stack. A previous model-box call can supply those bytes, even if the two calls have different stack depths. Every answered model box writes its caller’s 96-byte save area. For populated models the kernel supplies the holder, last mesh key, entry and local box addresses, and finished mesh box. The hook also leaves the model, output and frame-local addresses at their specified offsets. A call that transformed a box leaves the last pair of four-lane corners. All gaps keep their incoming bytes.

A bounding-sphere call with a record saves the incoming frame pointer and return address. With two or more spheres, the kernel supplies the last individually placed centre and radius, including the fourth centre lane. The hook writes these twenty bytes and preserves the twelve adjacent bytes. Check mode compares the frame destinations and the output record. Both kernels decline the FZ round-up class. Sphere merge’s answered paths are frameless.
