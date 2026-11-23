//! Field of view: the gameplay vertical angle as a percentage of the game's own (host/oot_fov.c).
//!
//! The hook site `camera.lens` is after the camera update loads its vertical angle into s0, before the game builds its
//! projection (including the cached half-angle tangent CPU culling uses). Only camera zero's gameplay view is changed,
//! and not during an event: event cameras keep their authored angle; portraits, reflections and the UI are left
//! alone. The source camera is never written: zooms still vary with the game, each update starts from its own angle,
//! and 100% gives the game's back at the next update.
//!
//! A script mod's camera (`crate::camera`) is told the angle too, and an override with a field of view puts its own
//! in its place (the full tip's mod API).

use guest::GuestCtx;

use crate::layout::sysmods::fov as layout;
use crate::mem;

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

/// `camera.lens`'s logic (`hos_oot_fov`): `row` is the Field of view row's percentage (100 the game's). The vertical
/// angle in s0 of camera zero's gameplay view (the camera in x19) becomes the game's times the percentage; a mod's
/// camera hears it, and an override's angle takes its place. s0 is written only when it changes.
pub fn lens(g: &mut GuestCtx<'_>, row: i32) {
    let percent = percent(row);
    // (a mod's camera: with no mod watching, one relaxed load)
    let mods = crate::camera::active();
    let camera = g.x(layout::CAMERA_REG);
    if (percent == 100 && !mods) || camera == 0 || !is_gameplay_camera(camera) {
        return;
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
}
