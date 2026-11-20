/* (longshot) Native versions of the game's visibility routines, bit for bit (host/oot_visibility.c wires them,
   HOS_NATIVE_VISIBILITY). Plain pointers, no Ctx: the hook reads the guest's registers and memory and writes back what
   the kernel says the game's routine leaves.

   f_80029240 (main+0x9240), the box-against-view test of the render calc's per-model visibility job f_8009bb80: x0 the
   view's culling volume, x1 the model's world box (min at +0, max at +0x10, four floats each). The volume holds a box
   (min +0, max +0x10), planes at +0x20 + 32 i (four floats: the normal and a fourth lane; the distance at +0x30 + 32 i),
   the plane count at +0xe0 (s32) and at +0xe4 a word that says the box is used (non-zero). The routine answers 0 (not
   visible) when the volume's box is in use and misses the model's box on an axis (Arm FCMGT, all four lanes), or when for
   a plane the model box's corner on the normal's negative side (min where the lane >= 0, max where it is < 0, by lane) has
   (n0 c0 + n2 c2) + (n1 c1 + n3 c3) + d > 0 (FMUL, FADD in that order, then FCMP); else 1. It writes no memory. */
#pragma once
#include <stdint.h>

typedef struct VisBoxRegs {
    uint64_t x0;          /* in: the volume's guest address (x9 is made from it); out: the answer, 0 or 1 */
    uint64_t x8, x9, x10;
    uint64_t q[4][2];     /* v0..v3 (low, high halves) */
    uint32_t nzcv;        /* N Z C V in bits 3..0 */
} VisBoxRegs;

/* The routine on host memory: obj = the volume (obj_n bytes there may be read), box = the model's box (32 bytes).
   1: r holds every register as the game's routine leaves it (x0, x8, x9, x10, v0..v3, NZCV; the others it does not
   touch), and the game's routine would raise no FPSR flag but IXC, which the caller must find set already, under an FPCR
   of 0 or FZ alone. 0: declined, r untouched: a value outside the class below, or the game would read past obj_n.

   The class (in it, IEEE single precision on the host gives Arm's bits, FZ changes nothing, and no flag but IXC):
   - compared lanes (the volume's box against the model's): no NaN (FCMGT raises IOC for any), no subnormal (flushed under
     FZ, with IDC); infinities and zeros are fine;
   - multiplied lanes (each plane's four lanes and the four corner lanes they meet) and the distance: zero, or magnitude
     in [2^-62, 2^62): every product is then exact zero or in [2^-124, 2^124), never tiny, and no sum can overflow;
   - every sum (the two pair sums, their sum, plus the distance): zero or at least 2^-126 in magnitude: an exact tiny sum
     would be flushed to zero under FZ (Arm) but not here. */
int vis_box_80029240(const uint8_t *obj, uint64_t obj_n, const uint8_t *box, VisBoxRegs *r);
/* the same in plain C (any host with IEEE single precision and FLT_EVAL_METHOD 0); the x86 build uses SSE2 above */
int vis_box_80029240_scalar(const uint8_t *obj, uint64_t obj_n, const uint8_t *box, VisBoxRegs *r);
