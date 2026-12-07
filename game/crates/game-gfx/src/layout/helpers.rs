//! Build `e0f3ccfa` offsets, register conventions, GOT/RODATA pointers, and ARM64 signatures for the E1 compute
//! helpers (`program::bind`, `binds19::apply`, `events::{signal,wait}`, `barrier_helper`, `ubo_bind_fast`) and the
//! list-gated E0 bind callbacks (`binds`).
//!
//! REA evidence backing this layout (verified in `E:/LongshotTools/nvnre-rea/` and `main-nvnre.exe` via
//! `llvm-objdump.exe`):
//! - `0x802a1760` (`program::bind`) `procedure_pseudo_code`:
//!   `ev_8a185fd107facc73fce0c43a8cebf065463fdf311b23950b4b28e514a9e66850`,
//!   `pc2`: `ev_663ea30be4b98749557325075d8c8e37063ec44504ea7e44e04ea0115947be85`,
//!   `callers2`: `ev_d673b91e1e86131298b8fb2011b2002c015d2e1cd5d95c27af56b013a0a7fd1e`
//! - `0x8067e350` (`binds19::apply`) `procedure_pseudo_code`:
//!   `ev_8a3ab1c03a37d93ad9184e1e20365579d15042fcee940a8c98d562950caf1c98`,
//!   `pc2`: `ev_7cef40fbabd32c6c13b0a54d9a719a5c5edf546200589f0c9ca5575dc6ec0ba4`,
//!   `callers2`: `ev_6ca230c34b7ee7e60839554593dd0b55f1824d47fc81cc6bb000f5e0c1b67c45` (11 callers)
//! - `0x834bbd40` (`events::signal`) `procedure_pseudo_code`:
//!   `ev_21e21eed97efe659a815df71e21c86cef863975e0558aab53c88795c103ec4ec`,
//!   `pc2`: `ev_5e3d97296c1bfae293ff0613062d2bd85c51845c81355ffabd74027fae129ab3`,
//!   `callers`: `ev_8b53b772402624a0a38400b03fde1331267f3bc49ce8e143ece007f3409f9b9c`,
//!   `callers2`: `ev_4d9818b3ab87a7d440b2cb3dd45ef43deb210755d28156cccd03d06db8248a59` (6 callers)
//! - `0x834bbe40` (`events::wait`) `procedure_pseudo_code`:
//!   `ev_1dce1d367434570df8fbfed4f19e2ad9ca54d14cae21931f9be5e31731fde675`,
//!   `pc2`: `ev_ef78c8c8d9275f18619e0ed5dc7fff3da3ed9ee0537af9bc5f15d63b195465f5`,
//!   `callers`: `ev_6964b4d72e82a96e6a9f2d888692de25542daa57707f3f43304a62fe0ea2bb4d`,
//!   `callers2`: `ev_aeaec8818a161d7246b378be6890e2ad12ad3c56fc8f94e34d9f4ce55ac1f667` (6 callers)
//! - `0x809ebc00` (`barrier_helper`) `procedure_pseudo_code`:
//!   `ev_42e2d3ea3cd042abccd42c76dc86f554d92e15e476326175b6ff9fac73881809`,
//!   `pc2`: `ev_5f800e6d24add2717bfa441195d5fd7dcf614b1d3970c97e71491d674660ea41`,
//!   `callers2`: `ev_5ca5fe189a66d4de94b40a3b2e680d514321674cfe3c4f92abc410575c102ac9`
//! - `0x8353e5d0` (`ubo_bind_fast`) `procedure_pseudo_code`:
//!   `ev_7946c639d095d5a70ce7ced2d649b12c30bb226e549984aeeedcaae94466a1cf`,
//!   `pc2`: `ev_aaff44926cb8f385288d842953e05acc7707b49f1ead6cb16e13ea5db5b2b0ae`,
//!   `callers`: `ev_6f328ccdc00f5e84d122e446103b9771cad008c85ce5ed80da150cd39ba86503`,
//!   `callers2`: `ev_7d750d3b854cd034326ca69a0bfb1aef3107542c6b759d4ce8b98bbf5dad22a4` (8 callers)
//! - E0 bind helpers `pc2`/`callers2`:
//!   - `0x80296c30`: `ev_9aabf1ab2c7b8270f722d8aaa2369ed9bb3adcc4bd7eb695d1ae864d74a0ccd1`,
//!     `callers2`: `ev_4d88d655999e30de0ce96f335346347e0bcd25c3103ac18704931bb80641bc33`
//!   - `0x801a2d70`: `ev_ea11de656d0ab0112a2c8521498d073d558d573775744abc4c67fdfedb4691fe`,
//!     `callers2`: `ev_1aa7021deece71796d5c8f57458503e73cc47f1dc36f03d06e9710cc4b595a26`
//!   - `0x801a6a40`: `ev_0833645f1ad3c7b0eda96bac9de20b8f52b739308ea23029ca7c2ec8eb904711`,
//!     `callers2`: `ev_41b633e068a8a20bce43046c3ee9076025f1848e4807e2ca5a0ae5238b680b1c`
//!   - `0x802a67c0`: `callers2`: `ev_4bcfe1c46c15f538908b00b55ab9e248ecbc4152d9c88e75796f6991538ca850`
//! - GOT/global `xrefs2`:
//!   - `0x84cad9c8` (`BindProgram` -> `0x84d67c60`): `ev_c458e65ac9073ee9952c5b54d206cd90241a8ca160558b63ac2d762122feb6e8`
//!     / `ev_418d9924acc537701e033079f0415f64e513e31168e8314c613d700cd777fed4`
//!   - `0x84cadb38` (`BindUniformBuffer` -> `0x84d67c78`): `ev_ed5c598b846ff1f94395d0ea0ea9ee3af70fc4d1b602abd1bb51c742b563f1a6`
//!     / `ev_f4b7d5ed83430fbe3ab5ed4baf70efcce2cff833fd31c318b6c9d877bd08ad5e`
//!   - `0x84cadb40` (`BindStorageBuffer` -> `0x84d67ca0`): `ev_2a9c453ab696e7e4df4150aa81e42a5b67e1289a3d699f517b9f69467b50d163`
//!     / `ev_27274702169c696cb5fb9fad0792f4a7e0ed00c5228fa19fe3994c94d6595f47`
//!   - `0x84cadaa8` (`Barrier` -> `0x84d67fd8`): `ev_dcc27ab7a74db3d52aef186409c81c975729525eb6fb3c03d5ae01dd74f4f442`
//!     / `ev_b0edf75ee219a2a4a2560a59421dd97e517ba224103bdc478c081681914f3e90`
//!   - `0x84caea18` (`SignalEvent` -> `0x84d68168`): `ev_3d9cac33de64b31fc785c48b7ff23f72da3dcaeb4356779cae2a65689a07c495`
//!     / `ev_44b1ac83e9324a0375fa0832e5256295873c219d751431af19fc2c930148ac63`
//!   - `0x84caea20` (`WaitEvent` -> `0x84d68170`): `ev_c1bfa56cf041fb564d03b813bdc74b86d1e007471d9c4031c4cafc774690755e`
//!     / `ev_07917ce3d4e87909c4264b229151b6e1a881c8cd51b7e8cf91721c63feb71af2`
//!   - `0x84ca2d60` (`compute.renderer` -> `0x84e9fca8`): `ev_ef4b84cb410790a2007ecef02460118ece74299b39b45a014e3e6c7f4ebc1afb`
//! - `[REA-PENDING]`: GOT/global `xrefs2` for `0x84ca2da8`, `0x84ca2dd8`, `0x84ca6db8`, `0x84cb4fd0`,
//!   `0x84cb56e0`, `0x84cb56e8`, `0x84cb4fa8`, `0x84cb4fb8` are absent from the offline cache and were verified via
//!   `llvm-objdump.exe` on `main-nvnre.exe` instead.

use crate::mem::Field;

// ---- program::bind (f_802a1760: x0 program, x1 context) ----

/// `0x802a1760` (`compute.programBind`): shader program (`x0`, `param_1`).
pub const PROG_REG: usize = 0;
/// `0x802a1760` (`compute.programBind`): draw context (`x1`, `param_2`).
pub const PROG_CONTEXT_REG: usize = 1;

/// Program's busy/lock word (`u32`; `+0x10`, non-zero lifts).
pub const PROG_LOCK: Field<u32> = Field::new(0x10);
/// Whether the program carries a shared uniform block (`u32`; `+0x18`).
pub const PROG_HAS_UBO: Field<u32> = Field::new(0x18);
/// Uniform location word (`u32`; `+0x1c`).
pub const PROG_LOCATION: Field<u32> = Field::new(0x1c);
/// Program active/enabled flag byte (`u8`; `+0x20`, bit 0 must be set).
pub const PROG_FLAGS: Field<u8> = Field::new(0x20);
/// Offset of the embedded `NVNprogram` object inside the game program struct (`+0xc0`).
pub const PROG_NVN_OFFSET: u64 = 0xc0;

/// Stage mask when recording in compute-only mode (`DL_REC_MODE == 1`, `NVN_SHADER_STAGE_COMPUTE_BIT`).
pub const PROG_STAGES_COMPUTE: u32 = 0x20;
/// Stage mask for non-compute recording modes (`all stages`).
pub const PROG_STAGES_ALL: u32 = 0xff;

/// GOT slot (`0x84cb4fd0`) holding `0x84ea1888` (the shared program uniform data pointer slot).
#[allow(dead_code)]
pub const PROGRAM_UNIFORM_GOT: u64 = 0x84cb_4fd0;
/// Static address (`0x84ea1888`) storing the shared program uniform block pointer (`program.uniformData`).
pub const PROGRAM_UNIFORM_DATA: u64 = 0x84ea_1888;
/// Shared program UBO object's GPU address (`u64`; `+0x78`).
pub const UBO_OBJ_ADDR: Field<u64> = Field::new(0x78);
/// Shared program UBO object's byte size (`u64`; `+0x38`).
pub const UBO_OBJ_SIZE: Field<u64> = Field::new(0x38);

// ---- binds19::apply (f_8067e350: x0 obj, x1 context, x2 program, w3 index) ----

/// `0x8067e350` (`compute.binds19`): descriptor owner object (`x0`, `param_1`).
pub const BINDS19_OBJ_REG: usize = 0;
/// `0x8067e350` (`compute.binds19`): draw context (`x1`, `param_2`).
pub const BINDS19_CONTEXT_REG: usize = 1;
/// `0x8067e350` (`compute.binds19`): shader program (`x2`, `param_3`).
pub const BINDS19_PROG_REG: usize = 2;
/// `0x8067e350` (`compute.binds19`): signed array element index (`w3`, `param_4`; `-1` skips block 3).
pub const BINDS19_INDEX_REG: usize = 3;

/// Offset of block 1 inside `obj` (`+0x2a98`).
pub const BINDS19_BLOCK1_OFF: u64 = 0x2a98;
/// Offset of block 2 inside `obj` (`+0x2b20`).
pub const BINDS19_BLOCK2_OFF: u64 = 0x2b20;
/// Base offset of block 3 array inside `obj` (`+0x2bb0`).
pub const BINDS19_BLOCK3_BASE_OFF: u64 = 0x2bb0;
/// Stride of each block 3 element inside `obj` (`0x90`).
pub const BINDS19_BLOCK3_STRIDE: u64 = 0x90;

/// Program lock word checked by `0x8067e350` (`u32`; `+0x14`, non-zero lifts).
pub const BINDS19_PROG_LOCK: Field<u32> = Field::new(0x14);
/// Pointer to block 1 location word (`u64`; `+0x50`).
pub const BINDS19_PROG_LOC1: Field<u64> = Field::new(0x50);
/// Program bind mode discriminant (`u32`; `+0x58`: `< 2` reads block 3 location at `+0x00`, else `+0x10`).
pub const BINDS19_PROG_KIND: Field<u32> = Field::new(0x58);
/// Pointer to block 2 location word (`u64`; `+0x60`; block 3 uses `+0x00` or `+0x10` relative to this pointer).
pub const BINDS19_PROG_LOC2: Field<u64> = Field::new(0x60);

// ---- events::signal (f_834bbd40) and events::wait (f_834bbe40) ----

/// `0x834bbd40` / `0x834bbe40`: game event object (`x0`, `param_1`).
pub const EVENT_REG: usize = 0;
/// `0x834bbd40` / `0x834bbe40`: display list (`x1`, `param_2`).
pub const EVENT_DL_REG: usize = 1;

/// Counter value stored in the event (`u32`; `+0x0c`).
pub const EVENT_VALUE: Field<u32> = Field::new(0x0c);
/// Event slot index (`i16`; `+0x10`; `-1` triggers lazy allocation).
pub const EVENT_SLOT: Field<i16> = Field::new(0x10);
/// Mutex embedded inside the event object (`+0x18`).
pub const EVENT_MUTEX_OFF: u64 = 0x18;

/// Static pointer target of `0x84ca6db8` (`events.counter`): `0x84e9fc78`.
pub const EVENTS_COUNTER_DATA: u64 = 0x84e9_fc78;
/// Atomic event counter offset inside `*events.counter` (`+0x10`).
pub const EVENTS_COUNTER_VAL_OFF: u64 = 0x10;

/// Static pointer target of `0x84ca2d60` (`compute.renderer`): `0x84e9fca8`.
pub const RENDERER_DATA: u64 = 0x84e9_fca8;
/// Atomic event slot allocator offset inside renderer (`+0x2d0`).
pub const RENDERER_EVENT_SLOT_OFF: u64 = 0x2d0;
/// Event ring capacity inside renderer (`u32`; `+0x2d8`).
pub const RENDERER_EVENT_CAP: Field<u32> = Field::new(0x2d8);
/// Event `NVNevent` array base pointer inside renderer (`u64`; `+0x2e0`).
pub const RENDERER_EVENTS_PTR: Field<u64> = Field::new(0x2e0);
/// Stride of each `NVNevent` entry (`0x48` bytes).
pub const EVENT_ENTRY_STRIDE: u64 = 0x48;

/// Bit 1 of `g_ptr + 0x272`: when set, `events::signal` is skipped.
pub const SIGNAL_G_DISABLE_BIT: u16 = 1 << 1;
/// Bit 4 of `g_ptr + 0x272`: when set, `events::wait` is skipped.
pub const WAIT_G_DISABLE_BIT: u16 = 1 << 4;
/// Bit 7 of queue slot flags (`+0x88`): must be set for `events::signal`.
pub const QUEUE_SIGNAL_ENABLE_BIT: u16 = 1 << 7;
/// Bit 8 of queue slot flags (`+0x88`): must be set for `events::wait`.
pub const QUEUE_WAIT_ENABLE_BIT: u16 = 1 << 8;

/// NVN sync condition `EQUAL` (`0`) emitted in `MkwVkEngEvent::mode` by `0x834bbd40` and `0x834bbe40`
/// (verified against `nvn_native.c` and `0x834bbd40` `mov w2, wzr` at `0x834bbe08`).
pub const EVENT_MODE_EQUAL: u32 = 0;

// ---- barrier_helper (f_809ebc00: x0 obj, x1 context, x2 flags_ptr) ----

/// `0x809ebc00` (`compute.barrierHelper`): helper object (`x0`, `param_1`).
pub const BARRIER_OBJ_REG: usize = 0;
/// `0x809ebc00` (`compute.barrierHelper`): draw context (`x1`, `param_2`).
pub const BARRIER_CONTEXT_REG: usize = 1;
/// `0x809ebc00` (`compute.barrierHelper`): pointer to barrier flags word (`x2`, `param_3`).
pub const BARRIER_FLAGS_PTR_REG: usize = 2;

/// Non-zero pointer enables barrier emission (`u64`; `+0x10`).
pub const BARRIER_OBJ_ENABLED: Field<u64> = Field::new(0x10);
/// Renderer barrier config byte (`u8`; `+0x9cc`: bit 1 adds `0x100` to `0x10` base flags).
pub const RENDERER_BARRIER_FLAGS: Field<u8> = Field::new(0x9cc);

// ---- ubo_bind_fast (f_8353e5d0: x0 block, x1 cmd, w2 stage, w3 slot, x4 addr, x5 size) ----

/// `0x8353e5d0` (`compute.uboBindFast`): direct `NVNcommandBuffer*` (`x1`, NOT a context).
pub const UBO_FAST_CMD_REG: usize = 1;
/// `0x8353e5d0` (`compute.uboBindFast`): NVN shader stage (`w2`).
pub const UBO_FAST_STAGE_REG: usize = 2;
/// `0x8353e5d0` (`compute.uboBindFast`): uniform buffer binding slot (`w3`).
pub const UBO_FAST_SLOT_REG: usize = 3;
/// `0x8353e5d0` (`compute.uboBindFast`): GPU address (`x4`).
pub const UBO_FAST_ADDR_REG: usize = 4;
/// `0x8353e5d0` (`compute.uboBindFast`): byte size (`x5`).
pub const UBO_FAST_SIZE_REG: usize = 5;

// ---- verified ARM64 signatures (build e0f3ccfa; each matches 1x in .text) ----

/// `sites.toml` entry signature record (`fn_addr`, `signature_offset`, masked hex words).
#[allow(dead_code)]
pub struct SiteSignature {
    /// Entry virtual address in `main-nvnre.exe`.
    pub fn_addr: u64,
    /// Offset from `fn_addr` where the signature begins.
    pub offset: u64,
    /// Masked ARM64 instruction words matching `game/sites/sites.toml`.
    pub pattern: &'static str,
}

/// ARM64 signatures verified via `llvm-objdump.exe` on `E:/LongshotTools/nvnre-rea/main-nvnre.exe`.
#[allow(dead_code)]
pub const SIGNATURES: &[(&str, SiteSignature)] = &[
    (
        "compute.programBind",
        SiteSignature {
            fn_addr: 0x802a_1760,
            offset: 0x20,
            pattern: "91004008 aa0003f3 b8bfc109 35000009/ff00001f 39408268 36000008/fff8001f",
        },
    ),
    (
        "compute.binds19",
        SiteSignature {
            fn_addr: 0x8067_e350,
            offset: 0x24,
            pattern: "b81f43a3 f81f83a1 91005048 9140081b 5285530b aa0203f3",
        },
    ),
    (
        "compute.eventSignal",
        SiteSignature {
            fn_addr: 0x834b_bd40,
            offset: 0x58,
            pattern: "910b4108 b8290108 79002288 91006280 94000000/fc000000 f94002a8 7944e509 37080009/fff8001f",
        },
    ),
    (
        "compute.eventWait",
        SiteSignature {
            fn_addr: 0x834b_be40,
            offset: 0x58,
            pattern: "910b4108 b8290108 79002288 91006280 94000000/fc000000 f94002a8 7944e509 37200009/fff8001f",
        },
    ),
    (
        "compute.barrierHelper",
        SiteSignature {
            fn_addr: 0x809e_bc00,
            offset: 0x0,
            pattern: "f9400808 b4000008/ff00001f b9400049 12000528 37100009/fff8001f 34000008/ff00001f",
        },
    ),
    (
        "compute.uboBindFast",
        SiteSignature {
            fn_addr: 0x8353_e5d0,
            offset: 0x0,
            pattern: "90000008/9f00001f 910ad108 52800029 b862d908 39004029 90000009/9f00001f",
        },
    ),
    (
        "compute.ssboBindFast",
        SiteSignature {
            fn_addr: 0x834b_c160,
            offset: 0x0,
            pattern: "90000008/9f00001f aa0103e0 2a0203e1 2a0303e2 aa0403e3 aa0503e4 f945a108",
        },
    ),
    (
        "compute.bindBlock",
        SiteSignature {
            fn_addr: 0x8029_6c30,
            offset: 0x24,
            pattern: "f9400009 90000018/9f00001f 39412814 f9404013 aa0203e8 aa0003f6",
        },
    ),
    (
        "compute.bindBlockListed",
        SiteSignature {
            fn_addr: 0x801a_2d70,
            offset: 0x1c,
            pattern: "b9401068 b9401869 f940106a 6b09011f 52801209 1a9f3108",
        },
    ),
    (
        "compute.bindBlockShader",
        SiteSignature {
            fn_addr: 0x801a_6a40,
            offset: 0x20,
            pattern: "f9400828 90000019/9f00001f 39412874 f9404073 79409075 b9404077",
        },
    ),
    (
        "compute.bindTexture",
        SiteSignature {
            fn_addr: 0x802a_67c0,
            offset: 0x20,
            pattern: "91005008 aa0103f3 b8bfc109 35000009/ff00001f b9406808 f9403809",
        },
    ),
];
