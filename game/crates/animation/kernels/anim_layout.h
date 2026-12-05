/* The guest layouts the palette and bone kernels read and write, named (their specs: palette SPEC.md section 2, bones
   SPEC.md section 1). The Rust hooks read some of the same fields (src/layout.rs); src/ffi.rs's test holds the two
   equal through layout.c. Offsets are in bytes. */
#ifndef ANIM_LAYOUT_H
#define ANIM_LAYOUT_H

/* ---- the skinning palette: the model object, its resource, a world matrix, a palette entry ---- */
#define ANIM_PAL_OBJ_RESOURCE 0x00   /* u64: the model's resource */
#define ANIM_PAL_OBJ_WORLD 0x20      /* u64: the bones' world matrices */
#define ANIM_PAL_OBJ_READ 0x28       /* the object's bytes the kernel asks for */
#define ANIM_PAL_RES_INDICES 0x18    /* u64: the palette's bone indices (i16 each) */
#define ANIM_PAL_RES_INVERSE 0x20    /* u64: the inverse bind matrices */
#define ANIM_PAL_RES_SMOOTH 0x3a     /* u16: the smooth entries */
#define ANIM_PAL_RES_RIGID 0x3c      /* u16: the rigid entries */
#define ANIM_PAL_RES_READ 0x26       /* the resource's bytes the kernel asks for, from ANIM_PAL_RES_INDICES */
#define ANIM_PAL_WORLD_BYTES 64      /* one world matrix: four columns of four floats */
#define ANIM_PAL_COL1 16             /* a world matrix's columns 1 to 3 */
#define ANIM_PAL_COL2 32
#define ANIM_PAL_COL3 48
#define ANIM_PAL_ENTRY 48            /* one palette entry, and one inverse bind matrix: three rows of four floats */
#define ANIM_PAL_INDEX_BYTES 2       /* one bone index */

/* ---- the bone matrices: the pose header, an input record, an output record ---- */
#define ANIM_BONES_POSE_COUNT 0x0a   /* u16: the records (the header's first u64 is the input records' address) */
#define ANIM_BONES_POSE_MODE 0x0c    /* u8: bits 1 and 2 choose the quaternion way */
#define ANIM_BONES_IN_TRANSLATION 0x10
#define ANIM_BONES_IN_ROW_U 0x20     /* the first row sum, or the quaternion */
#define ANIM_BONES_IN_ROW_A 0x30     /* the second row sum */
#define ANIM_BONES_IN_FLAGS 0x40     /* u32: the transform flags */
#define ANIM_BONES_IN_WEIGHT 0x44    /* float: the weight sum */
#define ANIM_BONES_OUT_SCALE 0x10
#define ANIM_BONES_OUT_ROW0 0x20     /* the three rows of the matrix */
#define ANIM_BONES_OUT_ROW1 0x30
#define ANIM_BONES_OUT_ROW2 0x40
#define ANIM_BONES_OUT_TRANSLATION 0x50
#define ANIM_BONES_OUT_TRANSLATION_W 0x5c

#endif
