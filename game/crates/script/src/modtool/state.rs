//! The mod tool's run: its interpreter and state ([`Tool`]), the module loader of its own JavaScript and of the realms
//! it makes (the runtime's [`Hooks`]: one set for the whole runtime, which tells the two apart by context), and the
//! loop of promise jobs and timers ([`run_entry`]).

use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::rc::{Rc, Weak};
use std::sync::Arc;
use std::time::Instant;

use super::fence::{self, Fence, Op};
use super::{ToolError, ToolHost, host, natives, paths};
use crate::heap::HeapCounter;
use crate::qjs::{Context, Hooks, Job, JsResult, ModuleDef, ModuleKind, PromiseState, Val};

/// `shim.js`: the `node:*` subset over `longshot:native` (the C's host/modtool/shim.js, and what it lacked for the fake
/// game: `structuredClone`, `URL`, node:module's `SourceMap`).
const SHIM: &str = include_str!("shim.js");

/// A realm a command made (`longshot:host`'s `realmNew`): its context and the module records of it.
pub(super) struct Realm {
    /// Its context.
    pub cx: Context,
    /// What it was named (a mod's id, a worker's: the fake game's words).
    pub name: String,
    /// The function the link going on asks for each import (`realmLink`), `None` between links.
    pub linker: Option<Val>,
    /// A module's name in this realm -> its record (the last the linker gave by that name).
    pub by_name: HashMap<String, usize>,
    /// Set when a link failed: QuickJS freed the modules of the realm not resolved, so none of its records is used again.
    pub broken: bool,
}

/// A module of a realm: compiled from source (`realmModule`) or made of an object's members (`realmSynthetic`).
pub(super) struct RealmModule {
    /// Its realm's index.
    pub realm: usize,
    /// Its name in the realm (its identifier, made unique there).
    pub name: String,
    /// The module, once there is one: a synthetic module's at once, a source module's once it is compiled (at a link:
    /// QuickJS loads a module's imports as it compiles it, so it is compiled while the linker can name them).
    pub def: Option<ModuleDef>,
    /// A source module's text until it is compiled ([`Tool::realm_compile`]).
    pub source: Option<String>,
    /// A source module's compiled value (what evaluating takes), once compiled; `None` for a synthetic one.
    pub compiled: Option<Val>,
    /// The promise its evaluation gave, once evaluated.
    pub evaluated: Option<Val>,
    /// Whether its imports are loaded (it is compiled: `realmLink` held, or an import of a module linked), which
    /// evaluating needs; a synthetic module has none.
    pub linked: bool,
}

/// One run of the mod tool: the interpreter, the game's parts and what the natives keep.
pub(super) struct Tool {
    /// The tool itself, weakly: what the loader gives the natives it makes (each holds the tool weakly).
    pub me: Weak<Tool>,
    /// The tools' own context.
    pub cx: Context,
    /// The game's parts.
    pub host: Arc<dyn ToolHost>,
    /// The exe's command line, as `process.argv`.
    pub argv: Vec<String>,
    /// The realms made, by index (`None` once disposed).
    pub realms: RefCell<Vec<Option<Realm>>>,
    /// The realms' modules, by index (`None` once their realm is gone).
    pub modules: RefCell<Vec<Option<RealmModule>>>,
    /// The time the code running in a realm must end by (`realmRun`, `realmEvaluate`'s timeout), and whether it ran out.
    pub deadline: Cell<Option<Instant>>,
    pub timed_out: Cell<bool>,
    /// The code `process.exit` asked for: set, the interpreter stops at its next poll.
    pub exit: Cell<Option<i32>>,
    /// The control bridge's connections.
    pub socks: RefCell<Vec<Option<natives::Sock>>>,
    /// The folders the command may touch ([`fence`]): open until it confines itself.
    pub fence: RefCell<Fence>,
    /// The SDK's folder, resolved: what the tools load before the mod's code can run.
    pub sdk_root: PathBuf,
    /// The run's scratch folder (`os.tmpdir()`), and whether it was made.
    pub scratch: PathBuf,
    /// Whether the scratch folder was made (it is removed at the run's end).
    pub scratch_made: Cell<bool>,
}

impl Tool {
    /// `path` checked against the command's folders for `op` (`follow`: a link at its end followed): the path to work
    /// on, or the refusal thrown (`ERR_ACCESS_DENIED`, naming `syscall`).
    pub(super) fn fenced(&self, cx: &Context, path: &str, op: Op, follow: bool, syscall: &str) -> JsResult<PathBuf> {
        let cwd = std::env::current_dir().unwrap_or_default();
        let checked = self.fence.borrow().check(&cwd, Path::new(path), op, follow);
        checked.map_err(|e| natives::throw_fence(cx, &e, path, op, syscall))
    }

    /// The command confined to its default (the current folder, the mod's) when it has not confined itself: the mod's
    /// code may run from here on.
    pub(super) fn seal_default(&self) {
        let cwd = std::env::current_dir().unwrap_or_default();
        self.fence.borrow_mut().seal_default(&cwd);
    }

    /// The index of the realm `cx` is, `None` for the tools' own context (or a context the tool does not know).
    fn realm_of(&self, cx: &Context) -> Option<usize> {
        self.realms.borrow().iter().position(|r| r.as_ref().is_some_and(|r| r.cx.same(cx)))
    }

    /// The module a specifier of the tools' own JavaScript names (see [`paths::normalize_specifier`]).
    fn tool_normalize(base: &str, name: &str) -> String {
        paths::normalize_specifier(base, name, paths::resolve_source)
    }

    /// A module of the tools: `longshot:*`, `node:*` (the shim's), or a file (TypeScript compiled as it loads; JSON
    /// with `{ type: "json" }`).
    fn tool_load(self: &Rc<Self>, cx: &Context, name: &str, attributes: &Val) -> JsResult<ModuleDef> {
        match name {
            "longshot:native" => return natives::module_of(cx, name, natives::object(self, cx)?),
            "longshot:host" => return natives::module_of(cx, name, host::object(self, cx)?),
            "longshot:shim" => {
                let compiled = cx.compile_module(SHIM, name)?;
                return cx.module_def(&compiled).ok_or_else(|| cx.throw_internal("longshot:shim: not a module"));
            }
            _ => {}
        }
        if let Some(sub) = name.strip_prefix("node:") {
            return node_module(cx, name, sub);
        }
        // (a module outside the SDK is the mod's code, or code it chose: the command is confined before it runs)
        let path = Path::new(name);
        if !self.fence.borrow().is_sealed() && path.is_absolute() && path.is_file() {
            let real = fence::resolve(Path::new("/"), path, true).unwrap_or_else(|_| path.to_path_buf());
            if !fence::within(&real, &self.sdk_root) {
                self.seal_default();
            }
        }
        let file = self.fenced(cx, name, Op::Read, true, "import")?;
        let bytes = std::fs::read(&file).map_err(|_| cx.throw_reference(&format!("cannot find module '{name}'")))?;
        let mut text = String::from_utf8_lossy(&bytes).into_owned();
        if is_json(cx, attributes)? {
            let value = cx.parse_json(&text, name)?;
            return cx.new_module(name, ModuleKind::Default, value, &[]);
        }
        // (a #! line at the top, as a bin script's: made a comment, the lines kept)
        if text.starts_with("#!") {
            text.replace_range(..2, "//");
        }
        if paths::is_typescript(name) {
            let tsx = name.to_ascii_lowercase().ends_with(".tsx");
            text =
                crate::ts::transform(&text, name, tsx, false).map(|(code, _)| code).map_err(|e| cx.throw_syntax(&e))?;
        }
        let compiled = cx.compile_module(&text, name)?;
        let m = cx.module_def(&compiled).ok_or_else(|| cx.throw_internal("not a module"))?;
        // (import.meta.url: the module's file: URL, as Node's, which the tools read their own folder from)
        cx.set_import_meta(m, "url", cx.string(&paths::file_url(name))?)?;
        Ok(m)
    }

    /// A realm's import, named by the command's linker (`realmLink`): the name of the record it gives.
    fn realm_normalize(
        &self,
        cx: &Context,
        realm: usize,
        base: &str,
        name: &str,
        attributes: &Val,
    ) -> JsResult<String> {
        let linker = self.realms.borrow()[realm].as_ref().and_then(|r| r.linker.clone());
        let Some(linker) = linker else {
            return Err(cx.throw_type(&format!("import \"{name}\" in {base}: this context links only in link()")));
        };
        let attributes = if cx.is_object(attributes) { attributes.clone() } else { self.cx.new_object()? };
        let args = [self.cx.string(name)?, self.cx.string(base)?, attributes];
        let answer = self.cx.call(&linker, &self.cx.undefined(), &args)?;
        let answer = settled_now(&self.cx, answer, "the linker")?;
        let mid = record_index(&self.cx, &answer)?;
        let target = {
            let modules = self.modules.borrow();
            match modules.get(mid).and_then(Option::as_ref) {
                Some(m) if m.realm == realm => Ok(m.name.clone()),
                Some(_) => Err("a module of another context"),
                None => Err("not a module of this run"),
            }
        };
        let target =
            target.map_err(|why| cx.throw_type(&format!("import \"{name}\" in {base}: the linker gave {why}")))?;
        if let Some(r) = self.realms.borrow_mut()[realm].as_mut() {
            r.by_name.insert(target.clone(), mid);
        }
        Ok(target)
    }

    fn realm_load(&self, cx: &Context, realm: usize, name: &str) -> JsResult<ModuleDef> {
        let mid = self.realms.borrow()[realm].as_ref().and_then(|r| r.by_name.get(name).copied());
        let Some(mid) = mid else { return Err(cx.throw_reference(&format!("no module {name} in this context"))) };
        self.realm_compile(cx, mid)
    }

    /// The module of record `mid`, a source module compiled first when it is not yet: in its realm's context `cx`,
    /// during a link (QuickJS loads and resolves its imports as it compiles it, each named by the linker). A module
    /// that imports one being compiled finds it by its name, before the loader is asked, so a cycle compiles once.
    pub(super) fn realm_compile(&self, cx: &Context, mid: usize) -> JsResult<ModuleDef> {
        let (def, source, name) = {
            let mut modules = self.modules.borrow_mut();
            let Some(m) = modules.get_mut(mid).and_then(Option::as_mut) else {
                return Err(cx.throw_type("this module's context is gone (disposed, or a link of it failed)"));
            };
            (m.def, m.source.take(), m.name.clone())
        };
        if let Some(def) = def {
            return Ok(def);
        }
        let Some(source) = source else {
            return Err(cx.throw_reference(&format!("no module {name} in this context (its compile failed)")));
        };
        // (no borrow held: the compile asks the linker, and this loader, for its imports)
        let compiled = cx.compile_module(&source, &name)?;
        let def = cx.module_def(&compiled).ok_or_else(|| cx.throw_internal("not a module"))?;
        if let Some(m) = self.modules.borrow_mut().get_mut(mid).and_then(Option::as_mut) {
            m.def = Some(def);
            m.compiled = Some(compiled);
            m.linked = true;
        }
        Ok(def)
    }
}

/// Whether an import's attributes ask for JSON (`{ type: "json" }`).
fn is_json(cx: &Context, attributes: &Val) -> JsResult<bool> {
    if !cx.is_object(attributes) {
        return Ok(false);
    }
    let ty = cx.get(attributes, "type")?;
    Ok(cx.is_string(&ty) && cx.to_string_lossy(&ty)? == "json")
}

/// `node:<sub>`: the shim's object of that name (`globalThis.__modtoolModule`), its members each an export.
fn node_module(cx: &Context, name: &str, sub: &str) -> JsResult<ModuleDef> {
    let g = cx.global();
    let f = cx.get(&g, "__modtoolModule")?;
    if !cx.is_function(&f) {
        return Err(cx.throw_reference(&format!("{name}: the shim is not loaded")));
    }
    let obj = cx.call(&f, &g, &[cx.string(sub)?])?;
    if !cx.is_object(&obj) {
        return Err(cx.throw_reference(&format!(
            "{name}: longshot mod has no such module (its node:* are a listed subset: docs/dev/reference/modtool.md)"
        )));
    }
    natives::module_of(cx, name, obj)
}

/// A value a function gave, settled: a promise's value when it is fulfilled already, its reason thrown when rejected; a
/// promise still pending is refused (`who` must answer at once: it may be `async`, but with no `await` before its
/// return).
pub(super) fn settled_now(cx: &Context, v: Val, who: &str) -> JsResult<Val> {
    match cx.promise_state(&v) {
        PromiseState::NotAPromise => Ok(v),
        PromiseState::Fulfilled => Ok(cx.promise_result(&v)),
        PromiseState::Rejected => Err(cx.throw(cx.promise_result(&v))),
        PromiseState::Pending => Err(cx.throw_type(&format!(
            "{who} answered later: under the game it must give its module at once (no await before its return)"
        ))),
    }
}

/// A realm module's record index: a number, or an object's `__mid` (lib/vm.js's module objects).
pub(super) fn record_index(cx: &Context, v: &Val) -> JsResult<usize> {
    let n = if cx.is_number(v) {
        v.clone()
    } else if cx.is_object(v) {
        cx.get(v, "__mid")?
    } else {
        cx.undefined()
    };
    if !cx.is_number(&n) {
        return Err(cx.throw_type("not a module of this run (a vm module made here)"));
    }
    usize::try_from(cx.to_i32(&n)?).map_err(|_| cx.throw_type("not a module of this run"))
}

impl Hooks for Tool {
    fn interrupt(&self) -> bool {
        if self.exit.get().is_some() {
            return true;
        }
        if self.deadline.get().is_some_and(|d| Instant::now() >= d) {
            self.timed_out.set(true);
            return true;
        }
        false
    }

    fn rejection(&self, _cx: &Context, _promise: &Val, _reason: &Val, _handled: bool) {
        // (a rejection nothing handles: the command's own business, as a test's; the run's end says the entry's)
    }

    fn normalize(&self, cx: &Context, base: &str, name: &str) -> JsResult<String> {
        let none = cx.undefined();
        self.normalize_with(cx, base, name, &none)
    }

    fn normalize_with(&self, cx: &Context, base: &str, name: &str, attributes: &Val) -> JsResult<String> {
        match self.realm_of(cx) {
            Some(realm) => self.realm_normalize(cx, realm, base, name, attributes),
            None if self.cx.same(cx) => Ok(Self::tool_normalize(base, name)),
            None => Err(gone(cx, name)),
        }
    }

    fn load(&self, cx: &Context, name: &str, attributes: &Val) -> JsResult<ModuleDef> {
        if let Some(realm) = self.realm_of(cx) {
            return self.realm_load(cx, realm, name);
        }
        // (a disposed realm's code, still alive, gets nothing: never the tools' loader, which would give it the natives)
        if !self.cx.same(cx) {
            return Err(gone(cx, name));
        }
        // (the tool's loader needs its Rc for the natives' functions, which hold it weakly)
        let Some(me) = self.me.upgrade() else { return Err(cx.throw_internal("longshot mod: the tool has ended")) };
        me.tool_load(cx, name, attributes)
    }
}

/// The refusal of an import in a realm that was disposed (its functions may outlive it).
fn gone(cx: &Context, name: &str) -> crate::qjs::Thrown {
    cx.throw_reference(&format!("import \"{name}\": this context was disposed, and imports nothing more"))
}

/// The command's error printed as the C printed it: `longshot mod: <error>` and its stack.
fn report(cx: &Context, exc: &Val) {
    let text = cx.to_string_lossy(exc).unwrap_or_else(|_| "an error".into());
    let stack = if cx.is_error(exc) {
        cx.get(exc, "stack").ok().filter(|s| cx.is_string(s)).and_then(|s| cx.to_string_lossy(&s).ok())
    } else {
        None
    };
    cx.clear_exception();
    eprint!("longshot mod: {text}\n{}", stack.unwrap_or_default());
}

/// mod-tools' entry (`entry`, a `lib/game-cli.js`) run: its `main(argv[first..])` to its end, on this thread, with an
/// interpreter of `js_stack` bytes of stack and `heap` bytes of heap at most. The exit code `main` gives, 1 when it
/// threw or never finished, or `process.exit`'s.
pub fn run_entry(
    host: Arc<dyn ToolHost>,
    entry: &Path,
    argv: Vec<String>,
    first: usize,
    js_stack: usize,
    heap: usize,
) -> Result<i32, ToolError> {
    let cx = Context::new(HeapCounter::new(heap), js_stack).ok_or(ToolError::NoMemory)?;
    if cx.add_tool_intrinsics().is_err() {
        return Err(ToolError::NoMemory);
    }
    cx.allow_dynamic_import();
    // (always the command's besides its own folders: the SDK, read only, and the run's scratch folder)
    let cwd = std::env::current_dir().unwrap_or_default();
    let sdk = paths::sdk_root(entry);
    let sdk_root = fence::resolve(&cwd, &sdk, true).unwrap_or_else(|_| sdk.clone());
    let scratch = scratch_path();
    let fence = Fence::new(&cwd, &[(sdk, false), (scratch.clone(), true)]);
    let tool = Rc::new_cyclic(|me| Tool {
        me: me.clone(),
        cx: cx.clone(),
        host,
        argv,
        realms: RefCell::new(Vec::new()),
        modules: RefCell::new(Vec::new()),
        deadline: Cell::new(None),
        timed_out: Cell::new(false),
        exit: Cell::new(None),
        socks: RefCell::new(Vec::new()),
        fence: RefCell::new(fence),
        sdk_root,
        scratch,
        scratch_made: Cell::new(false),
    });
    let hooks: Rc<dyn Hooks> = tool.clone();
    cx.set_hooks(Rc::downgrade(&hooks));
    cx.use_attribute_normalizer();
    let code = run_loop(&tool, &cx, entry, first);
    if tool.scratch_made.get() {
        let _ = std::fs::remove_dir_all(&tool.scratch);
    }
    // (nothing freed: the process ends with the command, and a module a command left half-run is not freed: the C's
    //  choice. The test harness runs many in one process, and their leaks are a test's)
    std::mem::forget(hooks);
    std::mem::forget(tool);
    std::mem::forget(cx);
    Ok(code)
}

/// The run's scratch folder: `longshot-mod-<pid>-<random>` in the system's temp folder (made when first asked for).
fn scratch_path() -> PathBuf {
    let tag = sys_random_hex();
    std::env::temp_dir().join(format!("longshot-mod-{}-{tag}", std::process::id()))
}

/// Eight random hex digits (the clock's nanoseconds when the system gives no random bytes).
fn sys_random_hex() -> String {
    match super::sys::random_bytes(4) {
        Ok(b) => b.iter().map(|x| format!("{x:02x}")).collect(),
        Err(_) => {
            let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH);
            format!("{:08x}", now.map_or(0, |d| d.subsec_nanos()))
        }
    }
}

fn run_loop(tool: &Rc<Tool>, cx: &Context, entry: &Path, first: usize) -> i32 {
    let entry = serde_json::to_string(&entry.to_string_lossy()).unwrap_or_default();
    let boot = format!(
        "import \"longshot:shim\";\n\
         import * as native from \"longshot:native\";\n\
         import * as host from \"longshot:host\";\n\
         globalThis.__longshotNatives = {{ native, host }};\n\
         const {{ main }} = await import({entry});\n\
         globalThis.__modtoolCode = await main(process.argv.slice({first}));\n"
    );
    let promise = match cx.compile_module(&boot, "<longshot mod>").and_then(|c| cx.eval_function(c)) {
        Ok(p) => p,
        Err(_) => {
            if let Some(code) = tool.exit.get() {
                return code;
            }
            report(cx, &cx.take_exception());
            return 1;
        }
    };
    loop {
        if let Some(code) = tool.exit.get() {
            return code;
        }
        match cx.run_job() {
            Job::Ran => continue,
            Job::Threw => {
                if let Some(code) = tool.exit.get() {
                    return code;
                }
                report(cx, &cx.take_exception());
                return 1;
            }
            Job::None => {}
        }
        let g = cx.global();
        let next = cx
            .get(&g, "__modtoolTimers")
            .and_then(|f| if cx.is_function(&f) { cx.call(&f, &g, &[]).and_then(|v| cx.to_i32(&v)) } else { Ok(-1) });
        let ms = match next {
            Ok(ms) => ms,
            Err(_) => {
                if let Some(code) = tool.exit.get() {
                    return code;
                }
                report(cx, &cx.take_exception());
                return 1;
            }
        };
        if cx.job_pending() {
            continue;
        }
        let Ok(ms) = u64::try_from(ms) else { break };
        std::thread::sleep(std::time::Duration::from_millis(ms.min(50)));
    }
    if let Some(code) = tool.exit.get() {
        return code;
    }
    match cx.promise_state(&promise) {
        PromiseState::Rejected => {
            report(cx, &cx.promise_result(&promise));
            1
        }
        PromiseState::Pending => {
            eprintln!("longshot mod: the command never finished (a promise nothing settles)");
            1
        }
        _ => {
            let g = cx.global();
            let code = cx.get(&g, "__modtoolCode").ok().filter(|c| cx.is_number(c));
            code.and_then(|c| cx.to_i32(&c).ok()).unwrap_or(0)
        }
    }
}
