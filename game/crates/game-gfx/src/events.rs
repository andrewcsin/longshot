//! Ported compute event helpers (`0x834bbd40` signal, `0x834bbe40` wait) on [`Backend`].

use guest::{GameFn, GuestCtx, GuestPtr};
use host_sys::gfx_engine::MkwVkEngEvent;

use crate::Locations;
use crate::binds::Outcome;
use crate::engine::{Backend, ListId};
use crate::layout::compute as compute_layout;
use crate::layout::helpers as layout;
use crate::mem;

#[derive(Clone, Copy)]
enum EventKind {
    Signal,
    Wait,
}

fn with_event_lock<R>(g: &mut GuestCtx<'_>, locs: &dyn Locations, event: u64, f: impl FnOnce(&mut GuestCtx<'_>) -> R) -> R {
    let lock_fn = locs
        .data("compute.lockMutexSlot")
        .and_then(|slot| mem::read_ptr(slot, 0))
        .map(GameFn)
        .filter(|func| func.exists());
    let unlock_fn = locs
        .data("compute.unlockMutexSlot")
        .and_then(|slot| mem::read_ptr(slot, 0))
        .map(GameFn)
        .filter(|func| func.exists());
    let mutex = event.wrapping_add(layout::EVENT_MUTEX_OFF);
    let locked = matches!((lock_fn, unlock_fn), (Some(l), Some(_)) if g.call(l, &[mutex]).is_ok());
    let out = f(g);
    if locked && let Some(u) = unlock_fn {
        let _ = g.call(u, &[mutex]);
    }
    out
}

fn run_event(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations, kind: EventKind) -> Outcome {
    let event = g.x(layout::EVENT_REG);
    let dl = g.x(layout::EVENT_DL_REG);

    let Some(slot_i16) = layout::EVENT_SLOT.read(event) else { return Outcome::Lifted };
    let renderer_slot = locs.data("compute.renderer").unwrap_or(layout::RENDERER_DATA);
    let Some(g_ptr) = mem::read_ptr(renderer_slot, 0) else { return Outcome::Lifted };
    let Some(g_272) = compute_layout::G_FLAGS_272.read(g_ptr) else { return Outcome::Lifted };
    let Some(queue_idx) = compute_layout::DL_QUEUE.read(dl) else { return Outcome::Lifted };

    let (g_disable_bit, q_enable_bit) = match kind {
        EventKind::Signal => (layout::SIGNAL_G_DISABLE_BIT, layout::QUEUE_SIGNAL_ENABLE_BIT),
        EventKind::Wait => (layout::WAIT_G_DISABLE_BIT, layout::QUEUE_WAIT_ENABLE_BIT),
    };

    if slot_i16 == -1 {
        let counter_slot = locs.data("events.counter").unwrap_or(layout::EVENTS_COUNTER_DATA);
        let Some(counter_base) = mem::read_ptr(counter_slot, 0) else { return Outcome::Lifted };
        let Some(counter_at) = mem::at(counter_base, layout::EVENTS_COUNTER_VAL_OFF, 4) else {
            return Outcome::Lifted;
        };
        let Some(slot_alloc_at) = mem::at(g_ptr, layout::RENDERER_EVENT_SLOT_OFF, 4) else {
            return Outcome::Lifted;
        };
        if !counter_at.is_multiple_of(4)
            || !slot_alloc_at.is_multiple_of(4)
            || mem::at(event, layout::EVENT_VALUE.offset(), 4).is_none()
            || mem::at(event, layout::EVENT_SLOT.offset(), 2).is_none()
        {
            return Outcome::Lifted;
        }
        let allocated = with_event_lock(g, locs, event, |_| {
            if layout::EVENT_SLOT.read(event) == Some(-1) {
                let Ok(val) = GuestPtr::<u32>::new(counter_at).fetch_add(1) else { return false };
                let _ = layout::EVENT_VALUE.write(event, val);
                let Ok(slot) = GuestPtr::<u32>::new(slot_alloc_at).fetch_add(1) else { return false };
                let _ = layout::EVENT_SLOT.write(event, (slot as u16).cast_signed());
            }
            true
        });
        if !allocated {
            return Outcome::Lifted;
        }
    }

    if (g_272 & g_disable_bit) != 0 {
        return Outcome::Done { x0: None };
    }
    let q_slot = g_ptr.wrapping_add(u64::from(queue_idx) * compute_layout::QUEUE_STRIDE);
    let Some(q_obj) = mem::read::<u64>(q_slot, compute_layout::QUEUE_OBJECT_OFF) else { return Outcome::Lifted };
    if q_obj == 0 {
        return Outcome::Done { x0: None };
    }
    let Some(q_88) = mem::read::<u16>(q_slot, compute_layout::QUEUE_FLAGS_OFF) else { return Outcome::Lifted };
    if (q_88 & q_enable_bit) == 0 {
        return Outcome::Done { x0: None };
    }

    if compute_layout::DL_CB.read_ptr(dl).is_none() {
        return Outcome::Lifted;
    }
    let Some(slot_u16) = mem::read::<u16>(event, layout::EVENT_SLOT.offset()) else { return Outcome::Lifted };
    let Some(cap) = layout::RENDERER_EVENT_CAP.read(g_ptr) else { return Outcome::Lifted };
    let Some(events_arr) = layout::RENDERER_EVENTS_PTR.read_ptr(g_ptr) else { return Outcome::Lifted };
    let Some(value) = layout::EVENT_VALUE.read(event) else { return Outcome::Lifted };

    let idx = if u32::from(slot_u16) < cap { u32::from(slot_u16) } else { 0 };
    let address = events_arr.wrapping_add(u64::from(idx) * layout::EVENT_ENTRY_STRIDE);
    let ev = MkwVkEngEvent { address, value, mode: layout::EVENT_MODE_EQUAL };
    match kind {
        EventKind::Signal => b.event_signal(l, &ev),
        EventKind::Wait => b.event_wait(l, &ev),
    }
    Outcome::Done { x0: None }
}

/// Port of `0x834bbd40` (`compute.eventSignal`: `x0` event, `x1` dl).
pub fn signal(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId) -> Outcome {
    struct FallbackLocs;
    impl Locations for FallbackLocs {
        fn func(&self, _name: &str) -> Option<u64> {
            None
        }
    }
    match crate::locations() {
        Some(locs) => signal_with_locs(g, b, l, locs),
        None => signal_with_locs(g, b, l, &FallbackLocs),
    }
}

/// Port of `0x834bbe40` (`compute.eventWait`: `x0` event, `x1` dl).
pub fn wait(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId) -> Outcome {
    struct FallbackLocs;
    impl Locations for FallbackLocs {
        fn func(&self, _name: &str) -> Option<u64> {
            None
        }
    }
    match crate::locations() {
        Some(locs) => wait_with_locs(g, b, l, locs),
        None => wait_with_locs(g, b, l, &FallbackLocs),
    }
}

/// Port of `0x834bbd40` with explicit [`Locations`].
pub fn signal_with_locs(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    run_event(g, b, l, locs, EventKind::Signal)
}

/// Port of `0x834bbe40` with explicit [`Locations`].
pub fn wait_with_locs(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    run_event(g, b, l, locs, EventKind::Wait)
}

#[cfg(test)]
mod tests {
    use guest::GuestCtx;
    use host_sys::fake;
    use host_sys::gfx_engine::{MkwVkEngEvent, MkwVkEngListDesc};

    use super::*;
    use crate::mem;
    use crate::trace::{Call, Trace};

    const DATA: u64 = 0x8b00_0000;
    const EVENT: u64 = DATA;
    const DL: u64 = DATA + 0x100;
    const RENDERER_SLOT: u64 = DATA + 0x200;
    const RENDERER: u64 = DATA + 0x300;
    const COUNTER_SLOT: u64 = DATA + 0x1000;
    const COUNTER_OBJ: u64 = DATA + 0x1100;
    const EVENTS_ARR: u64 = DATA + 0x2000;

    struct TestLocs;
    impl Locations for TestLocs {
        fn func(&self, _name: &str) -> Option<u64> {
            None
        }

        fn data(&self, name: &str) -> Option<u64> {
            match name {
                "compute.renderer" => Some(RENDERER_SLOT),
                "events.counter" => Some(COUNTER_SLOT),
                _ => None,
            }
        }
    }

    fn setup(slot: i16, g_272: u16, queue_idx: u8, q_flags: u16) -> (std::sync::MutexGuard<'static, ()>, Trace, ListId, guest::Ctx) {
        let guard = crate::objects::test_lock();
        fake::reset();
        fake::map(DATA, 0x3000);
        assert!(mem::write(EVENT, 0x0c, 42u32));
        assert!(mem::write(EVENT, 0x10, slot));
        assert!(mem::write(DL, 0xd8, DATA + 0x2800u64));
        assert!(mem::write(DL, 0x182, queue_idx));
        assert!(mem::write(RENDERER_SLOT, 0, RENDERER));
        assert!(mem::write(COUNTER_SLOT, 0, COUNTER_OBJ));
        assert!(mem::write(COUNTER_OBJ, 0x10, 100u32));
        assert!(mem::write(RENDERER, 0x272, g_272));
        assert!(mem::write(RENDERER, 0x2d0, 5u32));
        assert!(mem::write(RENDERER, 0x2d8, 8u32));
        assert!(mem::write(RENDERER, 0x2e0, EVENTS_ARR));
        let q_slot = RENDERER + u64::from(queue_idx) * 0x60;
        assert!(mem::write(q_slot, 0x30, 0x5555_0000u64));
        assert!(mem::write(q_slot, 0x88, q_flags));

        let t = Trace::new();
        let l = t.list_begin(&MkwVkEngListDesc::default());
        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = EVENT;
        raw.x[1] = DL;
        (guard, t, l, raw)
    }

    #[test]
    fn lazy_init_and_signal_emits_mode_zero() {
        let (_g, t, l, mut raw) = setup(-1, 0, 5, 1 << 7);
        let out = signal_with_locs(&mut GuestCtx::new(&mut raw), &t, l, &TestLocs);
        assert_eq!(out, Outcome::Done { x0: None });
        assert_eq!(mem::read::<u32>(EVENT, 0x0c), Some(100));
        assert_eq!(mem::read::<i16>(EVENT, 0x10), Some(5));
        assert_eq!(mem::read::<u32>(COUNTER_OBJ, 0x10), Some(101));
        assert_eq!(mem::read::<u32>(RENDERER, 0x2d0), Some(6));
        assert_eq!(
            t.calls(),
            vec![
                Call::ListBegin { desc: MkwVkEngListDesc::default(), list: l },
                Call::EventSignal {
                    list: l,
                    event: MkwVkEngEvent { address: EVENTS_ARR + 5 * 0x48, value: 100, mode: 0 },
                },
            ]
        );
    }

    #[test]
    fn wait_wraps_oob_slot_and_skips_when_disabled() {
        let (_g, t, l, mut raw) = setup(12, 0, 5, 1 << 8);
        assert_eq!(wait_with_locs(&mut GuestCtx::new(&mut raw), &t, l, &TestLocs), Outcome::Done { x0: None });
        assert_eq!(
            t.calls(),
            vec![
                Call::ListBegin { desc: MkwVkEngListDesc::default(), list: l },
                Call::EventWait { list: l, event: MkwVkEngEvent { address: EVENTS_ARR, value: 42, mode: 0 } },
            ]
        );
        drop(_g);

        let (_g2, t2, l2, mut raw2) = setup(1, 1 << 4, 5, 1 << 8);
        assert_eq!(wait_with_locs(&mut GuestCtx::new(&mut raw2), &t2, l2, &TestLocs), Outcome::Done { x0: None });
        assert_eq!(t2.calls(), vec![Call::ListBegin { desc: MkwVkEngListDesc::default(), list: l2 }]);
    }
}
