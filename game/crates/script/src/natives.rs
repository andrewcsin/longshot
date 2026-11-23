//! The native parts of the JavaScript Longshot ships (`longshot/ui`'s, the together source's, `longshot/behaviour`'s):
//! the members of the `native` object each source is called with.
//!
//! Most are the services' (the UI's `commit`, the together source's `emit`, `netFetch`, `inspect`...): the host is given
//! them as a table of [`NativeSpec`]s, each a function over the game's set of services (`api::services::Services`,
//! reached only on the main thread: a worker's runtime calls none of them), its arguments converted as any API call's. The engine defines its own: `context` and `onDeliver` (the together source's, how the host delivers what
//! arrives), the workers' members (crate::worker), and the UI's `settings` (`longshot/settings`' `get`, `set` and
//! `onChange` over its `changed` event).

use api::call::CallCx;
use api::error::ApiResult;
use api::services::Services;
use api::{Context as Place, Value};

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

fn call_native(m: &ModState, spec: &NativeSpec, args: &[Val]) -> JsResult<Val> {
    let cx = &m.cx;
    let what = format!("longshot/{} {}()", spec.group.name(), spec.name);
    let mut vals = Vec::with_capacity(args.len());
    for a in args {
        match values::to_value(m, a)? {
            values::Arg::Ok(v) => vals.push(v),
            values::Arg::Refused(why) => {
                return Err(bind::throw_error(m, api::ErrorClass::Argument, &format!("{what}: an argument {why}"), &[]));
            }
        }
    }
    let r = m.shared.full.with(|svc| {
        let Some(svc) = svc else {
            return Err(api::ApiError::context("only a mod's own runtime on the game's thread reaches this, not a worker"));
        };
        let mut host = NoHost { settlements: &m.shared.settlements };
        m.shared.main.with(|main| {
            let mut c = match (main, m.place) {
                (Some(main), Place::Mod) => CallCx::on_main(main, &m.id, &mut host),
                (_, place) => CallCx::elsewhere(place, &m.id, &mut host),
            };
            (spec.call)(svc, &mut c, &vals)
        })
    });
    let v = r.map_err(|e| bind::throw_api(m, &what, &e))?;
    let Some(undo) = spec.undo else { return values::to_js(m, &v, false) };
    let Some(back) = m.shared.natives.iter().find(|n| n.group == spec.group && n.name == undo).copied() else {
        return values::to_js(m, &v, false);
    };
    let w = m.weak();
    let done = std::cell::Cell::new(false);
    cx.new_function(undo, 0, move |cx, _this, _args| {
        if done.replace(true) {
            return Ok(cx.undefined()); // (a second time does nothing)
        }
        let Some(m) = w.upgrade() else { return Ok(cx.undefined()) };
        let arg = values::to_js(&m, &v, false)?;
        call_native(&m, &back, &[arg])?;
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
        Err(api::ApiError::host("a native member has no callback"))
    }
    fn keep(&mut self, _cb: api::CallbackId) {}
    fn release(&mut self, _cb: api::CallbackId) {}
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

/// The together source's `context` and `onDeliver`.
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
        NativeGroup::Ui => define_settings(m, native)?,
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
