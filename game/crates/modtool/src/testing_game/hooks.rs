//! The fake game's part of the test runner (`script::testing::TestHooks`): its JavaScript (`fake.js`, the members a
//! test's `game` has on the fake game), and the calls that JavaScript makes (`native.fake(op, args)`), each over the
//! game ([`Game`]) and, while a test's code runs, the services.

use std::cell::RefCell;
use std::rc::Rc;

use api::ModId;
use api::services::Services;
use api::services::ui::UiEvent;
use game_sites::MainThread;
use serde_json::{Value as J, json};

use super::session::Game;
use super::world::{ActorSpec, FlagValue, Mode, World};

/// The fake game's JavaScript: one function expression of the runner's `native` (runner.js's fake mode).
const FAKE_JS: &str = include_str!("fake.js");

/// The fake game's hooks of one test.
pub struct FakeHooks {
    game: Rc<RefCell<Game>>,
    only: usize,
}

impl FakeHooks {
    /// The hooks of the game, running its test numbered `only`.
    pub fn new(game: Rc<RefCell<Game>>, only: usize) -> Self {
        Self { game, only }
    }
}

impl script::testing::TestHooks for FakeHooks {
    fn fake_source(&self) -> Option<&str> {
        Some(FAKE_JS)
    }

    fn fake_call(
        &self,
        services: Option<&Services>,
        main: Option<&MainThread>,
        op: &str,
        args: &str,
    ) -> Result<String, String> {
        let args: J = serde_json::from_str(args).map_err(|e| format!("game.{op}: its arguments: {e}"))?;
        let mut g = self.game.borrow_mut();
        let out = call(&mut g, services, main, op, &args)?;
        Ok(out.to_string())
    }

    fn only(&self) -> Option<usize> {
        Some(self.only)
    }
}

fn str_of<'a>(v: &'a J, what: &str) -> Result<&'a str, String> {
    v.as_str().ok_or_else(|| format!("{what} is a string"))
}

fn names(v: &J) -> Vec<String> {
    v.as_array().map(|a| a.iter().filter_map(|x| x.as_str().map(str::to_owned)).collect()).unwrap_or_default()
}

fn f32_of(v: Option<&J>, or: f32) -> f32 {
    v.and_then(J::as_f64).map_or(or, |f| f as f32)
}

/// A lift state by the schema's name (`LiftState`).
fn lift_of(name: &str) -> Option<oot::actors::Lift> {
    use oot::actors::Lift as L;
    Some(match name {
        "free" => L::Free,
        "lifting" => L::Lifting,
        "carried" => L::Carried,
        "thrown" => L::Thrown,
        "fell" => L::Fell,
        "puttingDown" => L::PuttingDown,
        "putDown" => L::PutDown,
        "puttingAway" => L::PuttingAway,
        "putAway" => L::PutAway,
        _ => return None,
    })
}

/// An item reason by the schema's name (`ItemReason`).
fn item_reason(name: &str) -> Option<oot::items::Reason> {
    use oot::items::Reason as R;
    Some(match name {
        "pickedUp" => R::PickedUp,
        "bought" => R::Bought,
        "sold" => R::Sold,
        "borrowed" => R::Borrowed,
        "used" => R::Used,
        "putBack" => R::PutBack,
        "broke" => R::Broke,
        "event" => R::Event,
        "script" => R::Script,
        "sequence" => R::Sequence,
        "museumTrade" => R::MuseumTrade,
        "museumReturn" => R::MuseumReturn,
        _ => return None,
    })
}

/// One call of the fake game's.
fn call(g: &mut Game, services: Option<&Services>, main: Option<&MainThread>, op: &str, a: &J) -> Result<J, String> {
    let started = matches!(g.started, Some(Ok(())));
    match op {
        "frame" => Ok(json!(g.world.frame)),
        "info" => {
            let manifest = std::fs::read(g.root.join("mod.json"))
                .ok()
                .and_then(|b| serde_json::from_slice::<J>(&b).ok())
                .unwrap_or(J::Null);
            Ok(json!({ "id": g.id, "modDir": g.root.to_string_lossy(), "manifest": manifest }))
        }
        "status" => Ok(json!({
            "started": g.started.is_some(),
            "error": g.started.as_ref().and_then(|s| s.as_ref().err()),
            "stopped": g.stopped,
        })),
        // (the game starts its mod at its next step, whatever asked)
        "start" => Ok(J::Null),
        "stop" => {
            g.stop_wanted = true;
            Ok(J::Null)
        }
        "dt" => {
            g.dt = match a.as_f64() {
                None => None,
                Some(dt) if dt.is_finite() && (0.0..=3600.0).contains(&dt) => Some(dt),
                Some(dt) => return Err(format!("frames(n, {{ dt }}): dt is seconds, 0 to 3600, not {dt}")),
            };
            Ok(J::Null)
        }
        "dev" => {
            g.dev = a.as_bool().unwrap_or(false);
            if let Some(s) = services {
                s.set_dev_mode(g.dev);
            }
            Ok(J::Null)
        }
        "enterMap" => {
            let map = str_of(&a["map"], "enterMap(map): the map")?;
            g.world.set_map(map);
            g.world.set_child(a["age"].as_str() != Some("adult"));
            g.world.set_hours(a["timeOfDay"].as_f64().unwrap_or(12.0));
            g.world.set_mode(Mode::Play);
            g.world.set_link(true);
            Ok(J::Null)
        }
        "toTitle" => {
            g.world.set_mode(Mode::Title);
            g.world.set_link(false);
            Ok(J::Null)
        }
        "setState" => {
            if let Some(m) = a.get("map") {
                g.world.set_map(m.as_str().unwrap_or(""));
            }
            if let Some(age) = a.get("age").and_then(J::as_str) {
                g.world.set_child(age != "adult");
            }
            if let Some(h) = a.get("timeOfDay").and_then(J::as_f64) {
                g.world.set_hours(h);
            }
            if let Some(m) = a.get("mode").and_then(J::as_str) {
                let mode = Mode::by_name(m).ok_or_else(|| format!("setState: \"{m}\" is no mode of GameState"))?;
                g.world.set_mode(mode);
            }
            Ok(J::Null)
        }
        "setPlayer" => {
            if a.is_null() {
                g.world.set_link(false);
                return Ok(J::Null);
            }
            g.world.set_link(true);
            if let Some(p) = a.get("position") {
                let was = g.world.position();
                g.world.set_position([
                    f32_of(p.get("x"), was[0]),
                    f32_of(p.get("y"), was[1]),
                    f32_of(p.get("z"), was[2]),
                ]);
            }
            for (key, flag) in [
                ("life", World::LIFE),
                ("maxLife", World::MAX_LIFE),
                ("rupees", World::RUPEES),
                ("maxRupees", World::MAX_RUPEES),
            ] {
                if let Some(n) = a.get(key).and_then(J::as_f64) {
                    g.world.set_number(flag, n as i64);
                }
            }
            Ok(J::Null)
        }
        "setFlag" => {
            let name = str_of(&a["name"], "setFlag(name, value): the name")?;
            let v = &a["value"];
            let value = match v {
                J::Bool(b) => FlagValue::Bool(*b),
                J::String(s) => FlagValue::Text(s.clone()),
                J::Number(n) if n.as_i64().is_some_and(|i| i32::try_from(i).is_ok()) => {
                    FlagValue::Int(n.as_i64().and_then(|i| i32::try_from(i).ok()).unwrap_or(0))
                }
                J::Number(n) => FlagValue::Float(n.as_f64().unwrap_or(0.0) as f32),
                _ => return Err(format!("setFlag(\"{name}\", value): a boolean, a number or a string")),
            };
            if !g.world.set_flag(name, &value) {
                return Err(format!(
                    "setFlag(\"{name}\"): the fake game holds {} flags of a kind",
                    super::world::FLAGS
                ));
            }
            Ok(J::Null)
        }
        "flag" => {
            let name = str_of(a, "flag(name): the name")?;
            Ok(match g.world.flag(name) {
                None => J::Null,
                Some(FlagValue::Bool(b)) => json!(b),
                Some(FlagValue::Int(n)) => json!(n),
                Some(FlagValue::Float(f)) => json!(f),
                Some(FlagValue::Text(t)) => json!(t),
            })
        }
        "revoke" | "grant" => {
            let on = op == "grant";
            for p in names(a) {
                if on {
                    g.grants.insert(p.clone());
                } else {
                    g.grants.remove(&p);
                }
                if started && let Some(s) = services {
                    // (as the player switches it in the Mods tab: applied at the next frame, permissions.changed told)
                    let _ = s.perms.borrow_mut().switch(&g.id, &p, on, false);
                }
            }
            Ok(J::Null)
        }
        "granted" => Ok(json!(g.grants.iter().collect::<Vec<_>>())),
        "setSetting" => {
            let id = str_of(&a["id"], "setSetting(id, value): the id")?;
            let value = a["value"].to_string();
            match (started, services) {
                (true, Some(s)) => {
                    let m = s.manifest(&g.id).ok_or("setSetting: the mod has no manifest")?;
                    let ok = s.settings.borrow_mut().player_set(
                        &mut s.storage.borrow_mut(),
                        &g.id,
                        &m,
                        id,
                        Some(value.as_str()),
                        true,
                    );
                    if !ok {
                        return Err(format!("setSetting(\"{id}\", {value}): not one of the setting's values"));
                    }
                }
                _ => g.settings_waiting.push((id.to_owned(), value)),
            }
            Ok(J::Null)
        }
        "setting" => {
            let id = str_of(a, "setting(id): the id")?;
            let (Some(s), Some(main)) = (services, main) else { return Ok(J::Null) };
            let Some(m) = s.manifest(&g.id) else {
                return Err("setting(): the mod has not started".into());
            };
            let text = s
                .settings
                .borrow()
                .get(main, &s.storage.borrow(), &g.id, &m, id)
                .map_err(|e| format!("setting(\"{id}\"): {}", e.message))?;
            serde_json::from_str(&text).map_err(|e| e.to_string())
        }
        "uiBatches" => {
            let id = g.id.clone();
            let out: Vec<J> =
                super::ui::take_batches().into_iter().filter(|(m, _)| *m == id).map(|(_, t)| J::String(t)).collect();
            Ok(J::Array(out))
        }
        "uiPost" => {
            let serial = g
                .renderer
                .last()
                .and_then(|s| s.mods.iter().find(|m| &*m.id == g.id.as_str()).map(|m| m.serial))
                .ok_or("the mod's UI is not shown (no snapshot names it yet: step a frame first)")?;
            let num = |k: &str| a.get(k).and_then(J::as_f64).unwrap_or(0.0);
            let byte = |k: &str| a.get(k).and_then(J::as_u64).and_then(|n| u8::try_from(n).ok()).unwrap_or(0);
            g.renderer.post(UiEvent {
                mod_serial: serial,
                node: a.get("node").and_then(J::as_u64).and_then(|n| u32::try_from(n).ok()).unwrap_or(0),
                kind: byte("kind"),
                value_kind: byte("valueKind"),
                a: num("a"),
                b: num("b"),
                text: a.get("text").and_then(J::as_str).map(str::to_owned),
            });
            Ok(J::Null)
        }
        "setActor" => {
            let key = str_of(&a["key"], "setActor(key, actor): the key")?;
            let s = &a["spec"];
            let text = |k: &str| s.get(k).and_then(J::as_str).map(str::to_owned);
            let life = |k: &str| {
                s.get(k).map(|v| v.as_f64().map(|n| n.clamp(f64::from(i32::MIN), f64::from(i32::MAX)) as i32))
            };
            let vec3 = |k: &str| {
                s.get(k)
                    .filter(|v| v.is_object())
                    .map(|v| [f32_of(v.get("x"), 0.0), f32_of(v.get("y"), 0.0), f32_of(v.get("z"), 0.0)])
            };
            let rotation = s.get("rotation").filter(|v| v.is_object()).map(|v| {
                let n = |k: &str| v.get(k).and_then(J::as_f64).unwrap_or(0.0);
                [n("yaw"), n("pitch"), n("roll")]
            });
            let visible = s.get("visible").map(J::as_bool);
            let movable = s.get("movable").and_then(J::as_bool);
            let lift = match s.get("lift").and_then(J::as_str) {
                None => None,
                Some(name) => Some(lift_of(name).ok_or_else(|| format!("setActor: \"{name}\" is no lift state"))?),
            };
            let spec = ActorSpec {
                visible,
                movable,
                type_name: text("type"),
                file: text("file"),
                life: life("life"),
                max_life: life("maxLife"),
                position: vec3("position"),
                rotation,
                scale: vec3("scale"),
                body: s.get("body").and_then(J::as_bool),
                velocity: vec3("velocity"),
                lift,
                thrown_velocity: vec3("thrownVelocity"),
            };
            g.world.set_actor(key, &spec);
            Ok(J::Null)
        }
        "actorWrites" => Ok(J::Array(g.world.actor_writes.clone())),
        "content" => Ok(g.content.clone().unwrap_or(J::Null)),
        "netServer" => {
            let origin = str_of(&a["origin"], "net.server(origin): the server's origin")?;
            g.net.server(origin, a["local"].as_bool().unwrap_or(false));
            Ok(J::Null)
        }
        "netTake" => Ok(g.net.take()),
        "gfxShapes" => Ok(services.map_or(J::Array(Vec::new()), |s| s.world_shapes_of(&ModId::new(g.id.as_str())))),
        "gfxItems" => Ok(g.drawn.items()),
        "netPush" => super::net::Net::push(a).map(|()| J::Null),
        "grants" => {
            let grants = services.map(|s| s.grants_of(g.id.as_str())).unwrap_or_default();
            let state = |c| match c {
                'g' => "given",
                's' => "saved",
                _ => "queued",
            };
            let list = grants.into_iter().map(|(item, count, key, c)| {
                let key = if key.is_empty() { J::Null } else { J::String(key) };
                json!({ "item": item, "count": count, "key": key, "state": state(c) })
            });
            Ok(J::Array(list.collect()))
        }
        "checkPlace" => {
            let id = str_of(&a["id"], "checkPlace(id): the placement id")?;
            let n = u64::from_str_radix(id, 16)
                .ok()
                .filter(|_| id.len() == 16 && id.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)))
                .ok_or("checkPlace(id): the placement id as 16 lower-case hex digits")?;
            if !g.world.check_place(n, a["resets"].as_bool().unwrap_or(false)) {
                return Err("checkPlace: the fake game holds 256 checked places".into());
            }
            Ok(J::Null)
        }
        "takeItem" | "setHeld" => {
            let item = str_of(&a["item"], "takeItem(item): the item's name")?;
            if !oot::items::name_ok(item) {
                return Err(format!("{op}(item): \"{item}\" is no item name (1 to 63 of A-Z, a-z, 0-9, _)"));
            }
            let count = a["count"].as_i64().unwrap_or(1);
            if op == "setHeld" {
                let count = i32::try_from(count).ok().filter(|c| (0..=999).contains(c));
                World::set_held(item, count.ok_or("setHeld(item, count): count is a whole number of 0 to 999")?);
                return Ok(J::Null);
            }
            let count = i32::try_from(count)
                .ok()
                .filter(|c| (1..=999).contains(c))
                .ok_or("takeItem(item, count): count is a whole number of 1 or more")?;
            let reason = item_reason(a["reason"].as_str().unwrap_or("pickedUp"))
                .ok_or("takeItem(item, count, reason): no such item reason")?;
            g.world.take_item(item, count, reason);
            Ok(J::Null)
        }
        "removeActor" => {
            let key = str_of(a, "removeActor(key): the key")?;
            if !g.world.remove_actor(key) {
                return Err(format!("removeActor: no actor {key:?} (setActor first)"));
            }
            Ok(J::Null)
        }
        "damage" => {
            let target = a.get("target").and_then(J::as_str).unwrap_or("Player");
            let hit = a
                .get("hit")
                .and_then(J::as_i64)
                .filter(|&h| h >= 0)
                .ok_or("damage: hit is a whole number of quarter hearts from 0")?;
            let hit = i32::try_from(hit).unwrap_or(i32::MAX);
            if target == "Player" {
                let old =
                    g.world.number(World::LIFE).ok_or("damage: there is no Link (enterMap or setPlayer first)")?;
                let life = (old - i64::from(hit)).max(0);
                g.world.set_number(World::LIFE, life);
                return Ok(json!({ "life": life, "hit": old - life }));
            }
            let old = g
                .world
                .actor_life(target)
                .ok_or_else(|| format!("damage: no actor {target:?} with a life (setActor first)"))?;
            let life = old.saturating_sub(hit).max(0);
            g.world.set_actor(target, &ActorSpec { life: Some(Some(life)), ..ActorSpec::default() });
            Ok(json!({ "life": life, "hit": old - life }))
        }
        "removeFeature" => {
            for f in names(a) {
                if !api::bindings::Feature::ALL.iter().any(|k| k.name() == f) {
                    return Err(format!("removeFeature: \"{f}\" is not a feature of this API"));
                }
                if !g.removed.contains(&f) {
                    g.removed.push(f);
                }
            }
            if let Some(s) = services {
                s.set_removed_features(g.removed.clone());
            }
            Ok(J::Null)
        }
        "setPad" => {
            g.input.set_pad(a);
            Ok(J::Null)
        }
        "holdKey" | "releaseKey" => {
            let key = str_of(a, "holdKey(name): the key's name")?;
            if host_sys::input::key_vk(key).is_none() {
                return Err(format!(
                    "{op}: \"{key}\" is no key's name (a Keybind's: \"F6\", \"A\", \"Num1\", \"Space\")"
                ));
            }
            host_sys::fake::set_key(key, op == "holdKey");
            Ok(J::Null)
        }
        "movePointer" => {
            let n = |k: &str| a.get(k).and_then(J::as_f64).unwrap_or(0.0);
            host_sys::fake::set_pointer(Some((n("dx"), n("dy"))));
            Ok(J::Null)
        }
        "cameraSet" => {
            g.camera.set(a);
            g.camera.build();
            Ok(J::Null)
        }
        "cameraView" => Ok(g.camera.view()),
        "gameReads" => Ok(g.input.game_reads()),
        "presses" => Ok(J::Array(g.input.presses.clone())),
        "rumbles" => Ok(J::Array(g.input.rumbles.clone())),
        "storedData" => {
            // (what the mod's store holds now; a save slot's committed data needs the game's saves, not faked yet)
            let scope = match a["scope"].as_str() {
                Some("global") => api::storage::Scope::Global,
                Some("profile") => api::storage::Scope::Profile,
                Some("save") => api::storage::Scope::Save,
                _ => return Err("storedData(scope): \"global\", \"profile\" or \"save\"".into()),
            };
            if !a["slot"].is_null() {
                return Err("storedData(scope, slot): a save slot's data is not in the fake game yet".into());
            }
            let (Some(s), Some(main)) = (services, main) else { return Ok(J::Null) };
            let st = s.storage.borrow();
            let Ok(keys) = st.keys(main, &g.id, scope) else { return Ok(J::Null) };
            let mut out = serde_json::Map::new();
            for k in keys {
                if let Ok(Some(v)) = st.get(main, &g.id, scope, &k) {
                    out.insert(k, serde_json::from_str(&v).unwrap_or(J::Null));
                }
            }
            Ok(J::Object(out))
        }
        "claims" => {
            let Some(s) = services else { return Ok(json!({})) };
            let c = s.claims.borrow();
            let held: serde_json::Map<String, J> = ["camera", "input.pad"]
                .iter()
                .filter_map(|k| c.holder(k).map(|h| ((*k).to_owned(), J::String(h.to_owned()))))
                .collect();
            Ok(J::Object(held))
        }
        "claimHeldBy" => {
            let claim = str_of(&a["claim"], "claimHeldBy(claim, mod): the claim")?;
            let (Some(s), Some(main)) = (services, main) else { return Ok(J::Null) };
            let mut c = s.claims.borrow_mut();
            match a["mod"].as_str() {
                Some(by) => c.take(main, by, claim).map_err(|e| format!("claimHeldBy: {}", e.message))?,
                None => {
                    if let Some(h) = c.holder(claim).map(str::to_owned).filter(|h| *h != g.id) {
                        c.gone(&h);
                    }
                }
            }
            Ok(J::Null)
        }
        "logs" => {
            // (the mod's whole log from its start, its faults' and its stop's lines among them)
            let lines = g.rings.lines(&ModId::new(g.id.as_str()), 0);
            Ok(J::Array(
                lines
                    .into_iter()
                    .map(|l| {
                        let level = match l.level {
                            api::services::LogLevel::Debug => "debug",
                            api::services::LogLevel::Info => "info",
                            api::services::LogLevel::Warn => "warn",
                            api::services::LogLevel::Error => "error",
                        };
                        json!({ "level": level, "text": l.text, "frame": l.frame })
                    })
                    .collect(),
            ))
        }
        _ => Err(format!("game.{op}: not in the fake game yet (Longshot.exe mod test)")),
    }
}
