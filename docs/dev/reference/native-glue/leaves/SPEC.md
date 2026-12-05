# Three leaf routines of the physics glue: what they compute

Three small routines of the game's side of its physics engine, each a leaf (it calls nothing, keeps no state, has no
return value). The kernel for each must store exactly the bytes the routine stores and report exactly the float status
bits it raises (`glue_kernels.h`, `INTERFACE.md`). Everything here is defined on IEEE-754 single (binary32) and double
(binary64) values; "float" means single.

## 0. The float rules

**Rounding.** Every operation named below is one IEEE operation rounded to nearest, ties to even, at its own
precision: a single operation on singles rounds to single, a double operation rounds to double. There is no fused
multiply-add anywhere: a product is rounded before it is added. Converting a single to a double is exact. Converting a
double to a single rounds to nearest even. `|v|` is `v` with its sign bit cleared (no rounding, no status bits); `-v` is
`v` with its sign bit flipped.

**Order.** Where a formula has brackets, they are the order of evaluation. `a + b` and `b + a` give the same bits for
every value that is not a NaN (likewise `a * b`), so the order of the two operands of one operation does not matter
inside the class below; the grouping of a sum of three or more terms always does.

**The class K.** A value is in K when it is zero (either sign) or its magnitude lies in [2^-63, 2^63) (for singles:
biased exponent 64 to 189; for doubles: biased exponent 960 to 1085). When every operand of every operation a call
executes (each lane of the routine's work, including the lanes and values whose only effect is on the status bits,
listed per routine) is in K, then no result is infinite, NaN, subnormal or zero by underflow, IEEE round-to-nearest gives
the Arm processor's result bit for bit, flush-to-zero changes nothing, and no status bit is raised but IXC, which the
caller has already set. A comparison is exact and raises nothing when neither operand is a NaN or a subnormal.

**Outside the class** a call may be declined (`INTERFACE.md`): it costs speed only. A kernel that wants to do such calls
itself must give the Arm processor's results and status bits for them (flush-to-zero of subnormal inputs and outputs
when `fz`, with IDC for a flushed input and UFC for a flushed result; overflow, division by zero, invalid operations;
the Arm NaN rules), which this spec does not spell out further. The one case outside K that a kernel must do is the
zero bound of section 3.6. The one case outside K that a kernel must decline is the flush boundary class below.

**The flush boundary class (a required decline).** Longshot's lift, which the translated code runs, does not flush as
the Arm does at one boundary. With flush-to-zero on, the Arm decides tininess on the exact value, before rounding; the
lift rounds first and flushes only a result that is subnormal once rounded. They differ for an operation, with
`fz` = 1, whose exact value is nonzero with a magnitude in `[2^-126 - 2^-150, 2^-126)`: below the smallest normal,
but rounding (to nearest, ties to even) up to it. There the Arm's result is a zero of the value's sign and the lift's
is `2^-126` of that sign. With `fz` = 0 both give `2^-126`. A call in which an operation whose value reaches the
output meets this class with `fz` = 1 must be declined, even by a kernel that knows the Arm's bytes and status. Inside
K it never happens (a product of two values in K is zero or at least `2^-126`; a narrowing of a double in K, or of a
nudged zero, is far from the class). Outside K it can: a product (`q_i * q_i` aside: no single's square lies in the
interval) such as `A_i * c0`, `A_i * e0`, `p_i * s_i`; a quotient `q_i / r` only at the class's lower end, exactly (a
dividend of `2^e (2 - 2^-23)` over a power of two); and the box's narrowing of a nudged bound of exactly `+-2^-126`
(3.6: the nudge brings it just inside). Sums and differences of two values cannot (their exact values are multiples of
`2^-149`). The operations computed for their status bits only (3.3's `c3`, `e3`; section 4's `z * z`, `w * sp3`,
`w * sp1 - sp3 * y`) reach no output, so this rule does not concern them.

**Status bits** use the Arm FPSR's values (`GLUE_FPSR_*` in the header). IXC never needs reporting.

## 1. Memory

Each routine reads its inputs and writes one output (16 or 32 bytes). Except for the empty box of section 3.2, every
routine reads ALL of its inputs before it writes any output byte, so an output that overlaps an input changes nothing:
compute from the values read, then store. The inputs are little-endian floats at the offsets given; pointers may be
unaligned (use `memcpy` or unaligned loads).

## 2. Rotation matrix to normalised quaternion (`glue_quat_801c0d7c`)

**Input** `m`: three columns of four floats. Column 0 = `a = (a.x, a.y, a.z, -)` at bytes 0-15, column 1 =
`b = (b.x, b.y, b.z, -)` at 16-31, column 2 = `c = (c.x, c.y, c.z, -)` at 32-47. The fourth float of each column is
never read by any operation (it may hold anything, NaN included).

**2.1 The four cases** (Shepperd's method on the matrix with columns a, b, c). All operations single.

If `c.z < 0` is false (that is, c.z >= 0, a negative zero included):

    P = a.x + b.y        D = a.y - b.x        T = c.z + 1
    if a.x < -b.y:   q = ( a.z + c.x,   b.z + c.y,   T - P,   D       )
    else:            q = ( b.z - c.y,   c.x - a.z,   D,       P + T   )

If `c.z < 0`:

    M = a.x - b.y        S = a.y + b.x        U = 1 - c.z
    if a.x > b.y:    q = ( M + U,       S,           a.z + c.x,   b.z - c.y )
    else:            q = ( S,           U - M,       b.z + c.y,   c.x - a.z )

The comparisons are ordinary ordered comparisons of singles (`-b.y` is b.y with its sign flipped). Note the operand
order of each subtraction: `T - P`, not `-(P - T)`; `U - M`; `c.x - a.z`; and so on: with equal operands they give +0,
and the sign of a zero is kept in the output.

**2.2 Normalising.** With `q = (q_0, q_1, q_2, q_3)`:

    n = (q_0*q_0 + q_1*q_1) + (q_2*q_2 + q_3*q_3)          (single; this grouping)
    if n's biased exponent is 0 (n is zero, or subnormal):   out = (q_0 * 0, q_1 * 0, q_2 * 0, q_3 * 0)
    else:                                                     r = sqrt(n);  out = (q_0 / r, q_1 / r, q_2 / r, q_3 / r)

`* 0` multiplies by +0, so each lane becomes a zero with the sign of `q_i`. `sqrt` is the IEEE square root (correctly
rounded single). `out` is stored as four floats, x y z w = q_0 q_1 q_2 q_3 divided as above.

**2.3 The class for this routine.** It is enough (a shorter proof of the general rule, which a kernel may use instead)
that: the nine inputs a.x..c.z are in K; the four lanes of q are in K; n is finite; and, when n is not zero, r is in K.
Reason: every sum before q adds two inputs, or an input and 1, or two such sums: finite multiples of 2^-86 below 2^65,
so zero or normal; q in K makes each `q_i * q_i` zero or normal; the sums of squares cannot cancel (all >= 0) so n is
zero or normal, and finite n means no square overflowed; r in K makes each `q_i / r` normal and finite. Within that
class, no status bit but IXC is raised and `fz` changes nothing.

## 3. Box under a transform (`glue_aabb_80825860`)

**Inputs.** The transform `xf`: column 0 `A = (A0, A1, A2, A3)` at 0x00, column 1 `B` at 0x10, column 2 `G` at 0x20
(four floats each), the translation `t = (t0, t1, t2, t3)` at 0x30, the offset `o = (o0, o1, o2)` at 0x40, 0x44, 0x48.
The box: minimum `lo = (l0, l1, l2, l3)` at bytes 0-15, maximum `hi = (u0, u1, u2, u3)` at 16-31. Constants:
`half = (h0, h1)`, `bias = (b0, b1)`. Write `hv = (h0, h1, h0, h1)` and `bv = (b0, b1, b0, b1)` (each pair repeated to
four lanes).

**3.1 The empty test.** For each lane i = 0..3 the routine compares `l_i > u_i`. This comparison is signalling (on the
Arm processor a NaN operand raises IOC and compares false; under `fz` a subnormal operand is taken as zero and raises
IDC). The box is EMPTY when `l_0 > u_0` or `l_1 > u_1` or `l_2 > u_2`. Lane 3's comparison is made too (its status bits
count) but its result is ignored.

**3.2 An empty box** is copied to `out` unchanged: the 32 bytes of the box become the 32 bytes of out, and nothing else
is computed (`half` and `bias` are not read). The copy moves four 8-byte pieces; call the box's pieces P0 (bytes 0-7),
P1 (8-15), P2 (16-23), P3 (24-31) and out's Q0..Q3 likewise. The routine: reads P3 and P1; writes Q1 = P1, then Q3 = P3;
then reads P0 and P2 (after those two writes); writes Q2 = P2, then Q0 = P0. When out and the box do not overlap, or out
is the box itself, this is a plain copy; when they overlap partly, this order decides the bytes and must be kept.

**3.3 Centre and half extents** (single, four lanes, i = 0..3):

    s_i = l_i + u_i          d_i = u_i - l_i
    c_i = s_i * hv_i         e_i = d_i * hv_i

`c3` and `e3` are computed but used for nothing but their status bits.

**3.4 The transformed centre and extent** (single, per lane i = 0..3 of the columns):

    C_i = G_i * c2 + (A_i * c0 + B_i * c1)
    E_i = (bv_i + |A_i * e0|) + (|B_i * e1| + |G_i * e2|)

(c0, c1, c2 and e0, e1, e2 are lanes 0, 1, 2 of c and e; every lane i of the output uses lane i of each column.)

**3.5 The bounds in double** (per lane i = 0..3; `dbl(x)` is the exact conversion of a single to double):

    base_i = dbl(t_i) + dbl(o_k)      with k = 0, 1, 2, 2 for i = 0, 1, 2, 3   (lane 3 adds the offset's third value)
    X_i    = base_i + dbl(C_i)
    lo_i   = X_i - dbl(E_i)
    hi_i   = X_i + dbl(E_i)

**3.6 Rounded outwards.** Each bound is moved by 2^28 units of the double's last place before it is rounded to single
(2^28 units of a double's last place are half a unit of a single's), towards the outside of the box, by integer
arithmetic on its 64-bit pattern (wrapping):

    bits(lo'_i) = bits(lo_i) + 2^28   if lo_i <= 0,   else bits(lo_i) - 2^28
    bits(hi'_i) = bits(hi_i) + 2^28   if hi_i >= 0,   else bits(hi_i) - 2^28
    out lo_i = single(lo'_i),   out hi_i = single(hi'_i)           (round to nearest even)

A zero bound of either sign counts as `<= 0` and as `>= 0`: it gets +2^28, which makes it the double of that sign with
pattern 0x10000000 above the zero's (a subnormal double: 2^28 times the smallest one). Its conversion to single is the
one case outside K that the kernel must do (the lanes 3 of real boxes and transforms are often zero, so zero bounds are
common): the result is the zero of the same sign, and the status bit it raises is **IDC when `fz`** (the subnormal
input is flushed) and **UFC otherwise** (the result underflows; IXC too, already set). Every other bound in the class
converts with no status bit but IXC.

`out` gets lo0..lo3 at bytes 0-15 and hi0..hi3 at 16-31, all computed before any byte is written.

**3.7 The class for this routine.** The eight values compared in 3.1 are not NaN and not subnormal; every operand of
3.3 to 3.5 is in K (single operands: l, u, s, d, hv, c0..c2, e0..e2, A, B, G (all four lanes), the products, bv, the
partial sums; c3 and e3 are results only, never operands, so they need not be in K; double operands: dbl(t_i), dbl(o_k), base_i, X_i, dbl(C_i), dbl(E_i)); lo_i and hi_i are in K (doubles);
and each lo'_i, hi'_i is in K or is a nudged zero (3.6). Within that class the results are exact as stated and the only
status bits are the zero bounds' IDC or UFC.

## 4. Point under a QsTransform (`glue_qst_80171890`)

**Inputs.** `xf`: translation `t = (t0, t1, t2, t3)` at 0, rotation quaternion `q = (x, y, z, w)` at 16, scale
`s = (s_0, s_1, s_2, s_3)` at 32. The point `p = (p_0, p_1, p_2, p_3)`. Constant `half = (h0, h1)`. This is Havok's form of
`t + q (s p) q*` with the vector part written out; all four lanes are computed, lane 3 included. All operations single.

    sp_i = p_i * s_i                                   (i = 0..3)
    ww   = w * w
    k    = (ww - h0,  ww - h1,  ww - h0,  ww - h1)
    dot  = (x * sp0 + y * sp1) + z * sp2
    a_i  = sp_i * k_i + q_i * dot                       (i = 0..3; q_0..q_3 = x, y, z, w)
    X0   = y * sp2 - z * sp1
    X1   = z * sp0 - x * sp2
    X2   = x * sp1 - y * sp0
    r    = (X0 * w,  X1 * w,  X2 * w,  (+0) * w)
    v_i  = a_i + r_i
    out_i = t_i + (v_i + v_i)                           (i = 0..3)

In each `m * n + m' * n'` both products are rounded before the sum. `r3` is +0 times w: a zero with w's sign, which
decides the sign of `v_3` when `a_3` is a zero of the other sign.

Computed for their status bits only (their values are used for nothing): `z * z`, `w * sp3`, and
`w * sp1 - sp3 * y` (both products and the difference).

**The class for this routine.** Every operand of every operation above, those of the status-only ones included, is in
K. Within it no status bit but IXC is raised and `fz` changes nothing.

## 5. Summary of what a call reports

| Routine | Writes | Status bits it can raise within its class |
|---|---|---|
| quaternion | out, 16 bytes | none (IXC) |
| box | out, 32 bytes (the empty box: its copy) | IDC (fz) or UFC (not fz) for a zero bound; none otherwise |
| QsTransform point | out, 16 bytes | none (IXC) |

Nothing else of a call is observable: the routines return no value and leave no state.
