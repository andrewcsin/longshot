/* (longshot) Bit-exact native kernels for small float routines of the game's physics and actor loops (host/hos_math.c answers
   the game's functions with them: HOS_MATH). Plain C on host pointers: no guest memory, no OS, so the tests compile this file
   alone.

   Ported from Hookshot's native engine (Hookshot commit 60a53da7, "A fork's native engine", by NotRexed; the engine itself
   comes from the HeyListen fork of Hookshot, GPL-3.0-or-later): native/include/hl/math/Exact.h, Bounds.h, BodyBox.h and
   native/src/math/Bounds.cpp, BodyBox.cpp, from C++20 to C. Each kernel is the same sequence of operations as there, in
   the guest's order; only the language changed. Longshot is GPL-3.0-or-later as Hookshot is.

   The rules (Exact.h's): what x86 SSE and the translated Arm code agree on, bit for bit, is a binary32 or binary64 add,
   subtract or multiply of ordinary operands (finite, not subnormal) with an ordinary result, each rounded to nearest; the
   conversions between the widths; sign-bit operations. Not: flush-to-zero (FPCR.FZ: the kernels give up on any subnormal
   operand and any result at or below the smallest normal, so FZ cannot matter); NaN (FMIN / FMAX and NaN propagation
   differ: the kernels give up on any NaN or infinity); the fused multiply-add (computed through binary64, where the
   product of two binary32 is exact, and given up when the binary64 sum is inexact on a binary32 midpoint, the one case
   where rounding twice differs from once). A kernel that gives up returns 0 having written nothing to its output; the
   caller then runs the translated function. Build with -ffp-contract=off (Longshot's CPU flags), as the pragmas below
   ask too: a contracted multiply-add would round once where the guest rounds twice. */
#ifndef HOS_MATH_KERNELS_H
#define HOS_MATH_KERNELS_H
#include <stdint.h>

/* Havok's precise transform: three rotation rows (float4 each, applied as row0 x + row1 y + row2 z), a translation in two
   parts, high (4 lanes) and low (3 lanes; the w lane reuses z's), added in binary64 where the position is needed. */
typedef struct {
    float row[3][4];
    float hi[4];
    float lo[3];
} HosMathXf;

/* min x, y, z, w then max x, y, z, w (the w lanes computed like the others) */
typedef struct {
    float min[4];
    float max[4];
} HosMathBox;

/* a model's bounding sphere record: centre, radius, 12 bytes the guest copies along from its own stack */
typedef struct {
    float centre[4];
    float radius;
    uint8_t tail[12];
} HosMathSphere;

/* the body 0x817d9d80 updates (192 bytes); names say what the function does with a field, an offset where unknown */
typedef struct {
    HosMathXf xf;              /* 0: rows with the local centre of mass in their w lanes */
    uint16_t q76, q78;         /* 76, 78: quantised speeds (written) */
    uint8_t at80[8];
    uint32_t id;               /* 88: appended to the moved-bodies stream */
    uint16_t flags;            /* 92: bit 10 moving; bit 4 set when the box is stored */
    uint16_t q94;              /* 94 (written) */
    float box_hi[4];           /* 96: max x, y, z, min z */
    float box_lo[2];           /* 112: min x, y */
    uint64_t shape;            /* 120 */
    uint8_t at128[12];
    uint8_t flags140;          /* 140: bit 3 the inline (quantised local box) path */
    uint8_t at141[7];
    uint16_t q148, q150;       /* 148, 150 (written) */
    uint8_t at152[2];
    uint16_t scale154;         /* 154: a float's high half */
    uint8_t b156;              /* 156 */
    uint8_t ext157[3];         /* 157..159: the quantised local half extents */
    float orient[4];           /* 160: the body's orientation in its motion's frame */
    uint64_t at176;            /* 176: appended to the second stream */
    uint8_t at184[8];
} HosMathBody;

/* what 0x817d9d80 reads beside the body: its motion (x1), the solver record (x2), the box x3 points at, the motion state
   (x5), the physics module's global object (G) and, for the table path, the shape */
typedef struct {
    HosMathBody body;
    float m48[2], m64[2], m80, m96[2], m104[2], m120[2];   /* motion */
    float r76;                                              /* record +76 */
    uint32_t r32;                                           /* record +32 (flags) */
    float prev[8];                                          /* the box x3 points at: min 4, max 4 */
    float orient[4];                                        /* state +0 */
    double com[3];                                          /* state +16, +24, +32 */
    float s40[12];                                          /* state +40 .. +84 */
    float g80[4], g96[2], g336[2], g512[2], g640[2];        /* G */
    /* the table path's shape box: 1 convex vertex set (0x8173e2ac), 2 oriented box (0x81a040bc), 3 segment (0x8174bb00),
       0 another */
    int shape_kind;
    const float *vertices;      /* convex, segment: packed xyz (a segment: two) */
    int32_t vertex_count;
    float convex_radius;        /* convex, segment: shape +104 */
    uint16_t radius_scale;      /* convex: shape +108 */
    const float *box_frame;     /* box: shape +128, four float4 */
    float box_radius;           /* box: shape +104 */
    const float *vertex_start;  /* the starting bound of 0x81746440 (4 floats) */
    int has_ctx;                /* a thread context: the moved-bodies block's header, the second stream and its header */
    uint32_t header1;
    int has_stream2;
    uint32_t header2;
    int same_block;
} HosMathBodyIn;

enum { HOS_MATH_BODY_NONE, HOS_MATH_BODY_VALUES, HOS_MATH_BODY_SHAPE, HOS_MATH_BODY_CAST, HOS_MATH_BODY_NO_CTX,
       HOS_MATH_BODY_BLOCK_FULL, HOS_MATH_BODY_DECLINES };

typedef struct {
    uint32_t at;        /* the record's byte offset in its block (32 + the header's low half) */
    uint32_t header;    /* the block's header word afterwards */
    uint8_t rec[16];
    uint32_t len;       /* bytes of rec written */
} HosMathAppend;

typedef struct {
    HosMathBody body;           /* as the function leaves it */
    uint8_t written[192];       /* 1 where the function stores (a stored byte may keep its value) */
    int append1, append2;
    HosMathAppend add1, add2;
} HosMathBodyOut;

/* Why a kernel gave up first (Exact.h's Why, in its order), for the counters */
enum { HOS_MATH_WHY_NONE, HOS_MATH_WHY_IN_NAN_INF, HOS_MATH_WHY_IN_SUBNORMAL, HOS_MATH_WHY_SUM_TINY,
       HOS_MATH_WHY_SUM_OVERFLOW, HOS_MATH_WHY_MUL_UNDERFLOW, HOS_MATH_WHY_MUL_OVERFLOW, HOS_MATH_WHY_FMA_MIDPOINT,
       HOS_MATH_WHY_FMA_RANGE, HOS_MATH_WHY_DIV_RANGE, HOS_MATH_WHY_SQRT_RANGE, HOS_MATH_WHY_NARROW_TINY,
       HOS_MATH_WHY_NARROW_OVERFLOW, HOS_MATH_WHYS };

/* 0x81746440: the box of n vertices (packed xyz) under a precise transform from a starting bound (4 floats) */
int hos_math_vertex_set_box(const float *vertices, int32_t n, const HosMathXf *t, const float start[4], HosMathBox *out);
/* 0x8174bb00: the box of a segment (two vertices) under a precise transform, grown by a radius */
int hos_math_segment_box(const float v[6], const HosMathXf *t, float radius, HosMathBox *out);
/* 0x81a040bc (with 0x8170341c): a body's oriented box (q: its four float4 at +128) under a precise transform, plus its
   convex radius and the two floats g (lanes x, y, x, y) */
int hos_math_oriented_box_box(const HosMathXf *a, const float q[4][4], float radius, const float g[2], HosMathBox *out);
/* 0x80ba6d80: a box given as centre and half extents (6 floats) under a 3x4 affine matrix (four float4 columns) */
int hos_math_affine_box(const float centre_extents[6], const float m[4][4], HosMathBox *out);
/* 0x800a8400: the bounding sphere of n >= 1 local spheres (16 bytes each), sphere i under palette[bone[i]]; out is read for
   its tail and written whole; stale = the 12 bytes the guest copies along from its stack */
int hos_math_model_sphere(const float (*spheres)[4], const uint16_t *bone, int n, const float (*palette)[4][4],
                          const uint8_t stale[12], HosMathSphere *out);
/* 0x817d9d80: the body as the function leaves it, the bytes it stores and the records it appends; 0 with *why */
int hos_math_body_box_update(const HosMathBodyIn *in, HosMathBodyOut *out, int *why);

/* the calling thread's reason the last kernel gave up (HOS_MATH_WHY_*), cleared by the call; values: the operation's
   operands and result (bits) */
int hos_math_last_why(uint64_t values[3]);

/* 0x817036a0 (relxf): the placement of b relative to a, 80 bytes: rows as a's columns times b's rows, the translation (b's
   high + low minus a's high + low, binary64) rotated by a's rows and split into a float (x, y, z, z) and what the float left
   (3 floats), and a zero word. Ported from HeyListen's native/include/hl/math/Support.h (commit 7412a10f, Sacrappy), as in
   Hookshot 732c2bd1 (NotRexed) */
typedef struct {
    float row[3][4];
    float hi[4];
    float lo[3];
    uint32_t zero;
} HosMathRelXf;
int hos_math_relative_transform(const HosMathXf *a, const HosMathXf *b, HosMathRelXf *out);

/* ---- the support point (0x817472e0): from HeyListen's native engine (native/include/hl/math/Support.h and
   native/src/math/Support.cpp, by Sacrappy: commit 7412a10f and its fixes 1bc4239a, 4bb9c91d), as merged into Hookshot
   (commit 732c2bd1, NotRexed); C++20 to C, operation for operation ---- */

/* The constants the function reads from its module's data, given by host/hos_math.c from guest memory at each call (so the
   kernel assumes none of them): the jump table's bytes by n & 3 (0 for a count of 1 mod 4, 14 for 2, 40 for 3, 88 for 0),
   the padding the two-vertex case gives its other two lanes (minus infinity in the game), the lane indices 0..3 and the
   step added to them each round, and the table that turns the three-vertex case's comparison mask into an index. */
typedef struct {
    uint8_t jump[4];
    float pad;
    uint32_t index[4];
    uint32_t step[4];
    int8_t select[8];
} HosMathSupportTables;

/* The vertex of `vertices` (n of them, 12 bytes each, x y z) with the largest dot product with dir (x, y, z; each product
   rounded, summed as (x dx + y dy) + z dz): in four lanes, a lane takes a vertex only when it is strictly greater; then the
   first of each pair of lanes on a tie, and the first pair on a tie; for exactly three vertices the last of those at the
   maximum. out receives that vertex's 12 bytes and, in the fourth word, its index or-ed with 0x3f000000. Reads no vertex
   past the n-th. 0, writing nothing, for n < 1, no array, a jump byte it does not know, or a value the rules above do not
   cover (dir's w is not used). */
int hos_math_support_point(const uint8_t *vertices, int32_t n, const float dir[4], const HosMathSupportTables *t,
                           uint8_t out[16]);

#endif
