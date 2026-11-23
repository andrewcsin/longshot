//! The post-process passes the renderer draws (`game.h`'s `game_post_passes`): the CRT filter, the colour-vision
//! correction, and mods' GLSL effects, as the API's gfx service publishes them (game/DESIGN.md, "The post-process
//! interface").
//!
//! The list is published whole. The renderer reads it from its own thread at any time, and keeps the pointer until
//! it sees a new generation; so the list stays valid until the generation has changed twice: the one before the
//! current is kept alongside it.

use core::ffi::c_char;
use std::ffi::CString;
use std::sync::{Arc, Mutex};

/// What a pass is.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PassKind {
    /// The CRT filter (`params[0]` the filter 1 to 4, `params[1]` the lines 0 to 2).
    Crt = 1,
    /// The colour-vision correction (`params[0]` the mode 1 to 3).
    ColourVision = 2,
    /// A mod's GLSL fragment shader.
    Shader = 3,
}

/// Where in the picture's making a pass runs.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PassPoint {
    /// On the scene, before the upscaler.
    BeforeUpscale = 0,
    /// After the upscaler.
    AfterUpscale = 1,
    /// On the finished picture, the HUD included, before the window's output.
    Output = 2,
}

/// One pass, as the game side describes it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Pass {
    /// Stable while the pass lives.
    pub id: u64,
    /// What it is.
    pub kind: PassKind,
    /// Where it runs.
    pub point: PassPoint,
    /// Lower first at one point.
    pub order: i32,
    /// Its parameters, by kind.
    pub params: [i32; 4],
    /// A shader's GLSL source.
    pub code: Option<String>,
}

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
    _code: Vec<CString>,
}

// SAFETY: a published list is never written again; its pointers point into its own Vecs, which live as long as it.
unsafe impl Send for Published {}
// SAFETY: as Send: read-only once made.
unsafe impl Sync for Published {}

struct Lists {
    current: Arc<Published>,
    before: Option<Arc<Published>>,
}

fn make(generation: u64, passes: &[Pass]) -> Arc<Published> {
    let mut sorted: Vec<&Pass> = passes.iter().collect();
    sorted.sort_by_key(|p| (p.point as u32, p.order, p.id));
    let code: Vec<CString> = sorted
        .iter()
        .map(|p| CString::new(p.code.clone().unwrap_or_default().replace('\0', "")).unwrap_or_default())
        .collect();
    let out: Vec<GamePass> = sorted
        .iter()
        .zip(&code)
        .map(|(p, c)| GamePass {
            id: p.id,
            kind: p.kind as u32,
            point: p.point as u32,
            order: p.order,
            params: p.params,
            code: if p.code.is_some() { c.as_ptr() } else { core::ptr::null() },
            code_len: u32::try_from(c.as_bytes().len()).unwrap_or(u32::MAX),
        })
        .collect();
    let list = GamePassList { generation, count: out.len() as u32, passes: out.as_ptr() };
    Arc::new(Published { list, _passes: out, _code: code })
}

static LISTS: Mutex<Option<Lists>> = Mutex::new(None);

/// Publishes the passes to draw from the next frame on, in place of the last list (the gfx service, main thread).
pub fn publish(passes: &[Pass]) {
    let mut g = LISTS.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
    let generation = g.as_ref().map_or(1, |l| l.current.list.generation + 1);
    let new = make(generation, passes);
    let before = g.take().map(|l| l.current);
    *g = Some(Lists { current: new, before });
}

/// The passes to draw this frame. Any thread; valid until the generation changes twice.
#[unsafe(no_mangle)]
pub extern "C" fn game_post_passes() -> *const GamePassList {
    let mut g = LISTS.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
    let l = g.get_or_insert_with(|| Lists { current: make(0, &[]), before: None });
    &raw const l.current.list
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lists_are_sorted_by_point_then_order_and_the_one_before_is_kept() {
        let crt = Pass { id: 1, kind: PassKind::Crt, point: PassPoint::Output, order: 10, params: [2, 1, 0, 0], code: None };
        let cv = Pass { id: 2, kind: PassKind::ColourVision, point: PassPoint::Output, order: 0, params: [1, 0, 0, 0], code: None };
        publish(&[crt, cv]);
        let first = game_post_passes();
        publish(&[]);
        // SAFETY: test: the list before the current one is still kept, so the old pointer is valid.
        let l = unsafe { &*first };
        assert_eq!(l.count, 2);
        // SAFETY: as above: count passes at passes.
        let ids: Vec<u64> = unsafe { core::slice::from_raw_parts(l.passes, 2) }.iter().map(|p| p.id).collect();
        assert_eq!(ids, [2, 1]);
    }
}
