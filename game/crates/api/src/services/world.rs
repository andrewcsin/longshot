//! `longshot/world` (world.c, worldstate.c, travel.c) and `player.setAge`: rays cast by the physics step, the
//! destinations and travel through the host's own map change, and the world's story state by Longshot's names.
//!
//! A ray is asked into game-core's slots and settled at a later frame's world step with its hit (or null: no world to ask,
//! or not cast in [`RAY_FRAMES`] frames). A travel or an age switch goes into the host's one queue of map changes and
//! is settled by ticket once taken (or given up after [`TRAVEL_WAIT_FRAMES`]). With nothing asked, a frame costs a
//! load.

use game_sites::MainThread;

use crate::bindings::{GameMode, Vec3, WorldApi};
use crate::call::{CallCx, ModId, Promise};
use crate::error::{ApiError, ApiResult, ErrorClass};
use crate::journal::{FlagKind, Write};
use crate::value::Json;

use super::Services;

/// Rays a mod may ask in one frame.
pub const RAYS_A_FRAME: usize = 64;
/// Frames a ray waits for a step before it settles null.
pub const RAY_FRAMES: i64 = 4;
/// Frames an ask of travel waits to be taken (30 s at 60) before it is cancelled.
pub const TRAVEL_WAIT_FRAMES: i64 = 1800;
/// Asks of travel waiting at once (all mods).
pub const TRAVELS: usize = 8;

/// One part of the world's state: a few of the game's own saved switches, by their names' hashes, and the value
/// each has when the part is on. The fake game has the same table (`lib/services.js` `WORLD_STATES`).
struct WorldState {
    name: &'static str,
    flags: &'static [(u32, bool)],
}

const STATES: [WorldState; 13] = [
    // (the two blockers of the forest's exit, off)
    WorldState { name: "openForest", flags: &[(0xe5dc_5674, false), (0xf0fd_e374, false)] },
    WorldState { name: "openDoorOfTime", flags: &[(0x727c_2cbd, true)] },
    WorldState { name: "kakarikoGate", flags: &[(0x1989_8d14, true)] },
    WorldState { name: "gerudoCard", flags: &[(0x0e62_64c7, true)] },
    WorldState { name: "ganonCastleGate", flags: &[(0x8f89_5a5c, true)] },
    WorldState { name: "trialForest", flags: &[(0x6c72_86ee, true)] },
    WorldState { name: "trialFire", flags: &[(0x5be5_ac4d, true)] },
    WorldState { name: "trialWater", flags: &[(0x0942_ae9c, true)] },
    WorldState { name: "trialShadow", flags: &[(0xba2e_06e0, true)] },
    WorldState { name: "trialSpirit", flags: &[(0xbe1b_a489, true)] },
    WorldState { name: "trialLight", flags: &[(0x444d_4c74, true)] },
    WorldState { name: "trialsCleared", flags: &[(0x36aa_dc2d, true)] },
    WorldState { name: "ganonBossKey", flags: &[(0x2fd5_9293, true)] },
];

struct Ray {
    owner: ModId,
    promise: Promise,
    slot: usize,
    frame: i64,
}

struct Travel {
    promise: Promise,
    /// `world.travel`'s or `player.setAge`'s resolver.
    settle: fn(Promise, Json),
    ticket: game_core::travel::Ticket,
    frames: i64,
}

/// The world service's state.
#[derive(Default)]
pub(crate) struct WorldService {
    rays: Vec<Ray>,
    travels: Vec<Travel>,
}

fn find_state(name: &str) -> ApiResult<&'static WorldState> {
    STATES.iter().find(|s| s.name == name).ok_or_else(|| {
        let shown: String = name.chars().take(60).collect();
        ApiError::new(
            ErrorClass::UnknownName,
            format!("{shown:?} is no part of the world's state the host knows (world.states() lists them)"),
        )
    })
}

fn travel_json(done: bool, map: Option<&str>, why: Option<&str>) -> Json {
    let v = serde_json::json!({ "done": done, "map": map, "why": why });
    Json::from_value(&v).unwrap_or_else(|_| Json::null())
}

fn ray_json(a: &game_core::rays::Answer) -> Json {
    let fin = |v: &[f32; 3]| v.iter().all(|c| c.is_finite());
    let Some(hit) = a.hit else { return Json::null() };
    if !fin(&a.position) || !a.distance.is_finite() || (hit && !fin(&a.normal)) {
        return Json::null();
    }
    let p = |v: &[f32; 3]| serde_json::json!({ "x": v[0], "y": v[1], "z": v[2] });
    let v = serde_json::json!({
        "hit": hit,
        "position": p(&a.position),
        "normal": if hit { p(&a.normal) } else { serde_json::Value::Null },
        "distance": a.distance.max(0.0),
    });
    Json::from_value(&v).unwrap_or_else(|_| Json::null())
}

impl Services {
    fn travel_queue(&self, cx: &CallCx<'_>, ticket: Option<game_core::travel::Ticket>, age: bool, promise: Promise) {
        let settle: fn(Promise, Json) =
            if age { crate::bindings::resolve::player_set_age } else { crate::bindings::resolve::world_travel };
        let mut w = self.world.borrow_mut();
        let Some(ticket) = ticket.filter(|t| t.0 > 0) else {
            settle(promise, travel_json(false, None, Some("the game has no such destination")));
            return;
        };
        if w.travels.len() >= TRAVELS {
            settle(promise, travel_json(false, None, Some("too many travels waiting")));
            return;
        }
        w.travels.push(Travel { promise, settle, ticket, frames: 0 });
        host_sys::log::info(&format!(
            "travel: {} asked for {} (ticket {})",
            cx.mod_id,
            if age { "an age switch" } else { "a map change" },
            ticket.0
        ));
    }

    /// `player.setAge`.
    pub(crate) fn travel_age(&self, cx: &CallCx<'_>, age: &str, promise: Promise) -> ApiResult<()> {
        let adult = match age {
            "adult" => true,
            "child" => false,
            other => {
                let shown: String = other.chars().take(40).collect();
                return Err(ApiError::argument(format!("an age is \"child\" or \"adult\", not {shown:?}")));
            }
        };
        self.travel_queue(cx, Some(game_core::travel::ask_age(adult)), true, promise);
        Ok(())
    }

    /// The world's frame (after `update`, before the Promises settle): the rays answered or given up, and the travels
    /// taken settled.
    pub(crate) fn world_step(&mut self, main: &MainThread) {
        let running = !self.running.get_mut().is_empty();
        let frame = self.frame_no();
        let w = self.world.get_mut();
        if !w.rays.is_empty() {
            let rays = std::mem::take(&mut w.rays);
            for r in rays {
                if let Some(a) = game_core::rays::take(main, r.slot) {
                    crate::bindings::resolve::world_ray(r.promise, ray_json(&a));
                } else if !running || frame - r.frame >= RAY_FRAMES {
                    game_core::rays::cancel(main, r.slot);
                    crate::bindings::resolve::world_ray(r.promise, Json::null());
                } else {
                    w.rays.push(r);
                }
            }
            if w.rays.is_empty() {
                game_core::rays::idle(main);
            }
        }
        let travels = std::mem::take(&mut w.travels);
        for mut t in travels {
            use game_core::travel::{Outcome, TicketState};
            match game_core::travel::ticket_state(t.ticket) {
                TicketState::Waiting => {
                    t.frames += 1;
                    if t.frames < TRAVEL_WAIT_FRAMES {
                        w.travels.push(t);
                        continue;
                    }
                    game_core::travel::cancel(t.ticket);
                    let why = "not taken: Link was not in play (a menu, an event, a load) for 30 s";
                    (t.settle)(t.promise, travel_json(false, None, Some(why)));
                }
                TicketState::Done(Outcome::Sent { map, accepted }) => {
                    let why = (!accepted).then_some("the game's event manager did not take the request");
                    (t.settle)(t.promise, travel_json(true, Some(&map), why));
                }
                TicketState::Done(Outcome::AlreadyThatAge) => {
                    (t.settle)(t.promise, travel_json(true, None, None));
                }
                TicketState::Done(Outcome::Refused(why)) => {
                    (t.settle)(t.promise, travel_json(false, None, Some(&why.to_string())));
                }
                TicketState::Gone => {
                    let why = "replaced by a later travel (a mod's, the Debug tab's or the control bridge's)";
                    (t.settle)(t.promise, travel_json(false, None, Some(why)));
                }
            }
        }
    }

    /// A stopped mod's rays let go.
    pub(crate) fn world_gone(&self, main: &MainThread, id: &ModId) {
        let mut w = self.world.borrow_mut();
        w.rays.retain(|r| {
            if &r.owner == id {
                game_core::rays::cancel(main, r.slot);
                false
            } else {
                true
            }
        });
    }
}

impl WorldApi for Services {
    fn ray(&self, cx: &mut CallCx<'_>, from: &Vec3, to: &Vec3, promise: Promise) -> ApiResult<()> {
        let main = cx.main()?;
        let frame = self.frame_no();
        let mut w = self.world.borrow_mut();
        let mine = w.rays.iter().filter(|r| &r.owner == cx.mod_id && r.frame == frame).count();
        if mine >= RAYS_A_FRAME {
            return Err(ApiError::limit(format!(
                "{mine} rays in one frame already: at most {RAYS_A_FRAME} a frame a mod"
            )));
        }
        let ask = game_core::rays::Ask {
            from: [from.x as f32, from.y as f32, from.z as f32],
            to: [to.x as f32, to.y as f32, to.z as f32],
        };
        let slot = game_core::rays::ask(main, &ask).ok_or_else(|| {
            ApiError::limit(format!(
                "the game has {} rays waiting already, every mod's together",
                game_core::rays::RAYS
            ))
        })?;
        w.rays.push(Ray { owner: cx.mod_id.clone(), promise, slot, frame });
        Ok(())
    }

    fn destinations(&self, _cx: &mut CallCx<'_>) -> ApiResult<Json> {
        let list: Vec<serde_json::Value> = (0..)
            .map_while(game_core::travel::destination_maps)
            .map(|(child, adult)| serde_json::json!({ "child": child, "adult": adult }))
            .collect();
        Json::from_value(&serde_json::Value::Array(list))
    }

    fn travel(&self, cx: &mut CallCx<'_>, map: &str, promise: Promise) -> ApiResult<()> {
        let index = (0..)
            .map_while(|i| game_core::travel::destination_maps(i).map(|m| (i, m)))
            .find(|(_, (c, a))| *c == Some(map) || *a == Some(map));
        let Some((i, _)) = index else {
            let shown: String = map.chars().take(80).collect();
            return Err(ApiError::new(
                ErrorClass::UnknownName,
                format!("{shown:?} is no destination's map (world.destinations() lists them)"),
            ));
        };
        self.travel_queue(cx, game_core::travel::ask_teleport(i), false, promise);
        Ok(())
    }

    fn states(&self, _cx: &mut CallCx<'_>) -> ApiResult<Vec<String>> {
        Ok(STATES.iter().map(|s| s.name.to_owned()).collect())
    }

    fn state(&self, _cx: &mut CallCx<'_>, name: &str) -> ApiResult<Option<bool>> {
        let s = find_state(name)?;
        let Some(mgr) = game_core::flags::GameData::current() else { return Ok(None) };
        let mut on = true;
        for (h, want) in s.flags {
            let Some(v) = mgr.bool(*h) else { return Ok(None) };
            on &= v == *want;
        }
        Ok(Some(on))
    }

    fn set_state(&self, cx: &mut CallCx<'_>, name: &str, value: bool) -> ApiResult<bool> {
        let main = cx.main()?;
        let s = find_state(name)?;
        let Some(mgr) = game_core::flags::GameData::current() else { return Ok(false) };
        if self.game_mode() != GameMode::Play || game_core::state::loading(mgr) == Some(true) {
            return Ok(false);
        }
        for (h, _) in s.flags {
            if mgr.bool(*h).is_none() {
                host_sys::log::warn(&format!("world: {}: the game has no flag {h:08x}: {} not set", cx.mod_id, s.name));
                return Ok(false);
            }
        }
        for (h, on) in s.flags {
            let was = mgr.bool(*h).unwrap_or(false);
            let to = if value { *on } else { !*on };
            if mgr.set_bool_queued(&mut game_core::call::OwnThread, *h, to).is_ok() {
                self.journal.borrow_mut().write(
                    main,
                    cx.mod_id,
                    Write::Flag {
                        hash: *h,
                        kind: FlagKind::Bool,
                        name: s.name.to_owned(),
                        before: i64::from(was),
                        after: i64::from(to),
                    },
                );
            }
        }
        host_sys::log::info(&format!("world: {} set {} {}", cx.mod_id, s.name, if value { "on" } else { "off" }));
        Ok(true)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_states_are_named_once_and_travel_answers_are_records() {
        let mut names: Vec<_> = STATES.iter().map(|s| s.name).collect();
        names.sort_unstable();
        names.dedup();
        assert_eq!(names.len(), STATES.len());
        assert!(find_state("trialFire").is_ok());
        assert_eq!(find_state("nope").err().map(|e| e.class), Some(ErrorClass::UnknownName));
        assert_eq!(travel_json(false, None, Some("x")).as_str(), r#"{"done":false,"map":null,"why":"x"}"#);
    }

    #[test]
    fn a_ray_with_no_world_settles_null() {
        assert_eq!(ray_json(&game_core::rays::Answer::default()).as_str(), "null");
    }
}
