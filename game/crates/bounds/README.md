# Native model bounds

The engine registers three whole-function entries and the transform-history rotation step. The C kernels in `kernels/` were written from the [behavioural kits](../../../docs/dev/reference/native-bounds/README.md). `HOS_NATIVE_BOUNDS` selects native execution, translation (`0`), or comparison (`check`).

An ExeFS patch that touches a site's signature, guard or site point can prevent placement or be refused. Other patches apply normally. While a kernel answers, it bypasses changes in the replaced routine and any operations it absorbs, including the model box's shape-of-mesh class function, mesh-box class function and matrix transform. Use `HOS_NATIVE_BOUNDS=0` to run those patches through the translated code.

## Transform-history rotation

The default Cargo feature `rotation` builds the kernel and installs its sites. Removing it from the default feature list leaves the three entry hooks available.

The rotation kernel computes a relative quaternion from the two matrices in the object. Both exits receive the complete register state, including the cleared upper lanes of scalar destinations, zero-extended threshold words and the final floating-point comparison flags. The hook saves three frame words and preserves incoming FPSR. Check mode compares all integer and vector register bits, flags, FPSR and the twelve saved bytes.

The kernel’s seven intermediate fields (`x`, `y`, `z`, `axis_len`, `axis_inv`, `q_scaled` and `axis_scaled`) also determine architectural scratch results. Timing against the pinned main lift decides whether this feature stays enabled.

The engine supports one destination per jump. The rotation entry jumps to the arc cosine on that answer. For a zero angle it holds the answer on the current guest thread until the following site, reached through the existing error test. That site writes the answer and jumps to the zero-angle continuation. A decline leaves both registers and memory intact. In check mode, two exit observers compare the translated continuation with the private prediction and retain the translated result. The final counts include predictions that never reached either observer.

## Working stack and bounding-sphere padding

When a later bone sphere replaces the record, its last twelve bytes come from the incoming guest stack. A previous model-box call can supply those bytes, even if the two calls have different stack depths. An empty model saves its complete register frame. Populated models run translated because the box kernel does not supply their mesh-dependent working bytes.

A nonempty bounding-sphere call saves the incoming frame pointer and return address. Folding multiple spheres also leaves the last individually transformed centre and radius in the frame. The hook uses the gated sphere projection for those twenty bytes. The incoming padding beside them survives. Check mode compares the frame destinations as well as the output record. Sphere merge’s answered paths are frameless.
