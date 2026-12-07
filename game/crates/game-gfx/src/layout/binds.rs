//! What the ported bind helpers read (`crate::binds`): agl's uniform/storage block bind (`f_80296c30`) and its two
//! inlined callers' copies (`f_801a2d70`, `f_801a6a40`), and gsys's shader program texture bind (`f_802a67c0`), in build
//! e0f3ccfa.
//!
//! REA evidence backing this layout (verified in `E:/LongshotTools/nvnre-rea/`):
//! - `f_80296c30` `procedure_pseudo_code`: `ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49`
//!   (`procedure_callers`: `ev_91d561d08c1feaf7eba82ab5d7f4954e567ed09b1bb6634ced908de03a8c35d9`, 543 callers)
//! - `f_801a2d70` `procedure_pseudo_code`: `ev_7ba844f42eacea4be340a6e53ec709ef1e448f8ab30a5278b1d62e8a8f9c49c0`
//!   (`procedure_callers`: `ev_db6fd79882d022273466f9ba2d42f8dd59a90c82b90b379c642096a0c3aaadcb`, 11 callers)
//! - `f_801a6a40` `procedure_pseudo_code`: `ev_86d790968170caf1212f0ec17c778b4d2a5c709ffc508f76eb0d240d51fbfcd6`
//!   (`procedure_callers`: `ev_2fd8cc58934c8984f22d348dcd983577a745dffe1b48b0d66620c3d345f27e48`, 8 callers)
//! - `f_802a67c0` `procedure_pseudo_code`: `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349`
//!   (`procedure_callers`: `ev_38a5fc595c454a1f4206e6e6ba6ca946ac57aed981e78d262ec246a188879436`, 111 callers)
//! - `0x8353e5d0` (`render.uniformBlockBind`) `procedure_pseudo_code`:
//!   `ev_7946c639d095d5a70ce7ced2d649b12c30bb226e549984aeeedcaae94466a1cf`
//! - `0x834bc160` (`render.storageBlockBind`) `procedure_pseudo_code`:
//!   `ev_5e21a9fd01af8723e4ca4ed0107a28b63ce4b011cb0f46626882ec33dfafcccd`
//! - GOT `xrefs`: `0x84cadb38` (`got_pfnc_nvnCommandBufferBindUniformBuffer`,
//!   `ev_ebe5421633cf8637cb4ee22c25b95f0a915be816e7cd36b87d3103687d24c6f6`), `0x84cadb40`
//!   (`got_pfnc_nvnCommandBufferBindStorageBuffer`,
//!   `ev_6e0ecfdfa598c5920eaa06170977b0209476d912fbe522fafdd669baea3628ef`), `0x84cadb48`
//!   (`got_pfnc_nvnDeviceGetTextureHandle`, `ev_19d11f60a0ce47a7b989bfd2852abdc967c6323c0a633aa88674823691f2bdfe`),
//!   `0x84cadb50` (`got_pfnc_nvnCommandBufferBindTexture`,
//!   `ev_c05e873436b37adbf5f40149cb495d17b7c30497bafaf44a0faee0507dc6ecc6`).
//! - `[REA-PENDING]`: `analyze_function`, `procedure_info`, `find_xrefs_to_name`, and `inspect_native_instruction`
//!   (offline cache only; `reamain` not mounted).

use crate::mem::Field;

// ---- the block bind (f_80296c30: x0 the block, x1 the draw context, w2 the location, w3 the index) ----

/// The block (x0; `ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49` `param_1`).
pub const BLOCK_REG: usize = 0;
/// The agl draw context (x1; `ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49` `param_2`).
pub const CONTEXT_REG: usize = 1;
/// The location word (w2; `ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49` `param_3`).
pub const LOCATION_REG: usize = 2;
/// Which of the block's ranges (w3; `ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49` `param_4`).
pub const INDEX_REG: usize = 3;

/// The block's vtable (`ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49` `*param_1`).
pub const BLOCK_VTABLE: Field<u64> = Field::new(0);
/// The vtable's alignment getter (`render.blockAlignFixed` or `render.blockAlignField`;
/// `ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49` `*param_1 + 0x28`).
pub const VTABLE_ALIGNMENT: Field<u64> = Field::new(0x28);
/// The vtable's bind (`render.uniformBlockBind` or `render.storageBlockBind`;
/// `ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49` `*param_1 + 0x50`).
pub const VTABLE_BIND: Field<u64> = Field::new(0x50);
/// The size of one range (32 bits; `ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49` `param_1[8]`).
pub const BLOCK_SIZE: Field<u32> = Field::new(0x40);
/// The ranges a buffering holds (16 bits; `ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49`
/// `*(ushort *)(param_1 + 9)`).
pub const BLOCK_RANGES: Field<u16> = Field::new(0x48);
/// The buffering in use is this byte's high nibble (`ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49`
/// `*(byte *)(param_1 + 0x4a)`).
pub const BLOCK_BUFFERING: Field<u8> = Field::new(0x4a);
/// The GPU address of the block's first range (`ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49`
/// `param_1[0x10]`).
pub const BLOCK_BASE: Field<u64> = Field::new(0x80);
/// The alignment the field getter answers (32 bits;
/// `ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49` `param_1[0x11]`).
pub const BLOCK_ALIGNMENT: Field<u32> = Field::new(0x88);
/// What the fixed getter answers (`ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49` `0x100`).
pub const FIXED_ALIGNMENT: u32 = 0x100;

/// The draw context's command buffer (`ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49`
/// `param_2 + 0xd8`; `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349` `param_2 + 0xd8`).
pub const CONTEXT_CMD: Field<u64> = Field::new(0xd8);
/// The command buffer's guest flag set to 1 by uniform binds (NVNcommandBuffer +0x10;
/// `ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49` `*(puVar21 + 2) = 1`;
/// `ev_7946c639d095d5a70ce7ced2d649b12c30bb226e549984aeeedcaae94466a1cf` `*(param_2 + 2) = 1`; `[REA-PENDING]`
/// `inspect_native_instruction`).
pub const CMD_GUEST_FLAG: Field<u8> = Field::new(0x10);

/// The stages a pipeline kind (the location's byte 3) binds, in the helpers' order: (stage, byte of the location that
/// holds its binding index). Verified across `ev_b7e67fc650acf6df66c8c4528af1822798115c5faea8c0354ad8fe9c3f5bfe49`,
/// `ev_7ba844f42eacea4be340a6e53ec709ef1e448f8ab30a5278b1d62e8a8f9c49c0`,
/// `ev_86d790968170caf1212f0ec17c778b4d2a5c709ffc508f76eb0d240d51fbfcd6`, and
/// `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349`.
pub const STAGES: &[(u8, &[(u8, u8)])] = &[
    (0xff, &[(0, 0), (1, 2), (2, 1)]),
    (0xfe, &[(1, 2), (6, 0), (7, 1)]),
    (0xfd, &[(5, 0)]),
    (0xfc, &[(8, 0)]),
    (0xfb, &[(0, 0), (1, 0), (2, 0), (5, 0), (6, 0), (7, 0)]),
];

// ---- the two inlined copies (f_801a2d70, f_801a6a40) ----

/// The draw context (x0; `ev_7ba844f42eacea4be340a6e53ec709ef1e448f8ab30a5278b1d62e8a8f9c49c0`,
/// `ev_86d790968170caf1212f0ec17c778b4d2a5c709ffc508f76eb0d240d51fbfcd6` `param_1`).
pub const COPY_CONTEXT_REG: usize = 0;
/// The shader object (x1; `param_2` in both copies).
pub const COPY_SHADER_REG: usize = 1;
/// The location's index in the shader's table (w2, signed; `param_3` in both copies).
pub const COPY_LOCATION_INDEX_REG: usize = 2;
/// The block or list of blocks (x3; `param_4` in both copies).
pub const COPY_BLOCK_REG: usize = 3;
/// Which of the block's ranges (w4; `param_5` in both copies).
pub const COPY_INDEX_REG: usize = 4;
/// The shader object's first link to its locations (`[[[x1 + 0x10] + 8] + 8]`;
/// `ev_7ba844f42eacea4be340a6e53ec709ef1e448f8ab30a5278b1d62e8a8f9c49c0`).
pub const SHADER_LOCATIONS: Field<u64> = Field::new(0x10);
/// The next two links (`ev_7ba844f42eacea4be340a6e53ec709ef1e448f8ab30a5278b1d62e8a8f9c49c0`).
pub const LOCATIONS_NEXT: Field<u64> = Field::new(8);
/// A location's stride in the table (`table + 4 * index + 4`;
/// `ev_7ba844f42eacea4be340a6e53ec709ef1e448f8ab30a5278b1d62e8a8f9c49c0`).
pub const LOCATION_STRIDE: u64 = 4;
/// The table's leading 4-byte skip (`ev_7ba844f42eacea4be340a6e53ec709ef1e448f8ab30a5278b1d62e8a8f9c49c0`).
pub const LOCATION_SKIP: u64 = 4;
/// The list's block in use (32 bits; `ev_7ba844f42eacea4be340a6e53ec709ef1e448f8ab30a5278b1d62e8a8f9c49c0`
/// `param_4 + 0x10`).
pub const LIST_CURRENT: Field<u32> = Field::new(0x10);
/// How many blocks the list holds (32 bits;
/// `ev_7ba844f42eacea4be340a6e53ec709ef1e448f8ab30a5278b1d62e8a8f9c49c0` `param_4 + 0x18`).
pub const LIST_COUNT: Field<u32> = Field::new(0x18);
/// The list's blocks (`ev_7ba844f42eacea4be340a6e53ec709ef1e448f8ab30a5278b1d62e8a8f9c49c0` `param_4 + 0x20`).
pub const LIST_BLOCKS: Field<u64> = Field::new(0x20);
/// One block's stride in the list (`ev_7ba844f42eacea4be340a6e53ec709ef1e448f8ab30a5278b1d62e8a8f9c49c0` `0x90`).
pub const LIST_STRIDE: u64 = 0x90;

// ---- the texture bind (f_802a67c0: x0 program, x1 context, w2 index, x3 texture) ----

/// The shader program (x0; `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349` `param_1`).
pub const TEX_PROGRAM_REG: usize = 0;
/// The draw context (x1; `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349` `param_2`).
pub const TEX_CONTEXT_REG: usize = 1;
/// The program's sampler index (w2; `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349` `param_3`).
pub const TEX_INDEX_REG: usize = 2;
/// The texture (x3; `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349` `param_4`).
pub const TEX_DATA_REG: usize = 3;
/// The program's lock word (32 bits; `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349`
/// `param_1 + 0x14`).
pub const PROGRAM_LOCK: Field<u32> = Field::new(0x14);
/// How many samplers the program has (32 bits;
/// `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349` `param_1 + 0x68`).
pub const PROGRAM_SAMPLERS: Field<u32> = Field::new(0x68);
/// The program's sampler entries (`ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349`
/// `param_1 + 0x70`).
pub const PROGRAM_SAMPLER_TABLE: Field<u64> = Field::new(0x70);
/// A sampler entry's size in bytes (`ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349` `<< 4`).
pub const SAMPLER_STRIDE: u64 = 16;
/// The texture's state word (32 bits; `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349`
/// `param_4 + 0xec`; `[REA-PENDING]` `inspect_native_instruction` at `+0xec` CAS).
pub const TEXTURE_LOCK: Field<u32> = Field::new(0xec);
/// [`TEXTURE_LOCK`]'s held bit (bit 31; `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349`
/// `0x80000000`).
pub const TEXTURE_HELD: u32 = 1 << 31;
/// [`TEXTURE_LOCK`]'s sampler-dirty bits (`ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349`
/// `uVar7 & 0x3e`).
pub const TEXTURE_SAMPLER_DIRTY: u32 = 0x3e;
/// [`TEXTURE_LOCK`]'s view-dirty bit (`ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349`
/// `uVar7 & 1`).
pub const TEXTURE_VIEW_DIRTY: u32 = 1;
/// The texture's view flags (8 bits; `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349`
/// `param_4 + 0xf0`).
pub const TEXTURE_VIEW_FLAGS: Field<u8> = Field::new(0xf0);
/// [`TEXTURE_VIEW_FLAGS`]' bits that make a view (bits 1 and 5;
/// `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349`).
pub const TEXTURE_VIEW_KINDS: u8 = 0x22;
/// The texture's descriptor id (32 bits; `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349`
/// `param_4 + 0x68`).
pub const TEXTURE_ID: Field<u32> = Field::new(0x68);
/// The sampler's descriptor id (16 bits, sign-extended;
/// `ev_bfa16d5ce56865cb2dbd9984fe076e37e29d6d54d99f535c1faf28237e0c3349` `*(short *)(param_4 + 0xf2)`).
pub const TEXTURE_SAMPLER: Field<i16> = Field::new(0xf2);
