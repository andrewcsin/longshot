//! The reverb's buffer processor, hooked at its entry (an `entry` site that can return): `f_8372a5a0`, with the sample
//! helper `f_8372af30` it calls for two and four channels, as one kernel (SPEC.md: one call processes a buffer).
//!
//! The hook binds the routine's arguments (the effect object, the channel count, the block of six sample-buffer
//! addresses, the sample count: layout.rs) and checks what the kernel's interface leaves to its caller
//! (INTERFACE.md): every buffer in use and, for each stage that runs, every delay line's whole extent in the guest
//! window, each length and place in range; the object, the block, the buffers and the lines apart from each other and
//! from the routine's frame; nothing it writes in the game's image; the lines at one bias from guest to host. The
//! constants (SPEC.md section 10) are copied from the image at each call, so a mod that changes them is followed. The
//! object is read once, into an aligned copy the checks and the kernel use (a field another thread changes meanwhile
//! cannot reach the kernel unchecked). Then the kernel runs: done, it has written the buffers and the lines in place and
//! the object's state in the copy (SPEC.md section 9); the hook puts the state fields into the guest's object, marks
//! what was written for the renderer's write watch and answers non-zero: the routine returns at once. Declined, it has
//! written nothing, and the call is answered 0: the lifted routine runs.
//!
//! A call that does nothing is answered by the hook itself, as the routine does it: an effect that is off (nothing
//! read past its flag), a channel count other than 2, 4 or 6, a count below 1 (the block read first, so it must be in
//! the window). More than 4096 samples run lifted.
//!
//! What a caller can see of the routine is the memory it writes and the callee-saved registers (it returns nothing);
//! its scratch registers, the flags and its frame below the stack pointer are dead at its return: the callers (four
//! calls through the audio effect table's slot, in the audio engine's workers) read memory and preserved state after
//! it (docs/dev/reference/native-fx/README.md). FPSR: [`crate::gate_open`].
//!
//! Check mode: the regions the routine may write, from its arguments (the object's reverb part, the buffers in use,
//! and unless muted every line of each stage that runs, whole), copied; the kernel run and its bytes kept aside; the
//! entry bytes put back; the lifted routine run from the hook (its own hook answering 0 meanwhile); the
//! lifted bytes compared with the kernel's, then the callee-saved registers, FPCR and FPSR. A declined call's regions
//! are compared with their entry bytes too (a decline writes nothing).

use core::cell::Cell;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;
use native_hook::check::seen_diff;
use native_hook::mem::{host, mark, overlaps};

use crate::ffi::{self, CHANNELS, FLAGS_SET, ReverbConstants};
use crate::layout::{
    BLOCK_BYTES, CELL, CELL4, COUNT_MAX, EFFECT_BYTES, EFFECT_FROM, FOLD_AT, LINE_MAX, MIX_AT, MONO_AT, MUTE, ON,
    REVERB_BLOCK_X, REVERB_CHANNELS_X, REVERB_COUNT_X, REVERB_EFFECT_X, REVERB_FN, REVERB_FRAME, S1_CELLS,
    S1_CELLS_LEN, S1_CELLS_READ, S1_CELLS_WRITE, S1_LEN, S1_LINE, S1_POS, S1_STATE, S2_A_LEN, S2_A_LINE, S2_A_POS,
    S2_B_LEN, S2_B_LINE, S2_B_POS, S2_CELLS, S2_CELLS_LEN, S2_CELLS_POS, S2_STATE, SP, STAGE1_ON, STAGE2_ON, TABLE_AT,
};
use crate::stats::{self, Piece, Reason, S};
use crate::{Mode, ab_off, gate_open};

/// The buffers each channel count uses (`REVERB_FRONT_LEFT` ... `REVERB_REAR_RIGHT`).
const USED: [[bool; CHANNELS]; 3] =
    [[true, true, false, false, false, false], [true, true, false, false, true, true], [true; CHANNELS]];

/// Check mode copies at most this many bytes a call (the regions it compares); a call with more runs lifted.
const CHECK_MAX: u64 = 64 << 20;

/// A delay line of a stage that runs: its guest address, its length and write place (cells), its cell's bytes.
#[derive(Clone, Copy)]
struct Line {
    at: u64,
    len: u32,
    place: u32,
    cell: u64,
}

impl Line {
    fn bytes(self) -> u64 {
        u64::from(self.len) * self.cell
    }

    /// The cells `count` samples write from the write place, wrapping once at the end (the whole line when `count`
    /// reaches its length): one or two `(guest address, bytes)` spans.
    fn written(self, count: u32) -> [(u64, u64); 2] {
        if count >= self.len {
            return [(self.at, self.bytes()), (self.at, 0)];
        }
        let first = (self.len - self.place).min(count);
        [
            (self.at + u64::from(self.place) * self.cell, u64::from(first) * self.cell),
            (self.at, u64::from(count - first) * self.cell),
        ]
    }
}

/// The effect object's bytes as the kernel takes them (`ReverbEffect`: 8-byte aligned).
#[repr(C, align(8))]
pub(crate) struct Object(pub [u8; EFFECT_BYTES as usize]);

/// A call the kernel can be asked: everything checked.
pub(crate) struct Plan {
    effect: u64,
    /// The object as read once at the call's start: the kernel reads it and writes its state here, the hook checks
    /// the lines from it, and the state goes back to the guest's object when the kernel is done ([`commit`]). So a
    /// field another thread changes meanwhile cannot reach the kernel unchecked.
    pub(crate) obj: Box<Object>,
    io: [*mut i32; CHANNELS],
    buffers: Vec<u64>,
    channels: u32,
    count: u32,
    muted: bool,
    stage1: bool,
    stage2: bool,
    lines: Vec<Line>,
    bias: usize,
    fz: u32,
}

/// What a call is.
enum Call {
    /// It does nothing (the effect off, a channel count or a count the routine ignores).
    Noop,
    /// The kernel's.
    Run(Plan),
}

/// The reverb kernel: the constants and a checked call to 0 (done: the buffers and the lines written in place, the
/// object's state in the plan's copy) or the kernel's reasons.
pub(crate) type Kernel = fn(&ReverbConstants, &mut Plan) -> u32;

/// The reverb of `kernels/reverb_kernel.c`.
pub(crate) fn real_kernel(k: &ReverbConstants, p: &mut Plan) -> u32 {
    let mut raised = u32::MAX;
    let e = p.obj.0.as_mut_ptr();
    // SAFETY: the object is the plan's own aligned copy; the plan's other pointers are the host pointers of the ranges
    // the hook checked (INTERFACE.md, "What the caller guarantees"): the buffers in use for `count` samples, each line
    // of each stage that runs at `bias + its address`, as the copy names them. The kernel reads and writes nothing
    // else; `raised` is not used (crate::gate_open).
    let r = unsafe {
        ffi::reverb_process(k, e.cast(), p.bias, p.io.as_ptr(), p.channels, p.count, p.fz, FLAGS_SET, &raw mut raised)
    };
    r as u32
}

/// The state fields a done call wrote (SPEC.md section 9): none when muted, else those of each stage that runs.
fn state(p: &Plan) -> &'static [(u64, u64)] {
    match (p.muted, p.stage1, p.stage2) {
        (false, true, true) => {
            &[S1_STATE[0], S1_STATE[1], S1_STATE[2], S2_STATE[0], S2_STATE[1], S2_STATE[2], S2_STATE[3]]
        }
        (false, true, false) => &S1_STATE,
        (false, false, true) => &S2_STATE,
        _ => &[],
    }
}

/// A done call's object state put into the guest's object.
fn commit(p: &Plan) {
    for &(off, n) in state(p) {
        if let Some(t) = host(p.effect + off, n) {
            // SAFETY: `t` is the host pointer of the n guest bytes of the field; the copy holds them at `off`.
            unsafe { core::ptr::copy_nonoverlapping(p.obj.0.as_ptr().add(off as usize), t, n as usize) };
        }
    }
}

/// The kernel on a checked call, its state put back into the guest's object when done: 0, or its reasons.
fn run(k: &ReverbConstants, p: &mut Plan) -> u32 {
    let why = kernel()(k, p);
    if why == 0 {
        commit(p);
    }
    why
}

#[cfg(test)]
thread_local! {
    /// The kernel the hook runs (a test plants a broken one).
    pub(crate) static KERNEL: Cell<Kernel> = const { Cell::new(real_kernel) };
}

fn kernel() -> Kernel {
    #[cfg(test)]
    {
        KERNEL.get()
    }
    #[cfg(not(test))]
    {
        real_kernel
    }
}

thread_local! {
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// A field of the object's copy: `N` bytes at `off`.
fn field<const N: usize>(e: &Object, off: u64) -> [u8; N] {
    let off = off as usize;
    e.0[off..off + N].try_into().unwrap_or([0; N])
}

fn i32_at(e: &Object, off: u64) -> i32 {
    i32::from_le_bytes(field(e, off))
}

fn u64_at(e: &Object, off: u64) -> u64 {
    u64::from_le_bytes(field(e, off))
}

/// The call on the registers at the routine's entry, checked: a no-op, the kernel's, or why it runs lifted.
fn plan(r: &Regs) -> Result<Call, Reason> {
    if !gate_open(r.fpcr) {
        return Err(Reason::Gate);
    }
    let effect = r.x[REVERB_EFFECT_X];
    let src = host(effect, EFFECT_BYTES).ok_or(Reason::Memory)?;
    let mut obj = Box::new(Object([0; EFFECT_BYTES as usize]));
    // SAFETY: `src` is the host pointer of the object's EFFECT_BYTES, resolved above.
    unsafe { core::ptr::copy_nonoverlapping(src, obj.0.as_mut_ptr(), EFFECT_BYTES as usize) };
    let e = &*obj;
    if field::<1>(e, ON)[0] == 0 {
        return Ok(Call::Noop);
    }
    let block = r.x[REVERB_BLOCK_X];
    let b = host(block, BLOCK_BYTES).ok_or(Reason::Memory)?;
    let channels = r.w(REVERB_CHANNELS_X);
    let count = r.w(REVERB_COUNT_X) as i32;
    if !matches!(channels, 2 | 4 | 6) || count < 1 {
        return Ok(Call::Noop);
    }
    if count > COUNT_MAX {
        return Err(Reason::Count);
    }
    let count = count as u32;
    let mut io = [core::ptr::null_mut(); CHANNELS];
    let mut buffers = Vec::with_capacity(CHANNELS);
    for (i, used) in USED[channels as usize / 2 - 1].into_iter().enumerate() {
        if used {
            // SAFETY: the block's 48 bytes, resolved above (guest bytes: unaligned).
            let a = unsafe { b.cast::<u64>().add(i).read_unaligned() };
            io[i] = host(a, 4 * u64::from(count)).ok_or(Reason::Memory)?.cast();
            buffers.push(a);
        }
    }
    let muted = field::<1>(e, MUTE)[0] == 1;
    let (stage1, stage2) = (field::<1>(e, STAGE1_ON)[0] != 0, field::<1>(e, STAGE2_ON)[0] != 0);
    let mut lines = Vec::with_capacity(14);
    let mut bias = None;
    let mut line = |at: u64, len: i32, place: i32, cell: u64| -> Result<(), Reason> {
        if !(1..=LINE_MAX).contains(&len) || !(0..len).contains(&place) {
            return Err(Reason::Line);
        }
        let l = Line { at, len: len as u32, place: place as u32, cell };
        let h = host(at, l.bytes()).ok_or(Reason::Memory)?;
        let d = (h as usize).wrapping_sub(at as usize);
        if *bias.get_or_insert(d) != d {
            return Err(Reason::Line);
        }
        lines.push(l);
        Ok(())
    };
    if !muted && stage1 {
        let (len, pos) = (i32_at(e, S1_LEN), i32_at(e, S1_POS));
        for j in 0..4 {
            line(u64_at(e, S1_LINE + 8 * j), len, pos, CELL)?;
        }
        let (clen, read) = (i32_at(e, S1_CELLS_LEN), i32_at(e, S1_CELLS_READ));
        if !(0..clen).contains(&read) {
            return Err(Reason::Line);
        }
        line(u64_at(e, S1_CELLS), clen, i32_at(e, S1_CELLS_WRITE), CELL4)?;
    }
    if !muted && stage2 {
        line(u64_at(e, S2_CELLS), i32_at(e, S2_CELLS_LEN), i32_at(e, S2_CELLS_POS), CELL4)?;
        for j in 0..4 {
            line(u64_at(e, S2_A_LINE + 8 * j), i32_at(e, S2_A_LEN + 4 * j), i32_at(e, S2_A_POS + 4 * j), CELL)?;
            line(u64_at(e, S2_B_LINE + 8 * j), i32_at(e, S2_B_LEN + 4 * j), i32_at(e, S2_B_POS + 4 * j), CELL)?;
        }
    }
    // (no two of the object, the block, the buffers and the lines meet, and none meets the routine's frame)
    let frame = r.x[SP].checked_sub(REVERB_FRAME).ok_or(Reason::Memory)?;
    let blocks: Vec<(u64, u64)> = [(effect, EFFECT_BYTES), (block, BLOCK_BYTES)]
        .into_iter()
        .chain(buffers.iter().map(|&a| (a, 4 * u64::from(count))))
        .chain(lines.iter().map(|l| (l.at, l.bytes())))
        .collect();
    for (i, &(a, n)) in blocks.iter().enumerate() {
        if overlaps(a, n, frame, REVERB_FRAME) || blocks[..i].iter().any(|&(o, on)| overlaps(a, n, o, on)) {
            return Err(Reason::Overlap);
        }
    }
    // (what the call writes: the object's reverb part, the buffers, the lines; none of it in the game's image)
    if blocks.iter().enumerate().any(|(i, &(a, n))| i != 1 && !crate::writable(a, n)) {
        return Err(Reason::Image);
    }
    Ok(Call::Run(Plan {
        effect,
        obj,
        io,
        buffers,
        channels,
        count,
        muted,
        stage1,
        stage2,
        lines,
        bias: bias.unwrap_or(0),
        fz: crate::fz(r.fpcr),
    }))
}

/// The routine's constants, copied from the image (SPEC.md section 10).
fn constants() -> Result<ReverbConstants, Reason> {
    let mut k = ReverbConstants { mix: [[0.0; 4]; 4], fold: [[0.0; 4]; 2], table: [[0.0; 4]; 128], mono: 0.0 };
    let copy = |a: u64, to: *mut u8, n: usize| -> Result<(), Reason> {
        let from = host(a, n as u64).ok_or(Reason::Memory)?;
        // SAFETY: `from` is the host pointer of the n image bytes resolved, `to` a field of `k` of n bytes.
        unsafe { core::ptr::copy_nonoverlapping(from, to, n) };
        Ok(())
    };
    for (row, &a) in k.mix.iter_mut().zip(&MIX_AT) {
        copy(a, row.as_mut_ptr().cast(), 16)?;
    }
    for (row, &a) in k.fold.iter_mut().zip(&FOLD_AT) {
        copy(a, row.as_mut_ptr().cast(), 16)?;
    }
    copy(TABLE_AT, k.table.as_mut_ptr().cast(), 128 * 16)?;
    copy(MONO_AT, (&raw mut k.mono).cast(), 4)?;
    Ok(k)
}

/// The ranges a done call wrote, marked for the renderer's write watch: the buffers; unless muted, the state fields
/// of each stage that runs and the cells each line wrote.
fn mark_written(p: &Plan) {
    for &a in &p.buffers {
        mark(a, 4 * u64::from(p.count));
    }
    if p.muted {
        return;
    }
    for &(off, n) in state(p) {
        mark(p.effect + off, n);
    }
    for l in &p.lines {
        for (a, n) in l.written(p.count) {
            if n != 0 {
                mark(a, n);
            }
        }
    }
}

/// The regions a call may write, from its inputs (not from the kernel's answer): the object's reverb part, and for a
/// call the kernel is asked, the buffers in use and, unless muted, each line of each stage that runs, whole.
fn destinations(effect: u64, call: &Call) -> Vec<(u64, u64, &'static str)> {
    let mut v = vec![(effect + EFFECT_FROM, EFFECT_BYTES - EFFECT_FROM, "the effect object +0x2a0")];
    if let Call::Run(p) = call {
        v.extend(p.buffers.iter().map(|&a| (a, 4 * u64::from(p.count), "a sample buffer")));
        v.extend(p.lines.iter().map(|l| (l.at, l.bytes(), "a delay line")));
    }
    v
}

/// The regions' bytes as they stand.
fn copy(regions: &[(u64, u64, &'static str)]) -> Option<Vec<Vec<u8>>> {
    regions
        .iter()
        .map(|&(a, n, _)| {
            let mut b = vec![0u8; n as usize];
            host_sys::mem::copy_out(a, &mut b).then_some(b)
        })
        .collect()
}

/// The regions' bytes put back (each was resolved when the call was checked).
fn put_back(regions: &[(u64, u64, &'static str)], bytes: &[Vec<u8>]) {
    for (&(a, n, _), b) in regions.iter().zip(bytes) {
        if let Some(t) = host(a, n) {
            // SAFETY: `t` is the host pointer of the region's n bytes; `b` holds n bytes.
            unsafe { core::ptr::copy_nonoverlapping(b.as_ptr(), t, b.len()) };
        }
    }
}

/// The first byte where the regions now differ from `want`, in words (`who`: whose bytes `want` are).
fn diff(regions: &[(u64, u64, &'static str)], want: &[Vec<u8>], who: &str) -> Option<String> {
    let Some(got) = copy(regions) else { return Some("a region unreadable after the call".into()) };
    for ((&(a, _, what), w), g) in regions.iter().zip(want).zip(&got) {
        if let Some(i) = (0..w.len()).find(|&i| w[i] != g[i]) {
            return Some(format!("{what} at {a:#x}, byte {i}: {who} {:02x} lifted {:02x}", w[i], g[i]));
        }
    }
    None
}

/// `fx.reverb` (entry, can return), first in the reverb's buffer processor.
pub(crate) fn on_reverb(cx: &mut SiteCx<'_, '_>) -> i32 {
    if INSIDE.get() {
        return 0;
    }
    let mode = crate::mode_at_call();
    if mode == Mode::Off {
        return 0;
    }
    let c = crate::ctx(cx);
    // SAFETY: the running hook's context.
    let entry = unsafe { Regs::load(c) };
    let k = Piece::Reverb;
    stats::count(k, S::Calls, 1);
    if mode == Mode::Check {
        return check(c, &entry);
    }
    if ab_off() {
        stats::lifted(k, Reason::Ab);
        stats::call_done();
        return 0;
    }
    let done = plan(&entry).and_then(|call| match call {
        Call::Noop => Ok(true),
        Call::Run(mut p) => {
            let consts = constants()?;
            match run(&consts, &mut p) {
                0 => {
                    mark_written(&p);
                    Ok(false)
                }
                why => Err(Reason::Kernel(why)),
            }
        }
    });
    let answered = done.is_ok();
    match done {
        Ok(noop) => {
            stats::count(k, S::Native, 1);
            stats::count(k, S::Noop, i64::from(noop));
            stats::count(k, S::Fz, i64::from(crate::fz(entry.fpcr)));
        }
        Err(r) => stats::lifted(k, r),
    }
    stats::call_done();
    i32::from(answered)
}

/// Check mode (see the module's comment). A call that runs lifted on its own is answered 0.
fn check(c: *mut Ctx, entry: &Regs) -> i32 {
    let k = Piece::Reverb;
    let lifted = |r: Reason| {
        stats::lifted(k, r);
        stats::call_done();
        0
    };
    let mut call = match plan(entry) {
        Ok(call) => call,
        Err(r) => return lifted(r),
    };
    let regions = destinations(entry.x[REVERB_EFFECT_X], &call);
    if regions.iter().map(|r| r.1).sum::<u64>() > CHECK_MAX {
        return lifted(Reason::TooBig);
    }
    let consts = match &call {
        Call::Run(_) => match constants() {
            Ok(consts) => Some(consts),
            Err(r) => return lifted(r),
        },
        Call::Noop => None,
    };
    let Some(before) = copy(&regions) else { return lifted(Reason::Memory) };
    let noop = matches!(call, Call::Noop);
    if let (Call::Run(p), Some(consts)) = (&mut call, &consts) {
        let why = run(consts, p);
        if why != 0 {
            // (a decline writes nothing: what it left is compared with the entry bytes, and put back)
            if let Some(what) = diff(&regions, &before, "entry") {
                stats::mismatch(k, &format!("a declined call wrote: {what}"));
                put_back(&regions, &before);
            }
            return lifted(Reason::Kernel(why));
        }
    }
    // (the kernel's bytes kept aside, the entry bytes put back for the lifted routine)
    let Some(host_bytes) = copy(&regions) else {
        put_back(&regions, &before);
        return lifted(Reason::Memory);
    };
    put_back(&regions, &before);
    stats::count(k, S::Native, 1);
    stats::count(k, S::Noop, i64::from(noop));
    stats::count(k, S::Fz, i64::from(crate::fz(entry.fpcr)));
    if !host_sys::call::has(REVERB_FN) {
        stats::count(k, S::Unchecked, 1);
        stats::call_done();
        return 0;
    }
    INSIDE.set(true);
    // SAFETY: `c` is the running hook's own context, which the lifted code hands nothing else during the hook.
    let ran = unsafe { host_sys::call::run_on(c, REVERB_FN) };
    INSIDE.set(false);
    if ran {
        // SAFETY: as above.
        let got = unsafe { Regs::load(c) };
        stats::count(k, S::Checked, 1);
        let d = diff(&regions, &host_bytes, "host").or_else(|| seen_diff(entry, &got, 0)).or_else(|| {
            (got.fpcr != entry.fpcr).then(|| format!("FPCR host {:#x} lifted {:#x}", entry.fpcr, got.fpcr))
        });
        if let Some(what) = d {
            stats::mismatch(k, &what);
        }
    } else {
        stats::count(k, S::Unchecked, 1);
    }
    stats::call_done();
    // (the lifted routine ran: its result stays)
    i32::from(ran)
}
