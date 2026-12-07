//! List-gated `jump` callbacks for `0x80666d20` (`f110`).
//!
//! Covers all 6 static command-buffer NVN `blr` call sites in `0x80666d20`:
//! - `compute.f110.s0` (`0x8066740c`, `SignalEvent` on `param_2+0xd8`, kept on NVN when graphics)
//! - `compute.f110.s1` (`0x806674ac`, `WaitEvent` on `local_398`)
//! - `compute.f110.s2` (`0x806675d8`, `CopyTextureToTexture` on `local_398`)
//! - `compute.f110.s3` (`0x80667684`, `SignalEvent` on `local_398`)
//! - `compute.f110.s4` (`0x80667a18`, `CopyTextureToTexture` on `param_2+0xd8`, kept on NVN when graphics)
//! - `compute.f110.s5` (`0x80667a90`, `Barrier` on `param_2+0xd8`, kept on NVN when graphics)

use game_sites::SiteCx;
use guest::GuestCtx;

use crate::compute::helpers::call;
use crate::engine::Backend;

/// `0x8066740c` (`compute.f110.s0`): `nvnCommandBufferSignalEvent` on `param_2 + 0xd8`.
pub fn on_s0(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::event_signal(cx)
}

/// Inner handler for [`on_s0`] testable on [`crate::trace::Trace`].
pub fn s0_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::event_signal_on(g, b)
}

/// `0x806674ac` (`compute.f110.s1`): `nvnCommandBufferWaitEvent` on `local_398 + 0xd8`.
pub fn on_s1(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::event_wait(cx)
}

/// Inner handler for [`on_s1`] testable on [`crate::trace::Trace`].
pub fn s1_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::event_wait_on(g, b)
}

/// `0x806675d8` (`compute.f110.s2`): `nvnCommandBufferCopyTextureToTexture` on `local_398 + 0xd8`.
pub fn on_s2(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::copy_texture_to_texture(cx)
}

/// Inner handler for [`on_s2`] testable on [`crate::trace::Trace`].
pub fn s2_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::copy_texture_to_texture_on(g, b)
}

/// `0x80667684` (`compute.f110.s3`): `nvnCommandBufferSignalEvent` on `local_398 + 0xd8`.
pub fn on_s3(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::event_signal(cx)
}

/// Inner handler for [`on_s3`] testable on [`crate::trace::Trace`].
pub fn s3_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::event_signal_on(g, b)
}

/// `0x80667a18` (`compute.f110.s4`): `nvnCommandBufferCopyTextureToTexture` on `param_2 + 0xd8`.
pub fn on_s4(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::copy_texture_to_texture(cx)
}

/// Inner handler for [`on_s4`] testable on [`crate::trace::Trace`].
pub fn s4_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::copy_texture_to_texture_on(g, b)
}

/// `0x80667a90` (`compute.f110.s5`): `nvnCommandBufferBarrier` on `param_2 + 0xd8`.
pub fn on_s5(cx: &mut SiteCx<'_, '_>) -> i32 {
    call::barrier(cx)
}

/// Inner handler for [`on_s5`] testable on [`crate::trace::Trace`].
pub fn s5_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    call::barrier_on(g, b)
}

#[cfg(test)]
mod tests {
    use guest::GuestCtx;
    use host_sys::fake;
    use host_sys::gfx_engine::{MkwVkEngEvent, MkwVkEngListDesc};

    use super::*;
    use crate::engine::ListId;
    use crate::objects;
    use crate::trace::{Call, Trace};

    const DATA: u64 = 0x8e00_0000;
    const ENG_CMD: u64 = DATA + 0x100;
    const NVN_CMD: u64 = DATA + 0x200;
    const EVENT: u64 = DATA + 0x400;
    const SRC_TEX: u64 = DATA + 0x600;
    const DST_TEX: u64 = DATA + 0x700;
    const SV: u64 = DATA + 0x800;
    const DV: u64 = DATA + 0x820;
    const SR: u64 = DATA + 0x840;
    const DR: u64 = DATA + 0x860;

    fn setup() -> (std::sync::MutexGuard<'static, ()>, Trace, ListId) {
        let guard = objects::test_lock();
        fake::reset();
        objects::reset_for_test();
        fake::map(DATA, 0x2000);
        let t = Trace::new();
        let l = t.list_begin(&MkwVkEngListDesc::default());
        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);
        objects::mark_list(&mut g, ENG_CMD, l);
        objects::clear_list(&mut g, NVN_CMD);
        fake::write(SV, &(0..16u8).map(|i| 0x10 + i).collect::<Vec<_>>());
        fake::write(DV, &(0..16u8).map(|i| 0x30 + i).collect::<Vec<_>>());
        fake::write(SR, &(0..24u8).map(|i| 0x50 + i).collect::<Vec<_>>());
        fake::write(DR, &(0..24u8).map(|i| 0x70 + i).collect::<Vec<_>>());
        (guard, t, l)
    }

    #[test]
    fn f110_sites_and_copy_payload_packing() {
        let (_g, t, l) = setup();
        let mut raw = guest::Ctx::zeroed();

        raw.x[0] = ENG_CMD;
        raw.x[1] = EVENT;
        raw.x[2] = 0;
        raw.x[5] = 10;
        assert_eq!(s0_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = EVENT + 0x48;
        raw.x[2] = 1;
        raw.x[3] = 11;
        assert_eq!(s1_on(&mut GuestCtx::new(&mut raw), &t), 1);

        // CopyTextureToTexture with both sv & dv non-null.
        raw.x[1] = SRC_TEX;
        raw.x[2] = SV;
        raw.x[3] = SR;
        raw.x[4] = DST_TEX;
        raw.x[5] = DV;
        raw.x[6] = DR;
        raw.x[7] = 0;
        assert_eq!(s2_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = EVENT + 0x90;
        raw.x[2] = 0;
        raw.x[5] = 12;
        assert_eq!(s3_on(&mut GuestCtx::new(&mut raw), &t), 1);

        // CopyTextureToTexture with null sv and null dv.
        raw.x[1] = SRC_TEX;
        raw.x[2] = 0;
        raw.x[3] = SR;
        raw.x[4] = DST_TEX;
        raw.x[5] = 0;
        raw.x[6] = DR;
        raw.x[7] = 5;
        assert_eq!(s4_on(&mut GuestCtx::new(&mut raw), &t), 1);

        // Also null sv with non-null dv on s4.
        raw.x[2] = 0;
        raw.x[5] = DV;
        raw.x[7] = 2;
        assert_eq!(s4_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 0x112;
        assert_eq!(s5_on(&mut GuestCtx::new(&mut raw), &t), 1);

        let calls = t.calls();
        assert!(calls.contains(&Call::EventSignal {
            list: l,
            event: MkwVkEngEvent { address: EVENT, value: 10, mode: 0 },
        }));
        assert!(calls.contains(&Call::EventWait {
            list: l,
            event: MkwVkEngEvent { address: EVENT + 0x48, value: 11, mode: 1 },
        }));
        assert!(calls.contains(&Call::EventSignal {
            list: l,
            event: MkwVkEngEvent { address: EVENT + 0x90, value: 12, mode: 0 },
        }));
        assert!(calls.contains(&Call::Barrier { list: l, flags: 0x112 }));

        assert!(calls.iter().any(|c| matches!(
            c,
            Call::CopyTexture { list, src_object, dst_object, regions }
                if *list == l
                    && *src_object == SRC_TEX
                    && *dst_object == DST_TEX
                    && regions.len() == 88
                    && regions[32] == 1
                    && regions[33] == 1
                    && regions[0] == 0x10
                    && regions[16] == 0x30
                    && regions[36] == 0x50
                    && regions[60] == 0x70
                    && regions[84..88] == 0u32.to_le_bytes()
        )));
        assert!(calls.iter().any(|c| matches!(
            c,
            Call::CopyTexture { list, src_object, dst_object, regions }
                if *list == l
                    && *src_object == SRC_TEX
                    && *dst_object == DST_TEX
                    && regions.len() == 88
                    && regions[32] == 0
                    && regions[33] == 0
                    && regions[0..32] == [0u8; 32]
                    && regions[84..88] == 5u32.to_le_bytes()
        )));
        assert!(calls.iter().any(|c| matches!(
            c,
            Call::CopyTexture { list, src_object, dst_object, regions }
                if *list == l
                    && *src_object == SRC_TEX
                    && *dst_object == DST_TEX
                    && regions.len() == 88
                    && regions[32] == 0
                    && regions[33] == 1
                    && regions[0..16] == [0u8; 16]
                    && regions[16] == 0x30
                    && regions[84..88] == 2u32.to_le_bytes()
        )));
    }

    #[test]
    fn gate_leaves_nvn_lists() {
        let (_g, t, _l) = setup();
        let before = t.calls().len();
        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = NVN_CMD;
        raw.x[1] = EVENT;
        raw.x[5] = 1;
        assert_eq!(s0_on(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[3] = 1;
        assert_eq!(s1_on(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[1] = SRC_TEX;
        raw.x[2] = SV;
        raw.x[3] = SR;
        raw.x[4] = DST_TEX;
        raw.x[5] = DV;
        raw.x[6] = DR;
        assert_eq!(s2_on(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[1] = EVENT;
        raw.x[5] = 2;
        assert_eq!(s3_on(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[1] = SRC_TEX;
        assert_eq!(s4_on(&mut GuestCtx::new(&mut raw), &t), 0);
        raw.x[1] = 0x12;
        assert_eq!(s5_on(&mut GuestCtx::new(&mut raw), &t), 0);

        assert_eq!(t.calls().len(), before, "NVN command buffers must leave Backend untouched: {:?}", t.calls());
    }
}
