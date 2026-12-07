//! Ported F23 named-block reflection binders (`0x805848d0`, `0x80585c40`) for F31 compute passes.
//!
//! Both functions resolve a uniform/storage block name across up to 7 NVN shader stages (rebuilding a packed 32-bit
//! `(kind, s1, s2, s0)` location word identical to the game's reflection loop) and then delegate binding to
//! [`binds::prepare_block_binds`] + [`binds::apply_block_binds`].

use game_sites::SiteCx;
use guest::GuestCtx;

use crate::Locations;
use crate::binds::{self, Outcome};
use crate::engine::{Backend, ListId, Port};
use crate::layout::binds as binds_layout;
use crate::layout::compute_f31 as layout;
use crate::{mem, objects};

static BIND_NAMED_BLOCK_PORT: Port = Port::new("compute.f31.bindNamedBlock");
static BIND_NAMED_BLOCK_LISTED_PORT: Port = Port::new("compute.f31.bindNamedBlockListed");

/// Maximum C-string length scanned from guest memory before lifting.
const MAX_CSTR_LEN: u64 = 4096;

#[derive(Clone, Copy)]
struct StageState {
    kind: u32,
    s1: u32,
    s2: u32,
    s0: u32,
}

impl Default for StageState {
    fn default() -> Self {
        Self { kind: 0xff, s1: 0xff, s2: 0xff, s0: 0xff }
    }
}

impl StageState {
    fn pack(self) -> u32 {
        ((self.kind & 0xff) << 24) | ((self.s1 & 0xff) << 16) | ((self.s2 & 0xff) << 8) | (self.s0 & 0xff)
    }

    fn update(&mut self, stage: usize, val: u32) {
        match stage {
            0 | 2 => {
                if self.kind != 0xff {
                    if val == u32::MAX {
                        return;
                    }
                    self.s2 = 0xff;
                    self.s0 = 0xff;
                    if self.kind != 0xfe {
                        self.s1 = 0xff;
                    }
                }
                self.kind = 0xff;
                if stage == 0 {
                    self.s0 = val;
                } else {
                    self.s2 = val;
                }
            }
            1 => {
                if self.kind < 0xfe {
                    if val != u32::MAX {
                        self.kind = 0xff;
                        self.s2 = 0xff;
                        self.s0 = 0xff;
                        self.s1 = val;
                    }
                } else {
                    self.s1 = val;
                }
            }
            3 => {
                if self.kind != 0xfd {
                    if val == u32::MAX {
                        return;
                    }
                    self.s1 = 0xff;
                    self.s2 = 0xff;
                }
                self.kind = 0xfd;
                self.s0 = val;
            }
            4 | 5 => {
                if self.kind != 0xfe {
                    if val == u32::MAX {
                        return;
                    }
                    if self.kind != 0xff {
                        self.s1 = 0xff;
                    }
                    self.s2 = 0xff;
                    self.s0 = 0xff;
                }
                self.kind = 0xfe;
                if stage == 4 {
                    self.s0 = val;
                } else {
                    self.s2 = val;
                }
            }
            6 if val != u32::MAX => {
                self.s1 = 0xff;
                self.kind = 0xfc;
                self.s2 = 0xff;
                self.s0 = val;
            }
            _ => {}
        }
    }
}

fn read_cstr(ptr: u64) -> Option<Vec<u8>> {
    let mut out = Vec::new();
    for i in 0..MAX_CSTR_LEN {
        let b = mem::read::<u8>(ptr, i)?;
        if b == 0 {
            return Some(out);
        }
        out.push(b);
    }
    None
}

struct QueryName {
    full: Vec<u8>,
    truncated: Option<Vec<u8>>,
}

impl QueryName {
    fn from_guest(ptr: u64) -> Option<Self> {
        let full = read_cstr(ptr)?;
        let truncated = full.iter().position(|&b| b == b'[').map(|pos| {
            let take = pos.min(layout::MAX_TRUNCATED_NAME_LEN);
            full[..take].to_vec()
        });
        Some(Self { full, truncated })
    }

    fn matches(&self, candidate: &[u8]) -> bool {
        candidate == self.full || self.truncated.as_deref() == Some(candidate)
    }
}

fn table_offset(stage: usize, mode: u8) -> Option<u64> {
    match (stage, mode) {
        (0, 0) | (3, 2) | (4, 1) | (6, 3) => Some(layout::SHADER_TBL_A),
        (2, 0) | (5, 1) => Some(layout::SHADER_TBL_B),
        (1, m) if m < 2 => Some(layout::SHADER_TBL_C),
        _ => None,
    }
}

fn lookup_stage_slot(shader: u64, off: u64, name_ptr: u64, query_cache: &mut Option<QueryName>) -> Option<u32> {
    let tbl = mem::read::<u64>(shader, off)?;
    if tbl == 0 {
        return Some(u32::MAX);
    }
    let count = layout::TBL_COUNT.read(tbl)?;
    let entries = mem::read::<u64>(tbl, layout::TBL_ENTRIES.offset())?;
    for i in 0..count {
        if query_cache.is_none() {
            *query_cache = Some(QueryName::from_guest(name_ptr)?);
        }
        let query = query_cache.as_ref()?;
        let entry = entries.wrapping_add(u64::from(i).wrapping_mul(layout::TBL_ENTRY_STRIDE));
        let ename_ptr = layout::TBL_ENTRY_NAME.read_ptr(entry)?;
        let ename = read_cstr(ename_ptr)?;
        if query.matches(&ename) {
            return layout::TBL_ENTRY_SLOT.read(entry);
        }
    }
    Some(u32::MAX)
}

fn resolve_named_location(shader: u64, name_ptr: u64) -> Option<u32> {
    let lock = layout::SHADER_LOCK.read(shader)?;
    if lock != 0 {
        return None;
    }
    let mask = layout::SHADER_STAGE_MASK.read(shader)?;
    let mode = layout::SHADER_MODE.read(shader)?;

    let mut state = StageState::default();
    let mut query_cache: Option<QueryName> = None;

    for (stage, &bit) in layout::STAGE_MASK_BITS.iter().enumerate() {
        let val = if (bit & u32::from(mask)) == 0 {
            u32::MAX
        } else {
            if stage == 1 && mode >= 2 {
                if state.kind > 0xfd {
                    state.s1 = u32::MAX;
                }
                continue;
            }
            if stage == 3 && mode != 2 {
                if state.kind == 0xfd {
                    state.s0 = u32::MAX;
                }
                continue;
            }
            match table_offset(stage, mode) {
                Some(off) => lookup_stage_slot(shader, off, name_ptr, &mut query_cache)?,
                None => u32::MAX,
            }
        };
        state.update(stage, val);
    }

    Some(state.pack())
}

fn listed_block(list: u64) -> Option<u64> {
    let current = binds_layout::LIST_CURRENT.read(list)?;
    let count = binds_layout::LIST_COUNT.read(list)?;
    let k = if current < count { current } else { 0 };
    let blocks = binds_layout::LIST_BLOCKS.read(list)?;
    Some(blocks.wrapping_add(i64::from(k.cast_signed()).cast_unsigned().wrapping_mul(binds_layout::LIST_STRIDE)))
}

fn bind_block_resolved(g: &GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations, block: u64) -> Outcome {
    let context = g.x(layout::F23_CONTEXT_REG);
    let shader = g.x(layout::F23_SHADER_REG);
    let name_ptr = g.x(layout::F23_NAME_REG);

    let Some(location) = resolve_named_location(shader, name_ptr) else {
        return Outcome::Lifted;
    };
    let Some(plan) = binds::prepare_block_binds(locs, block, context, location, 0) else {
        return Outcome::Lifted;
    };
    binds::apply_block_binds(b, l, &plan);
    Outcome::Done { x0: None }
}

/// Port of `0x805848d0` (`compute.f31.bindNamedBlock`: `x0` context, `x1` shader, `x2` name, `x3` block).
pub fn bind_named_block(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    bind_block_resolved(g, b, l, locs, g.x(layout::F23_TARGET_REG))
}

/// Port of `0x80585c40` (`compute.f31.bindNamedBlockListed`: `x0` context, `x1` shader, `x2` name, `x3` list).
pub fn bind_named_block_listed(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    let Some(block) = listed_block(g.x(layout::F23_TARGET_REG)) else {
        return Outcome::Lifted;
    };
    bind_block_resolved(g, b, l, locs, block)
}

fn list_from_context(g: &GuestCtx<'_>) -> Option<ListId> {
    let context = g.x(layout::F23_CONTEXT_REG);
    let cmd = binds_layout::CONTEXT_CMD.read(context)?;
    objects::list_of(g, cmd)
}

fn gate_with(
    g: &mut GuestCtx<'_>,
    b: &dyn Backend,
    locs: &dyn Locations,
    f: fn(&mut GuestCtx<'_>, &dyn Backend, ListId, &dyn Locations) -> Outcome,
) -> i32 {
    let Some(l) = list_from_context(g) else { return 0 };
    match f(g, b, l, locs) {
        Outcome::Done { .. } => 1,
        Outcome::Lifted => 0,
    }
}

/// List-gated inner dispatcher for `compute.f31.bindNamedBlock` (`0x805848d0`).
pub fn gate_bind_named_block(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    gate_with(g, b, locs, bind_named_block)
}

/// List-gated inner dispatcher for `compute.f31.bindNamedBlockListed` (`0x80585c40`).
pub fn gate_bind_named_block_listed(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    gate_with(g, b, locs, bind_named_block_listed)
}

/// `compute.f31.bindNamedBlock` (`0x805848d0`, `at = "entry"`, `can_return = true`).
pub fn on_bind_named_block(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (BIND_NAMED_BLOCK_PORT.backend(), crate::locations()) else { return 0 };
    gate_bind_named_block(cx.guest(), b, locs)
}

/// `compute.f31.bindNamedBlockListed` (`0x80585c40`, `at = "entry"`, `can_return = true`).
pub fn on_bind_named_block_listed(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (BIND_NAMED_BLOCK_LISTED_PORT.backend(), crate::locations()) else {
        return 0;
    };
    gate_bind_named_block_listed(cx.guest(), b, locs)
}

#[cfg(test)]
mod tests {
    use guest::GuestCtx;
    use host_sys::fake;
    use host_sys::gfx_engine::{MKWVK_ENG_STORAGE, MKWVK_ENG_UNIFORM, MkwVkEngListDesc, MkwVkEngRange};

    use super::*;
    use crate::engine::ListId;
    use crate::mem;
    use crate::objects;
    use crate::trace::{Call, Trace};

    const GETTER_FIXED: u64 = 0x8000_1000;
    const GETTER_FIELD: u64 = 0x8000_2000;
    const UNIFORM_BIND: u64 = 0x8000_3000;
    const STORAGE_BIND: u64 = 0x8000_4000;

    const DATA: u64 = 0x8b00_0000;
    const VTABLE_UBO: u64 = DATA;
    const VTABLE_SSBO: u64 = DATA + 0x100;
    const CONTEXT: u64 = DATA + 0x1000;
    const CMD: u64 = DATA + 0x2000;
    const SHADER: u64 = DATA + 0x3000;
    const BLOCK: u64 = DATA + 0x4000;
    const LIST: u64 = DATA + 0x5000;
    const BLOCK_ARR: u64 = DATA + 0x6000;
    const TBL_A: u64 = DATA + 0x7000;
    const TBL_B: u64 = DATA + 0x7400;
    const ENTRIES_A: u64 = DATA + 0x8000;
    const ENTRIES_B: u64 = DATA + 0x8400;
    const NAME_BUF: u64 = DATA + 0x9000;
    const ENTRY_STRS: u64 = DATA + 0x9400;

    struct TestLocs;
    impl Locations for TestLocs {
        fn func(&self, name: &str) -> Option<u64> {
            match name {
                "render.blockAlignFixed" => Some(GETTER_FIXED),
                "render.blockAlignField" => Some(GETTER_FIELD),
                "render.uniformBlockBind" => Some(UNIFORM_BIND),
                "render.storageBlockBind" => Some(STORAGE_BIND),
                _ => None,
            }
        }
    }

    fn write_cstr(addr: u64, bytes: &[u8]) {
        for (i, &b) in bytes.iter().enumerate() {
            assert!(mem::write::<u8>(addr, i as u64, b));
        }
        assert!(mem::write::<u8>(addr, bytes.len() as u64, 0));
    }

    fn write_block(addr: u64, vtable: u64, align: u32, base: u64, size: u32) {
        assert!(mem::write::<u64>(addr, 0, vtable));
        assert!(mem::write::<u32>(addr, 0x40, size));
        assert!(mem::write::<u16>(addr, 0x48, 2));
        assert!(mem::write::<u8>(addr, 0x4a, 0x10));
        assert!(mem::write::<u64>(addr, 0x80, base));
        assert!(mem::write::<u32>(addr, 0x88, align));
    }

    fn write_table(tbl: u64, entries_ptr: u64, items: &[(&[u8], u32)], str_base: &mut u64) {
        assert!(mem::write::<u32>(tbl, 0x20, items.len() as u32));
        assert!(mem::write::<u64>(tbl, 0x24, entries_ptr));
        for (i, &(name, slot)) in items.iter().enumerate() {
            let s_addr = *str_base;
            write_cstr(s_addr, name);
            *str_base += (name.len() as u64 + 16) & !15;
            let ent = entries_ptr + (i as u64) * 16;
            assert!(mem::write::<u64>(ent, 0, s_addr));
            assert!(mem::write::<u32>(ent, 8, slot));
        }
    }

    fn setup_base() -> (std::sync::MutexGuard<'static, ()>, Trace, ListId, guest::Ctx) {
        let guard = objects::test_lock();
        fake::reset();
        objects::reset_for_test();
        fake::map(DATA, 0x20000);
        assert!(mem::write::<u64>(VTABLE_UBO, 0x28, GETTER_FIELD));
        assert!(mem::write::<u64>(VTABLE_UBO, 0x50, UNIFORM_BIND));
        assert!(mem::write::<u64>(VTABLE_SSBO, 0x28, GETTER_FIXED));
        assert!(mem::write::<u64>(VTABLE_SSBO, 0x50, STORAGE_BIND));
        assert!(mem::write::<u64>(CONTEXT, 0xd8, CMD));
        let trace = Trace::new();
        let list = trace.list_begin(&MkwVkEngListDesc::default());
        (guard, trace, list, guest::Ctx::zeroed())
    }

    #[test]
    fn direct_mode_and_truncated_array_name() {
        let (_lock, trace, list, mut raw) = setup_base();

        write_block(BLOCK, VTABLE_UBO, 0x100, 0x1_2000_0000, 0x80);
        let mut str_cur = ENTRY_STRS;
        write_table(TBL_A, ENTRIES_A, &[(b"UboCtx", 3)], &mut str_cur);
        assert!(mem::write::<u32>(SHADER, 0x10, 0));
        assert!(mem::write::<u8>(SHADER, 0x21, 3)); // compute-only mode -> stage 6 uses TBL_A
        assert!(mem::write::<u16>(SHADER, 0x168, 0x100));
        assert!(mem::write::<u64>(SHADER, 0x88, TBL_A));
        write_cstr(NAME_BUF, b"UboCtx[2]");

        raw.x[0] = CONTEXT;
        raw.x[1] = SHADER;
        raw.x[2] = NAME_BUF;
        raw.x[3] = BLOCK;

        let mut g = GuestCtx::new(&mut raw);
        assert_eq!(bind_named_block(&mut g, &trace, list, &TestLocs), Outcome::Done { x0: None });

        assert_eq!(
            trace.calls(),
            vec![
                Call::ListBegin { desc: MkwVkEngListDesc::default(), list },
                Call::BindBuffers {
                    list,
                    kind: MKWVK_ENG_UNIFORM,
                    stage: 8,
                    first: 3,
                    ranges: vec![MkwVkEngRange { address: 0x1_2000_0200, size: 0x80 }],
                },
            ]
        );
        assert_eq!(mem::read::<u8>(CMD, 0x10), Some(1));
    }

    #[test]
    fn listed_block_multistage_and_lock_lift() {
        let (_lock, trace, list, mut raw) = setup_base();

        write_block(BLOCK_ARR + 0x90, VTABLE_SSBO, 0x40, 0x1_3000_0000, 0x200);
        assert!(mem::write::<u32>(LIST, 0x10, 1));
        assert!(mem::write::<u32>(LIST, 0x18, 2));
        assert!(mem::write::<u64>(LIST, 0x20, BLOCK_ARR));

        let mut str_cur = ENTRY_STRS;
        // mode 1: stage 4 uses TBL_A, stage 5 uses TBL_B
        write_table(TBL_A, ENTRIES_A, &[(b"SsboGather", 5)], &mut str_cur);
        write_table(TBL_B, ENTRIES_B, &[(b"SsboGather", 7)], &mut str_cur);
        assert!(mem::write::<u32>(SHADER, 0x10, 0));
        assert!(mem::write::<u8>(SHADER, 0x21, 1));
        assert!(mem::write::<u16>(SHADER, 0x168, 0xc0)); // bits 0x40 | 0x80 (stages 4 & 5)
        assert!(mem::write::<u64>(SHADER, 0x88, TBL_A));
        assert!(mem::write::<u64>(SHADER, 0x98, TBL_B));
        write_cstr(NAME_BUF, b"SsboGather");

        raw.x[0] = CONTEXT;
        raw.x[1] = SHADER;
        raw.x[2] = NAME_BUF;
        raw.x[3] = LIST;

        {
            let mut g = GuestCtx::new(&mut raw);
            assert_eq!(bind_named_block_listed(&mut g, &trace, list, &TestLocs), Outcome::Done { x0: None });
        }
        let calls = trace.calls();
        assert_eq!(calls.len(), 3);
        assert!(matches!(
            calls[1],
            Call::BindBuffers { list: l, kind: MKWVK_ENG_STORAGE, first: 5, .. } if l == list
        ));
        assert!(matches!(
            calls[2],
            Call::BindBuffers { list: l, kind: MKWVK_ENG_STORAGE, first: 7, .. } if l == list
        ));

        // Non-zero lock lifts safely without side effects.
        assert!(mem::write::<u32>(SHADER, 0x10, 1));
        let mut g = GuestCtx::new(&mut raw);
        assert_eq!(bind_named_block_listed(&mut g, &trace, list, &TestLocs), Outcome::Lifted);
        assert_eq!(trace.calls().len(), 3);
    }

    #[test]
    fn gate_leaves_nvn_lists() {
        let (_lock, trace, list, mut raw) = setup_base();
        write_block(BLOCK, VTABLE_UBO, 0x100, 0x1_2000_0000, 0x80);
        assert!(mem::write::<u32>(SHADER, 0x10, 0));
        assert!(mem::write::<u8>(SHADER, 0x21, 0));
        assert!(mem::write::<u16>(SHADER, 0x168, 0));

        raw.x[0] = CONTEXT;
        raw.x[1] = SHADER;
        raw.x[2] = NAME_BUF;
        raw.x[3] = BLOCK;

        {
            // NVN list (CMD not registered in objects::mark_list): returns 0 with zero backend calls or stores.
            let mut g = GuestCtx::new(&mut raw);
            assert_eq!(gate_bind_named_block(&mut g, &trace, &TestLocs), 0);
            assert_eq!(gate_bind_named_block_listed(&mut g, &trace, &TestLocs), 0);
        }
        assert_eq!(trace.calls().len(), 1);
        assert_eq!(mem::read::<u8>(CMD, 0x10), Some(0));

        // Register CMD as an engine list: gate returns 1 cleanly.
        let mut g = GuestCtx::new(&mut raw);
        objects::mark_list(&mut g, CMD, list);
        assert_eq!(gate_bind_named_block(&mut g, &trace, &TestLocs), 1);
    }
}
