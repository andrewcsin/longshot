//! The heap retry: allocations of the game's "OptimizeChangeBank" thread tried again when their heap has no room,
//! instead of the game going on with a null pointer and crashing a few frames later. (This was host/oot_heap_retry.c
//! and the heap.* callbacks of host/oot_sites.c.)
//!
//! The OptimizeChangeBank thread rebuilds a model's material block (f_804566e0, "gsys::ModelResource(MatBlock)") and
//! takes memory for it from heaps its caller names (its second argument's +8 for the CPU's parts, +16 for the GPU's):
//! small heaps of their own per model resource ("Model/....bfres", tens of KB), children of a large one. When such a
//! heap is full none of these allocations is checked:
//!
//! - two CPU buffers from the heap's tryAlloc (vtable +0x30), at 0x8045690c (stored at the MatBlock's +200, its bump
//!   allocator's memory) and 0x80456da0 (stored at +168), each sized for the model. A null one makes its bump allocator
//!   hand out guest address 0: the next store, in f_8044cb30, writes guest 0x8 (issue 1697: "CRASH: exception
//!   0xc0000005 (write ..., guest 0x8)", thread OptimizeChangeBanc, every time a few frames after loading that
//!   player's save, since 2.0.12);
//! - the GPU memory, f_80522050 called at 0x80456f18 and 0x80457094, leaves the material block with no memory pool
//!   (0x80457248), and the block is written to guest address 0 two calls later (TomShafford/Hookshot's crash at
//!   backflip + attack).
//!
//! Each is tried again in the heap's parents up to the root ([`walk_parents`]: the first with room; the GPU memory then
//! in the game's default heap). Only these call sites are changed: f_80522050's other callers (some 30) are as
//! shipped.
//!
//! Freeing: the MatBlock's destructor (f_8093f940) frees +168 and +200 through f_8021dea0, the game's free by address,
//! which walks the heap tree for the heap whose range holds the block (read from the lifted code, not traced in a run),
//! so a block from a parent goes back to that parent. The model's own heap does not count it. Every block moved to a
//! parent is counted per call site, and the totals are logged every 16 moves after the first 60 log lines (a growing
//! total over a session would be a leak).
//!
//! The GPU part is ported from TomShafford/Hookshot 55d68e8cd6 and 65c1998222 (GPL-3.0, a Hookshot fork), by
//! TomShafford; its waits before the parents are left out (its own log showed they did not help).
//!
//! `HOS_GPU_ALLOC_RETRY=0`: none is tried again (as shipped). `HOS_GPU_ALLOC_TEST_FAIL=<n>` or `<gpu>,<cpu>` (a test):
//! the first n allocations of each kind at these sites (or that many of the GPU memory and of the CPU buffers) are
//! refused by the heap they name, as a full heap would, so the retry runs (with `HOS_GPU_ALLOC_RETRY=0`: the game's
//! crash, as shipped).
//!
//! The sites are outcome sites on the loading thread: nothing is allocated or locked on their way through when the
//! game's own allocation succeeds; a failure (rare) builds its log lines.

use std::sync::OnceLock;
use std::sync::atomic::{AtomicI64, AtomicU64, Ordering};

use game_sites::{SiteCx, SiteFn};
use guest::{GameFn, GuestCtx};

use crate::call::fixes as call;
use crate::fixes::high_fps::{hex, switch_on_or};
use crate::layout::fixes::heap as layout;
use crate::mem;

/// Which allocation a refusal or a move is of.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    /// The GPU memory (f_80522050 at heap.gpuAlloc*).
    Gpu,
    /// A CPU buffer (the heap's tryAlloc at heap.cpuAlloc*).
    Cpu,
}

/// The call sites a block moved to a parent heap is counted by.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Site {
    /// The CPU buffer at 0x8045690c.
    CpuFirst = 0,
    /// The CPU buffer at 0x80456da0.
    CpuSecond = 1,
    /// The GPU memory.
    Gpu = 2,
}

impl Site {
    fn name(self) -> &'static str {
        match self {
            Site::CpuFirst => "model buffer (0x8045690c)",
            Site::CpuSecond => "model buffer (0x80456da0)",
            Site::Gpu => "GPU memory",
        }
    }
}

/// `HOS_GPU_ALLOC_RETRY`: on unless set off.
fn retry_on() -> bool {
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| switch_on_or("HOS_GPU_ALLOC_RETRY", true))
}

/// The C's `atol`: leading spaces, a sign and the digits after it; 0 when there are none.
fn atol(s: &str) -> i64 {
    let t = s.trim_start_matches([' ', '\t', '\n', '\r', '\x0b', '\x0c']);
    let (neg, digits) = match t.as_bytes().first() {
        Some(b'-') => (true, &t[1..]),
        Some(b'+') => (false, &t[1..]),
        _ => (false, t),
    };
    let mut v: i64 = 0;
    for b in digits.bytes().take_while(u8::is_ascii_digit) {
        v = v.saturating_mul(10).saturating_add(i64::from(b - b'0'));
    }
    if neg { -v } else { v }
}

/// `HOS_GPU_ALLOC_TEST_FAIL`'s counts: `<n>` both kinds, `<gpu>,<cpu>` each its own; unset, none.
#[must_use]
pub fn test_fail_counts(value: Option<&str>) -> [i64; 2] {
    match value {
        None => [0, 0],
        Some(e) => {
            let gpu = atol(e);
            let cpu = e.find(',').map_or(gpu, |at| atol(&e[at + 1..]));
            [gpu, cpu]
        }
    }
}

/// Whether this kind's allocation is refused by `HOS_GPU_ALLOC_TEST_FAIL` (its first n of each kind).
fn test_fail(kind: Kind) -> bool {
    static LEFT: OnceLock<[AtomicI64; 2]> = OnceLock::new();
    let left = LEFT.get_or_init(|| {
        test_fail_counts(host_sys::paths::switch("HOS_GPU_ALLOC_TEST_FAIL").as_deref()).map(AtomicI64::new)
    });
    let i = usize::from(kind == Kind::Cpu);
    left[i].fetch_sub(1, Ordering::Relaxed) > 0
}

/// Whether the retry reads at `a` (the game's memory, below the guest space's end).
#[must_use]
pub fn readable(a: u64) -> bool {
    (layout::READABLE_FROM..layout::READABLE_TO).contains(&a)
}

/// A guest word at `a`: 0 when it cannot be read.
fn load(a: u64) -> u64 {
    if readable(a) { mem::read::<u64>(a, 0).unwrap_or(0) } else { 0 }
}

/// A guest C string of printable characters, at most `max` of them, as it names a heap: `None` when it does not read
/// as one (a character outside 32 to 126, or fewer than 2).
fn guest_string(at: u64, max: usize) -> Option<String> {
    if !readable(at) {
        return None;
    }
    let mut out = String::new();
    for i in 0..max as u64 {
        let ch = mem::read::<u8>(at, i)?;
        if ch == 0 {
            break;
        }
        if !(32..127).contains(&ch) {
            return None;
        }
        out.push(char::from(ch));
    }
    (out.len() >= 2).then_some(out)
}

/// The heap tree as [`walk_parents`] walks it: each heap's parent and the free it says it has.
pub trait HeapTree {
    /// The heap's parent (0 or itself at the root).
    fn parent(&mut self, heap: u64) -> u64;
    /// The heap's own free size, `None` when unknown.
    fn free_size(&mut self, heap: u64) -> Option<u64>;
}

/// What an attempt in a parent did.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Attempt {
    /// It was not tried there (no allocation method).
    Skipped,
    /// It was tried and refused.
    Failed,
    /// It was made: the value to hand back.
    Made(u64),
}

/// The heap retry's rule: the parents of `heap` up to the root, at most [`layout::MAX_UP`] of them, each one tried
/// (`attempt`) unless it says it has less free than `need` and some room ([`layout::HEADROOM`]); the walk stops at
/// an unreadable heap, or a parent that is unreadable or the heap itself. The first made is the answer.
pub fn walk_parents<T: HeapTree>(
    tree: &mut T,
    heap: u64,
    need: u64,
    mut attempt: impl FnMut(&mut T, u64) -> Attempt,
) -> Option<u64> {
    let mut h = heap;
    for _ in 0..layout::MAX_UP {
        if !readable(h) {
            break;
        }
        let parent = tree.parent(h);
        if !readable(parent) || parent == h {
            break;
        }
        h = parent;
        if tree.free_size(h).is_some_and(|f| f < need.saturating_add(layout::HEADROOM)) {
            continue;
        }
        if let Attempt::Made(v) = attempt(tree, h) {
            return Some(v);
        }
    }
    None
}

/// The heap tree in guest memory, its methods called on the site's thread.
struct GuestHeaps<'a, 'g> {
    g: &'a mut GuestCtx<'g>,
}

impl GuestHeaps<'_, '_> {
    /// The heap's method at a vtable slot, 0 for none.
    fn method(heap: u64, slot: crate::mem::Field<u64>) -> u64 {
        if !readable(heap) {
            return 0;
        }
        let vt = load(heap);
        if readable(vt) { slot.read(vt).unwrap_or(0) } else { 0 }
    }

    /// `heap 0x... "name" (N KB, M KB free)`, for the log.
    fn describe(&mut self, heap: u64) -> String {
        if !readable(heap) {
            return format!("heap {}", hex(heap));
        }
        let name = guest_string(load(heap + layout::NAME.offset()), 47)
            .or_else(|| guest_string(load(heap + layout::START.offset()), 47))
            .unwrap_or_else(|| "?".to_owned());
        let free = self.free_size(heap).map_or_else(|| "?".to_owned(), |f| (f >> 10).to_string());
        let size = load(heap + layout::SIZE.offset()) >> 10;
        format!("heap {} \"{name}\" ({size} KB, {free} KB free)", hex(heap))
    }
}

impl HeapTree for GuestHeaps<'_, '_> {
    fn parent(&mut self, heap: u64) -> u64 {
        load(heap + layout::PARENT.offset())
    }

    fn free_size(&mut self, heap: u64) -> Option<u64> {
        let f = Self::method(heap, layout::VT_FREE_SIZE);
        if f == 0 || !GameFn(f).exists() {
            return None;
        }
        let lr = self.g.lr();
        // (the C's guest call: 0 when it could not be called)
        Some(call::heap_free_size(&mut *self.g, f, heap, lr).unwrap_or(0))
    }
}

/// The first 60 failures are logged.
fn tell() -> bool {
    static TOLD: AtomicI64 = AtomicI64::new(0);
    TOLD.fetch_add(1, Ordering::Relaxed) < 60
}

/// Blocks moved to a parent heap, per call site, and their bytes: the totals logged every 16th move after the log
/// budget, and with each move while it lasts.
fn count_moved(site: Site, bytes: u64, say: bool) {
    static MOVED: [AtomicU64; 3] = [const { AtomicU64::new(0) }; 3];
    static BYTES: [AtomicU64; 3] = [const { AtomicU64::new(0) }; 3];
    let i = site as usize;
    let n = MOVED[i].fetch_add(1, Ordering::Relaxed) + 1;
    let b = BYTES[i].fetch_add(bytes, Ordering::Relaxed).wrapping_add(bytes);
    if say || n.is_multiple_of(16) {
        host_sys::log::info(&format!(
            "oot: heap-full retries so far: {} {n} blocks, {} KB in parent heaps",
            site.name(),
            b >> 10
        ));
    }
}

/// Runs the game's function on the site's context as the lifted call would (its registers as it leaves them).
/// Runs the game's function at `f` on the site's registers: whether it ran (a function this build lacks runs
/// nothing, and x0 stays as the caller left it; the C's lookup would have stopped the thread).
fn run(g: &mut GuestCtx<'_>, f: u64) -> bool {
    g.run(GameFn(f)).is_ok()
}

/// The GPU memory in heap `inn` (0: the game's default) for the request at `a1`: the request's heap swapped for the
/// call and put back, the registers as the site gave them. Whether the game made it (x0's bit 0).
fn gpu_alloc_in(g: &mut GuestCtx<'_>, game: u64, regs: [u64; 3], lr: u64, heap: u64, inn: u64) -> bool {
    let a1 = regs[1];
    let _ = layout::REQUEST_HEAP.write(a1, inn);
    g.set_x(layout::GPU_BLOCK_REG, regs[0]);
    g.set_x(layout::GPU_REQUEST_REG, regs[1]);
    g.set_x(layout::GPU_SIZE_REG, regs[2]);
    g.set_x(layout::LR_REG, lr);
    run(g, game);
    let _ = layout::REQUEST_HEAP.write(a1, heap);
    g.x(layout::RESULT_REG) & 1 != 0
}

/// The GPU memory (`hos_oot_gpu_alloc`): f_80522050(x0 the memory block, x1 the request: +0 the count, +8 the heap,
/// +0x20 what it is for; x2 the size of one), `game` the game's function. Called in place of f_804566e0's two calls of
/// it; tried again in the heap's parents when it fails.
pub fn gpu_alloc(g: &mut GuestCtx<'_>, game: u64) {
    let regs = [g.x(layout::GPU_BLOCK_REG), g.x(layout::GPU_REQUEST_REG), g.x(layout::GPU_SIZE_REG)];
    let (a1, a2, lr) = (regs[1], regs[2], g.lr());
    let on = retry_on() && readable(a1);
    let refused = readable(a1) && load(a1 + layout::REQUEST_HEAP.offset()) != 0 && test_fail(Kind::Gpu);
    if refused && !on {
        // (the failure alone, as a full heap gives it)
        host_sys::log::info(&format!(
            "oot: GPU memory refused by HOS_GPU_ALLOC_TEST_FAIL, not tried again (HOS_GPU_ALLOC_RETRY=0) (lr {})",
            hex(lr)
        ));
        g.set_x(layout::RESULT_REG, 0);
        return;
    }
    if !refused {
        run(g, game);
        if !on || g.x(layout::RESULT_REG) & 1 != 0 {
            return;
        }
    }
    let count = load(a1 + layout::REQUEST_COUNT.offset());
    let heap = load(a1 + layout::REQUEST_HEAP.offset());
    let what = load(a1 + layout::REQUEST_WHAT.offset());
    let need = count.wrapping_mul(a2);
    let name = guest_string(what, 63).unwrap_or_else(|| "?".to_owned());
    let where_ = GuestHeaps { g: &mut *g }.describe(heap);
    let say = tell();
    if say {
        let how = if refused { "refused by HOS_GPU_ALLOC_TEST_FAIL" } else { "failed" };
        host_sys::log::info(&format!(
            "oot: GPU memory for {name}, {} bytes from {where_}, {how} (lr {})",
            hex(need),
            hex(lr)
        ));
    }
    // (the heaps it was made in: their parents up to the root, the free left in them after their children)
    let mut tree = GuestHeaps { g: &mut *g };
    let made = walk_parents(&mut tree, heap, need, |t, h| {
        let ok = gpu_alloc_in(&mut *t.g, game, regs, lr, heap, h);
        if say {
            let where_ = t.describe(h);
            let what = if ok { "made" } else { "not made either" };
            host_sys::log::info(&format!("oot: GPU memory: {what} in its parent {where_}"));
        }
        if ok { Attempt::Made(1) } else { Attempt::Failed }
    });
    let mut ok = made.is_some();
    if !ok && heap != 0 {
        // (the game's own default when no heap is named: the thread's heap, or the root)
        ok = gpu_alloc_in(g, game, regs, lr, heap, 0);
        if say {
            let what = if ok { "made" } else { "not made either" };
            host_sys::log::info(&format!("oot: GPU memory: {what} in the game's default heap"));
        }
    }
    if ok {
        count_moved(Site::Gpu, need, say);
    }
    if !ok && say {
        host_sys::log::info(
            "oot: GPU memory: no heap had room: the game goes on without it (and crashes writing to it)",
        );
    }
}

/// Whether `HOS_GPU_ALLOC_TEST_FAIL` refuses the next CPU buffer (`hos_oot_heap_refuse`): the site then makes no call.
#[must_use]
pub fn heap_refuse() -> bool {
    test_fail(Kind::Cpu)
}

/// A CPU buffer the heap's tryAlloc at 0x8045690c or 0x80456da0 (lr 0x80456910, 0x80456da4) did not give (x0 = 0, or
/// [`heap_refuse`] refused it), tried in each parent with room (`hos_oot_heap_retry`): x0 the block, or 0 still.
pub fn heap_retry(g: &mut GuestCtx<'_>, heap: u64, size: u64, align: u64, lr: u64) {
    if !retry_on() {
        host_sys::log::info(&format!(
            "oot: model buffer, {} bytes from heap {}, failed: not tried again (HOS_GPU_ALLOC_RETRY=0) (lr {})",
            hex(size),
            hex(heap),
            hex(lr)
        ));
        return;
    }
    let say = tell();
    let mut tree = GuestHeaps { g: &mut *g };
    let where_ = tree.describe(heap);
    if say {
        host_sys::log::info(&format!("oot: model buffer, {} bytes from {where_}, failed (lr {})", hex(size), hex(lr)));
    }
    let got = walk_parents(&mut tree, heap, size, |t, h| {
        let f = GuestHeaps::method(h, layout::VT_TRY_ALLOC);
        if f == 0 || !GameFn(f).exists() {
            return Attempt::Skipped;
        }
        let got = call::heap_try_alloc(&mut *t.g, f, h, size, align, lr).unwrap_or(0);
        if say {
            let where_ = t.describe(h);
            let what = if got != 0 { "made" } else { "not made either" };
            host_sys::log::info(&format!("oot: model buffer: {what} in its parent {where_}"));
        }
        if got != 0 { Attempt::Made(got) } else { Attempt::Failed }
    })
    .unwrap_or(0);
    if got != 0 {
        let site = if lr == layout::CPU_SECOND_LR { Site::CpuSecond } else { Site::CpuFirst };
        count_moved(site, size, say);
    }
    if got == 0 && say {
        host_sys::log::info(
            "oot: model buffer: no heap had room: the game goes on without it (and crashes writing to it)",
        );
    }
    g.set_x(layout::RESULT_REG, got);
}

/// heap.cpuAlloc and heap.cpuAllocOther (replace `blr x8`, x30 set): the heap's tryAlloc (not called while
/// `HOS_GPU_ALLOC_TEST_FAIL` refuses it: x0 = 0), and a null tried in the heap's parents.
fn heap_alloc_site(g: &mut GuestCtx<'_>) {
    let heap = g.x(layout::CPU_HEAP_REG);
    let size = g.x(layout::CPU_SIZE_REG);
    let align = g.x(layout::CPU_ALIGN_REG);
    let lr = g.lr();
    // (refused, or a tryAlloc that did not run: no allocation, not the heap pointer x0 still holds)
    let f = g.x(layout::CPU_FN_REG);
    if heap_refuse() || !run(g, f) {
        g.set_x(layout::RESULT_REG, 0);
    }
    if g.x(layout::RESULT_REG) == 0 {
        heap_retry(g, heap, size, align, lr);
    }
}

/// heap.gpuAlloc and heap.gpuAllocOther (replace `bl f_80522050`, x30 set): [`gpu_alloc`], given the game's function.
pub(crate) fn on_heap_gpu_alloc(cx: &mut SiteCx<'_, '_>) -> i32 {
    let game = cx.callee();
    gpu_alloc(cx.guest(), game);
    0
}

/// heap.cpuAlloc and heap.cpuAllocOther.
pub(crate) fn on_heap_cpu_alloc(cx: &mut SiteCx<'_, '_>) -> i32 {
    heap_alloc_site(cx.guest());
    0
}

/// This module's engine callbacks, by site (for `engine::install`).
pub(crate) const ENGINE_CALLBACKS: &[(&str, SiteFn)] = &[
    ("heap.gpuAlloc", on_heap_gpu_alloc),
    ("heap.gpuAllocOther", on_heap_gpu_alloc),
    ("heap.cpuAlloc", on_heap_cpu_alloc),
    ("heap.cpuAllocOther", on_heap_cpu_alloc),
];

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashMap;

    /// A heap tree of the test's: parents and free sizes; each attempt logged.
    struct Tree {
        parent: HashMap<u64, u64>,
        free: HashMap<u64, u64>,
        tried: Vec<u64>,
    }

    impl HeapTree for Tree {
        fn parent(&mut self, heap: u64) -> u64 {
            self.parent.get(&heap).copied().unwrap_or(0)
        }
        fn free_size(&mut self, heap: u64) -> Option<u64> {
            self.free.get(&heap).copied()
        }
    }

    const A: u64 = 0x8100_0000;
    const B: u64 = 0x8200_0000;
    const C: u64 = 0x8300_0000;
    const D: u64 = 0x8400_0000;

    fn tree(free: &[(u64, u64)]) -> Tree {
        Tree {
            parent: [(A, B), (B, C), (C, D), (D, D)].into_iter().collect(),
            free: free.iter().copied().collect(),
            tried: Vec::new(),
        }
    }

    #[test]
    fn the_retry_tries_each_parent_with_room_up_to_the_root() {
        let mut t = tree(&[(B, 0x1000), (C, 0x10_0000)]);
        let got = walk_parents(&mut t, A, 0x8000, |t, h| {
            t.tried.push(h);
            if h == D { Attempt::Made(0x9000_0000) } else { Attempt::Failed }
        });
        assert_eq!(got, Some(0x9000_0000));
        assert_eq!(t.tried, [C, D], "B says it has too little; D, the root, its own parent, is the last");
    }

    #[test]
    fn a_parent_with_too_little_beyond_the_headroom_is_passed() {
        let mut t = tree(&[(B, 0x8000 + layout::HEADROOM - 1)]);
        let _ = walk_parents(&mut t, A, 0x8000, |t, h| {
            t.tried.push(h);
            Attempt::Failed
        });
        assert_eq!(t.tried, [C, D]);
        let mut t = tree(&[(B, 0x8000 + layout::HEADROOM)]);
        let got = walk_parents(&mut t, A, 0x8000, |t, h| {
            t.tried.push(h);
            Attempt::Made(h)
        });
        assert_eq!(got, Some(B), "exactly the block and the headroom: tried");
    }

    #[test]
    fn the_walk_stops_at_an_unreadable_parent_and_after_eight() {
        let mut t = tree(&[]);
        t.parent.insert(B, 0x10);
        let got = walk_parents(&mut t, A, 1, |t, h| {
            t.tried.push(h);
            Attempt::Failed
        });
        assert_eq!(got, None);
        assert_eq!(t.tried, [B]);
        // (a chain longer than eight)
        let mut long = Tree { parent: HashMap::new(), free: HashMap::new(), tried: Vec::new() };
        for i in 0..20u64 {
            long.parent.insert(0x8000_0000 + i * 0x1000, 0x8000_0000 + (i + 1) * 0x1000);
        }
        let _ = walk_parents(&mut long, 0x8000_0000, 1, |t, h| {
            t.tried.push(h);
            Attempt::Skipped
        });
        assert_eq!(long.tried.len(), layout::MAX_UP);
    }

    #[test]
    fn the_test_switch_counts_both_kinds_or_each() {
        assert_eq!(test_fail_counts(None), [0, 0]);
        assert_eq!(test_fail_counts(Some("3")), [3, 3]);
        assert_eq!(test_fail_counts(Some("2,5")), [2, 5]);
        assert_eq!(test_fail_counts(Some(" 4x")), [4, 4]);
        assert_eq!(test_fail_counts(Some("x")), [0, 0]);
    }

    #[test]
    fn only_the_games_memory_is_read() {
        assert!(!readable(0x7fff_ffff));
        assert!(readable(0x8000_0000));
        assert!(!readable(layout::READABLE_TO));
    }

    #[test]
    fn a_heaps_name_reads_only_as_printable_text() {
        host_sys::fake::reset();
        host_sys::fake::map(0x8000_0000, 0x100);
        host_sys::fake::write(0x8000_0000, b"Model/Link.bfres\0");
        assert_eq!(guest_string(0x8000_0000, 47).as_deref(), Some("Model/Link.bfres"));
        host_sys::fake::write(0x8000_0040, b"a\0");
        assert_eq!(guest_string(0x8000_0040, 47), None, "under 2 characters");
        host_sys::fake::write(0x8000_0080, b"ab\x01cd\0");
        assert_eq!(guest_string(0x8000_0080, 47), None);
    }

    #[test]
    fn every_callback_names_a_site_of_the_def() {
        for (site, _) in ENGINE_CALLBACKS {
            assert!(game_sites::SiteId::by_name(site).is_some(), "{site}");
        }
    }
}
