# Box-against-view hook

The offline harness uses `visibility.boxTest` as a worker `entry` site with `can_return = true`. It takes the view's
culling volume in the first integer argument and the model's world box in the second. The routine returns 0 or 1 in the
integer return register. Both inputs are read-only. Placement over the pinned image found one match. The production
builder omits the site after the native hook measured slower than the lift.

The caller audit found 14 direct calls in six functions. Each reads the return value. No path reads any of the
leaf's scratch values or condition flags after the call before redefining them. Five call sites do keep their
own caller-saved vector values across the leaf, which preserves them. The hook writes only the return register,
preserving those vectors as well as callee-saved state. The leaf calls no other routine.

The hook requires both arguments above the null page and uses guarded reads to copy the box and the fixed volume
prefix into local storage. The kernel takes contiguous readable inputs. If it needs more planes, the hook copies a
longer prefix within the checked 64-bit guest range and retries. A shorter readable prefix can still answer if the
kernel exits within it. The kernel receives flush-to-zero from guest FPCR and declines products that round up to the
minimum normal while the Arm would flush them. The hook counts `VIS_BOX_BOUNDARY` separately and preserves guest FPSR.
Underflow below the rounding boundary can be answered by the kernel because the lift and the Arm both flush the product.

In check mode the kernel result stays in a local variable while the lifted routine runs on the current context.
The same entry callback lets the nested lifted call through. Check mode compares the Boolean, FPSR, the callee-saved
registers and the full vectors that callers keep in v16 through v19. It then returns the lifted result. It counts
each mismatch and reports the first one's detail. There are no guest-memory outputs to copy and compare.
