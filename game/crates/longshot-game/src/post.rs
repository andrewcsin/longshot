//! The post-process passes the renderer draws (`game.h`'s `game_post_passes`): the CRT filter, the colour-vision
//! correction, and mods' GLSL effects, as the API's gfx service publishes them (game/DESIGN.md, "The post-process
//! interface"), and what the renderer reports back of each shader pass (`game_post_report`).
//!
//! The list is published whole. The renderer reads it from its own thread at any time, and keeps the pointer until
//! it sees a new generation; so the list stays valid until the generation has changed twice: the one before the
//! current is kept alongside it.
//!
//! [`Sink`] is the gfx service's `PostSink` over this: it publishes, reads the reports, and checks a shader's SPIR-V
//! against the effects' template ([`crate::spirv`], `fx_spirv_check` and `fx_spirv_source` in Rust).

use core::ffi::{c_char, c_int};
use std::collections::BTreeMap;
use std::ffi::CString;
use std::sync::{Arc, Mutex, PoisonError};

use api::services::host::{PassReport, PostKind, PostPass, PostPoint, PostSink, ShaderInfo};

/// `GamePass` of `game.h`.
#[repr(C)]
#[derive(Debug)]
pub struct GamePass {
    id: u64,
    kind: u32,
    point: u32,
    order: i32,
    params: [i32; 4],
    code: *const c_char,
    code_len: u32,
    spirv: *const u32,
    spirv_words: u32,
    block: *const u8,
    block_len: u32,
    enabled: i32,
    revision: u32,
    owner: *const c_char,
}

/// `GamePassList` of `game.h`.
#[repr(C)]
#[derive(Debug)]
pub struct GamePassList {
    generation: u64,
    count: u32,
    passes: *const GamePass,
}

/// One published list and the memory its pointers point into.
struct Published {
    list: GamePassList,
    _passes: Vec<GamePass>,
    _held: Vec<PostPass>,
    _texts: Vec<CString>,
}

// SAFETY: a published list is never written again; its pointers point into its own Vecs (and the Arcs its passes
// hold), which live as long as it.
unsafe impl Send for Published {}
// SAFETY: as Send: read-only once made.
unsafe impl Sync for Published {}

struct Lists {
    current: Arc<Published>,
    /// The list before `current`, only held: a pointer the renderer took from it stays valid one generation more.
    _before: Option<Arc<Published>>,
}

/// `GamePassKind` of a kind.
fn kind_code(k: PostKind) -> u32 {
    match k {
        PostKind::Crt => 1,
        PostKind::ColourVision => 2,
        PostKind::Shader => 3,
    }
}

/// `GamePassPoint` of a point.
fn point_code(p: PostPoint) -> u32 {
    match p {
        PostPoint::BeforeUpscale => 0,
        PostPoint::AfterUpscale => 1,
        PostPoint::Output => 2,
    }
}

fn make(generation: u64, passes: &[PostPass]) -> Arc<Published> {
    let mut held: Vec<PostPass> = passes.to_vec();
    held.sort_by_key(|p| (point_code(p.point), p.order, p.id));
    let mut texts = Vec::new();
    let mut out = Vec::with_capacity(held.len());
    for p in &held {
        let code = p.code.as_ref().map(|c| CString::new(c.replace('\0', "")).unwrap_or_default());
        let owner = CString::new(p.owner.replace('\0', "")).unwrap_or_default();
        // (a CString's buffer does not move when the CString is moved into the Vec: the pointers stay valid)
        let (code_ptr, code_len) = code
            .as_ref()
            .map_or((core::ptr::null(), 0), |c| (c.as_ptr(), u32::try_from(c.as_bytes().len()).unwrap_or(u32::MAX)));
        let (spirv, spirv_words) =
            p.spirv.as_ref().map_or((core::ptr::null(), 0), |s| (s.as_ptr(), u32::try_from(s.len()).unwrap_or(0)));
        out.push(GamePass {
            id: p.id,
            kind: kind_code(p.kind),
            point: point_code(p.point),
            order: p.order,
            params: p.params,
            code: code_ptr,
            code_len,
            spirv,
            spirv_words,
            block: if p.block.is_empty() { core::ptr::null() } else { p.block.as_ptr() },
            block_len: u32::try_from(p.block.len()).unwrap_or(0),
            enabled: i32::from(p.enabled),
            revision: p.revision,
            owner: owner.as_ptr(),
        });
        texts.extend(code);
        texts.push(owner);
    }
    let list = GamePassList { generation, count: u32::try_from(out.len()).unwrap_or(0), passes: out.as_ptr() };
    Arc::new(Published { list, _passes: out, _held: held, _texts: texts })
}

static LISTS: Mutex<Option<Lists>> = Mutex::new(None);
static REPORTS: Mutex<BTreeMap<u64, PassReport>> = Mutex::new(BTreeMap::new());

/// Publishes the passes to draw from the next frame on, in place of the last list (the gfx service, main thread).
pub fn publish(passes: &[PostPass]) {
    let mut g = LISTS.lock().unwrap_or_else(PoisonError::into_inner);
    let generation = g.as_ref().map_or(1, |l| l.current.list.generation + 1);
    let new = make(generation, passes);
    let before = g.take().map(|l| l.current);
    *g = Some(Lists { current: new, _before: before });
    drop(g);
    // (the reports of passes that are gone)
    REPORTS.lock().unwrap_or_else(PoisonError::into_inner).retain(|id, _| passes.iter().any(|p| p.id == *id));
}

/// The passes to draw this frame. Any thread; valid until the generation changes twice.
#[unsafe(no_mangle)]
pub extern "C" fn game_post_passes() -> *const GamePassList {
    let mut g = LISTS.lock().unwrap_or_else(PoisonError::into_inner);
    let l = g.get_or_insert_with(|| Lists { current: make(0, &[]), _before: None });
    &raw const l.current.list
}

/// `GAME_PASS_*` states of `game_post_report`.
pub mod state {
    /// Not made yet (its pipeline compiles).
    pub const WAITING: i32 = 0;
    /// It runs.
    pub const RUNNING: i32 = 1;
    /// Stopped (over its budget, a compile error): `why` says.
    pub const STOPPED: i32 = 2;
    /// This renderer cannot run it.
    pub const UNSUPPORTED: i32 = 3;
}

/// The renderer's report of a shader pass: its state ([`state`]), its GPU time last frame in microseconds (0: not
/// measured), and why it stopped (null: none). The renderer's thread.
///
/// # Safety
///
/// `why` null or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_post_report(id: u64, st: c_int, gpu_us: u32, why: *const c_char) {
    // SAFETY: the caller's contract.
    let why = unsafe { crate::options::c_str(why) }.map(str::to_owned);
    let report = PassReport {
        running: st == state::RUNNING,
        stopped: (st == state::STOPPED).then(|| why.unwrap_or_else(|| "stopped by the renderer".into())),
        unsupported: st == state::UNSUPPORTED,
        gpu_ms: (gpu_us > 0).then(|| f64::from(gpu_us) / 1000.0),
    };
    REPORTS.lock().unwrap_or_else(PoisonError::into_inner).insert(id, report);
}

/// The gfx service's sink of passes.
#[derive(Debug, Default, Clone, Copy)]
pub struct Sink;

impl PostSink for Sink {
    fn publish(&self, passes: &[PostPass]) {
        publish(passes);
    }

    fn report(&self, id: u64) -> Option<PassReport> {
        REPORTS.lock().unwrap_or_else(PoisonError::into_inner).get(&id).cloned()
    }

    fn check(&self, spirv: &[u32]) -> Result<ShaderInfo, String> {
        crate::spirv::check(spirv)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The list is one for the process: the tests take turns.
    static TURN: Mutex<()> = Mutex::new(());

    fn pass(id: u64, kind: PostKind, order: i32) -> PostPass {
        PostPass {
            id,
            kind,
            point: PostPoint::Output,
            order,
            params: [0; 4],
            code: None,
            spirv: None,
            block: Vec::new(),
            enabled: true,
            revision: 0,
            owner: "system/crt".into(),
        }
    }

    #[test]
    fn lists_are_sorted_by_point_then_order_and_the_one_before_is_kept() {
        let _turn = TURN.lock().unwrap_or_else(PoisonError::into_inner);
        publish(&[pass(1, PostKind::Crt, 10), pass(2, PostKind::ColourVision, 0)]);
        let first = game_post_passes();
        publish(&[]);
        // SAFETY: test: the list before the current one is still kept, so the old pointer is valid.
        let l = unsafe { &*first };
        assert_eq!(l.count, 2);
        // SAFETY: as above: count passes at passes.
        let ids: Vec<u64> = unsafe { core::slice::from_raw_parts(l.passes, 2) }.iter().map(|p| p.id).collect();
        assert_eq!(ids, [2, 1]);
    }

    #[test]
    fn a_report_is_read_back_by_its_pass() {
        let _turn = TURN.lock().unwrap_or_else(PoisonError::into_inner);
        publish(&[pass(7, PostKind::Shader, 0)]);
        // SAFETY: test: a static NUL-terminated string.
        unsafe { game_post_report(7, state::STOPPED, 0, c"over budget".as_ptr()) };
        let r = Sink.report(7).unwrap();
        assert_eq!(r.stopped.as_deref(), Some("over budget"));
        assert!(!r.running);
    }
}
