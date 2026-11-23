//! The C site's way into Field of view, until the C site runtime is replaced: `game/oot_sites.c`'s `camera.lens`
//! callback calls [`hos_oot_fov`] (it was `game/oot_fov.c`, then #2411's Rust port of it).
//!
//! Field of view itself is a system mod now (`game/mods/fov`), over [`crate::sysmods::fov::lens`]: this export is that
//! same logic with the Insert menu row's percentage, read from the option the row still keeps (`HOS_OPT_FOV`,
//! [`crate::options::FOV`]). When the C sites go, the mod's own handler on `camera.lens` is the only caller and this
//! file goes with them.

use guest::{Ctx, GuestCtx};

use crate::options;

/// The site's callback (`void hos_oot_fov(Ctx *c, uint64_t camera)`): `c` the thread's context at `camera.lens`, x19
/// the camera, s0 the angle, which it scales by the row's percentage. `camera` is the site's x19, which
/// [`crate::sysmods::fov::lens`] reads itself.
// (no_mangle: the symbol game/oot_sites.c calls, as the C's was; the one exported function of this crate, kept only
// while that C site is)
#[allow(unsafe_code)]
#[unsafe(no_mangle)]
pub extern "C" fn hos_oot_fov(c: Option<&mut Ctx>, camera: u64) {
    let _ = camera;
    if let Some(c) = c {
        lens(&mut GuestCtx::new(c));
    }
}

/// `camera.lens` with the Insert menu row's percentage (100, the game's angle, when the option is not set).
pub fn lens(g: &mut GuestCtx<'_>) {
    crate::sysmods::fov::lens(g, host_sys::options::renderer(options::FOV, 100));
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::layout::sysmods::fov as layout;
    use host_sys::fake;

    /// The made-up world of one camera update: camera zero's gameplay view, no event. The camera's address.
    fn world() -> u64 {
        fake::reset();
        let heap = 0x9000_0000;
        fake::map(heap, 0x1000);
        fake::map(layout::CAMERA_MGR_HOLDER, 8);
        let (camera, views, view, mgr, cameras, zero) =
            (heap, heap + 0x100, heap + 0x200, heap + 0x300, heap + 0x400, heap + 0x500);
        fake::write_u64(camera + layout::CAMERA_VIEWS.offset(), views);
        fake::write_u64(views + layout::VIEWS_FIRST.offset(), view);
        fake::write_u64(view, layout::LOOK_AT_CAMERA_VTABLE);
        fake::write_u64(layout::CAMERA_MGR_HOLDER, heap + 0x800);
        fake::write_u64(heap + 0x800, mgr);
        fake::write_u32(mgr + layout::CAMERA_MGR_COUNT.offset(), 1);
        fake::write_u64(mgr + layout::CAMERA_MGR_CAMERAS.offset(), cameras);
        fake::write_u64(cameras, zero);
        fake::write_u64(zero + layout::CAMERA_VIEW.offset(), view);
        camera
    }

    /// V0 after one update at this percentage (`None`: the option not set) from this angle, V0's other bits set.
    fn v0_after(percent: Option<i32>, angle: f32) -> [u64; 2] {
        let camera = world();
        if let Some(p) = percent {
            fake::set_renderer_option(options::FOV, p);
        }
        let mut raw = Ctx::zeroed();
        raw.x[layout::CAMERA_REG] = camera;
        raw.vreg[layout::ANGLE_VREG] = [0x5a5a_5a5a_0000_0000 | u64::from(angle.to_bits()), 7];
        hos_oot_fov(Some(&mut raw), camera);
        raw.vreg[layout::ANGLE_VREG]
    }

    #[test]
    fn the_rows_percentage_scales_the_gameplay_angle() {
        let [lo, hi] = v0_after(Some(120), 1.0);
        assert_eq!(f32::from_bits(lo as u32), 1.2);
        assert_eq!((lo >> 32, hi), (0, 0), "s0 written as a scalar write: the rest of V0 cleared");
    }

    #[test]
    fn no_option_100_or_no_rows_value_leaves_the_register_as_the_game_left_it() {
        let game = [0x5a5a_5a5a_0000_0000 | u64::from(1.0f32.to_bits()), 7];
        assert_eq!(v0_after(None, 1.0), game);
        assert_eq!(v0_after(Some(100), 1.0), game);
        assert_eq!(v0_after(Some(151), 1.0), game, "no row has 151: the game's angle");
    }

    #[test]
    fn no_context_is_nothing() {
        hos_oot_fov(None, 0);
    }
}
