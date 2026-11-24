//! `longshot:host`: the game's own parts as the mod tool's JavaScript reaches them (mod-tools' `lib/host-game.js`), and
//! the realms `lib/vm.js` makes the fake game's `node:vm` of.
//!
//! The game's parts: `version()`, `gameDir()`, `exePath()`, `transform(source, file)` and `tsVersion()` (the game's
//! TypeScript compiler, [`crate::ts`]), `helper(name)` (oxc's runtime helpers the game serves), `manifest(text)`,
//! `format(dir, check)`, and the data readers `longshot mod data` uses: `byml`, `sarc`, `msbt`, `bars`, `archiveCode`
//! ([`super::ToolHost`]'s).
//!
//! Realms (each a context of the tool's runtime, [`crate::qjs::Context::new_realm`]):
//!
//! - `realmNew(name)` -> `[id, global]`; `realmDispose(id)`;
//! - `realmRun(id, code, filename, timeoutMs)`: a script's completion value (node:vm's `Script.runInContext`);
//! - `realmModule(id, source, identifier)` -> a module's record (node:vm's `SourceTextModule`: its syntax checked now,
//!   a `SyntaxError` thrown now; compiled at its link, as QuickJS loads a module's imports while it compiles it);
//!   `realmSynthetic(id, exports, identifier)` -> one whose exports are an object's own members (`SyntheticModule`,
//!   its `init` run by `lib/vm.js` first);
//! - `realmLink(record, linker)`: its imports, and theirs, each named by `linker(specifier, importer's identifier,
//!   attributes)`, which gives a record (or an object whose `__mid` is one) at once;
//! - `realmEvaluate(record, timeoutMs)` -> the promise of its evaluation (a link error thrown now, as QuickJS links at
//!   evaluation); `realmNamespace(record)`, once evaluated;
//! - `evalHere(code, filename)`: a script run in the tools' own context (node:vm's `runInThisContext`).
//!
//! A time limit stops the code with an `Error` whose `.code` is `ERR_SCRIPT_EXECUTION_TIMEOUT`, as Node's says it.

use std::rc::Rc;
use std::time::{Duration, Instant};

use super::fence::Op;
use super::natives::{Native, arg, bytes_of, given, object_of, plain_path, set, str_arg, string_array, throw_coded};
use super::state::{Realm, RealmModule, Tool, record_index};
use crate::qjs::sys::JS_PROP_C_W_E;
use crate::qjs::{Context, JsResult, ModuleKind, Val};

// ---- the game's parts ----

fn version(tool: &Rc<Tool>, cx: &Context, _: &[Val]) -> JsResult<Val> {
    cx.string(&tool.host.version())
}

fn game_dir(_: &Rc<Tool>, cx: &Context, _: &[Val]) -> JsResult<Val> {
    cx.string(&super::game_dir().map(|d| plain_path(&d)).unwrap_or_default())
}

fn exe_path(_: &Rc<Tool>, cx: &Context, _: &[Val]) -> JsResult<Val> {
    cx.string(&super::exe_path().map(|d| plain_path(&d)).unwrap_or_default())
}

/// transform(source, filename): `{code, map}` as the game compiles a mod's TypeScript; a `SyntaxError`
/// `"<file>:<line>:<col>: <message>"` when it does not compile.
fn transform(_: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let source = str_arg(cx, args, 0, "transform")?;
    let file = str_arg(cx, args, 1, "transform")?;
    let tsx = file.to_ascii_lowercase().ends_with(".tsx");
    if source.contains('\0') {
        return Err(cx.throw_syntax(&format!("{file}: a NUL byte in the source")));
    }
    let (code, map) = crate::ts::transform(&source, &file, tsx, true).map_err(|e| cx.throw_syntax(&e))?;
    let o = cx.new_object()?;
    set(cx, &o, "code", cx.string(&code)?)?;
    set(
        cx,
        &o,
        "map",
        match map {
            Some(m) => cx.string(&m)?,
            None => cx.null(),
        },
    )?;
    Ok(o)
}

fn ts_version(_: &Rc<Tool>, cx: &Context, _: &[Val]) -> JsResult<Val> {
    cx.string(crate::ts::VERSION)
}

fn helper(_: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let name = str_arg(cx, args, 0, "helper")?;
    match crate::ts::helper(&name) {
        Some(src) => cx.string(src),
        None => Ok(cx.null()),
    }
}

/// manifest(text): `{ok: true, id, permissions}` or `{ok: false, why, field}`, as the game reads a mod.json.
fn manifest(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let text = str_arg(cx, args, 0, "manifest")?;
    let o = cx.new_object()?;
    match tool.host.manifest(text.as_bytes()) {
        Ok(m) => {
            set(cx, &o, "ok", cx.bool(true))?;
            set(cx, &o, "id", cx.string(&m.id)?)?;
            set(cx, &o, "permissions", cx.float64(m.permissions as f64))?;
        }
        Err(r) => {
            set(cx, &o, "ok", cx.bool(false))?;
            set(cx, &o, "why", cx.string(&r.why)?)?;
            set(cx, &o, "field", cx.string(&r.field)?)?;
        }
    }
    Ok(o)
}

/// format(dir, check): `longshot mod format`'s exit code, its lines printed. The folder is one the command may write
/// (it is formatted in place).
fn format(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let dir = str_arg(cx, args, 0, "format")?;
    let at = tool.fenced(cx, &dir, Op::Write, true, "format")?;
    let check = cx.to_bool(&arg(cx, args, 1))?;
    Ok(cx.int32(tool.host.format(&at, check)))
}

fn data_error(cx: &Context, what: &str, why: &str) -> crate::qjs::Thrown {
    throw_coded(cx, &format!("{what}: {why}"), "ERR_GAME_DATA")
}

fn byml(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let b = bytes_of(cx, &arg(cx, args, 0), "byml")?;
    match tool.host.byml(&b) {
        Ok(json) => cx.string(&json),
        Err(why) => Err(data_error(cx, "a BYML document", &why)),
    }
}

fn pair(cx: &Context, a: Val, b: Val) -> JsResult<Val> {
    let p = cx.new_array()?;
    cx.define_index(&p, 0, a, JS_PROP_C_W_E)?;
    cx.define_index(&p, 1, b, JS_PROP_C_W_E)?;
    Ok(p)
}

fn sarc(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let b = bytes_of(cx, &arg(cx, args, 0), "sarc")?;
    let members = tool.host.sarc(&b).map_err(|why| data_error(cx, "a SARC archive", &why))?;
    let list = cx.new_array()?;
    for (i, (name, data)) in members.iter().enumerate() {
        cx.define_index(&list, i as u32, pair(cx, cx.string(name)?, cx.array_buffer(data)?)?, JS_PROP_C_W_E)?;
    }
    Ok(list)
}

fn msbt(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let b = bytes_of(cx, &arg(cx, args, 0), "msbt")?;
    let texts = tool.host.msbt(&b).map_err(|why| data_error(cx, "a message file", &why))?;
    let list = cx.new_array()?;
    for (i, (label, text)) in texts.iter().enumerate() {
        cx.define_index(&list, i as u32, pair(cx, cx.string(label)?, cx.string(text)?)?, JS_PROP_C_W_E)?;
    }
    Ok(list)
}

fn bars(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let b = bytes_of(cx, &arg(cx, args, 0), "bars")?;
    let names = tool.host.bars(&b).map_err(|why| data_error(cx, "a sound archive", &why))?;
    string_array(cx, names)
}

fn archive_code(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let language = str_arg(cx, args, 0, "archiveCode")?;
    match tool.host.archive_code(&language) {
        Some(c) => cx.string(&c),
        None => Ok(cx.null()),
    }
}

// ---- realms ----

/// The argument `i` as a time limit in milliseconds, `None` for none (not given, or not above 0).
fn timeout_arg(cx: &Context, args: &[Val], i: usize) -> JsResult<Option<u64>> {
    if !given(cx, args, i) {
        return Ok(None);
    }
    let ms = cx.to_f64(&args[i])?;
    Ok((ms.is_finite() && ms > 0.0).then_some(ms as u64))
}

/// `f` run with the tool's deadline `ms` from now (a deadline set already and sooner is kept); when it ran out the
/// error is Node's timeout.
fn with_deadline<T>(tool: &Tool, cx: &Context, ms: Option<u64>, f: impl FnOnce() -> JsResult<T>) -> JsResult<T> {
    let before = tool.deadline.get();
    if let Some(ms) = ms {
        let mine = Instant::now() + Duration::from_millis(ms);
        tool.deadline.set(Some(before.map_or(mine, |b| b.min(mine))));
    }
    let r = f();
    tool.deadline.set(before);
    if r.is_err() && tool.timed_out.replace(false) {
        cx.clear_exception();
        let ms = ms.unwrap_or(0);
        return Err(throw_coded(
            cx,
            &format!("Script execution timed out after {ms}ms"),
            "ERR_SCRIPT_EXECUTION_TIMEOUT",
        ));
    }
    r
}

/// The realm the argument `i` names, its context and whether a link of it failed.
fn realm_arg(tool: &Tool, cx: &Context, args: &[Val], i: usize) -> JsResult<(usize, Context)> {
    let id = cx.to_i32(&arg(cx, args, i))?;
    let realms = tool.realms.borrow();
    let found = usize::try_from(id).ok().and_then(|id| realms.get(id).and_then(Option::as_ref).map(|r| (id, r)));
    match found {
        Some((id, r)) if !r.broken => Ok((id, r.cx.clone())),
        Some((_, r)) => {
            Err(cx.throw_type(&format!("{}: a link failed in this context, which takes no more modules", r.name)))
        }
        None => Err(cx.throw_type("not a context of this run (vm.createContext's)")),
    }
}

fn realm_new(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    // (a realm runs the mod's code: the command is confined first, to its default when it has not confined itself)
    tool.seal_default();
    let name = if given(cx, args, 0) { cx.to_string_lossy(&args[0])? } else { "a context".into() };
    let Some(realm) = tool.cx.new_realm() else { return Err(cx.throw_out_of_memory()) };
    let global = realm.global();
    let id = {
        let mut realms = tool.realms.borrow_mut();
        realms.push(Some(Realm {
            cx: realm,
            name,
            linker: None,
            by_name: std::collections::HashMap::new(),
            broken: false,
        }));
        realms.len() - 1
    };
    pair(cx, cx.int32(id as i32), global)
}

fn realm_dispose(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let id = cx.to_i32(&arg(cx, args, 0))?;
    let Ok(id) = usize::try_from(id) else { return Ok(cx.undefined()) };
    // (its records' values first, then the realm: a module value is never the last reference of its module)
    let gone: Vec<RealmModule> = {
        let mut modules = tool.modules.borrow_mut();
        modules.iter_mut().filter(|m| m.as_ref().is_some_and(|m| m.realm == id)).filter_map(Option::take).collect()
    };
    drop(gone);
    let realm = tool.realms.borrow_mut().get_mut(id).and_then(Option::take);
    drop(realm);
    Ok(cx.undefined())
}

fn realm_run(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let (_, realm) = realm_arg(tool, cx, args, 0)?;
    let code = cx.to_string_lossy(&arg(cx, args, 1))?;
    let file = if given(cx, args, 2) { cx.to_string_lossy(&args[2])? } else { "evalmachine.<anonymous>".into() };
    let ms = timeout_arg(cx, args, 3)?;
    with_deadline(tool, cx, ms, || realm.eval_global(&code, &file, false))
}

/// A name for a module of the realm: its identifier, with `#2`, `#3`... when one of the realm has it already.
fn unique_name(tool: &Tool, realm: usize, identifier: &str) -> String {
    let modules = tool.modules.borrow();
    let taken = |n: &str| modules.iter().flatten().any(|m| m.realm == realm && m.name == n);
    if !taken(identifier) {
        return identifier.to_string();
    }
    (2..).map(|i| format!("{identifier}#{i}")).find(|n| !taken(n)).unwrap_or_default()
}

fn push_module(tool: &Tool, cx: &Context, m: RealmModule) -> Val {
    let mut modules = tool.modules.borrow_mut();
    modules.push(Some(m));
    cx.int32((modules.len() - 1) as i32)
}

fn realm_module(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let (id, _) = realm_arg(tool, cx, args, 0)?;
    let source = str_arg(cx, args, 1, "SourceTextModule: the source")?;
    let identifier = if given(cx, args, 2) { cx.to_string_lossy(&args[2])? } else { "vm:module".into() };
    // (QuickJS would load its imports as it compiles it, and the linker is given at link(): the syntax is checked
    //  now, as Node's constructor checks it, and the module compiled at its link)
    if let Some(e) = crate::ts::syntax_error(&source, &identifier) {
        return Err(cx.throw_syntax(&e));
    }
    let name = unique_name(tool, id, &identifier);
    let m = RealmModule {
        realm: id,
        name,
        def: None,
        source: Some(source),
        compiled: None,
        evaluated: None,
        linked: false,
    };
    Ok(push_module(tool, cx, m))
}

fn realm_synthetic(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let (id, realm) = realm_arg(tool, cx, args, 0)?;
    let exports = arg(cx, args, 1);
    if !cx.is_object(&exports) {
        return Err(cx.throw_type("SyntheticModule: its exports, an object"));
    }
    let identifier = if given(cx, args, 2) { cx.to_string_lossy(&args[2])? } else { "vm:synthetic".into() };
    let name = unique_name(tool, id, &identifier);
    let names: Vec<String> = cx.own_keys(&exports)?.into_iter().filter_map(|k| k.name.ok()).collect();
    let def = realm.new_module(&name, ModuleKind::Own, exports, &names)?;
    let m = RealmModule {
        realm: id,
        name,
        def: Some(def),
        source: None,
        compiled: None,
        evaluated: None,
        linked: true,
    };
    Ok(push_module(tool, cx, m))
}

/// A module's record as [`record_arg`] reads it: its index, its realm, its compiled value, whether it is linked and its
/// evaluated value.
type RecordParts = (usize, usize, Option<Val>, bool, Option<Val>);

/// The record `v` names: its realm, its compiled value (a source module's) and whether it is linked and evaluated.
fn record_arg(tool: &Tool, cx: &Context, v: &Val) -> JsResult<RecordParts> {
    let mid = record_index(cx, v)?;
    let modules = tool.modules.borrow();
    let Some(m) = modules.get(mid).and_then(Option::as_ref) else {
        return Err(cx.throw_type("this module's context is gone (disposed, or a link of it failed)"));
    };
    Ok((mid, m.realm, m.compiled.clone(), m.linked, m.evaluated.clone()))
}

fn realm_link(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let (mid, realm, compiled, linked, _) = record_arg(tool, cx, &arg(cx, args, 0))?;
    let linker = arg(cx, args, 1);
    if !cx.is_function(&linker) {
        return Err(cx.throw_type("link: a linker function"));
    }
    // (a synthetic module, or a source module compiled already, is linked)
    if linked || compiled.is_some() {
        return Ok(cx.undefined());
    }
    let rcx = {
        let mut realms = tool.realms.borrow_mut();
        let Some(r) = realms.get_mut(realm).and_then(Option::as_mut) else {
            return Err(cx.throw_type("this module's context is gone"));
        };
        r.linker = Some(linker);
        r.cx.clone()
    };
    let resolved = tool.realm_compile(&rcx, mid).map(|_| ());
    if let Some(r) = tool.realms.borrow_mut().get_mut(realm).and_then(Option::as_mut) {
        r.linker = None;
        if resolved.is_err() {
            r.broken = true;
        }
    }
    match resolved {
        Ok(()) => {
            if let Some(m) = tool.modules.borrow_mut().get_mut(mid).and_then(Option::as_mut) {
                m.linked = true;
            }
            Ok(cx.undefined())
        }
        Err(t) => {
            // (QuickJS freed the module whose compile failed, which others of the realm may point at: their values are
            //  forgotten, never dropped, and no record of the realm is used again)
            let dead: Vec<RealmModule> = {
                let mut modules = tool.modules.borrow_mut();
                modules
                    .iter_mut()
                    .filter(|m| m.as_ref().is_some_and(|m| m.realm == realm))
                    .filter_map(Option::take)
                    .collect()
            };
            std::mem::forget(dead);
            Err(t)
        }
    }
}

fn realm_evaluate(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let (mid, realm, compiled, linked, evaluated) = record_arg(tool, cx, &arg(cx, args, 0))?;
    if let Some(p) = evaluated {
        return Ok(p);
    }
    if !linked {
        return Err(cx.throw_type("evaluate: the module must be linked first (link())"));
    }
    let Some(compiled) = compiled else {
        return Err(cx.throw_type("evaluate: a synthetic module is evaluated by what imports it"));
    };
    let rcx = tool.realms.borrow().get(realm).and_then(Option::as_ref).map(|r| r.cx.clone());
    let Some(rcx) = rcx else { return Err(cx.throw_type("this module's context is gone")) };
    let ms = timeout_arg(cx, args, 1)?;
    let promise = with_deadline(tool, cx, ms, || rcx.eval_function(compiled.clone()))?;
    if let Some(m) = tool.modules.borrow_mut().get_mut(mid).and_then(Option::as_mut) {
        m.evaluated = Some(promise.clone());
    }
    Ok(promise)
}

fn realm_namespace(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let mid = record_index(cx, &arg(cx, args, 0))?;
    let found =
        tool.modules.borrow().get(mid).and_then(Option::as_ref).map(|m| (m.realm, m.def, m.evaluated.is_some()));
    let Some((realm, def, evaluated)) = found else { return Err(cx.throw_type("this module's context is gone")) };
    let (true, Some(def)) = (evaluated, def) else {
        return Err(cx.throw_type(
            "namespace: under the game a module's namespace is there once it is evaluated (evaluate() first)",
        ));
    };
    let rcx = tool.realms.borrow().get(realm).and_then(Option::as_ref).map(|r| r.cx.clone());
    let Some(rcx) = rcx else { return Err(cx.throw_type("this module's context is gone")) };
    rcx.module_namespace(def)
}

fn eval_here(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let code = cx.to_string_lossy(&arg(cx, args, 0))?;
    let file = if given(cx, args, 1) { cx.to_string_lossy(&args[1])? } else { "evalmachine.<anonymous>".into() };
    tool.cx.eval_global(&code, &file, false)
}

const HOST: &[(&str, i32, Native)] = &[
    ("version", 0, version),
    ("gameDir", 0, game_dir),
    ("exePath", 0, exe_path),
    ("transform", 2, transform),
    ("tsVersion", 0, ts_version),
    ("helper", 1, helper),
    ("manifest", 1, manifest),
    ("format", 2, format),
    ("byml", 1, byml),
    ("sarc", 1, sarc),
    ("msbt", 1, msbt),
    ("bars", 1, bars),
    ("archiveCode", 1, archive_code),
    ("realmNew", 1, realm_new),
    ("realmDispose", 1, realm_dispose),
    ("realmRun", 4, realm_run),
    ("realmModule", 3, realm_module),
    ("realmSynthetic", 3, realm_synthetic),
    ("realmLink", 2, realm_link),
    ("realmEvaluate", 2, realm_evaluate),
    ("realmNamespace", 1, realm_namespace),
    ("evalHere", 2, eval_here),
];

/// The object `longshot:host` is made of.
pub(super) fn object(tool: &Rc<Tool>, cx: &Context) -> JsResult<Val> {
    object_of(tool, cx, HOST)
}
