//! The mods' world layer (`gfx.world`): the shapes the gfx service publishes, as a list the renderer draws in the scene
//! (`game.h`'s `game_world_draws`). Each shape keeps its kind: the renderer makes a box's edges and a circle's segments
//! (`gpu/vk/world_list.h`, into the primitives `gpu/vk/world_layer.h` draws, `gpu/vk/vk_world_layer.cpp`).
//!
//! Published whole, as the post-process passes are: valid until the generation has changed twice.

use core::ffi::c_char;
use std::ffi::CString;
use std::sync::{Arc, Mutex, PoisonError};

use api::services::host::{WorldDraw, WorldDrawShape, WorldSink};

/// `GAME_WORLD_*` shapes of `game.h`.
pub mod shape {
    /// A line from `a` to `b`.
    pub const LINE: u32 = 1;
    /// An axis-aligned box from `a` (its least corner) to `b`.
    pub const BOX: u32 = 2;
    /// A circle on the ground plane at `a`, of `radius`.
    pub const CIRCLE: u32 = 3;
    /// A billboard at `a`: its text, or its image.
    pub const BILLBOARD: u32 = 4;
}

/// `GameWorldDraw` of `game.h`.
#[repr(C)]
#[derive(Debug)]
pub struct GameWorldDraw {
    id: u64,
    shape: u32,
    occlude: u32,
    a: [f32; 3],
    b: [f32; 3],
    radius: f32,
    width: f32,
    size: f32,
    max_distance: f32,
    fade: f32,
    color: [f32; 4],
    background: [f32; 4],
    pixels: i32,
    text: *const c_char,
    image: *const u8,
    image_w: u32,
    image_h: u32,
    image_id: u64,
}

/// `GameWorldList` of `game.h`.
#[repr(C)]
#[derive(Debug)]
pub struct GameWorldList {
    generation: u64,
    count: u32,
    draws: *const GameWorldDraw,
}

struct Published {
    list: GameWorldList,
    _draws: Vec<GameWorldDraw>,
    _held: Vec<WorldDraw>,
    _texts: Vec<CString>,
}

// SAFETY: a published list is never written again; its pointers point into its own Vecs and the images' Arcs its
// shapes hold, which live as long as it.
unsafe impl Send for Published {}
// SAFETY: as Send.
unsafe impl Sync for Published {}

struct Lists {
    current: Arc<Published>,
    /// The list before `current`, only held: a pointer the renderer took from it stays valid one generation more.
    _before: Option<Arc<Published>>,
}

static LISTS: Mutex<Option<Lists>> = Mutex::new(None);

fn make(generation: u64, shapes: &[WorldDraw]) -> Arc<Published> {
    let held = shapes.to_vec();
    let mut texts = Vec::new();
    let mut draws = Vec::with_capacity(held.len());
    for d in &held {
        let mut g = GameWorldDraw {
            id: d.id,
            shape: 0,
            occlude: u32::from(d.occlude),
            a: [0.0; 3],
            b: [0.0; 3],
            radius: 0.0,
            width: d.width,
            size: 0.0,
            max_distance: d.max_distance,
            fade: d.fade,
            color: d.color,
            background: [0.0; 4],
            pixels: 0,
            text: core::ptr::null(),
            image: core::ptr::null(),
            image_w: 0,
            image_h: 0,
            image_id: 0,
        };
        match &d.shape {
            WorldDrawShape::Line(a, b) => (g.shape, g.a, g.b) = (shape::LINE, *a, *b),
            WorldDrawShape::Box(a, b) => (g.shape, g.a, g.b) = (shape::BOX, *a, *b),
            WorldDrawShape::Circle { center, radius } => (g.shape, g.a, g.radius) = (shape::CIRCLE, *center, *radius),
            WorldDrawShape::Billboard { at, text, image, background, size, pixels } => {
                g.shape = shape::BILLBOARD;
                g.a = *at;
                g.background = *background;
                g.size = *size;
                g.pixels = i32::from(*pixels);
                if let Some(t) = text {
                    let c = CString::new(t.replace('\0', "")).unwrap_or_default();
                    g.text = c.as_ptr();
                    texts.push(c);
                }
                if let Some(img) = image {
                    (g.image, g.image_w, g.image_h, g.image_id) = (img.rgba.as_ptr(), img.width, img.height, img.id);
                }
            }
        }
        draws.push(g);
    }
    let list = GameWorldList { generation, count: u32::try_from(draws.len()).unwrap_or(0), draws: draws.as_ptr() };
    Arc::new(Published { list, _draws: draws, _held: held, _texts: texts })
}

/// The shapes to draw from the next frame on (the gfx service, main thread).
pub fn publish(shapes: &[WorldDraw]) {
    let mut g = LISTS.lock().unwrap_or_else(PoisonError::into_inner);
    let generation = g.as_ref().map_or(1, |l| l.current.list.generation + 1);
    let new = make(generation, shapes);
    let before = g.take().map(|l| l.current);
    *g = Some(Lists { current: new, _before: before });
}

/// The world layer's shapes to draw this frame. Any thread; valid until the generation changes twice.
#[unsafe(no_mangle)]
pub extern "C" fn game_world_draws() -> *const GameWorldList {
    let mut g = LISTS.lock().unwrap_or_else(PoisonError::into_inner);
    let l = g.get_or_insert_with(|| Lists { current: make(0, &[]), _before: None });
    &raw const l.current.list
}

/// The gfx service's sink of the world layer.
#[derive(Debug, Default, Clone, Copy)]
pub struct Sink;

impl WorldSink for Sink {
    fn publish(&self, shapes: &[WorldDraw]) {
        publish(shapes);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The layout `game.h`'s `GameWorldDraw` has on a 64-bit target, which the renderer's fixture checks too
    /// (`tests/test_gfx_world.py`).
    #[test]
    #[cfg(target_pointer_width = "64")]
    fn a_draw_is_laid_out_as_game_h_says() {
        use core::mem::{offset_of, size_of};
        assert_eq!(size_of::<GameWorldDraw>(), 128);
        assert_eq!(offset_of!(GameWorldDraw, a), 16);
        assert_eq!(offset_of!(GameWorldDraw, color), 60);
        assert_eq!(offset_of!(GameWorldDraw, pixels), 92);
        assert_eq!(offset_of!(GameWorldDraw, text), 96);
        assert_eq!(offset_of!(GameWorldDraw, image_id), 120);
        assert_eq!(size_of::<GameWorldList>(), 24);
    }

    /// A billboard's image reaches the list with its pixels and the id the renderer keeps its texture by.
    #[test]
    fn a_billboards_image_reaches_the_list_with_its_id() {
        let rgba: std::sync::Arc<[u8]> = vec![255u8; 2 * 3 * 4].into();
        let shapes = [WorldDraw {
            id: 9,
            shape: WorldDrawShape::Billboard {
                at: [1.0, 2.0, 3.0],
                text: None,
                image: Some(api::services::host::WorldImage { id: 42, rgba: rgba.clone(), width: 2, height: 3 }),
                background: [0.0; 4],
                size: 0.5,
                pixels: false,
            },
            color: [1.0; 4],
            width: 1.0,
            occlude: 0,
            max_distance: 60.0,
            fade: 12.0,
        }];
        let p = make(1, &shapes);
        let d = &p._draws[0];
        assert_eq!((d.shape, d.image_id, d.image_w, d.image_h), (shape::BILLBOARD, 42, 2, 3));
        assert_eq!(d.image, rgba.as_ptr(), "the list holds the image's own pixels");
        assert!(d.text.is_null());
    }

    #[test]
    fn a_billboards_text_and_a_circles_radius_reach_the_list() {
        let shapes = [
            WorldDraw {
                id: 1,
                shape: WorldDrawShape::Circle { center: [1.0, 2.0, 3.0], radius: 4.0 },
                color: [1.0; 4],
                width: 2.0,
                occlude: 1,
                max_distance: 0.0,
                fade: 0.0,
            },
            WorldDraw {
                id: 2,
                shape: WorldDrawShape::Billboard {
                    at: [0.0; 3],
                    text: Some("hi".into()),
                    image: None,
                    background: [0.0; 4],
                    size: 1.0,
                    pixels: true,
                },
                color: [1.0; 4],
                width: 1.0,
                occlude: 2,
                max_distance: 50.0,
                fade: 10.0,
            },
        ];
        let p = make(3, &shapes);
        assert_eq!(p.list.count, 2);
        assert_eq!(p._draws[0].shape, shape::CIRCLE);
        assert!((p._draws[0].radius - 4.0).abs() < f32::EPSILON);
        // SAFETY: test: the published list owns its text.
        assert_eq!(unsafe { core::ffi::CStr::from_ptr(p._draws[1].text) }.to_str().unwrap(), "hi");
        assert_eq!(p._draws[1].pixels, 1);
    }
}
