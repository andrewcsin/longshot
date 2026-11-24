//! Field of view: the gameplay vertical angle as a percentage of the game's own (it was host/oot_fov.c, then #2411's
//! `oot::fov`; the Field of view system mod's handler on `camera.lens` is its one caller now, `game/mods/fov`).
//!
//! The hook site `camera.lens` is after the camera update loads its vertical angle into s0, before the game builds its
//! projection (including the cached half-angle tangent CPU culling uses). Only camera zero's gameplay view is changed,
//! and not during an event: event cameras keep their authored angle; portraits, reflections and the UI are left
//! alone. The source camera is never written: zooms still vary with the game, each update starts from its own angle,
//! and 100% gives the game's back at the next update.
//!
//! A script mod's camera (`crate::camera`) is told the angle too, and an override with a field of view puts its own
//! in its place (the full tip's mod API).

use std::cell::Cell;

use guest::GuestCtx;

use crate::layout::sysmods::fov as layout;
use crate::mem;

thread_local! {
    /// The Field of view row's percentage for the `camera.lens` call running on this thread (the mod's handler
    /// hands it to the core's callback, [`with_row`]); 100 outside one.
    static ROW: Cell<i32> = const { Cell::new(100) };
}

/// Runs `f` (the rest of `camera.lens`'s chain) with the Field of view row at `row`: the core's callback, last in the
/// chain, scales by it ([`row_now`]), so the mod's handler scales once and the handlers after it still run.
pub fn with_row<R>(row: i32, f: impl FnOnce() -> R) -> R {
    let was = ROW.replace(row);
    let r = f();
    ROW.set(was);
    r
}

/// The Field of view row's percentage for the `camera.lens` call running now: its handler's, else 100.
#[must_use]
pub fn row_now() -> i32 {
    ROW.get()
}

/// The row's percentage as the site takes it: one outside 50 to 150 is 100 (the game's angle).
#[must_use]
pub fn percent(row: i32) -> i32 {
    if layout::PERCENT_RANGE.contains(&row) { row } else { 100 }
}

/// Whether `camera` builds the gameplay view: its view is a `sead::LookAtCamera`, the view CameraMgr's camera zero
/// supplies (the same ownership check as the free camera's), and no event runs.
#[must_use]
pub fn is_gameplay_camera(camera: u64) -> bool {
    let Some(views) = layout::CAMERA_VIEWS.read_ptr(camera) else { return false };
    let Some(view) = layout::VIEWS_FIRST.read_ptr(views) else { return false };
    if mem::read::<u64>(view, 0) != Some(layout::LOOK_AT_CAMERA_VTABLE) {
        return false;
    }
    if main_camera_view() != Some(view) {
        return false;
    }
    !super::event_running()
}

/// The view CameraMgr's first camera builds, `None` when there is no manager or no camera.
#[must_use]
pub fn main_camera_view() -> Option<u64> {
    let holder = mem::read_ptr(layout::CAMERA_MGR_HOLDER, 0)?;
    let manager = mem::read_ptr(holder, 0)?;
    if layout::CAMERA_MGR_COUNT.read(manager)? == 0 {
        return None;
    }
    let cameras = layout::CAMERA_MGR_CAMERAS.read_ptr(manager)?;
    let first = mem::read_ptr(cameras, 0)?;
    layout::CAMERA_VIEW.read_ptr(first)
}

/// Whether `angle` is a lens the site changes: finite, above 0, below pi.
#[must_use]
pub fn is_lens(angle: f32) -> bool {
    angle.is_finite() && angle > 0.0 && angle < layout::ANGLE_PI
}

/// The game's angle times the percentage, kept within 5 to 140 degrees even during an extreme zoom.
#[must_use]
pub fn scaled(angle: f32, percent: i32) -> f32 {
    // (the percentage is 50 to 150: exact as a float)
    #[allow(clippy::cast_precision_loss, reason = "a percentage of 50 to 150 is exact as a float")]
    let k = percent as f32 / 100.0;
    (angle * k).clamp(layout::ANGLE_MIN, layout::ANGLE_MAX)
}

/// `camera.lens`'s logic (the C's `hos_oot_fov`): `row` is the Field of view row's percentage (100 the game's). The vertical
/// angle in s0 of camera zero's gameplay view (the camera in x19) becomes the game's times the percentage; a mod's
/// camera hears it, and an override's angle takes its place (and its near plane the projection's, x20). s0 is written
/// only when it changes.
pub fn lens(g: &mut GuestCtx<'_>, row: i32) {
    let percent = percent(row);
    // (a mod's camera: with no mod watching, one relaxed load)
    let mods = crate::camera::active();
    let camera = g.x(layout::CAMERA_REG);
    if (percent == 100 && !mods) || camera == 0 || !is_gameplay_camera(camera) {
        return;
    }
    if mods {
        // (a rig's near plane, written into the projection the site's next instruction stores the angle in)
        crate::camera::near_hook(g.x(crate::layout::camera::LENS_PROJECTION_REG));
    }
    let mut angle = g.vreg_f32(layout::ANGLE_VREG);
    if !is_lens(angle) {
        return;
    }
    if percent != 100 {
        angle = scaled(angle, percent);
    }
    // (a mod's camera.override with a field of view puts its own here, 5 to 140 degrees already)
    let replaced = if mods { crate::camera::fov_hook(angle) } else { None };
    if let Some(theirs) = replaced {
        angle = theirs;
    } else if percent == 100 {
        return; // (only seen: the register is the game's, untouched)
    }
    g.set_vreg_f32(layout::ANGLE_VREG, angle);
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    #[test]
    fn a_percentage_out_of_range_is_the_games() {
        assert_eq!(percent(49), 100);
        assert_eq!(percent(151), 100);
        assert_eq!(percent(120), 120);
    }

    #[test]
    fn the_scaled_angle_stays_a_lens() {
        assert!(!is_lens(f32::NAN));
        assert!(!is_lens(0.0));
        assert!(!is_lens(3.2));
        assert!((scaled(1.0, 120) - 1.2).abs() < 1e-6);
        assert_eq!(scaled(2.4, 150), layout::ANGLE_MAX, "140 degrees at most");
        assert_eq!(scaled(0.1, 50), layout::ANGLE_MIN, "5 at least");
    }

    #[test]
    fn only_camera_zeros_look_at_view_is_the_gameplay_camera() {
        fake::reset();
        let heap = 0x9000_0000;
        fake::map(heap, 0x1000);
        fake::map(layout::CAMERA_MGR_HOLDER, 8);
        let (camera, views, view, mgr, cameras, zero) =
            (heap, heap + 0x100, heap + 0x200, heap + 0x300, heap + 0x400, heap + 0x500);
        fake::write_u64(camera + layout::CAMERA_VIEWS.offset(), views);
        fake::write_u64(views + layout::VIEWS_FIRST.offset(), view);
        fake::write_u64(view, layout::LOOK_AT_CAMERA_VTABLE);
        assert!(!is_gameplay_camera(camera), "no camera manager");
        fake::write_u64(layout::CAMERA_MGR_HOLDER, heap + 0x800);
        fake::write_u64(heap + 0x800, mgr);
        fake::write_u32(mgr + layout::CAMERA_MGR_COUNT.offset(), 1);
        fake::write_u64(mgr + layout::CAMERA_MGR_CAMERAS.offset(), cameras);
        fake::write_u64(cameras, zero);
        fake::write_u64(zero + layout::CAMERA_VIEW.offset(), view);
        assert!(is_gameplay_camera(camera));
        fake::write_u64(zero + layout::CAMERA_VIEW.offset(), view + 8);
        assert!(!is_gameplay_camera(camera), "another camera's view");
    }

    /// The made-up world of one camera update: camera zero's gameplay view, no event. The camera's address and the
    /// addresses of the links a test may break.
    struct World {
        camera: u64,
        views: u64,
        view: u64,
        holder: u64,
        mgr: u64,
        cameras: u64,
        events: u64,
    }

    fn world() -> World {
        fake::reset();
        let heap = 0x9000_0000;
        fake::map(heap, 0x1000);
        fake::map(layout::CAMERA_MGR_HOLDER, 8);
        fake::map(crate::layout::sysmods::shared::EVENT_MGR_HOLDER, 8);
        let (camera, views, view, mgr, cameras, zero, holder, events) =
            (heap, heap + 0x100, heap + 0x200, heap + 0x300, heap + 0x400, heap + 0x500, heap + 0x800, heap + 0x900);
        fake::write_u64(camera + layout::CAMERA_VIEWS.offset(), views);
        fake::write_u64(views + layout::VIEWS_FIRST.offset(), view);
        fake::write_u64(view, layout::LOOK_AT_CAMERA_VTABLE);
        fake::write_u64(layout::CAMERA_MGR_HOLDER, holder);
        fake::write_u64(holder, mgr);
        fake::write_u32(mgr + layout::CAMERA_MGR_COUNT.offset(), 1);
        fake::write_u64(mgr + layout::CAMERA_MGR_CAMERAS.offset(), cameras);
        fake::write_u64(cameras, zero);
        fake::write_u64(zero + layout::CAMERA_VIEW.offset(), view);
        fake::write_u64(crate::layout::sysmods::shared::EVENT_MGR_HOLDER, heap + 0xa00);
        fake::write_u64(heap + 0xa00, events);
        World { camera, views, view, holder, mgr, cameras, events }
    }

    /// V0 after one update of `camera` at `row` percent from `angle`, V0's other bits set as the game leaves them.
    fn v0_after(camera: u64, row: i32, angle: f32) -> [u64; 2] {
        let mut raw = guest::Ctx::zeroed();
        raw.x[layout::CAMERA_REG] = camera;
        raw.vreg[layout::ANGLE_VREG] = [0x5a5a_5a5a_0000_0000 | u64::from(angle.to_bits()), 7];
        lens(&mut GuestCtx::new(&mut raw), row);
        raw.vreg[layout::ANGLE_VREG]
    }

    fn game(angle: f32) -> [u64; 2] {
        [0x5a5a_5a5a_0000_0000 | u64::from(angle.to_bits()), 7]
    }

    fn angle_of(v: [u64; 2]) -> f32 {
        f32::from_bits(v[0] as u32)
    }

    #[test]
    fn the_rows_percentage_scales_the_gameplay_angle() {
        let w = world();
        let [lo, hi] = v0_after(w.camera, 120, 1.0);
        assert_eq!(f32::from_bits(lo as u32), 1.2);
        assert_eq!((lo >> 32, hi), (0, 0), "s0 written as a scalar write: the rest of V0 cleared");
        assert!((angle_of(v0_after(w.camera, 150, 1.0)) - 1.5).abs() < 1e-6);
        assert!((angle_of(v0_after(w.camera, 50, 1.0)) - 0.5).abs() < 1e-6);
        assert!((angle_of(v0_after(w.camera, 125, 0.4)) - 0.5).abs() < 1e-6, "a zoom, from its current angle");
    }

    #[test]
    fn the_scaled_angle_is_bounded_and_nothing_else_is_changed() {
        let w = world();
        assert!((angle_of(v0_after(w.camera, 150, 3.0)) - layout::ANGLE_MAX).abs() < 1e-6, "140 degrees at most");
        assert!((angle_of(v0_after(w.camera, 50, 0.01)) - layout::ANGLE_MIN).abs() < 1e-6, "5 at least");
        for angle in [f32::NAN, f32::INFINITY, 0.0, -1.0, 3.2] {
            let got = v0_after(w.camera, 150, angle);
            assert_eq!(got[1], 7, "{angle}: not a lens, left as the game left it");
            assert_eq!(got[0] >> 32, 0x5a5a_5a5a, "{angle}");
        }
    }

    #[test]
    fn the_original_or_an_unknown_percentage_leaves_the_register_as_the_game_left_it() {
        let w = world();
        assert_eq!(v0_after(w.camera, 100, 1.0), game(1.0));
        assert_eq!(v0_after(w.camera, 151, 1.0), game(1.0), "no row has 151: the game's angle");
        assert_eq!(v0_after(w.camera, 49, 1.0), game(1.0));
        assert_eq!(
            v0_after(w.camera, 0, 0.4),
            game(0.4),
            "each update starts from the game's own angle: 100 is it again"
        );
    }

    #[test]
    fn another_view_an_event_or_a_broken_link_keeps_the_games_angle() {
        let w = world();
        assert_eq!(v0_after(0, 150, 1.0), game(1.0), "no camera");
        fake::write_u64(crate::layout::sysmods::shared::EVENT_ACTIVE.offset() + w.events, 1);
        assert_eq!(v0_after(w.camera, 150, 1.0), game(1.0), "an event runs");
        let breaks: [(u64, u64); 7] = [
            (w.view, 0),
            (w.camera + layout::CAMERA_VIEWS.offset(), 0),
            (w.views + layout::VIEWS_FIRST.offset(), 0),
            (layout::CAMERA_MGR_HOLDER, 0),
            (w.holder, 0),
            (w.mgr + layout::CAMERA_MGR_CAMERAS.offset(), 0),
            (w.cameras, 0), // (a null first camera)
        ];
        for (at, value) in breaks {
            let w = world();
            fake::write_u64(at, value);
            assert_eq!(v0_after(w.camera, 150, 1.0), game(1.0), "the link at {at:#x} broken");
        }
        let w = world();
        fake::write_u32(w.mgr + layout::CAMERA_MGR_COUNT.offset(), 0);
        assert_eq!(v0_after(w.camera, 150, 1.0), game(1.0), "no camera in the manager");
    }

    /// (as #2411's parity check had it of the C) with no EventMgr, or its slot holding null, no event is known to run:
    /// the angle is the row's, whatever an event word behind it holds.
    #[test]
    fn no_event_manager_is_no_event() {
        let shared = crate::layout::sysmods::shared::EVENT_MGR_HOLDER;
        for (what, at) in [("no EventMgr", shared), ("EventMgr's slot holding null", 0x9000_0a00)] {
            let w = world();
            fake::write_u64(crate::layout::sysmods::shared::EVENT_ACTIVE.offset() + w.events, 1);
            fake::write_u64(at, 0);
            assert!((angle_of(v0_after(w.camera, 150, 1.0)) - 1.5).abs() < 1e-6, "{what}: the row's angle");
        }
    }

    #[test]
    fn a_row_is_handed_down_the_chain_for_its_call_only() {
        assert_eq!(row_now(), 100);
        assert_eq!(with_row(120, || with_row(80, row_now) + row_now()), 200);
        assert_eq!(row_now(), 100, "the game's again after the call");
    }
}
