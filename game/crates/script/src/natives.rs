//! The native parts of the JavaScript Longshot ships (`longshot/ui`'s, the together source's, `longshot/behaviour`'s):
//! the members of the `native` object each source is called with.
//!
//! The services' members are a table of [`NativeSpec`]s, each a function over the game's set of services
//! (`api::services::Services`, reached only on the main thread: in a worker's runtime they refuse), its arguments
//! converted as any API call's. [`NATIVES`] is the game's table, the members whose service side the API has:
//!
//! - the together source's `running(id)`, `claimant(claim)` and `claims()`;
//! - the UI's `project(x, y, z)` (`state.read`), and `hideGameHud()` (`camera.write`), whose result is a function that
//!   shows the HUD again once (through `showGameHud`).
//!
//! The engine defines its own: the together source's `context`, `self`, `onDeliver` (how the host delivers what
//! arrives), `checkPermission`, `caller` and `callerHas` (no mod calls another's exports in this build: `mod:` imports
//! are refused, so a call never has a caller), and the workers' members (crate::worker); the UI's `settings`
//! (`longshot/settings`' `get`, `set` and `onChange` over its `changed` event) and `actorRef` (an actor's handle object
//! as `[id, generation]`).
//!
//! Not given yet, as the API has no service side for them: the UI's `commit`, `onEvents` and `requestFlush` (the UI
//! tree), the together source's `load`, `call`, `listen`, `emit`, `regAdd`, `regRemove`, `regList`, `regWatch` (exports,
//! events and registries between mods), `inspect`, `logs`, `restart`, `setEnabled`, `reload` (the inspector and the
//! loader's switches) and `net*` and `ipc*`. The sources say so where they test for a member, or fail at the call.

use api::call::{CallCx, ModId};
use api::error::{ApiError, ApiResult};
use api::services::Services;
use api::{Context as Place, ErrorClass, Value};

use crate::bind::{self, values};
use crate::qjs::sys::JS_PROP_ENUMERABLE;
use crate::qjs::{JsResult, Val};
use crate::runtime::ModState;

/// Which source's `native` a member is on.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum NativeGroup {
    /// `longshot/ui` and its jsx-runtime (`game/modapi/ui/runtime.js`).
    Ui,
    /// `longshot/mods`, `/net`, `/ipc`, `/worker` (`game/modapi/together/runtime.js`).
    Together,
    /// `longshot/behaviour` (`game/modapi/behaviour/runtime.js`).
    Behaviour,
}

impl NativeGroup {
    fn name(self) -> &'static str {
        match self {
            NativeGroup::Ui => "ui",
            NativeGroup::Together => "together",
            NativeGroup::Behaviour => "behaviour",
        }
    }
}

/// One native member a service gives.
#[derive(Clone, Copy)]
pub struct NativeSpec {
    /// The source it is for.
    pub group: NativeGroup,
    /// Its name on `native` ("commit").
    pub name: &'static str,
    /// Its `length`.
    pub length: i32,
    /// The call, over the game's services: its arguments converted as an API call's (plain values: no structured or
    /// record argument), its result made the script's.
    pub call: fn(&Services, &mut CallCx<'_>, &[Value]) -> ApiResult<Value>,
    /// When set, the call's result is not given to the script: a function is, which calls that native member of
    /// the same group once with the result (`hideGameHud` gives the function that shows the HUD again).
    pub undo: Option<&'static str>,
}

/// The game's native members: the ones whose service side the API has (the module's documentation lists the rest).
pub static NATIVES: &[NativeSpec] = &[
    NativeSpec { group: NativeGroup::Together, name: "running", length: 1, call: running, undo: None },
    NativeSpec { group: NativeGroup::Together, name: "claimant", length: 1, call: claimant, undo: None },
    NativeSpec { group: NativeGroup::Together, name: "claims", length: 0, call: claims, undo: None },
    NativeSpec { group: NativeGroup::Ui, name: "project", length: 3, call: project, undo: None },
    NativeSpec { group: NativeGroup::Ui, name: "hideGameHud", length: 0, call: hide_game_hud, undo: Some("showGameHud") },
    NativeSpec { group: NativeGroup::Ui, name: "showGameHud", length: 1, call: show_game_hud, undo: None },
    NativeSpec { group: NativeGroup::Behaviour, name: "attached", length: 0, call: attached, undo: None },
];

/// `attached()`: the `[type, component]` pairs of the mod's content declarations (content.actor's `scripts`).
fn attached(s: &Services, cx: &mut CallCx<'_>, _args: &[Value]) -> ApiResult<Value> {
    let pairs = s.content_scripts(cx.mod_id);
    Ok(Value::List(
        pairs.into_iter().map(|(t, c)| Value::List(vec![Value::String(t), Value::String(c)])).collect(),
    ))
}

// ---- the services' members

/// Argument `i` as text.
fn text_arg<'a>(args: &'a [Value], i: usize, what: &str) -> ApiResult<&'a str> {
    match args.get(i) {
        Some(Value::String(s) | Value::Text(s)) => Ok(s.as_str()),
        _ => Err(ApiError::argument(format!("{what} is text"))),
    }
}

/// Argument `i` as a finite number.
#[allow(clippy::cast_precision_loss)]
fn number_arg(args: &[Value], i: usize, what: &str) -> ApiResult<f64> {
    match args.get(i) {
        Some(Value::Int(n)) => Ok(*n as f64),
        Some(Value::Number(x)) if x.is_finite() => Ok(*x),
        _ => Err(ApiError::argument(format!("{what} is a finite number"))),
    }
}

fn require(s: &Services, cx: &CallCx<'_>, permission: &str) -> ApiResult<()> {
    if s.holds(cx.mod_id, permission) { Ok(()) } else { Err(ApiError::permission(permission)) }
}

/// `running(id)`: whether that mod runs now.
fn running(s: &Services, _cx: &mut CallCx<'_>, args: &[Value]) -> ApiResult<Value> {
    let id = text_arg(args, 0, "the mod's id")?;
    Ok(Value::Bool(s.runs(&ModId::new(id))))
}

/// `claimant(claim)`: the mod that holds it, else one that declares it, else null.
fn claimant(s: &Services, _cx: &mut CallCx<'_>, args: &[Value]) -> ApiResult<Value> {
    let claim = text_arg(args, 0, "the claim")?;
    let c = s.claims.borrow();
    // (no mod's id is empty: the declarer is looked for among every mod)
    let who = c.holder(claim).or_else(|| c.declarer(claim, ""));
    Ok(who.map_or(Value::Null, |w| Value::String(w.to_owned())))
}

/// `claims()`: the claims the mod's manifest declares.
fn claims(s: &Services, cx: &mut CallCx<'_>, _args: &[Value]) -> ApiResult<Value> {
    let declared = s.manifest(cx.mod_id.as_str()).map(|m| m.claims.iter().cloned().map(Value::String).collect());
    Ok(Value::List(declared.unwrap_or_default()))
}

/// `project(x, y, z)`: where a point of the world is on the screen this frame (`{ x, y, visible, behind }` in the
/// 1920x1080 virtual space), or null while there is no gameplay view.
fn project(s: &Services, cx: &mut CallCx<'_>, args: &[Value]) -> ApiResult<Value> {
    require(s, cx, "state.read")?;
    let p = [number_arg(args, 0, "x")?, number_arg(args, 1, "y")?, number_arg(args, 2, "z")?];
    Ok(s.project(p).map_or(Value::Null, |p| {
        Value::Record(vec![
            ("x".into(), Value::Number(p.x)),
            ("y".into(), Value::Number(p.y)),
            ("visible".into(), Value::Bool(p.on_screen)),
            ("behind".into(), Value::Bool(!p.in_front)),
        ])
    }))
}

/// `hideGameHud()`: the game's HUD hidden while the mod holds the hide (counted with every mod's): its handle, which
/// the engine keeps for `showGameHud`.
fn hide_game_hud(s: &Services, cx: &mut CallCx<'_>, _args: &[Value]) -> ApiResult<Value> {
    require(s, cx, "camera.write")?;
    if !s.hud_hidable() {
        return Err(ApiError::not_available("ui.hideGameHud"));
    }
    s.hud_hide(cx.main()?, cx.mod_id).map(Value::Handle)
}

/// `showGameHud(hide)`: a hide given back (a stale one does nothing).
fn show_game_hud(s: &Services, cx: &mut CallCx<'_>, args: &[Value]) -> ApiResult<Value> {
    let Some(Value::Handle(h)) = args.first() else { return Err(ApiError::argument("the hide is a handle")) };
    s.hud_show(cx.main()?, cx.mod_id, *h);
    Ok(Value::Null)
}

// ---- the calls

fn call_native(m: &ModState, spec: &NativeSpec, args: &[Val]) -> JsResult<Val> {
    let what = format!("longshot/{} {}()", spec.group.name(), spec.name);
    let mut vals = Vec::with_capacity(args.len());
    for a in args {
        match values::to_value(m, a)? {
            values::Arg::Ok(v) => vals.push(v),
            values::Arg::Refused(why) => {
                return Err(bind::throw_error(m, ErrorClass::Argument, &format!("{what}: an argument {why}"), &[]));
            }
        }
    }
    call_spec(m, spec, &what, &vals)
}

/// A member called with values: its result made the script's (or, for one with an `undo`, the function that undoes it).
fn call_spec(m: &ModState, spec: &NativeSpec, what: &str, vals: &[Value]) -> JsResult<Val> {
    let cx = &m.cx;
    let r = m.shared.full.with(|svc| {
        let Some(svc) = svc else {
            return Err(ApiError::context("only a mod's own runtime on the game's thread reaches this, not a worker"));
        };
        let mut host = NoHost { settlements: &m.shared.settlements };
        m.shared.main.with(|main| {
            let mut c = match (main, m.place) {
                (Some(main), Place::Mod) => CallCx::on_main(main, &m.id, &mut host),
                (_, place) => CallCx::elsewhere(place, &m.id, &mut host),
            };
            (spec.call)(svc, &mut c, vals)
        })
    });
    let v = r.map_err(|e| bind::throw_api(m, what, &e))?;
    let Some(undo) = spec.undo else { return values::to_js(m, &v, false) };
    let Some(back) = m.shared.natives.iter().find(|n| n.group == spec.group && n.name == undo).copied() else {
        return values::to_js(m, &v, false);
    };
    let w = m.weak();
    let done = std::cell::Cell::new(false);
    let back_what = format!("longshot/{} {}()", back.group.name(), back.name);
    // (the result is kept as it is, never made the script's: it goes back to the service unchanged)
    cx.new_function(undo, 0, move |cx, _this, _args| {
        if done.replace(true) {
            return Ok(cx.undefined()); // (a second time does nothing)
        }
        let Some(m) = w.upgrade() else { return Ok(cx.undefined()) };
        call_spec(&m, &back, &back_what, std::slice::from_ref(&v))?;
        Ok(cx.undefined())
    })
}

/// A native call has no callback, and no promise the script is given (one asked for settles nothing: id 0).
struct NoHost<'a> {
    settlements: &'a std::sync::Arc<api::call::Settlements>,
}

impl api::call::CallHost for NoHost<'_> {
    fn promise(&mut self) -> api::Promise {
        self.settlements.promise(0)
    }
    fn call_now(&mut self, _cb: api::CallbackId) -> ApiResult<Value> {
        Err(ApiError::host("a native member has no callback"))
    }
    fn keep(&mut self, _cb: api::CallbackId) {}
    fn release(&mut self, _cb: api::CallbackId) {}
    fn charge(&mut self, _bytes: usize) -> Option<api::call::HeapCharge> {
        None
    }
    fn fault(&mut self, _at: &str, _what: &str) {}
}

/// The UI's `native.settings`: `longshot/settings`' `get` and `set`, and `onChange(fn)` over its `changed` event.
fn define_settings(m: &ModState, native: &Val) -> JsResult<()> {
    let cx = &m.cx;
    let Some(ns) = bind::module_object(m, "longshot/settings") else { return Ok(()) };
    let null = cx.null();
    let s = cx.new_object_proto(&null)?;
    // (the closure keeps no value of the context: it finds the event again on the namespace at each call)
    let w = m.weak();
    let on_change = cx.new_function("onChange", 1, move |cx, _this, args| {
        let Some(m) = w.upgrade() else { return Ok(cx.undefined()) };
        let Some(ns) = bind::module_object(&m, "longshot/settings") else { return Ok(cx.undefined()) };
        let ev = cx.get(&ns, "changed")?;
        let on = cx.get(&ev, "on")?;
        cx.call(&on, &ev, &args[..args.len().min(1)])
    })?;
    cx.define(&s, "onChange", on_change, JS_PROP_ENUMERABLE)?;
    cx.define(&s, "get", cx.get(&ns, "get")?, JS_PROP_ENUMERABLE)?;
    cx.define(&s, "set", cx.get(&ns, "set")?, JS_PROP_ENUMERABLE)?;
    cx.freeze(&s)?;
    cx.define(native, "settings", s, JS_PROP_ENUMERABLE)
}

/// The UI's `native.actorRef(v)`: an actor's handle object as `[id, generation]` (what a `<World at={actor}>` follows),
/// null for anything else.
fn define_actor_ref(m: &ModState, native: &Val) -> JsResult<()> {
    let actor = m.shared.tables.handles.iter().position(|h| h.name == "Actor");
    let f = m.cx.new_function("actorRef", 1, move |cx, _this, args| {
        let h = args.first().filter(|v| cx.is_object(v)).and_then(|v| cx.handle_of(v));
        match (h, actor) {
            (Some(h), Some(actor)) if h.ty as usize == actor => {
                let a = cx.new_array()?;
                cx.set_index(&a, 0, cx.int64(i64::from(h.id)))?;
                cx.set_index(&a, 1, cx.int64(i64::from(h.generation)))?;
                Ok(a)
            }
            _ => Ok(cx.null()),
        }
    })?;
    cx_define(m, native, "actorRef", f)
}

fn cx_define(m: &ModState, native: &Val, name: &str, v: Val) -> JsResult<()> {
    m.cx.define(native, name, v, JS_PROP_ENUMERABLE)
}

/// What `longshot/mods guard()` is told of a permission's name: nothing for a permission of this API (or a `net:`
/// origin's), why not for anything else.
fn permission_refused(name: Option<&str>) -> Option<String> {
    match name {
        Some(n) if api::manifest::permission::known(n) => None,
        Some(n) => Some(format!("longshot/mods guard(): \"{n}\" is no permission of this API")),
        None => Some("longshot/mods guard(): its first argument is a permission's name".into()),
    }
}

/// The together source's engine members: `self`, `checkPermission`, `caller` and `callerHas` (module documentation).
fn define_together_own(m: &ModState, native: &Val) -> JsResult<()> {
    let cx = &m.cx;
    cx_define(m, native, "self", cx.string(m.id.as_str())?)?;
    let w = m.weak();
    let check = cx.new_function("checkPermission", 1, move |cx, _this, args| {
        let name = match args.first().filter(|a| cx.is_string(a)) {
            Some(a) => cx.to_text(a)?.ok(),
            None => None,
        };
        match (permission_refused(name.as_deref()), w.upgrade()) {
            (Some(why), Some(m)) => Err(bind::throw_error(&m, ErrorClass::Argument, &why, &[])),
            _ => Ok(cx.undefined()),
        }
    })?;
    cx_define(m, native, "checkPermission", check)?;
    // (no call between mods is made in this build: none has a caller)
    let caller = cx.new_function("caller", 0, |cx, _this, _args| Ok(cx.null()))?;
    cx_define(m, native, "caller", caller)?;
    let caller_has = cx.new_function("callerHas", 1, |cx, _this, _args| Ok(cx.bool(false)))?;
    cx_define(m, native, "callerHas", caller_has)
}

/// The together source's `context`, `onDeliver` and its other engine members, and the workers'.
fn define_together(m: &ModState, native: &Val) -> JsResult<()> {
    let cx = &m.cx;
    let context = match m.place {
        Place::Mod => "mod",
        Place::Worker => "worker",
        Place::Content => "content",
    };
    cx.define(native, "context", cx.string(context)?, JS_PROP_ENUMERABLE)?;
    let w = m.weak();
    let on_deliver = cx.new_function("onDeliver", 1, move |cx, _this, args| {
        if let (Some(m), Some(f)) = (w.upgrade(), args.first()) {
            if cx.is_function(f) {
                m.bind.borrow_mut().deliver = Some(f.clone());
            }
        }
        Ok(cx.undefined())
    })?;
    cx.define(native, "onDeliver", on_deliver, JS_PROP_ENUMERABLE)?;
    define_together_own(m, native)?;
    crate::worker::define(m, native)
}

/// Every native member of `group` ("ui", "together", "behaviour") defined on `native`.
pub(crate) fn define(m: &ModState, group: &str, native: &Val) -> JsResult<()> {
    let g = match group {
        "ui" => NativeGroup::Ui,
        "behaviour" => NativeGroup::Behaviour,
        _ => NativeGroup::Together,
    };
    match g {
        NativeGroup::Ui => {
            define_settings(m, native)?;
            define_actor_ref(m, native)?;
        }
        NativeGroup::Together => define_together(m, native)?,
        NativeGroup::Behaviour => {}
    }
    for (i, spec) in m.shared.natives.iter().enumerate().filter(|(_, n)| n.group == g) {
        let w = m.weak();
        let natives = m.shared.natives;
        let f = m.cx.new_function(spec.name, spec.length, move |cx, _this, args| match w.upgrade() {
            Some(m) => call_native(&m, &natives[i], args),
            None => Err(cx.throw_internal("the mod is gone")),
        })?;
        bind::define_native(m, native, spec.name, f)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_games_members_are_named_once_and_their_undo_is_there() {
        for (i, n) in NATIVES.iter().enumerate() {
            assert!(!NATIVES[..i].iter().any(|o| o.group == n.group && o.name == n.name), "{} twice", n.name);
            if let Some(u) = n.undo {
                assert!(NATIVES.iter().any(|o| o.group == n.group && o.name == u), "{}'s undo {u} missing", n.name);
            }
        }
    }

    #[test]
    fn guard_takes_the_apis_permissions_only() {
        assert_eq!(permission_refused(Some("state.read")), None);
        assert_eq!(permission_refused(Some("net:https://example.org")), None);
        assert!(permission_refused(Some("native")).is_some());
        assert!(permission_refused(Some("no.such")).is_some());
        assert!(permission_refused(None).is_some());
    }

    #[test]
    fn the_members_read_their_arguments_as_the_api_does() {
        let args = [Value::String("me/a".into()), Value::Int(2), Value::Number(f64::NAN)];
        assert_eq!(text_arg(&args, 0, "the id"), Ok("me/a"));
        assert_eq!(text_arg(&args, 1, "the id").map_err(|e| e.class), Err(ErrorClass::Argument));
        assert_eq!(number_arg(&args, 1, "y"), Ok(2.0));
        assert_eq!(number_arg(&args, 2, "z").map_err(|e| e.class), Err(ErrorClass::Argument));
        assert_eq!(number_arg(&args, 3, "w").map_err(|e| e.class), Err(ErrorClass::Argument));
    }

    #[test]
    fn running_and_claimant_answer_from_the_services() {
        host_sys::fake::reset();
        let main = game_sites::MainThread::for_tests();
        let s = Services::for_tests(std::sync::Arc::new(api::disk::MemDisk::new()));
        let me = ModId::new("me/a");
        s.claims.borrow_mut().take(&main, "me/b", "camera").unwrap();
        let settlements = std::sync::Arc::new(api::call::Settlements::default());
        let mut host = NoHost { settlements: &settlements };
        let mut cx = CallCx::on_main(&main, &me, &mut host);
        assert_eq!(running(&s, &mut cx, &[Value::String("me/b".into())]), Ok(Value::Bool(false)));
        assert_eq!(claimant(&s, &mut cx, &[Value::String("camera".into())]), Ok(Value::String("me/b".into())));
        assert_eq!(claimant(&s, &mut cx, &[Value::String("input.pad".into())]), Ok(Value::Null));
        assert_eq!(claims(&s, &mut cx, &[]), Ok(Value::List(Vec::new())));
        // (without the permissions: refused)
        let origin = [Value::Int(0), Value::Int(0), Value::Int(0)];
        assert_eq!(project(&s, &mut cx, &origin).map_err(|e| e.class), Err(ErrorClass::Permission));
        assert_eq!(hide_game_hud(&s, &mut cx, &[]).map_err(|e| e.class), Err(ErrorClass::Permission));
    }
}
