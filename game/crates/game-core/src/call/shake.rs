//! The game's camera shake: what its flows' `EventTriggerRequestCameraShake` / `…StopCameraShake` steps start and
//! stop (the behaviour-tree nodes `OneShotGenericRequestCameraShake` 0x828ff640 and `…StopCameraShake` 0x828ff830).
//!
//! The shake manager (`[0x84e40c08]`) holds eight shakes. A request is a record the node fills on its stack and passes
//! to the manager's start (`f_82bad190(manager, &request, _)`: the third argument is not read), which answers a shake
//! id (its slot's generation × 10 + the slot) or -1 when it refuses; the stop (`f_82bad560(manager, id, damp frames)`)
//! ignores an id whose slot has moved on. Both take the manager's own mutex for a moment and hold no other lock, so
//! the main thread may call them (build e0f3ccfa).

use guest::GameFn;

use super::{Caller, GameCallError, fixed};
use crate::mem;

/// The holder of the shake manager: the manager is `[this]`.
const MANAGER: u64 = 0x84e4_0c08;
/// `(manager, &request, _) -> id`, -1 when refused.
const START: GameFn = GameFn(0x82ba_d190);
/// The stop node's main (`OneShotGenericRequestStopCameraShake`, `(node)`): reads the id at `[[node+0x20]]` and the
/// damp frames (a float) at `[[node+0x28]]`, then calls the manager's stop (`f_82bad560(manager, id, s0)`), which a
/// binding cannot pass a float to: the binding hands it a node record of its own.
const STOP_NODE: GameFn = GameFn(0x828f_f830);
/// The node record: its status word (the node writes it), the two input pointers, and the values they point at.
const NODE_SIZE: u64 = 0x40;
const NODE_STATUS: u64 = 0x18;
const NODE_ID: u64 = 0x20;
const NODE_DAMP: u64 = 0x28;
const NODE_ID_VALUE: u64 = 0x30;
const NODE_DAMP_VALUE: u64 = 0x38;
/// The manager's flags: bit 13 set when it takes shakes.
const FLAGS: u64 = 0x250;
const ENABLED: u16 = 1 << 13;
/// The manager's slots: eight pointers from here.
const SLOTS: u64 = 0x200;
/// A slot's generation (the id / 10) and its in-use byte.
const SLOT_GENERATION: u64 = 0x7c;
const SLOT_IN_USE: u64 = 0x8c;
const SLOT_COUNT: i32 = 8;

/// The request record (0x3c bytes; the node's own is on its stack).
const REQUEST_SIZE: usize = 0x40;
mod request {
    /// The apply type (0, the game's default `TransPos`: the camera moves along `Y_DIR`).
    pub const APPLY_TYPE: usize = 0x00;
    /// 1 when an event asked (the node: its tree is an `.event.root`). 0 from elsewhere, where the manager also refuses
    /// while the game's state says so.
    pub const FROM_EVENT: usize = 0x04;
    /// The direction the camera moves along (`ShakeYDir`), then where the shake is (`ShakePos`, for distance falloff).
    pub const Y_DIR: usize = 0x10;
    pub const POS: usize = 0x1c;
    /// The distance falloff's range (`ImpactRange`): read only with `FALLOFF`.
    pub const RANGE: usize = 0x28;
    pub const POWER: usize = 0x2c;
    /// How many times its pattern plays (`LoopEndCount`), at least 1 unless `ENDURING`.
    pub const LOOPS: usize = 0x30;
    /// The pattern, 0 to 16.
    pub const PATTERN: usize = 0x34;
    /// Until stopped (`IsEnduring`), with distance falloff (`IsDisAttenuation`), and the controller rumbling with it.
    pub const ENDURING: usize = 0x38;
    pub const FALLOFF: usize = 0x39;
    pub const RUMBLE: usize = 0x3a;
}

/// The patterns the game has (`game::camera::CameraShakePatternType`), in its order: the flows use 1, 2, 4, 7 and 11.
pub const PATTERNS: [&str; 17] = [
    "OneTimeShake",
    "Converge00",
    "Converge01",
    "Sin00",
    "Sin01",
    "Stairs00",
    "CeilingClipper",
    "Converge02",
    "CameraShakePatternType08",
    "RollingRockShake",
    "Converge03",
    "FastLoop00",
    "BoxLandSmall",
    "Blocked",
    "BoxLandCompact",
    "Converge04",
    "Sin02Jabujabu",
];

/// A shake asked for, as the flows' shake step gives it.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Shake {
    /// An index into [`PATTERNS`].
    pub pattern: u32,
    /// How strong: the flows use 0.05 to 3 (1 is the game's default).
    pub power: f32,
    /// How many times the pattern plays (at least 1).
    pub loops: u32,
    /// Until stopped instead of `loops` times.
    pub enduring: bool,
    /// The controller rumbles with it.
    pub rumble: bool,
}

/// Fills the request record the start reads.
fn request(s: &Shake) -> [u8; REQUEST_SIZE] {
    use request as r;
    let mut b = [0u8; REQUEST_SIZE];
    let mut put = |at: usize, v: &[u8]| b[at..at + v.len()].copy_from_slice(v);
    // (both vectors up: the position is only read with falloff, which a mod's shake has not)
    for at in [r::Y_DIR, r::POS] {
        put(at + 4, &1f32.to_le_bytes());
    }
    put(r::POWER, &s.power.to_le_bytes());
    put(r::LOOPS, &s.loops.max(1).to_le_bytes());
    put(r::PATTERN, &s.pattern.to_le_bytes());
    put(r::ENDURING, &[u8::from(s.enduring)]);
    put(r::RUMBLE, &[u8::from(s.rumble)]);
    let _ = (r::APPLY_TYPE, r::FROM_EVENT, r::RANGE, r::FALLOFF);
    b
}

/// The shake manager when it takes shakes now.
fn manager() -> Option<u64> {
    let m = mem::read_ptr(MANAGER, 0)?;
    (mem::read::<u16>(m, FLAGS)? & ENABLED != 0).then_some(m)
}

/// Whether this build has the shake's functions (the fake game has its own).
#[must_use]
pub fn available() -> bool {
    #[cfg(feature = "fake")]
    if FAKE.with_borrow(Option::is_some) {
        return true;
    }
    START.exists() && STOP_NODE.exists()
}

#[cfg(feature = "fake")]
thread_local! {
    /// The fake game's shakes: the ids running, `None` until the fake game makes the manager ([`fake_manager`]).
    static FAKE: std::cell::RefCell<Option<(i32, Vec<i32>)>> = const { std::cell::RefCell::new(None) };
}

/// The fake game has a shake manager (with no shake running) or none.
#[cfg(feature = "fake")]
pub fn fake_manager(present: bool) {
    FAKE.set(present.then(|| (0, Vec::new())));
}

/// Starts a shake as the flows' shake step does: its id, `None` when the game refused it (no manager, all eight
/// slots busy, or a state where it takes none) or this thread cannot build the request.
pub fn start(caller: &mut impl Caller, s: Shake) -> Result<Option<i32>, GameCallError> {
    #[cfg(feature = "fake")]
    if let Some(id) = FAKE.with_borrow_mut(|f| {
        f.as_mut().map(|(next, running)| {
            *next += 1;
            let id = *next * 10;
            running.push(id);
            id
        })
    }) {
        return Ok(Some(id));
    }
    let f = fixed(START, "the camera shake's start")?;
    if s.pattern as usize >= PATTERNS.len() || s.power.is_nan() || s.power <= 0.0 {
        return Ok(None);
    }
    let Some(m) = manager() else { return Ok(None) };
    // (the start reads the request through a pointer: it goes below the caller's stack, and the call runs below it)
    let Some(at) = caller.stack_pointer().and_then(|sp| sp.checked_sub(REQUEST_SIZE as u64 + 0x100)).map(|a| a & !0xf)
    else {
        return Ok(None);
    };
    if !mem::write_bytes(at, 0, &request(&s)) {
        return Ok(None);
    }
    let id = caller.call_at(f, at, &[m, at, 0])? as u32 as i32;
    Ok((id >= 0).then_some(id))
}

/// The slot an id names, and its generation.
fn slot_of(id: i32) -> Option<(u64, i32)> {
    let slot = id % 10;
    (id >= 0 && slot < SLOT_COUNT).then(|| (slot as u64, id / 10))
}

/// Whether the shake `id` still runs (its slot is in use and still has its generation).
pub fn running(id: i32) -> bool {
    #[cfg(feature = "fake")]
    if let Some(r) = FAKE.with_borrow(|f| f.as_ref().map(|(_, running)| running.contains(&id))) {
        return r;
    }
    let Some((slot, generation)) = slot_of(id) else { return false };
    let Some(entry) = manager().and_then(|m| mem::read_ptr(m, SLOTS + slot * 8)) else { return false };
    mem::read::<u8>(entry, SLOT_IN_USE) == Some(1) && mem::read::<i32>(entry, SLOT_GENERATION) == Some(generation)
}

/// Stops the shake `id`, eased out over `damp_frames` (0: at once); an id that has ended is left alone, by the game.
pub fn stop(caller: &mut impl Caller, id: i32, damp_frames: f32) -> Result<bool, GameCallError> {
    #[cfg(feature = "fake")]
    if let Some(had) = FAKE.with_borrow_mut(|f| {
        f.as_mut().map(|(_, running)| {
            let had = running.contains(&id);
            running.retain(|&r| r != id);
            had
        })
    }) {
        return Ok(had);
    }
    let f = fixed(STOP_NODE, "the camera shake's stop")?;
    if slot_of(id).is_none() || manager().is_none() {
        return Ok(false);
    }
    let Some(node) = caller.stack_pointer().and_then(|sp| sp.checked_sub(NODE_SIZE + 0x100)).map(|a| a & !0xf) else {
        return Ok(false);
    };
    let mut b = [0u8; NODE_SIZE as usize];
    let mut put = |at: u64, v: &[u8]| b[at as usize..at as usize + v.len()].copy_from_slice(v);
    put(NODE_ID, &(node + NODE_ID_VALUE).to_le_bytes());
    put(NODE_DAMP, &(node + NODE_DAMP_VALUE).to_le_bytes());
    put(NODE_ID_VALUE, &id.to_le_bytes());
    put(NODE_DAMP_VALUE, &damp_frames.max(0.0).to_le_bytes());
    let _ = NODE_STATUS;
    if !mem::write_bytes(node, 0, &b) {
        return Ok(false);
    }
    let was = running(id);
    caller.call_at(f, node, &[node])?;
    Ok(was)
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::call::CallResult;
    use host_sys::fake;

    const MGR: u64 = 0x9000_0000;
    const ENTRY: u64 = 0x9000_0800;
    const STACK: u64 = 0x9100_0000;

    /// A shake manager that takes shakes, its slot 3 an entry of generation 5.
    fn manager_up() {
        fake::reset();
        fake::map(MANAGER & !0xfff, 0x1000);
        fake::map(MGR, 0x1000);
        fake::write_u64(MANAGER, MGR);
        fake::write(MGR + FLAGS, &ENABLED.to_le_bytes());
        fake::write_u64(MGR + SLOTS + 3 * 8, ENTRY);
        fake::map(STACK, 0x1000);
    }

    /// A guest context whose stack is the fake stack's top.
    fn ctx() -> guest::Ctx {
        let mut raw = guest::Ctx::zeroed();
        raw.x[31] = STACK + 0xf00;
        raw
    }

    #[test]
    fn a_shake_is_a_request_record_and_its_id() {
        manager_up();
        let seen = std::rc::Rc::new(std::cell::RefCell::new(Vec::new()));
        let s2 = seen.clone();
        fake::add_function(START.0, move |a| {
            assert_eq!(a[0], MGR);
            let b: [u8; REQUEST_SIZE] = fake::read(a[1], REQUEST_SIZE).try_into().unwrap();
            s2.borrow_mut().push(b);
            CallResult { x0: 53, ..CallResult::default() }
        });
        let mut raw = ctx();
        let mut g = guest::GuestCtx::new(&mut raw);
        let s = Shake { pattern: 1, power: 0.5, loops: 0, enduring: false, rumble: true };
        assert_eq!(start(&mut g, s), Ok(Some(53)));
        let b = seen.borrow()[0];
        let f32_at = |o: usize| f32::from_le_bytes(b[o..o + 4].try_into().unwrap());
        let u32_at = |o: usize| u32::from_le_bytes(b[o..o + 4].try_into().unwrap());
        assert_eq!((f32_at(request::Y_DIR + 4), f32_at(request::POWER)), (1.0, 0.5));
        // (loops held to at least 1)
        assert_eq!((u32_at(request::LOOPS), u32_at(request::PATTERN)), (1, 1));
        assert_eq!((b[request::ENDURING], b[request::FALLOFF], b[request::RUMBLE]), (0, 0, 1));
        assert_eq!((u32_at(request::APPLY_TYPE), u32_at(request::FROM_EVENT)), (0, 0));
        // (slot 3 of generation 5, in use)
        fake::write(ENTRY + SLOT_GENERATION, &5i32.to_le_bytes());
        fake::write(ENTRY + SLOT_IN_USE, &[1]);
        assert!(running(53));
        assert!(!running(63) && !running(43));
    }

    #[test]
    fn a_stop_passes_the_id_and_its_damp_frames() {
        manager_up();
        let seen = std::rc::Rc::new(std::cell::RefCell::new(Vec::new()));
        let s2 = seen.clone();
        fake::add_function(STOP_NODE.0, move |a| {
            let node = a[0];
            let id_at = u64::from_le_bytes(fake::read(node + NODE_ID, 8).try_into().unwrap());
            let damp_at = u64::from_le_bytes(fake::read(node + NODE_DAMP, 8).try_into().unwrap());
            let id = i32::from_le_bytes(fake::read(id_at, 4).try_into().unwrap());
            let damp = f32::from_le_bytes(fake::read(damp_at, 4).try_into().unwrap());
            s2.borrow_mut().push((id, damp));
            CallResult::default()
        });
        let mut raw = ctx();
        let mut g = guest::GuestCtx::new(&mut raw);
        fake::write(ENTRY + SLOT_GENERATION, &5i32.to_le_bytes());
        fake::write(ENTRY + SLOT_IN_USE, &[1]);
        assert_eq!(stop(&mut g, 53, 30.0), Ok(true));
        // (an id no slot has: not passed on)
        assert_eq!(stop(&mut g, 59, 0.0), Ok(false));
        assert_eq!(*seen.borrow(), vec![(53, 30.0)]);
    }

    #[test]
    fn no_manager_or_a_bad_request_is_no_shake() {
        manager_up();
        fake::add_function(START.0, |_| panic!("no start"));
        let mut raw = ctx();
        let mut g = guest::GuestCtx::new(&mut raw);
        let s = Shake { pattern: 17, power: 1.0, loops: 1, enduring: false, rumble: false };
        assert_eq!(start(&mut g, s), Ok(None));
        assert_eq!(start(&mut g, Shake { pattern: 0, power: 0.0, ..s }), Ok(None));
        fake::write(MGR + FLAGS, &[0, 0]);
        assert_eq!(start(&mut g, Shake { pattern: 0, ..s }), Ok(None));
    }
}
