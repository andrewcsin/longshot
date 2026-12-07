//! Unit tests for `crate::binds` over `Trace` and `host_sys::fake`: stage orders, address widths, fallbacks,
//! return values, the command buffer's guest flag, and the texture's no-work state word cleared to 0.

use guest::GuestCtx;
use host_sys::fake;
use host_sys::gfx_engine::{
    MKWVK_ENG_STORAGE, MKWVK_ENG_TEXTURE, MKWVK_ENG_UNIFORM, MkwVkEngListDesc, MkwVkEngRange,
};

use super::*;
use crate::engine::{Backend, ListId};
use crate::mem;
use crate::trace::{Call, Trace};

const GETTER_FIXED: u64 = 0x8000_1000;
const GETTER_FIELD: u64 = 0x8000_2000;
const UNIFORM_BIND: u64 = 0x8000_3000;
const STORAGE_BIND: u64 = 0x8000_4000;

const DATA: u64 = 0x8800_0000;
const VTABLE: u64 = DATA;
const BLOCK: u64 = DATA + 0x1000;
const CONTEXT: u64 = DATA + 0x2000;
const CMD: u64 = DATA + 0x3000;
const SHADER: u64 = DATA + 0x4000;
const TABLE: u64 = DATA + 0x5000;
const LIST: u64 = DATA + 0x6000;
const PROGRAM: u64 = DATA + 0x7000;
const SAMPLERS: u64 = DATA + 0x8000;
const TEXTURE_DATA: u64 = DATA + 0x9000;

struct TestLocations;
impl Locations for TestLocations {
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

fn world(getter: u64, bind: u64) -> (Trace, ListId) {
    fake::reset();
    fake::map(DATA, 0x10000);
    assert!(mem::write(CONTEXT, 0xd8, CMD));
    assert!(mem::write(VTABLE, 0x28, getter));
    assert!(mem::write(VTABLE, 0x50, bind));
    block_fields(BLOCK);
    let t = Trace::new();
    let l = t.list_begin(&MkwVkEngListDesc::default());
    (t, l)
}

fn block_fields(block: u64) {
    assert!(mem::write(block, 0, VTABLE));
    assert!(mem::write(block, 0x40, 0x30u32));
    assert!(mem::write(block, 0x48, 3u16));
    assert!(mem::write(block, 0x4a, 0x2fu8));
    assert!(mem::write(block, 0x80, 0x1_2340_0000u64));
    assert!(mem::write(block, 0x88, 0x40u32));
}

fn regs() -> guest::Ctx {
    let mut raw = guest::Ctx::zeroed();
    for (r, x) in raw.x.iter_mut().enumerate().take(31) {
        *x = 0x9e37_79b9_7f4a_7c15_u64.wrapping_mul(r as u64 + 1);
    }
    raw
}

fn run_block(t: &Trace, l: ListId, location: u32, index: u32) -> (Outcome, u64) {
    let mut raw = regs();
    raw.x[0] = BLOCK;
    raw.x[1] = CONTEXT;
    raw.x[2] = 0xdead_0000_0000_0000 | u64::from(location);
    raw.x[3] = 0xbeef_0000_0000_0000 | u64::from(index);
    let out = bind_block(&mut GuestCtx::new(&mut raw), t, l, &TestLocations);
    (out, raw.x[0])
}

fn buf_call(l: ListId, kind: u32, stage: u32, first: u32, address: u64, size: u64) -> Call {
    Call::BindBuffers { list: l, kind, stage, first, ranges: vec![MkwVkEngRange { address, size }] }
}

fn tex_call(l: ListId, stage: u32, first: u32, handle: u64) -> Call {
    Call::BindHandles { list: l, kind: MKWVK_ENG_TEXTURE, stage, first, handles: vec![handle] }
}

fn flag() -> u8 {
    mem::read::<u8>(CMD, 0x10).unwrap()
}

#[test]
fn a_uniform_block_binds_its_range_in_each_stage_its_location_names() {
    let (t, l) = world(GETTER_FIELD, UNIFORM_BIND);
    // (graphics: vertex <- byte 0, fragment <- byte 2, geometry <- byte 1 (0xff: none); the range: 0x30 aligned up to
    // 0x40, times 3 * (0x2f >> 4) + 1 = 7)
    assert_eq!(run_block(&t, l, 0xff02_ff01, 1), (Outcome::Done { x0: Some(1) }, 1));
    let addr = 0x1_2340_0000 + 0x40 * 7;
    assert_eq!(
        t.calls()[1..],
        [buf_call(l, MKWVK_ENG_UNIFORM, 0, 1, addr, 0x30), buf_call(l, MKWVK_ENG_UNIFORM, 1, 2, addr, 0x30)]
    );
    assert_eq!(t.effect_lines(l), format!("B u 0 1 {addr:x} 30\nB u 1 2 {addr:x} 30\n"));
    assert_eq!(flag(), 1, "the uniform binds set the command buffer's guest flag");
}

#[test]
fn a_storage_block_binds_without_the_flag() {
    let (t, l) = world(GETTER_FIXED, STORAGE_BIND);
    assert_eq!(run_block(&t, l, 0xfd00_0004, 0), (Outcome::Done { x0: Some(1) }, 1));
    // (the fixed getter's 0x100: 0x30 aligned up to 0x100, times 3 * 2 + 0)
    let addr = 0x1_2340_0000 + 0x100 * 6;
    assert_eq!(t.calls()[1..], [buf_call(l, MKWVK_ENG_STORAGE, 5, 4, addr, 0x30)]);
    assert_eq!(t.effect_lines(l), format!("B s 5 4 {addr:x} 30\n"));
    assert_eq!(flag(), 0);
}

#[test]
fn each_pipeline_kind_binds_its_stages_in_the_helpers_order() {
    let addr = 0x1_2340_0000 + 0x40 * 6;
    let u = |l, stage, slot| buf_call(l, MKWVK_ENG_UNIFORM, stage, slot, addr, 0x30);
    for (location, stages_and_slots) in [
        (0xff03_0405_u32, vec![(0, 5), (1, 3), (2, 4)]),
        (0xfe03_0405, vec![(1, 3), (6, 5), (7, 4)]),
        (0xfeff_04ff, vec![(7, 4)]),
        (0xfd03_0405, vec![(5, 5)]),
        (0xfc03_0405, vec![(8, 5)]),
        (0xfbff_ff09, vec![(0, 9), (1, 9), (2, 9), (5, 9), (6, 9), (7, 9)]),
        // (a byte past 0x7f: a negative index, sign-extended as the helper's sxtb)
        (0xff80_ff7f, vec![(0, 127), (1, (-128_i32).cast_unsigned())]),
    ] {
        let (t, l) = world(GETTER_FIELD, UNIFORM_BIND);
        assert_eq!(run_block(&t, l, location, 0), (Outcome::Done { x0: Some(1) }, 1), "location {location:#x}");
        let want: Vec<Call> = stages_and_slots.into_iter().map(|(st, sl)| u(l, st, sl)).collect();
        assert_eq!(t.calls()[1..], want, "location {location:#x}");
    }
}

#[test]
fn a_location_that_binds_nothing_records_nothing() {
    // (a kind that binds no stage, or every byte it reads 0xff: the helper answers 1 with no call; -1: it answers 0)
    for (location, x0) in [(0x1203_0405_u32, 1), (0xfb00_00ff, 1), (0xfd12_34ff, 1), (u32::MAX, 0)] {
        let (t, l) = world(GETTER_FIELD, UNIFORM_BIND);
        assert_eq!(run_block(&t, l, location, 0), (Outcome::Done { x0: Some(x0) }, x0), "location {location:#x}");
        assert_eq!(t.calls().len(), 1, "only list_begin");
        assert_eq!(flag(), 0);
    }
    // (with no bind made, a bind the converter does not know is never called: still answered)
    let (t, l) = world(GETTER_FIELD, 0x8000_5000);
    assert_eq!(run_block(&t, l, 0xfd12_34ff, 0), (Outcome::Done { x0: Some(1) }, 1));
}

#[test]
fn a_getter_or_bind_the_helper_would_call_leaves_it_to_the_game() {
    for (getter, bind) in [(0x8000_5000, UNIFORM_BIND), (GETTER_FIELD, 0x8000_5000)] {
        let (t, l) = world(getter, bind);
        assert_eq!(run_block(&t, l, 0xff02_ff01, 1), (Outcome::Lifted, BLOCK));
        assert_eq!(t.calls().len(), 1);
        assert_eq!(flag(), 0);
    }
    // (an unknown getter is called before the location is looked at: -1 too is the game's)
    let (t, l) = world(0x8000_5000, UNIFORM_BIND);
    assert_eq!(run_block(&t, l, u32::MAX, 1).0, Outcome::Lifted);
}

#[test]
fn the_address_wraps_as_the_helpers_registers_do() {
    // (32-bit stride and index, the index sign-extended: index -1 is the range before the base)
    let (t, l) = world(GETTER_FIELD, STORAGE_BIND);
    assert!(mem::write(BLOCK, 0x4a, 0u8));
    assert_eq!(run_block(&t, l, 0xfd00_0000, u32::MAX), (Outcome::Done { x0: Some(1) }, 1));
    assert_eq!(t.calls()[1], buf_call(l, MKWVK_ENG_STORAGE, 5, 0, 0x1_2340_0000 - 0x40, 0x30));
    // (an alignment of 0: the stride is size - 1 masked by 0)
    let (t, l) = world(GETTER_FIELD, STORAGE_BIND);
    assert!(mem::write(BLOCK, 0x88, 0u32));
    assert_eq!(run_block(&t, l, 0xfd00_0000, 1), (Outcome::Done { x0: Some(1) }, 1));
    assert_eq!(t.calls()[1], buf_call(l, MKWVK_ENG_STORAGE, 5, 0, 0x1_2340_0000, 0x30));
}

fn shader_table(index: i32, location: u32) {
    assert!(mem::write(SHADER, 0x10, SHADER + 0x100));
    assert!(mem::write(SHADER + 0x100, 8, SHADER + 0x200));
    assert!(mem::write(SHADER + 0x200, 8, TABLE + 0x100));
    assert!(mem::write(TABLE + 0x100, (i64::from(index) * 4 + 4).cast_unsigned(), location));
}

#[test]
fn the_inlined_copies_take_their_location_from_the_shader_and_their_block_from_the_list() {
    for (current, count, block_at) in [(1u32, 3u32, 1u64), (3, 3, 0), (0, 0, 0)] {
        let (t, l) = world(GETTER_FIELD, UNIFORM_BIND);
        shader_table(-1, 0xfe03_ffff);
        assert!(mem::write(LIST, 0x10, current));
        assert!(mem::write(LIST, 0x18, count));
        assert!(mem::write(LIST, 0x20, LIST + 0x100));
        block_fields(LIST + 0x100 + 0x90 * block_at);
        let mut raw = regs();
        (raw.x[0], raw.x[1], raw.x[2], raw.x[3], raw.x[4]) = (CONTEXT, SHADER, u64::from(u32::MAX), LIST, 2);
        let out = bind_block_listed(&mut GuestCtx::new(&mut raw), &t, l, &TestLocations);
        assert_eq!(out, Outcome::Done { x0: None }, "current {current} of {count}");
        assert_eq!(t.calls()[1..], [buf_call(l, MKWVK_ENG_UNIFORM, 1, 3, 0x1_2340_0000 + 0x40 * 8, 0x30)]);
        assert_eq!(flag(), 1);
        assert_eq!(raw.x[0], CONTEXT, "the function returns nothing: x0 is left as it was");
    }
    let (t, l) = world(GETTER_FIELD, STORAGE_BIND);
    shader_table(2, 0xff01_02ff);
    let mut raw = regs();
    (raw.x[0], raw.x[1], raw.x[2], raw.x[3], raw.x[4]) = (CONTEXT, SHADER, 2, BLOCK, 0);
    let out = bind_block_shader(&mut GuestCtx::new(&mut raw), &t, l, &TestLocations);
    assert_eq!(out, Outcome::Done { x0: None });
    let addr = 0x1_2340_0000 + 0x40 * 6;
    assert_eq!(
        t.calls()[1..],
        [buf_call(l, MKWVK_ENG_STORAGE, 1, 1, addr, 0x30), buf_call(l, MKWVK_ENG_STORAGE, 2, 2, addr, 0x30)]
    );
    assert_eq!(flag(), 0);
}

fn texture(count: u32, index: u32, location: u32, id: u32, sampler: i16, locks: (u32, u32)) -> (Trace, ListId, Outcome, u64) {
    texture_viewing(count, index, location, id, sampler, locks, 0)
}

fn texture_viewing(
    count: u32,
    index: u32,
    location: u32,
    id: u32,
    sampler: i16,
    locks: (u32, u32),
    view: u8,
) -> (Trace, ListId, Outcome, u64) {
    let (t, l) = world(GETTER_FIELD, UNIFORM_BIND);
    assert!(mem::write(PROGRAM, 0x14, locks.0));
    assert!(mem::write(PROGRAM, 0x68, count));
    assert!(mem::write(PROGRAM, 0x70, SAMPLERS));
    for k in 0..16u64 {
        assert!(mem::write(SAMPLERS, 16 * k, 0xff00_0000u32 | k as u32));
    }
    let k = if index < count { u64::from(index) } else { 0 };
    assert!(mem::write(SAMPLERS, 16 * k, location));
    assert!(mem::write(TEXTURE_DATA, 0xec, locks.1));
    assert!(mem::write(TEXTURE_DATA, 0x68, id));
    assert!(mem::write(TEXTURE_DATA, 0xf2, sampler));
    assert!(mem::write(TEXTURE_DATA, 0xf0, view));
    let mut raw = regs();
    (raw.x[0], raw.x[1], raw.x[2], raw.x[3]) = (PROGRAM, CONTEXT, 0x7777_0000_0000_0000 | u64::from(index), TEXTURE_DATA);
    let out = bind_texture(&mut GuestCtx::new(&mut raw), &t, l);
    (t, l, out, raw.x[0])
}

#[test]
fn a_texture_binds_its_handle_in_each_stage_of_the_samplers_location() {
    let h = 0x123 | 5 << 20;
    let (t, l, out, x0) = texture(4, 2, 0xff02_ff01, 0x123, 5, (0, 0));
    assert_eq!((out, x0), (Outcome::Done { x0: Some(1) }, 1));
    assert_eq!(t.calls()[1..], [tex_call(l, 0, 1, h), tex_call(l, 1, 2, h)]);
    assert_eq!(flag(), 0, "the texture bind sets no flag");

    // (past the count: the first sampler; task and mesh; texture 0: handle 0; a negative sampler id sign-extended)
    let (t, l, out, x0) = texture(2, 9, 0xfe03_0405, 0, 5, (0, 0));
    assert_eq!((out, x0), (Outcome::Done { x0: Some(1) }, 1));
    assert_eq!(t.calls()[1..], [tex_call(l, 1, 3, 0), tex_call(l, 6, 5, 0), tex_call(l, 7, 4, 0)]);

    let (t, l, out, x0) = texture(1, 0, 0xfc00_0007, 0x8000_0001, -2, (0, 0));
    assert_eq!((out, x0), (Outcome::Done { x0: Some(1) }, 1));
    let h = 0xffff_ffff_8000_0001 | (-2i64).cast_unsigned() << 20;
    assert_eq!(t.calls()[1..], [tex_call(l, 8, 7, h)]);
}

#[test]
fn an_id_of_minus_one_binds_nothing_and_answers_zero() {
    for (location, id, sampler) in [(u32::MAX, 0x123, 5), (0xff02_ff01, u32::MAX, 5), (0xff02_ff01, 0x123, -1)] {
        let (t, _, out, x0) = texture(4, 0, location, id, sampler, (0, 0));
        assert_eq!((out, x0), (Outcome::Done { x0: Some(0) }, 0), "{location:#x} {id:#x} {sampler}");
        assert_eq!(t.calls().len(), 1);
    }
    // (a location that binds no stage: answered 1 with no call)
    let (t, _, out, x0) = texture(4, 0, 0x1200_0000, 0x123, 5, (0, 0));
    assert_eq!((out, x0), (Outcome::Done { x0: Some(1) }, 1));
    assert_eq!(t.calls().len(), 1);
}

#[test]
fn a_lock_held_or_work_asked_for_leaves_the_texture_bind_to_the_game() {
    for (locks, view) in
        [((1, 0), 0), ((0, 0x8000_0000), 0), ((0, 0xff), 0), ((0, 0x7fff_ffff), 0), ((0, 5), 0), ((0, 1), 2), ((0, 1), 0x20)]
    {
        let (t, _, out, _) = texture_viewing(4, 0, 0xff02_ff01, 0x123, 5, locks, view);
        assert_eq!(out, Outcome::Lifted, "{locks:x?} view {view:#x}");
        assert_eq!(t.calls().len(), 1);
        assert_eq!(mem::read::<u32>(TEXTURE_DATA, 0xec), Some(locks.1), "the word is the lifted code's");
    }
    let (_, _, out, x0) = texture(4, 0, u32::MAX, 0x123, 5, (0, 1));
    assert_eq!((out, x0), (Outcome::Done { x0: Some(0) }, 0));
}

#[test]
fn a_state_word_that_asks_for_no_work_is_put_back_to_zero_and_the_bind_is_native() {
    for (word, view) in [(1, 0), (1, 0xdd), (0x40, 0), (0x4000_0041, 0x10)] {
        let (t, _, out, x0) = texture_viewing(4, 0, 0xff02_ff01, 0x123, 5, (0, word), view);
        assert_eq!((out, x0), (Outcome::Done { x0: Some(1) }, 1), "{word:#x} view {view:#x}");
        assert_eq!(t.calls().len(), 3);
        assert_eq!(mem::read::<u32>(TEXTURE_DATA, 0xec), Some(0), "{word:#x}: the word left 0");
    }
    // (an id of -1 after it: the word is still put back, as the helper puts it back before it reads the ids)
    let (_, _, out, x0) = texture(4, 0, 0xff02_ff01, u32::MAX, 5, (0, 1));
    assert_eq!((out, x0), (Outcome::Done { x0: Some(0) }, 0));
    assert_eq!(mem::read::<u32>(TEXTURE_DATA, 0xec), Some(0));
}

#[test]
fn unreadable_memory_is_lifted_with_no_writes_or_calls() {
    fake::reset();
    let t = Trace::new();
    let l = t.list_begin(&MkwVkEngListDesc::default());
    let mut raw = regs();
    assert_eq!(bind_block(&mut GuestCtx::new(&mut raw), &t, l, &TestLocations), Outcome::Lifted);
    assert_eq!(bind_block_listed(&mut GuestCtx::new(&mut raw), &t, l, &TestLocations), Outcome::Lifted);
    assert_eq!(bind_block_shader(&mut GuestCtx::new(&mut raw), &t, l, &TestLocations), Outcome::Lifted);
    assert_eq!(bind_texture(&mut GuestCtx::new(&mut raw), &t, l), Outcome::Lifted);
    assert_eq!(t.calls().len(), 1);
}
