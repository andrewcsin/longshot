# Native model bounds

The engine registers three whole-function entries and the transform-history rotation step. The C kernels in `kernels/` were written from the [behavioural kits](../../../docs/dev/reference/native-bounds/README.md). `HOS_NATIVE_BOUNDS` selects native execution, translation (`0`), or comparison (`check`).

An ExeFS patch that touches a site's signature, guard or site point can prevent placement or be refused. Other patches apply normally. While a kernel answers, it bypasses changes in the replaced routine and any operations it absorbs, including the model box's matrix transform. Use `HOS_NATIVE_BOUNDS=0` to run those patches through the translated code.

## Transform-history rotation

The default Cargo feature `rotation` builds the kernel and installs its sites. Removing it from the default feature list leaves the three entry hooks available.

The rotation kernel computes a relative quaternion from two orientation matrices. The continuation uses its three axis components and the exit selection. On the arc-cosine path it also reads the absolute scalar component. On the other path the angle is zero. The callback saves three frame words, restores the comparison word, and supplies the two thresholds on the zero-angle path. It leaves FPSR and the live-through values in place.

The gated kernel also computes `x`, `y`, `z`, `axis_len`, `axis_inv`, `q_scaled` and `axis_scaled`. Their only cost here is computation. The continuation never reads them, and the callback publishes none of them. Timing against the pinned main lift decides whether rotation stays enabled. A slower result calls for a kit amendment to remove those fields.

The engine supports one destination per jump. The rotation entry jumps to the arc cosine on that answer. For a zero angle it holds the answer on the current guest thread until the following site, reached through the existing error test. That site writes the answer and jumps to the zero-angle continuation. A decline leaves both registers and memory intact. In check mode, two exit observers compare the translated continuation with the private prediction and retain the translated result. The final counts include predictions that never reached either observer.
