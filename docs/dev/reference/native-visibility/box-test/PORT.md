# Box-against-view hook

`visibility.boxTest` is a worker `entry` site with `can_return = true`. It takes the view's culling volume in the
first integer argument and the model's world box in the second. The routine returns 0 or 1 in the integer return
register. Both inputs are read-only. The signature identifies the supported function, and guards verify the
argument bindings and the volume's plane count field. Placement over the pinned image found one match.

The caller audit found 14 direct calls in six functions. Each reads the return value. No path reads any of the
leaf's scratch values or condition flags after the call before redefining them. Five call sites do keep their
own caller-saved vector values across the leaf, which preserves them. The hook writes only the return register,
preserving those vectors as well as callee-saved state. The leaf calls no other routine.

The hook resolves the box and volume with the host's 64-bit guest range check and requires both above the null page.
A count greater than six extends the checked volume through the last plane if that range is readable. With a shorter
readable prefix, the kernel can answer if it exits within that prefix. The kernel receives flush-to-zero from guest
FPCR and declines products that round up to the minimum normal while the Arm would flush them. The hook counts
`VIS_BOX_BOUNDARY` separately and preserves guest FPSR. Underflow below the rounding boundary can be answered
by the kernel because the lift and the Arm both flush the product.

In check mode the kernel result stays in a local variable while the lifted routine runs on the current context.
The same entry callback lets the nested lifted call through. Check mode compares the Boolean, FPSR, the callee-saved
registers and the full vectors that callers keep in v16 through v19. It then returns the lifted result. It counts
each mismatch and reports the first one's detail. There are no guest-memory outputs to copy and compare.
