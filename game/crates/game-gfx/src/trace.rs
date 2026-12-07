//! The trace backend: the engine API on no renderer, for the differential checks of the ported functions against the
//! originals. It records the calls and keeps one state per list, and writes that state as the abstract GPU effect
//! `gpu/vk/draw_tuple.h` defines, byte for byte as `draw_tuple.cpp` writes it from the replay's state
//! (`tests/data/effect_golden.txt` holds both to it): the B lines ([`Trace::effect_lines`]), an op's D line
//! ([`Trace::op_line`]), the W lines and X ([`effect_tail`]).
//!
//! The state is the replay's `NvnState` (gpu/vk/vk_state.h), the members the encoding reads, starting as it starts;
//! each call changes it as the replay's state ops do (gpu/vk/vk_state_apply.cpp): a stage outside 0-7 or a slot at or
//! past its kind's length (uniform and storage 16, texture and sampler 128, image 32) binds nothing. The targets, the
//! state objects and the push constants are no engine API entries yet: the trace takes them by its own methods, for
//! the steps that add those entries.

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::sync::{Mutex, MutexGuard, PoisonError};

use content::textures::xxh64;
use host_sys::gfx_engine::{
    MKWVK_ENG_IMAGE, MKWVK_ENG_SAMPLER, MKWVK_ENG_STAGES, MKWVK_ENG_STORAGE, MKWVK_ENG_TEXTURE, MKWVK_ENG_UNIFORM,
    MkwVkEngEvent, MkwVkEngListDesc, MkwVkEngRange,
};

use crate::engine::{Backend, ListId};

const STAGES: usize = MKWVK_ENG_STAGES as usize;

// ---- the state ----

/// A blend state object (`nvn_blend_st`): its target names the slot it is bound to.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
#[allow(missing_docs)]
pub struct Blend {
    pub target: u8,
    pub src_rgb: u8,
    pub dst_rgb: u8,
    pub src_a: u8,
    pub dst_a: u8,
    pub eq_rgb: u8,
    pub eq_a: u8,
}

/// A colour state object (`nvn_color_st`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
#[allow(missing_docs)]
pub struct Color {
    pub blend_en: u8,
    pub logic_op: u8,
    pub alpha_func: u8,
}

/// A multisample state object (`nvn_ms_st`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
#[allow(missing_docs)]
pub struct Ms {
    pub enable: u8,
    pub samples: u8,
    pub a2c: u8,
    pub a2c_dither: u8,
    pub raster_samples: u8,
    pub cov_mod: u8,
    pub cov2color_en: u8,
    pub cov2color_out: u8,
    pub sl_en: u8,
    pub sl_grid: u8,
}

/// A polygon state object (`nvn_poly_st`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
#[allow(missing_docs)]
pub struct Poly {
    pub cull: u8,
    pub front: u8,
    pub mode: u8,
    pub offset_en: u8,
}

/// A depth-stencil state object (`nvn_ds_st`).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
#[allow(missing_docs)]
pub struct Ds {
    pub dt: u8,
    pub dw: u8,
    pub df: u8,
    pub st: u8,
    pub sf_f: u8,
    pub sf_b: u8,
    pub fail_f: u8,
    pub zfail_f: u8,
    pub zpass_f: u8,
    pub fail_b: u8,
    pub zfail_b: u8,
    pub zpass_b: u8,
}

/// One state object bound (`NOP_BIND_STATE`'s kinds).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum StateObject {
    /// To the slot its target names.
    Blend(Blend),
    /// The colour state.
    Color(Color),
    /// The channel mask: 4 bits a target, r 1 g 2 b 4 a 8 (set: written).
    ChannelMask(u32),
    /// The multisample state.
    Multisample(Ms),
    /// The polygon state.
    Polygon(Poly),
    /// The depth-stencil state.
    DepthStencil(Ds),
}

/// A render target: its storage's identity (never a texture object's pointer).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Target {
    /// Its storage's GPU address.
    pub gpu: u64,
    /// Its format.
    pub format: u32,
    /// Its width.
    pub width: u32,
    /// Its height.
    pub height: u32,
}

/// A target's view (`nvn_view`): which of its fields are set, and their values.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
#[allow(missing_docs)]
pub struct View {
    pub set_levels: bool,
    pub set_layers: bool,
    pub set_format: bool,
    pub set_target: bool,
    pub set_swizzle: bool,
    pub base_level: u8,
    pub nlevels: u8,
    pub target: u8,
    pub min_layer: u16,
    pub nlayers: u16,
    pub format: u16,
    pub swz: [u8; 4],
}

/// The bound targets (`nvn_p_set_rt`): `n` colour targets, each `None` or one, their views, the depth target.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
#[allow(missing_docs)]
pub struct Targets {
    pub n: i32,
    pub color: [Option<Target>; 8],
    pub cview: [View; 8],
    pub has_cview: [bool; 8],
    pub depth: Option<Target>,
    pub dview: View,
    pub has_dview: bool,
}

/// A list's state: `NvnState`'s members the encoding reads, as it starts.
#[derive(Clone)]
struct State {
    ubo: [[MkwVkEngRange; 16]; STAGES],
    ssbo: [[MkwVkEngRange; 16]; STAGES],
    tex: [[u64; 128]; STAGES],
    samp: [[u64; 128]; STAGES],
    img: [[u64; 32]; STAGES],
    blend: [Blend; 8],
    color: Color,
    chmask: u32,
    ms: Ms,
    poly: Poly,
    ds: Ds,
    vattr: [u32; 16],
    nvattr: i32,
    vstream: [(u32, u32); 16],
    vbuf: [MkwVkEngRange; 16],
    rt: Targets,
    viewport: [[f32; 4]; 16],
    depth_near: f32,
    depth_far: f32,
    scissor: [i32; 4],
    stencil_value_mask: [u32; 2],
    stencil_mask: [u32; 2],
    stencil_ref: [u32; 2],
    poly_offset: [f32; 3],
    blend_color: [f32; 4],
    restart: bool,
    restart_index: u32,
    depth_clamp: bool,
    raster_discard: bool,
    render_enabled: bool,
    cs_push: [u8; 0x400],
    cs_push_n: u32,
    /// The bound program object address (`bind_program`).
    prog: u64,
    /// True once `list_submit` has ended ownership of this list.
    submitted: bool,
    /// The D and Q lines made on the list, in call order.
    ops: String,
}

impl Default for State {
    fn default() -> Self {
        Self {
            ubo: [[MkwVkEngRange::default(); 16]; STAGES],
            ssbo: [[MkwVkEngRange::default(); 16]; STAGES],
            tex: [[0; 128]; STAGES],
            samp: [[0; 128]; STAGES],
            img: [[0; 32]; STAGES],
            blend: [Blend::default(); 8],
            color: Color::default(),
            chmask: u32::MAX,
            ms: Ms::default(),
            poly: Poly::default(),
            ds: Ds::default(),
            vattr: [0; 16],
            nvattr: 0,
            vstream: [(0, 0); 16],
            vbuf: [MkwVkEngRange::default(); 16],
            rt: Targets::default(),
            viewport: [[0.0; 4]; 16],
            depth_near: 0.0,
            depth_far: 1.0,
            scissor: [0; 4],
            stencil_value_mask: [0xff; 2],
            stencil_mask: [0xff; 2],
            stencil_ref: [0; 2],
            poly_offset: [0.0; 3],
            blend_color: [0.0; 4],
            restart: false,
            restart_index: 0,
            depth_clamp: false,
            raster_discard: false,
            render_enabled: true,
            cs_push: [0; 0x400],
            cs_push_n: 0,
            prog: 0,
            submitted: false,
            ops: String::new(),
        }
    }
}

impl State {
    fn bind_buffers(&mut self, kind: u32, stage: u32, first: u32, r: &[MkwVkEngRange]) {
        let to = match kind {
            MKWVK_ENG_UNIFORM => &mut self.ubo,
            MKWVK_ENG_STORAGE => &mut self.ssbo,
            _ => return,
        };
        let Some(to) = to.get_mut(stage as usize) else { return };
        for (slot, r) in (first as usize..).zip(r) {
            if let Some(s) = to.get_mut(slot) {
                *s = *r;
            }
        }
    }

    fn bind_handles(&mut self, kind: u32, stage: u32, first: u32, h: &[u64]) {
        let stage = stage as usize;
        let to: &mut [u64] = match kind {
            MKWVK_ENG_TEXTURE if stage < STAGES => &mut self.tex[stage],
            MKWVK_ENG_IMAGE if stage < STAGES => &mut self.img[stage],
            MKWVK_ENG_SAMPLER if stage < STAGES => &mut self.samp[stage],
            _ => return,
        };
        for (slot, h) in (first as usize..).zip(h) {
            if let Some(s) = to.get_mut(slot) {
                *s = *h;
            }
        }
    }

    fn bind_state(&mut self, o: StateObject) {
        match o {
            StateObject::Blend(b) => self.blend[usize::from(b.target & 7)] = b,
            StateObject::Color(c) => self.color = c,
            StateObject::ChannelMask(m) => self.chmask = m,
            StateObject::Multisample(m) => self.ms = m,
            StateObject::Polygon(p) => self.poly = p,
            StateObject::DepthStencil(d) => self.ds = d,
        }
    }

    /// `op_apply_push_const`'s rule: bytes past the 0x400 or none at all push nothing.
    fn push_constants(&mut self, offset: u32, bytes: &[u8]) {
        let (at, end) = (offset as usize, offset as usize + bytes.len());
        if bytes.is_empty() || end > self.cs_push.len() {
            return;
        }
        self.cs_push[at..end].copy_from_slice(bytes);
        self.cs_push_n = self.cs_push_n.max(end as u32);
    }
}

// ---- the encoding (gpu/vk/draw_tuple.h) ----

/// What a draw or a dispatch was asked to do (`mkwvk::tuple::Args`). op 0: a dispatch (x, y, z groups; indirect: the
/// arguments' address, 0 for a direct one); 1: a draw (indirect as a dispatch's; index_type and index_address for an
/// indexed one).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
#[allow(missing_docs)]
pub struct Args {
    pub op: u8,
    pub x: u32,
    pub y: u32,
    pub z: u32,
    pub indirect: u64,
    pub count: u32,
    pub instances: u32,
    pub first: u32,
    pub base_vertex: u32,
    pub base_instance: u32,
    pub primitive: u32,
    pub index_type: u32,
    pub index_address: u64,
}

/// A state word's named fields packed from bit 0 in order, each cut to its width.
fn word(fields: &[(u8, u32)]) -> u64 {
    let (mut w, mut at) = (0u64, 0);
    for &(v, bits) in fields {
        w |= (u64::from(v) & ((1 << bits) - 1)) << at;
        at += bits;
    }
    w
}

/// The B lines of the stages in the mask (bit k: stage k), sorted by (kind u s t i m, stage, slot).
fn bind_lines(s: &State, stages: u32, out: &mut String) {
    let mut line = |k: char, stage: usize, slot: usize, value: u64, size: u64| {
        let _ = writeln!(out, "B {k} {stage} {slot} {value:x} {size:x}");
    };
    let on = |st: usize| stages >> st & 1 != 0;
    for (k, b) in [('u', &s.ubo), ('s', &s.ssbo)] {
        for (st, b) in b.iter().enumerate().filter(|(st, _)| on(*st)) {
            for (i, r) in b.iter().enumerate().filter(|(_, r)| r.address != 0 || r.size != 0) {
                line(k, st, i, r.address, r.size);
            }
        }
    }
    let tex: [&[u64]; STAGES] = core::array::from_fn(|st| &s.tex[st][..]);
    let img: [&[u64]; STAGES] = core::array::from_fn(|st| &s.img[st][..]);
    let samp: [&[u64]; STAGES] = core::array::from_fn(|st| &s.samp[st][..]);
    for (k, h) in [('t', tex), ('i', img), ('m', samp)] {
        for (st, h) in h.iter().enumerate().filter(|(st, _)| on(*st)) {
            for (i, &v) in h.iter().enumerate().filter(|(_, v)| **v != 0) {
                line(k, st, i, v, 0);
            }
        }
    }
}

fn put_f32s(b: &mut Vec<u8>, v: &[f32]) {
    v.iter().for_each(|f| b.extend(f.to_le_bytes()));
}
fn put_u32s(b: &mut Vec<u8>, v: &[u32]) {
    v.iter().for_each(|u| b.extend(u.to_le_bytes()));
}

/// The fixed function's 433 bytes.
fn fixed_bytes(s: &State) -> Vec<u8> {
    let mut b = Vec::with_capacity(433);
    for v in &s.blend {
        let w = word(&[(v.target, 3), (v.src_rgb, 7), (v.dst_rgb, 7), (v.src_a, 7), (v.dst_a, 7), (v.eq_rgb, 3), (v.eq_a, 3)]);
        b.extend(w.to_le_bytes());
    }
    let c = &s.color;
    b.extend((word(&[(c.blend_en, 8), (c.logic_op, 4), (c.alpha_func, 4)]) as u32).to_le_bytes());
    b.extend(s.chmask.to_le_bytes());
    let m = &s.ms;
    b.extend([
        m.enable,
        m.samples,
        m.a2c,
        m.a2c_dither,
        m.raster_samples,
        m.cov_mod,
        m.cov2color_en,
        m.cov2color_out,
        m.sl_en,
        m.sl_grid,
    ]);
    let p = &s.poly;
    b.extend((word(&[(p.cull, 2), (p.front, 1), (p.mode, 2), (p.offset_en, 3)]) as u32).to_le_bytes());
    let d = &s.ds;
    let ds = word(&[
        (d.dt, 1),
        (d.dw, 1),
        (d.df, 4),
        (d.st, 1),
        (d.sf_f, 4),
        (d.sf_b, 4),
        (d.fail_f, 4),
        (d.zfail_f, 4),
        (d.zpass_f, 4),
        (d.fail_b, 4),
        (d.zfail_b, 4),
        (d.zpass_b, 4),
    ]);
    b.extend(ds.to_le_bytes());
    s.viewport.iter().for_each(|v| put_f32s(&mut b, v));
    put_f32s(&mut b, &[s.depth_near, s.depth_far]);
    s.scissor.iter().for_each(|v| b.extend(v.to_le_bytes()));
    put_u32s(&mut b, &s.stencil_value_mask);
    put_u32s(&mut b, &s.stencil_mask);
    put_u32s(&mut b, &s.stencil_ref);
    put_f32s(&mut b, &s.poly_offset);
    put_f32s(&mut b, &s.blend_color);
    b.push(u8::from(s.restart));
    b.extend(s.restart_index.to_le_bytes());
    b.extend([u8::from(s.depth_clamp), u8::from(s.raster_discard)]);
    debug_assert_eq!(b.len(), 433);
    b
}

/// A target's 20 bytes: its storage's GPU address, format, width and height (none: 0s).
fn put_target(b: &mut Vec<u8>, t: Option<&Target>) {
    let t = t.copied().unwrap_or_default();
    b.extend(t.gpu.to_le_bytes());
    put_u32s(b, &[t.format, t.width, t.height]);
}

/// A view's 16 bytes: the flags byte, base_level, nlevels, target, min_layer, nlayers, format, swz, then 2 bytes 0.
fn put_view(b: &mut Vec<u8>, v: &View) {
    let set = [v.set_levels, v.set_layers, v.set_format, v.set_target, v.set_swizzle];
    b.push(set.iter().enumerate().fold(0, |f, (i, &on)| f | u8::from(on) << i));
    b.extend([v.base_level, v.nlevels, v.target]);
    for h in [v.min_layer, v.nlayers, v.format] {
        b.extend(h.to_le_bytes());
    }
    b.extend(v.swz);
    b.extend([0, 0]);
}

/// The targets' 337 bytes.
fn target_bytes(s: &State) -> Vec<u8> {
    let rt = &s.rt;
    let mut b = Vec::with_capacity(337);
    b.extend(rt.n.to_le_bytes());
    rt.color.iter().for_each(|t| put_target(&mut b, t.as_ref()));
    rt.cview.iter().for_each(|v| put_view(&mut b, v));
    b.extend(rt.has_cview.map(u8::from));
    put_target(&mut b, rt.depth.as_ref());
    put_view(&mut b, &rt.dview);
    b.push(u8::from(rt.has_dview));
    debug_assert_eq!(b.len(), 337);
    b
}

/// The vertex input's bytes: the attributes bound, the streams, the vertex buffers.
fn vertex_bytes(s: &State) -> Vec<u8> {
    let n = s.nvattr.clamp(0, 16) as usize;
    let mut b = Vec::with_capacity(n * 4 + 384);
    put_u32s(&mut b, &s.vattr[..n]);
    s.vstream.iter().for_each(|&(stride, divisor)| put_u32s(&mut b, &[stride, divisor]));
    for r in &s.vbuf {
        b.extend(r.address.to_le_bytes());
        b.extend(r.size.to_le_bytes());
    }
    b
}

fn op_line(s: &State, a: &Args, prog: u64) -> String {
    let draw = a.op == 1;
    let mut out = format!("D {} p={prog:x} a=", a.op);
    let fields: &[u64] = if draw {
        &[
            a.count.into(),
            a.instances.into(),
            a.first.into(),
            a.base_vertex.into(),
            a.base_instance.into(),
            a.primitive.into(),
            a.index_type.into(),
            a.index_address,
            a.indirect,
        ]
    } else {
        &[a.x.into(), a.y.into(), a.z.into(), a.indirect]
    };
    for (i, f) in fields.iter().enumerate() {
        let _ = write!(out, "{}{f:x}", if i == 0 { "" } else { "," });
    }
    let mut binds = String::new();
    bind_lines(s, if draw { 0xdf } else { 0x20 }, &mut binds); // (a draw: every stage but compute; a dispatch: compute's)
    let _ = write!(out, " b={:016x}", xxh64(binds.as_bytes(), 0));
    if draw {
        let _ = write!(
            out,
            " pc=0 ff={:016x} rt={:016x} vb={:016x}",
            xxh64(&fixed_bytes(s), 0),
            xxh64(&target_bytes(s), 0),
            xxh64(&vertex_bytes(s), 0)
        );
    } else {
        let n = (s.cs_push_n as usize).min(s.cs_push.len());
        let _ = write!(out, " pc={:016x} ff=0 rt=0 vb=0", xxh64(&s.cs_push[..n], 0));
    }
    out += if s.render_enabled { " c=1\n" } else { " c=0\n" };
    out
}

fn dispatch_line(s: &State, x: u32, y: u32, z: u32, indirect: u64, prog: u64) -> String {
    op_line(s, &Args { op: 0, x, y, z, indirect, ..Args::default() }, prog)
}

/// The W lines and X: `changed` each guest byte outside the stack whose value after the case differs from before (its
/// address and final byte, in any order), written sorted by address; then x0.
#[must_use]
pub fn effect_tail(changed: &[(u64, u8)], x0: u64) -> String {
    let mut sorted = changed.to_vec();
    sorted.sort_by_key(|&(addr, _)| addr);
    let mut out = String::new();
    for (addr, v) in sorted {
        let _ = writeln!(out, "W {addr:x} {v:x}");
    }
    let _ = writeln!(out, "X {x0:x}");
    out
}

// ---- the backend ----

/// One call of the engine API, as the trace saw it.
#[derive(Debug, Clone, PartialEq, Eq)]
#[allow(missing_docs)]
pub enum Call {
    ListBegin { desc: MkwVkEngListDesc, list: ListId },
    ListEnd(ListId),
    ListDiscard(ListId),
    BindBuffers { list: ListId, kind: u32, stage: u32, first: u32, ranges: Vec<MkwVkEngRange> },
    BindHandles { list: ListId, kind: u32, stage: u32, first: u32, handles: Vec<u64> },
    BindProgram { list: ListId, program_object: u64, stages: u32 },
    Dispatch { list: ListId, x: u32, y: u32, z: u32 },
    DispatchIndirect { list: ListId, address: u64 },
    Barrier { list: ListId, flags: u32 },
    EventSignal { list: ListId, event: MkwVkEngEvent },
    EventWait { list: ListId, event: MkwVkEngEvent },
    ReportCounter { list: ListId, kind: u32, address: u64 },
    CopyTexture { list: ListId, src_object: u64, dst_object: u64, regions: Vec<u8> },
    ListSubmit { list: ListId, queue_object: u64 },
    Wait { value: u64, timeout_ns: u64 },
}

/// The most handles one bind takes: past it the NVN side stops the game (`host/nvn_native.c`'s `bind_handles`), and
/// the trace stops the case at the same call.
pub const MAX_HANDLES: usize = 32;

/// The NVN call a bind of handles of `kind` stands for in the harness's cases (its covered calls).
fn handles_proc(kind: u32) -> Option<&'static str> {
    match kind {
        MKWVK_ENG_TEXTURE => Some("BindTextures"),
        MKWVK_ENG_IMAGE => Some("BindImages"),
        MKWVK_ENG_SAMPLER => Some("BindSeparateSamplers"),
        _ => None,
    }
}

/// What ended a case at one of its calls, the call named as the cases name it (its NVN name without "nvn" and
/// "CommandBuffer").
#[derive(Debug, Clone, PartialEq, Eq)]
enum End {
    /// The call stops the game; why, for a comment line.
    Stop { proc: String, why: String },
    /// The call answered another value than the case's function saw (want), the port's (got): the rest of the case
    /// would be another run.
    Ret { proc: String, want: u64, got: u64 },
}

impl End {
    /// Its lines of the case's block.
    fn lines(&self, out: &mut String) {
        let _ = match self {
            End::Stop { proc, why } if why.is_empty() => writeln!(out, "stop {proc}"),
            End::Stop { proc, why } => writeln!(out, "stop {proc}\n# {why}"),
            End::Ret { proc, want, got } => writeln!(out, "ret {proc} want={want:x} got={got:x}"),
        };
    }
}

#[derive(Default)]
struct Inner {
    /// The last list's number (lists are numbered from 1).
    last: u64,
    /// The last submitted fence value (fences are numbered from 1).
    fence: u64,
    /// Each list begun and not dropped.
    lists: BTreeMap<u64, Box<State>>,
    calls: Vec<Call>,
    /// The call that ended the case: nothing after it changes any state.
    end: Option<End>,
}

impl Inner {
    /// The case ends at this call, unless an earlier one ended it.
    fn end(&mut self, e: End) {
        self.end.get_or_insert(e);
    }

    /// The list's state, to change: none for a list not begun, dropped, or submitted, or once the case has ended.
    fn state(&mut self, l: ListId) -> Option<&mut State> {
        if self.end.is_some() {
            return None;
        }
        self.lists.get_mut(&l.0).filter(|s| !s.submitted).map(|s| &mut **s)
    }
}

/// The trace backend: every call recorded, a state per list.
#[derive(Default)]
pub struct Trace(Mutex<Inner>);

impl Trace {
    /// A trace with no list.
    #[must_use]
    pub fn new() -> Self {
        Self::default()
    }

    fn inner(&self) -> MutexGuard<'_, Inner> {
        self.0.lock().unwrap_or_else(PoisonError::into_inner)
    }

    /// The list's state changed by `f` (a list not begun, or dropped, or the case stopped: nothing).
    fn with_state(&self, l: ListId, f: impl FnOnce(&mut State)) {
        if let Some(s) = self.inner().state(l) {
            f(s);
        }
    }

    /// The case stops here, as a call that stops the game ends it on the NVN side (`host/nvn_native.c`'s `die`: a
    /// count out of range, an array outside the guest window): `proc` the NVN call it stopped at (its name without
    /// "nvn" and "CommandBuffer", `BindTextures`), `why` a word for the comment line ("": none). The first end
    /// stands; nothing after it changes any state.
    pub fn stop(&self, proc: &str, why: &str) {
        self.inner().end(End::Stop { proc: proc.to_owned(), why: why.to_owned() });
    }

    /// A call that returns a value (a handle call: `DeviceGetTextureHandle`) answered `got`, where the case's function
    /// saw `want` (its N line's `=<hex>`): another value ends the case there, as the NVN side ends it, the rest of it
    /// being another run.
    pub fn returned(&self, proc: &str, want: u64, got: u64) {
        if want != got {
            self.inner().end(End::Ret { proc: proc.to_owned(), want, got });
        }
    }

    /// The lines the case ended with (`stop <proc>` and its comment, or `ret ...`), if a call ended it.
    #[must_use]
    pub fn ended(&self) -> Option<String> {
        let mut out = String::new();
        self.inner().end.as_ref()?.lines(&mut out);
        Some(out)
    }

    /// The calls so far, in order.
    #[must_use]
    pub fn calls(&self) -> Vec<Call> {
        self.inner().calls.clone()
    }

    /// The list's binds as B lines (`draw_tuple::state_lines`); a list not begun or dropped has none.
    #[must_use]
    pub fn effect_lines(&self, l: ListId) -> String {
        let mut out = String::new();
        if let Some(s) = self.inner().lists.get(&l.0) {
            bind_lines(s, 0xff, &mut out);
        }
        out
    }

    /// The list's recorded D and Q lines in call order; a list not begun or dropped has none.
    #[must_use]
    pub fn ops_lines(&self, l: ListId) -> String {
        self.inner().lists.get(&l.0).map_or_else(String::new, |s| s.ops.clone())
    }

    /// An op's D line on the list's state (`draw_tuple::op_line`); `prog` the op's program identity.
    #[must_use]
    pub fn op_line(&self, l: ListId, a: &Args, prog: u64) -> String {
        let inner = self.inner();
        match inner.lists.get(&l.0) {
            Some(s) => op_line(s, a, prog),
            None => op_line(&State::default(), a, prog),
        }
    }

    /// A draw or dispatch made on the list now: its D line kept, in order, for [`Trace::case_block`].
    pub fn op(&self, l: ListId, a: &Args, prog: u64) {
        self.with_state(l, |s| {
            let line = op_line(s, a, prog);
            s.ops += &line;
        });
    }

    /// One case's block of the differential harness's output (`tests/engine_diff/FORMAT.txt`): `C <fn>`; then the
    /// list's B lines (its state after the case), its D lines in order, the W lines and X ([`effect_tail`]); `E`. A
    /// case a call ended is `C <fn>`, the end's lines ([`Trace::ended`]), `E`, as the NVN side writes it.
    #[must_use]
    pub fn case_block(&self, fn_addr: u64, l: ListId, changed: &[(u64, u8)], x0: u64) -> String {
        let mut out = format!("C {fn_addr:x}\n");
        let inner = self.inner();
        if let Some(end) = &inner.end {
            end.lines(&mut out);
        } else {
            if let Some(s) = inner.lists.get(&l.0) {
                bind_lines(s, 0xff, &mut out);
                out += &s.ops;
            }
            out += &effect_tail(changed, x0);
        }
        out += "E\n";
        out
    }

    /// The targets bound (`NOP_SET_RT`).
    pub fn set_targets(&self, l: ListId, t: &Targets) {
        self.with_state(l, |s| s.rt = *t);
    }

    /// A state object bound (`NOP_BIND_STATE`).
    pub fn bind_state(&self, l: ListId, o: StateObject) {
        self.with_state(l, |s| s.bind_state(o));
    }

    /// Compute push constants at `offset` (`NOP_PUSH_CONST`).
    pub fn push_constants(&self, l: ListId, offset: u32, bytes: &[u8]) {
        self.with_state(l, |s| s.push_constants(offset, bytes));
    }
}

impl Backend for Trace {
    fn list_begin(&self, d: &MkwVkEngListDesc) -> ListId {
        let mut inner = self.inner();
        inner.last += 1;
        let list = ListId(inner.last);
        inner.lists.insert(list.0, Box::default());
        inner.calls.push(Call::ListBegin { desc: *d, list });
        list
    }

    fn list_end(&self, l: ListId) {
        let mut inner = self.inner();
        if let Some(s) = inner.state(l) {
            s.ops += "Q end\n";
        }
        inner.calls.push(Call::ListEnd(l));
    }

    fn list_discard(&self, l: ListId) {
        let mut inner = self.inner();
        inner.lists.remove(&l.0);
        inner.calls.push(Call::ListDiscard(l));
    }

    fn bind_buffers(&self, l: ListId, kind: u32, stage: u32, first: u32, r: &[MkwVkEngRange]) {
        let mut inner = self.inner();
        if let Some(s) = inner.state(l) {
            s.bind_buffers(kind, stage, first, r);
        }
        inner.calls.push(Call::BindBuffers { list: l, kind, stage, first, ranges: r.to_vec() });
    }

    fn bind_handles(&self, l: ListId, kind: u32, stage: u32, first: u32, h: &[u64]) {
        let mut inner = self.inner();
        match handles_proc(kind) {
            Some(proc) if h.len() > MAX_HANDLES => {
                inner.end(End::Stop { proc: proc.to_owned(), why: format!("bind of {} handles", h.len()) });
            }
            _ => {
                if let Some(s) = inner.state(l) {
                    s.bind_handles(kind, stage, first, h);
                }
            }
        }
        inner.calls.push(Call::BindHandles { list: l, kind, stage, first, handles: h.to_vec() });
    }

    fn bind_program(&self, l: ListId, program_object: u64, stages: u32) {
        let mut inner = self.inner();
        if let Some(s) = inner.state(l) {
            s.prog = program_object;
        }
        inner.calls.push(Call::BindProgram { list: l, program_object, stages });
    }

    fn dispatch(&self, l: ListId, x: u32, y: u32, z: u32) {
        let mut inner = self.inner();
        if let Some(s) = inner.state(l) {
            let line = dispatch_line(s, x, y, z, 0, s.prog);
            s.ops += &line;
        }
        inner.calls.push(Call::Dispatch { list: l, x, y, z });
    }

    fn dispatch_indirect(&self, l: ListId, address: u64) {
        let mut inner = self.inner();
        if let Some(s) = inner.state(l) {
            let line = dispatch_line(s, 0, 0, 0, address, s.prog);
            s.ops += &line;
        }
        inner.calls.push(Call::DispatchIndirect { list: l, address });
    }

    fn barrier(&self, l: ListId, flags: u32) {
        let mut inner = self.inner();
        if let Some(s) = inner.state(l) {
            let _ = writeln!(s.ops, "Q barrier {flags:x}");
        }
        inner.calls.push(Call::Barrier { list: l, flags });
    }

    fn event_signal(&self, l: ListId, e: &MkwVkEngEvent) {
        let mut inner = self.inner();
        if let Some(s) = inner.state(l) {
            let _ = writeln!(s.ops, "Q signal {:x} {:x} {:x}", e.address, e.value, e.mode);
        }
        inner.calls.push(Call::EventSignal { list: l, event: *e });
    }

    fn event_wait(&self, l: ListId, e: &MkwVkEngEvent) {
        let mut inner = self.inner();
        if let Some(s) = inner.state(l) {
            let _ = writeln!(s.ops, "Q wait {:x} {:x} {:x}", e.address, e.value, e.mode);
        }
        inner.calls.push(Call::EventWait { list: l, event: *e });
    }

    fn report_counter(&self, l: ListId, kind: u32, address: u64) {
        let mut inner = self.inner();
        if let Some(s) = inner.state(l) {
            let _ = writeln!(s.ops, "Q counter {kind:x} {address:x}");
        }
        inner.calls.push(Call::ReportCounter { list: l, kind, address });
    }

    fn copy_texture(&self, l: ListId, src_object: u64, dst_object: u64, regions: &[u8]) {
        let mut inner = self.inner();
        if let Some(s) = inner.state(l) {
            let h = xxh64(regions, 0);
            let _ = writeln!(s.ops, "Q copy {src_object:x} {dst_object:x} {h:016x}");
        }
        inner.calls.push(Call::CopyTexture { list: l, src_object, dst_object, regions: regions.to_vec() });
    }

    fn list_submit(&self, l: ListId, queue_object: u64) -> u64 {
        let mut inner = self.inner();
        let fence = if inner.end.is_none()
            && let Some(s) = inner.lists.get_mut(&l.0).filter(|s| !s.submitted)
        {
            let _ = writeln!(s.ops, "Q submit {queue_object:x}");
            s.submitted = true;
            inner.fence += 1;
            inner.fence
        } else {
            0
        };
        inner.calls.push(Call::ListSubmit { list: l, queue_object });
        fence
    }

    fn wait(&self, value: u64, timeout_ns: u64) -> bool {
        self.inner().calls.push(Call::Wait { value, timeout_ns });
        true
    }
}
