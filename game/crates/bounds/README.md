# Native model bounds

The engine registers the three whole-function entries listed in `src/lib.rs`. The C kernels in `kernels/` were written from the [behavioural kits](../../../docs/dev/reference/native-bounds/README.md). `HOS_NATIVE_BOUNDS` selects native execution, translation (`0`), or comparison (`check`).

An ExeFS patch that touches a site's signature, guard or site point can prevent placement or be refused. Other patches apply normally. While a kernel answers, it bypasses changes in the replaced routine and any operations it absorbs, including the model box's matrix transform. Use `HOS_NATIVE_BOUNDS=0` to run those patches through the translated code.
