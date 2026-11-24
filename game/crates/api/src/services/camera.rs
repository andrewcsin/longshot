//! `longshot/camera` and `game.pause` (camera.c, services_input.c): the gameplay view as the game last built it, a
//! mod's override of it under the claim `camera`, the game held still by any number of mods' pauses, and the game's
//! HUD hidden while any hide is held (`longshot/ui`'s `hideGameHud`). Also the projection of a world point through
//! this frame's view, which the UI's world roots and placed sounds use.
//!
//! Everything here runs on the main thread at the acquire phase. Each override, pause and hide is a live effect in the
//! journal: a stopped mod's are taken back.

use game_sites::MainThread;

use crate::bindings::{CameraApi, CameraOverrideApi, CameraRig, CameraState, GameMode, GamePauseApi, HandleType, Vec3};
use crate::call::{CallCx, ModId};
use crate::error::{ApiError, ApiResult, ErrorClass};
use crate::journal::LiveKey;
use crate::value::Handle;

use super::Services;
use super::slots::Slots;

/// Metres from the world's origin a view may be set: past it is no place in a map.
pub const CAMERA_FAR: f64 = 100_000.0;
/// Pauses, and hides, held at once by all mods together.
pub const HOLDS_MAX: usize = 32;
/// The nearest depth a projected point is taken at, in metres.
pub const PROJECT_NEAR: f64 = 0.05;

#[derive(Debug, Clone, Copy)]
struct View {
    eye: [f64; 3],
    target: [f64; 3],
    /// Radians; `None` while none was seen.
    fov: Option<f64>,
}

struct Override {
    eye: [f64; 3],
    target: [f64; 3],
    /// Degrees; 0: the game's.
    fov: f64,
    key: LiveKey,
}

/// The camera's state: the last whole view, the override, the pauses and hides, the frame's projection.
pub(crate) struct CameraService {
    seen: Option<View>,
    over: Slots<Override>,
    pauses: Slots<LiveKey>,
    hides: Slots<LiveKey>,
    proj: Projection,
    proj_frame: i64,
    /// The picture's width over its height (the renderer's: 16:9 until it says).
    pub(crate) aspect: f64,
}

impl Default for CameraService {
    fn default() -> Self {
        Self {
            seen: None,
            over: Slots::new(HandleType::CameraOverride, 1),
            pauses: Slots::new(HandleType::GamePause, HOLDS_MAX),
            // (a hide's handle is the UI's function, not a script's handle: the type only keeps the slots apart)
            hides: Slots::new(HandleType::GamePause, HOLDS_MAX),
            proj: Projection::default(),
            proj_frame: -1,
            aspect: 16.0 / 9.0,
        }
    }
}

/// This frame's view as a projection: rows right, up and back, and the lens.
#[derive(Debug, Clone, Copy, Default)]
struct Projection {
    have: bool,
    rows: [[f64; 4]; 3],
    tan_half: f64,
    aspect: f64,
}

/// A world point through this frame's view.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Projected {
    /// Where on the picture, 0 to 1 left to right.
    pub fx: f64,
    /// 0 to 1 top to bottom.
    pub fy: f64,
    /// In the 1920x1080 virtual space of a picture of this ratio.
    pub x: f64,
    /// Likewise.
    pub y: f64,
    /// Along the view, in metres.
    pub depth: f64,
    /// From the eye, in metres.
    pub distance: f64,
    /// Pixels of the virtual space a metre spans at that depth.
    pub px_per_metre: f64,
    /// In front of the eye.
    pub in_front: bool,
    /// On the picture.
    pub on_screen: bool,
}

fn far_off(v: &Vec3) -> bool {
    !(v.x.abs() <= CAMERA_FAR && v.y.abs() <= CAMERA_FAR && v.z.abs() <= CAMERA_FAR)
}

fn distance(a: [f64; 3], b: &Vec3) -> f64 {
    ((b.x - a[0]).powi(2) + (b.y - a[1]).powi(2) + (b.z - a[2]).powi(2)).sqrt()
}

fn v3(a: [f64; 3]) -> Vec3 {
    Vec3 { x: a[0], y: a[1], z: a[2] }
}

/// The rows of a view from `eye` to `target` with the world's up; `None` looking straight up or down.
fn rows_of(eye: [f64; 3], target: [f64; 3]) -> Option<[[f64; 4]; 3]> {
    let (x, y, z) = (eye[0] - target[0], eye[1] - target[1], eye[2] - target[2]);
    if x.hypot(z) <= 1e-6 {
        return None;
    }
    let (yaw, pitch) = (x.atan2(z), y.atan2(x.hypot(z)));
    let (sy, cy, sp, cp) = (yaw.sin(), yaw.cos(), pitch.sin(), pitch.cos());
    let axes = [[cy, 0.0, -sy], [-sp * sy, cp, -sp * cy], [cp * sy, sp, cp * cy]];
    let mut rows = [[0.0; 4]; 3];
    for r in 0..3 {
        rows[r][..3].copy_from_slice(&axes[r]);
        rows[r][3] = -(axes[r][0] * eye[0] + axes[r][1] * eye[1] + axes[r][2] * eye[2]);
    }
    Some(rows)
}

/// Rows of unit length at right angles: what a view's matrix is.
fn orthonormal(rows: &[[f64; 4]; 3]) -> bool {
    (0..3).all(|a| {
        (a..3).all(|b| {
            let d = rows[a][0] * rows[b][0] + rows[a][1] * rows[b][1] + rows[a][2] * rows[b][2];
            (d - if a == b { 1.0 } else { 0.0 }).abs() < 0.02
        })
    })
}

impl CameraService {
    /// The game's view now (a torn read keeps the last one).
    fn read_view(&mut self) -> Option<View> {
        match oot::camera::last() {
            oot::camera::Last::Live(c) => {
                let v = View { eye: c.eye, target: c.target, fov: c.fov().filter(|f| f.is_finite()) };
                self.seen = Some(v);
                Some(v)
            }
            oot::camera::Last::NotLive => {
                self.seen = None;
                None
            }
            oot::camera::Last::Torn => self.seen,
        }
    }

    fn publish(&self) {
        match self.over.iter().next() {
            Some((_, _, o)) => {
                oot::camera::set(true, o.eye, o.target, if o.fov > 0.0 { o.fov.to_radians() } else { 0.0 })
            }
            None => oot::camera::set(false, [0.0; 3], [0.0; 3], 0.0),
        }
    }

    fn projection(&mut self, frame: i64) -> Projection {
        if self.proj_frame == frame {
            return self.proj;
        }
        let c = match oot::camera::last() {
            oot::camera::Last::Torn => return self.proj,
            oot::camera::Last::NotLive => {
                self.proj_frame = frame;
                self.proj = Projection::default();
                return self.proj;
            }
            oot::camera::Last::Live(c) => c,
        };
        self.proj_frame = frame;
        self.proj = Projection::default();
        if !(c.fov > 0.01 && c.fov < 3.1) || !(self.aspect > 0.1 && self.aspect < 10.0) {
            return self.proj;
        }
        // (the matrix recorded with the eye, in the same view build; one older than a frame or two is from before a load)
        let matrix = c.matrix().filter(|_| (c.at_ns - c.matrix_ns).abs() < 100_000_000).map(|m| {
            let mut rows = [[0.0; 4]; 3];
            for (i, v) in m.iter().enumerate() {
                rows[i / 4][i % 4] = f64::from(*v);
            }
            rows
        });
        let rows = match matrix.filter(orthonormal) {
            Some(r) => r,
            None => match rows_of(c.eye, c.target) {
                Some(r) => r,
                None => return self.proj,
            },
        };
        self.proj = Projection { have: true, rows, tan_half: (c.fov * 0.5).tan(), aspect: self.aspect };
        self.proj
    }
}

impl Services {
    /// Whether any mod holds the game still.
    #[must_use]
    pub fn pause_held(&self) -> bool {
        self.camera.borrow().pauses.len() > 0
    }

    /// The picture's ratio, as the renderer draws it (16:9 until told).
    pub fn set_picture_aspect(&self, aspect: f64) {
        if aspect.is_finite() && aspect > 0.0 {
            self.camera.borrow_mut().aspect = aspect;
        }
    }

    /// A world point through this frame's view (read once a frame); `None` while there is no gameplay view.
    #[must_use]
    pub fn project(&self, world: [f64; 3]) -> Option<Projected> {
        let pv = self.camera.borrow_mut().projection(self.frame_no());
        if !pv.have {
            return None;
        }
        let mut v = [0.0; 3];
        for (r, out) in v.iter_mut().enumerate() {
            let row = pv.rows[r];
            *out = row[0] * world[0] + row[1] * world[1] + row[2] * world[2] + row[3];
        }
        let depth = -v[2];
        let in_front = depth > PROJECT_NEAR;
        let d = if in_front { depth } else { PROJECT_NEAR };
        let (u, w) = (v[0] / (d * pv.tan_half), v[1] / (d * pv.tan_half));
        let (fx, fy) = (0.5 + u / (2.0 * pv.aspect), 0.5 - w * 0.5);
        let vh = if pv.aspect >= 16.0 / 9.0 { 1080.0 } else { 1920.0 / pv.aspect };
        let vw = vh * pv.aspect;
        Some(Projected {
            fx,
            fy,
            x: fx * vw,
            y: fy * vh,
            depth,
            distance: (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]).sqrt(),
            px_per_metre: vh / (2.0 * d * pv.tan_half),
            in_front,
            on_screen: in_front && (0.0..=1.0).contains(&fx) && (0.0..=1.0).contains(&fy),
        })
    }

    /// `game.pause`.
    pub(crate) fn game_pause(&self, cx: &CallCx<'_>) -> ApiResult<Handle> {
        let main = cx.main()?;
        let mode = self.game_mode();
        if mode != GameMode::Play && mode != GameMode::Paused {
            let when = match mode {
                GameMode::Loading => "while a map loads",
                GameMode::Movie => "in a movie",
                _ => "on the title screen",
            };
            return Err(ApiError::context(format!("the game is held still in play (or while paused), not {when}")));
        }
        let id = cx.mod_id.clone();
        let h = {
            let mut c = self.camera.borrow_mut();
            let first = c.pauses.len() == 0;
            let Some(h) = c.pauses.insert(&id, LiveKey::default()) else {
                return Err(ApiError::limit(format!(
                    "{HOLDS_MAX} pauses are held at once, all mods together: release one first"
                )));
            };
            // (the first: the game asked; the others count on it)
            if first && !oot::pause::hold(main, true) {
                c.pauses.remove(&id, h);
                return Err(ApiError::context(
                    "the game cannot be held still now (its pause manager is not there yet)",
                ));
            }
            h
        };
        let owner = id.clone();
        let key = self.live_add(main, &id, "a pause (game.pause)".into(), move |s, main| {
            s.pause_give(main, &owner, h);
        });
        if let Some(k) = self.camera.borrow_mut().pauses.get_mut(cx.mod_id, h) {
            *k = key;
        }
        Ok(h)
    }

    fn pause_give(&self, main: &MainThread, id: &ModId, h: Handle) -> Option<LiveKey> {
        let mut c = self.camera.borrow_mut();
        let key = c.pauses.remove(id, h)?;
        if c.pauses.len() == 0 && !oot::pause::hold(main, false) {
            host_sys::log::warn("mods: the game's pause could not be released (not the game's thread)");
        }
        Some(key)
    }

    /// The game's HUD hidden for a mod (`hideGameHud`): the hide's handle, to give back with [`Services::hud_show`].
    pub fn hud_hide(&self, main: &MainThread, id: &ModId) -> ApiResult<Handle> {
        let mut c = self.camera.borrow_mut();
        let first = c.hides.len() == 0;
        let Some(h) = c.hides.insert(id, LiveKey::default()) else {
            return Err(ApiError::limit(format!(
                "{HOLDS_MAX} hides are held at once, all mods together: release one first"
            )));
        };
        if first && !oot::pause::hud_hide(main, true) {
            c.hides.remove(id, h);
            return Err(ApiError::context("the game's HUD cannot be hidden now (its 2D layer is not there yet)"));
        }
        drop(c);
        let owner = id.clone();
        let key = self.live_add(main, id, "the game's HUD hidden".into(), move |s, main| {
            s.hud_give(main, &owner, h);
        });
        if let Some(k) = self.camera.borrow_mut().hides.get_mut(id, h) {
            *k = key;
        }
        Ok(h)
    }

    /// A hide given back.
    pub fn hud_show(&self, main: &MainThread, id: &ModId, h: Handle) {
        if let Some(key) = self.hud_give(main, id, h) {
            self.live_end(key);
        }
    }

    fn hud_give(&self, main: &MainThread, id: &ModId, h: Handle) -> Option<LiveKey> {
        let mut c = self.camera.borrow_mut();
        let key = c.hides.remove(id, h)?;
        if c.hides.len() == 0 && !oot::pause::hud_hide(main, false) {
            host_sys::log::warn("mods: the game's HUD could not be shown again (not the game's thread)");
        }
        Some(key)
    }

    /// Whether the game's HUD can be hidden in this build.
    #[must_use]
    pub fn hud_hidable(&self) -> bool {
        oot::state::features() & oot::state::field::MODE != 0 && oot::pause::features() & oot::pause::feature::HUD != 0
    }

    /// Whether the game shows its HUD now (not in a cutscene; shown when it cannot be read).
    #[must_use]
    pub fn hud_shown(&self) -> bool {
        if oot::state::read().is_some_and(|s| s.mode == oot::state::Mode::Movie) {
            return false;
        }
        oot::pause::hud_shown().unwrap_or(true)
    }

    /// The game's HUD kept hidden while a mod hides it (each frame, in the input step).
    pub(crate) fn hud_step(&self, main: &MainThread) {
        if self.camera.borrow().hides.len() > 0 {
            oot::pause::hud_frame(main);
        }
    }

    fn override_release(&self, main: &MainThread, id: &ModId, h: Handle) -> Option<LiveKey> {
        let mut c = self.camera.borrow_mut();
        let o = c.over.remove(id, h)?;
        c.publish();
        drop(c);
        self.claims.borrow_mut().release(main, id.as_str(), "camera");
        Some(o.key)
    }
}

impl CameraApi for Services {
    fn state(&self, _cx: &mut CallCx<'_>) -> ApiResult<Option<CameraState>> {
        let mut c = self.camera.borrow_mut();
        let Some(v) = c.read_view() else { return Ok(None) };
        let over = c.over.iter().next().map(|(_, _, o)| o.fov);
        // (with an override that sets a field of view, it is that; null while none was seen)
        let fov = match over {
            Some(f) if f > 0.0 => Some(f),
            _ => v.fov.map(f64::to_degrees),
        };
        Ok(Some(CameraState {
            frame: self.frame_no(),
            position: v3(v.eye),
            target: v3(v.target),
            fov,
            overridden: over.is_some(),
        }))
    }

    fn r#override(&self, cx: &mut CallCx<'_>, rig: &CameraRig) -> ApiResult<Handle> {
        let main = cx.main()?;
        if let Some(f) = rig.fov
            && !(5.0..=140.0).contains(&f)
        {
            return Err(ApiError::argument(format!("the rig's fov is from 5 to 140 degrees, given {f}")));
        }
        let id = cx.mod_id.clone();
        let v = {
            let mut c = self.camera.borrow_mut();
            if c.over.count_of(&id) > 0 {
                return Err(ApiError::context("the mod overrides the camera already: release that override first"));
            }
            c.read_view().ok_or_else(|| {
                ApiError::context(
                    "there is no gameplay camera now (the title screen, a map loading): override it in play",
                )
            })?
        };
        self.claims.borrow_mut().take(main, id.as_str(), "camera")?;
        let h = {
            let mut c = self.camera.borrow_mut();
            let h = c.over.insert(
                &id,
                Override { eye: v.eye, target: v.target, fov: rig.fov.unwrap_or(0.0), key: LiveKey::default() },
            );
            c.publish();
            h
        };
        let Some(h) = h else {
            // (another mod's override holds the one slot: the claim said so already; this is a bug)
            self.claims.borrow_mut().release(main, id.as_str(), "camera");
            return Err(ApiError::new(ErrorClass::Claim, "the claim \"camera\" is another mod's"));
        };
        let owner = id.clone();
        let key = self.live_add(main, &id, "a camera override".into(), move |s, main| {
            s.override_release(main, &owner, h);
        });
        if let Some(o) = self.camera.borrow_mut().over.get_mut(&id, h) {
            o.key = key;
        }
        Ok(h)
    }
}

impl CameraOverrideApi for Services {
    fn set_position(&self, cx: &mut CallCx<'_>, this: Handle, position: &Vec3) -> ApiResult<()> {
        let mut c = self.camera.borrow_mut();
        let o = c.over.get_mut(cx.mod_id, this).ok_or_else(|| ApiError::stale("override"))?;
        if far_off(position) {
            return Err(ApiError::argument(format!(
                "the position is more than {CAMERA_FAR:.0} m from the world's origin"
            )));
        }
        if distance(o.target, position) < 0.01 {
            return Err(ApiError::argument(
                "the position is on the target (less than 0.01 m from it): move the target first",
            ));
        }
        o.eye = [position.x, position.y, position.z];
        c.publish();
        Ok(())
    }

    fn set_target(&self, cx: &mut CallCx<'_>, this: Handle, target: &Vec3) -> ApiResult<()> {
        let mut c = self.camera.borrow_mut();
        let o = c.over.get_mut(cx.mod_id, this).ok_or_else(|| ApiError::stale("override"))?;
        if far_off(target) {
            return Err(ApiError::argument(format!(
                "the target is more than {CAMERA_FAR:.0} m from the world's origin"
            )));
        }
        let d = distance(o.eye, target);
        if d < 0.01 {
            return Err(ApiError::argument(format!("the target is {d} m from the eye: at least 0.01 m")));
        }
        o.target = [target.x, target.y, target.z];
        c.publish();
        Ok(())
    }

    fn set_fov(&self, cx: &mut CallCx<'_>, this: Handle, fov: f64) -> ApiResult<()> {
        let mut c = self.camera.borrow_mut();
        let o = c.over.get_mut(cx.mod_id, this).ok_or_else(|| ApiError::stale("override"))?;
        if !(5.0..=140.0).contains(&fov) {
            return Err(ApiError::argument(format!("fov is from 5 to 140 degrees, given {fov}")));
        }
        o.fov = fov;
        c.publish();
        Ok(())
    }

    fn release(&self, cx: &mut CallCx<'_>, this: Handle) -> ApiResult<()> {
        let main = cx.main()?;
        if let Some(key) = self.override_release(main, cx.mod_id, this) {
            self.live_end(key);
        }
        Ok(())
    }
}

impl GamePauseApi for Services {
    fn release(&self, cx: &mut CallCx<'_>, this: Handle) -> ApiResult<()> {
        let main = cx.main()?;
        if let Some(key) = self.pause_give(main, cx.mod_id, this) {
            self.live_end(key);
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_view_from_behind_looks_along_minus_back() {
        let rows = rows_of([0.0, 0.0, 10.0], [0.0, 0.0, 0.0]).unwrap();
        assert!(orthonormal(&rows));
        // (the target is 10 m ahead: depth 10)
        let v2 = rows[2][2] * 0.0 + rows[2][3];
        assert!((-v2 - 10.0).abs() < 1e-9);
        assert!(rows_of([0.0, 10.0, 0.0], [0.0, 0.0, 0.0]).is_none(), "straight down");
    }
}
