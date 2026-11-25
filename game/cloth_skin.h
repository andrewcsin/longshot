/* Native kernel for the hot block loop of f_81db9a40 (main+0x1d99a40, hclObjectSpaceSkinPOperator::execute, "Object Space
   Deform"): a block of 16 vertices skinned by 4, 3, 2 or 1 bones (step 12).

   The loop (0x81dc0620..0x81dc0cb4; x1 the block types, u8 each; w10 the block, w9 the blocks; x27 the vertices' local
   positions, 8 bytes a vertex; x0 a table of u16, the type's code at 0x81dc0664 + 4 * table[type]; x11..x18 one stream
   pointer a kind of block; x25 the bones, 64 bytes each; x20 the output's descriptor: [x20+0x18] the base, byte
   [x20+0x24] the stride; [x21+0x100] the first vertex's number; v0 = 0, v1 the weights' scale, v2 a constant vector):
     type byte > 7: the block is skipped (x1 and w10 advance, x27 does not); else the table's code. In this image types 0..3
     name the paths below (the hook takes a path by the code address its table entry names, read at run time), types
     4..7 others (u16 weights; never seen in play).
   Per vertex i of a block (16), the stream block st (out_i = u16 st[2i]; the bone indices u16 from st+0x20, NB a vertex):
     z     = the four u16 at x27 + 8i, each into the upper half of a 32-bit lane over v0's halfwords (zip1 v0, z)
     p     = SCVTF(z) * f, f = z's lane 3 read as a float (FMUL by element)
     w     = UCVTF(bytes) * v1 (NB 4: st+0xa0+4i, four bytes; NB 3: st+0x80+3i, three bytes and v2's lane 3 as the
             fourth lane, not converted; NB 2: st+0x60+2i, four bytes (the next vertex's two in lanes 2, 3); NB 1: none)
     B_b   = the bone matrix x25 + 64 idx_b, columns c0..c3 (16 bytes each)
     M_j   = ((c_j(B_0) * w0 + c_j(B_1) * w1) + c_j(B_2) * w2) + c_j(B_3) * w3   (NB terms; NB 1: M_j = c_j(B_0))
     s1    = M0 * p.x + M3 (NB 4, 3)  |  M3 + M0 * p.x (NB 2, 1)
     s2    = M1 * p.y + s1;   out = M2 * p.z + s2
     the 16 bytes of out stored at [x20+0x18] + (uint32_t)(([x21+0x100] + out_i) * stride)
   All four lanes of every vector op are computed (FMUL by element: the element's lane of the second operand), so lane 3
   counts for its value and flags. FMUL / FADD unfused, SCVTF / UCVTF of exact integers.

   Every vertex is done, whatever its values, one of three ways, each the Arm's bits:
   R  every input operand (the columns, f, p's factors, the weights' factors) and every value used as an operand of a
      product (p, w, M_j) and every sum is zero or of magnitude in [2^-63, 2^63) (cloth_common.hpp's class): a product of two
      class values is zero or normal, a sum of two such values that lands in the class rounded once, so IEEE gives the
      Arm's bits, nothing is flushed under FZ and no flag but IXC (the gate's) is raised;
   W  the guest FPSR already holds IOC, OFC and UFC, every NaN read is the default NaN 0x7fc00000, and under FZ no value
      (inputs, products, sums) is a nonzero of magnitude at most 2^-126: IEEE's values, every NaN made 0x7fc00000;
   A  otherwise every lane by the Arm's operations (cloth_wlane.hpp), with their flags.
   The hook's gate (RECOMP_FPX_OPEN: round to nearest, no DN, no AH, no traps, FZ either way, IXC already set) is what all
   three assume; the conversions are exact (or, with v0's halfwords nonzero, rounded to nearest as SCVTF does, IXC only).
   The hook declines a block whose stores meet anything it reads; then every load sees what it would on the Arm. */
#ifndef CLOTH_SKIN_H
#define CLOTH_SKIN_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ClothSkinCall {
    uint16_t v0h[4];        /* v0's halfwords 0..3 (zip1's lower halves; 0 in the game) */
    uint32_t v1[4];         /* v1: the weights' scale */
    uint32_t v2w;           /* v2's lane 3 (the 3-bone path's fourth weight lane before the scale) */
    int fz;                 /* FPCR.FZ */
    uint32_t fpsr_in;       /* the guest FPSR */
    uint32_t slow, wway;    /* (diagnostics) vertices done lane by lane with the Arm's operations, by W */
} ClothSkinCall;

typedef struct ClothSkinBlock {
    int nb;                 /* the bones a vertex: 4, 3, 2 or 1 */
    const uint8_t *pos;     /* x27: 16 x 8 bytes */
    const uint8_t *st;      /* the stream block (CLOTH_SKIN_READ(nb) bytes) */
    const uint8_t *bones;   /* host address of bone blo (guest x25 + 64 blo) */
    uint32_t blo;
    uint8_t *out;           /* host address of the guest output base + olo */
    uint32_t olo;
    uint32_t base, stride;  /* [x21+0x100], byte [x20+0x24] */
} ClothSkinBlock;

/* the bytes of a stream block the path reads (the 4- and 2-bone paths' 8-byte weight loads read past the block's own
   0xe0 / 0x80), and how far the stream pointer advances */
#define CLOTH_SKIN_READ(nb) ((nb) == 4 ? 0xe4u : (nb) == 3 ? 0xb0u : (nb) == 2 ? 0x86u : 0x40u)
#define CLOTH_SKIN_STEP(nb) ((nb) == 4 ? 0xe0u : (nb) == 3 ? 0xb0u : (nb) == 2 ? 0x80u : 0x40u)
/* the vector registers a block leaves (its last vertex's values): v4..v7, then v16 on, CLOTH_SKIN_NV(nb) of them */
#define CLOTH_SKIN_NV(nb) ((nb) == 4 ? 16 : (nb) == 3 ? 13 : (nb) == 2 ? 9 : 5)
static inline int cloth_skin_reg(int k) { return k < 4 ? 4 + k : 12 + k; }

typedef struct ClothSkinKeep {
    uint32_t v[16][4];      /* v[k] is the guest's register cloth_skin_reg(k), for k < CLOTH_SKIN_NV(nb) */
    uint32_t bone2;         /* (the 4-bone path's x23 = x25 + 64 bone2 of the last vertex: its bone2 index) */
    uint32_t off;           /* the last vertex's store offset (w6, or w5 on the 1-bone path) */
} ClothSkinKeep;

/* the bone indices' and the store offsets' least and greatest (the offsets as the Arm's 32-bit arithmetic makes them) */
void cloth_skin_scan(const ClothSkinBlock *b, uint32_t *blo, uint32_t *bhi, uint32_t *olo, uint32_t *ohi);
/* one block: its 16 stores, the registers its last vertex leaves; returns the FPSR flags it raises (IXC left out) */
uint32_t cloth_skin_81db9a40(ClothSkinCall *k, const ClothSkinBlock *b, ClothSkinKeep *keep);          /* SSE4.1 if built */
uint32_t cloth_skin_81db9a40_scalar(ClothSkinCall *k, const ClothSkinBlock *b, ClothSkinKeep *keep);   /* lane by lane */

#ifdef __cplusplus
}
#endif
#endif
