//! TypeScript in the game (Modding API spec 7.2): a script mod ships its sources, and each `.ts`, `.tsx` or `.mts`
//! module is compiled to JavaScript as it loads, so a mod needs no build step. oxc 0.157.0 is an ordinary dependency of
//! this crate, called from Rust here (no library of its own, no C ABI): types stripped, JSX for the automatic runtime
//! of `longshot/ui/jsx-runtime`, what is newer than ES2023 lowered, and a source map, which crate::sourcemap is given
//! for the module's stack lines. A feature lowered with one of oxc's runtime helpers imports it (`using`'s
//! `@oxc-project/runtime/helpers/usingCtx`): the game serves the helpers of [`HELPERS`] (third_party/oxc-runtime,
//! embedded) and refuses a module that needs another, naming it.
//!
//! The builder's `mod test` compiles with this same module, so a mod's tests run the JavaScript the game runs. Change
//! [`VERSION`] with [`options`]: the cache is keyed by it.
//!
//! **The cache**, `modcache/js/<key>` in the game folder: the key the SHA-256 of the version line, the module's path in
//! the mod's folder and its source. A record is `LSTS2 <key> <code bytes> <map bytes> <sha256 of code and map>\n`, the
//! code and the map; one that does not read as one is compiled again and written over (beside itself, then moved, so
//! no thread sees half of one). A system mod's modules never come from the cache: they are compiled from its hashed
//! files at each start, or found as [`Compiler::prepare`] compiled them ahead, in memory.
//!
//! An error is the module's: `src/main.ts:3:7: <message>`, thrown as a `SyntaxError`. A panic inside oxc is caught
//! (`catch_unwind`): with the game's `panic = "abort"` it ends the game instead, but a switch to `unwind` is then one
//! line of the profile, and the module's fault is what a player sees.

use std::collections::HashMap;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use std::sync::atomic::{AtomicU32, Ordering};

use oxc_allocator::Allocator;
use oxc_codegen::{Codegen, CodegenOptions};
use oxc_diagnostics::OxcDiagnostic;
use oxc_parser::Parser;
use oxc_semantic::SemanticBuilder;
use oxc_span::SourceType;
use oxc_transformer::{EnvOptions, JsxOptions, JsxRuntime, TransformOptions, Transformer};

use crate::qjs::{JsResult, Val};
use crate::runtime::ModState;

/// The compiler and its options, as the cache key and the log name them.
pub const VERSION: &str =
    "longshot_ts 2 (oxc 0.157.0; es2023, jsx automatic longshot/ui, source map, helpers usingCtx)";

/// The runtime helpers the game provides as modules.
pub const HELPERS: &[&str] = &["usingCtx"];

const USING_CTX: &str = include_str!("../../../../third_party/oxc-runtime/src/helpers/esm/usingCtx.js");

const RECORD: &str = "LSTS2 ";
/// A record's bytes at most (a module and its map).
const CACHE_MAX: usize = 64 << 20;
/// System mods' modules compiled ahead, kept for the run.
const PREPARED_MAX: usize = 512;

/// A runtime helper's module source by its specifier ("@oxc-project/runtime/helpers/usingCtx"), or `None`.
#[must_use]
pub fn helper(name: &str) -> Option<&'static str> {
    (name == "@oxc-project/runtime/helpers/usingCtx").then_some(USING_CTX)
}

/// The transform options: the old mod tools' `OXC_OPTIONS` as oxc-transform turned them into these: `{ target:
/// "es2023", jsx: { runtime: "automatic", importSource: "longshot/ui" }, sourcemap: true }`, every other option its
/// default.
pub fn options() -> Result<TransformOptions, String> {
    Ok(TransformOptions {
        env: EnvOptions::from_target("es2023")?,
        jsx: JsxOptions {
            runtime: JsxRuntime::Automatic,
            import_source: Some("longshot/ui".to_string()),
            ..JsxOptions::enable()
        },
        ..TransformOptions::default()
    })
}

/// The source type oxc-transform gives a file of that name and `sourceType: "module"`: .ts, .mts and .cts TypeScript,
/// .tsx TypeScript with JSX, .jsx JavaScript with JSX, anything else JavaScript; always a module.
#[must_use]
pub fn source_type(filename: &str, tsx: bool) -> SourceType {
    let ext = Path::new(filename).extension().and_then(|e| e.to_str()).unwrap_or("");
    let ts = tsx || matches!(ext, "ts" | "mts" | "cts" | "tsx");
    let jsx = tsx || matches!(ext, "tsx" | "jsx");
    SourceType::unambiguous().with_typescript(ts).with_jsx(jsx).with_module(true)
}

/// "<file>:<line>:<col>: <message>" of a diagnostic (line and column 1-based, the column in characters).
fn describe(src: &str, filename: &str, d: &OxcDiagnostic) -> String {
    let mut msg = d.message.to_string();
    if let Some(help) = &d.help {
        msg.push_str(" (");
        msg.push_str(help);
        msg.push(')');
    }
    match d.labels.first() {
        Some(l) => {
            let at = (l.offset() as usize).min(src.len());
            let at = (0..=at).rev().find(|&i| src.is_char_boundary(i)).unwrap_or(0);
            let before = &src[..at];
            let line = before.matches('\n').count() + 1;
            let col = before.rsplit('\n').next().unwrap_or("").chars().count() + 1;
            format!("{filename}:{line}:{col}: {msg}")
        }
        None => format!("{filename}: {msg}"),
    }
}

/// One module compiled (oxc's own pipeline, as oxc-transform runs it): parse, semantic, transform, code generation;
/// any error is the module's. The JavaScript, and the map's JSON when `map`.
pub fn transform(src: &str, filename: &str, tsx: bool, map: bool) -> Result<(String, Option<String>), String> {
    let options = options()?;
    let allocator = Allocator::default();
    let parsed = Parser::new(&allocator, src, source_type(filename, tsx)).parse();
    if let Some(d) = parsed.diagnostics.iter().find(|d| d.severity == oxc_diagnostics::Severity::Error) {
        return Err(describe(src, filename, d));
    }
    let mut program = parsed.program;
    let semantic = SemanticBuilder::new_compiler()
        .with_excess_capacity(2.0)
        .with_enum_eval(true)
        .with_check_syntax_error(true)
        .with_build_nodes(false)
        .build(&program);
    if let Some(d) = semantic.diagnostics.first() {
        return Err(describe(src, filename, d));
    }
    let scoping = semantic.semantic.into_scoping();
    let path = Path::new(filename);
    let ret = Transformer::new(&allocator, path, &options).build_with_scoping(scoping, &mut program);
    if let Some(d) = ret.diagnostics.iter().find(|d| d.severity == oxc_diagnostics::Severity::Error) {
        return Err(describe(src, filename, d));
    }
    #[expect(deprecated)]
    let missing = ret.helpers_used.keys().map(|h| h.name()).filter(|n| !HELPERS.contains(n)).min();
    if let Some(helper) = missing {
        return Err(format!(
            "{filename}: it uses a feature that compiles to oxc's runtime helper {helper}, which the game does not \
             have: write it another way"
        ));
    }
    let out = Codegen::new()
        .with_options(CodegenOptions {
            source_map_path: if map { Some(path.to_path_buf()) } else { None },
            ..CodegenOptions::default()
        })
        .build(&program);
    Ok((out.code, out.map.map(|m| m.to_json_string())))
}

/// The first syntax error of a JavaScript module (parsed as `filename` names it, no type stripped), as [`transform`]
/// words one; `None` when it parses. A panic inside oxc is caught and said as an error. What the mod tool's
/// `realmModule` checks when the module is made, before QuickJS compiles it at its link.
#[must_use]
pub fn syntax_error(src: &str, filename: &str) -> Option<String> {
    let check = || {
        let allocator = Allocator::default();
        let ty = SourceType::mjs();
        let parsed = Parser::new(&allocator, src, ty).parse();
        parsed
            .diagnostics
            .iter()
            .find(|d| d.severity == oxc_diagnostics::Severity::Error)
            .map(|d| describe(src, filename, d))
    };
    catch_unwind(AssertUnwindSafe(check))
        .unwrap_or_else(|_| Some(format!("{filename}: the parser failed on it (an internal error of oxc)")))
}

/// [`transform`] with a map, a NUL refused and a panic inside oxc caught (see the module's top).
pub fn transform_caught(src: &str, filename: &str, tsx: bool) -> Result<(String, String), String> {
    if src.contains('\0') {
        return Err(format!("{filename}: a NUL byte in the source"));
    }
    match catch_unwind(AssertUnwindSafe(|| transform(src, filename, tsx, true))) {
        Ok(Ok((code, map))) => {
            if code.contains('\0') {
                return Err(format!("{filename}: the compiled module holds a NUL byte"));
            }
            Ok((code, map.unwrap_or_default()))
        }
        Ok(Err(e)) => Err(e),
        Err(_) => Err(format!("{filename}: the compiler failed on it (an internal error of oxc)")),
    }
}

/// The cache's key of a module (nx2/mod_ts.py's `cache_key` makes the same).
#[must_use]
pub fn key_of(rel: &str, tsx: bool, src: &str) -> String {
    let head = format!("longshot-ts\0{VERSION}\0{rel}\0{}\0", if tsx { '1' } else { '0' });
    crate::sha256::hex(&[head.as_bytes(), src.as_bytes()])
}

/// A record of the cache as written.
#[must_use]
pub fn record(key: &str, code: &str, map: &str) -> Vec<u8> {
    let sum = crate::sha256::hex(&[code.as_bytes(), map.as_bytes()]);
    let mut out = format!("{RECORD}{key} {} {} {sum}\n", code.len(), map.len()).into_bytes();
    out.extend_from_slice(code.as_bytes());
    out.extend_from_slice(map.as_bytes());
    out
}

/// A record read back: its code and map when it is one of `key`, whole.
#[must_use]
pub fn read_record(bytes: &[u8], key: &str) -> Option<(String, String)> {
    let nl = bytes.iter().position(|&b| b == b'\n')?;
    let head = std::str::from_utf8(&bytes[..nl]).ok()?.strip_prefix(RECORD)?;
    let mut it = head.split(' ');
    let k = it.next()?;
    let cl = it.next()?.parse::<usize>().ok()?;
    let ml = it.next()?.parse::<usize>().ok()?;
    let sum = it.next()?;
    if k != key || cl > CACHE_MAX || ml > CACHE_MAX || it.next().is_some() {
        return None;
    }
    let body = &bytes[nl + 1..];
    if body.len() != cl + ml {
        return None;
    }
    let code = std::str::from_utf8(&body[..cl]).ok()?;
    let map = std::str::from_utf8(&body[cl..]).ok()?;
    (crate::sha256::hex(&[code.as_bytes(), map.as_bytes()]) == sum).then(|| (code.to_string(), map.to_string()))
}

/// A module compiled: its JavaScript, its map, and the CPU time the compile took (0 from the cache).
#[derive(Debug, Clone)]
pub struct Compiled {
    /// The JavaScript.
    pub code: String,
    /// The source map's JSON.
    pub map: String,
    /// CPU ns of the compile.
    pub compile_ns: i64,
}

/// The game's compiler: its cache's folder, and the system mods' modules compiled ahead. Shared by the main thread,
/// the workers and the loader's thread (`Arc`).
#[derive(Debug, Default)]
pub struct Compiler {
    cache: Option<PathBuf>,
    prepared: Mutex<HashMap<String, (String, String)>>,
    seq: AtomicU32,
}

impl Compiler {
    /// A compiler whose cache is `modcache/js/` of the game folder (none when this run has no game folder).
    #[must_use]
    pub fn for_game() -> Self {
        let cache = host_sys::paths::dir(host_sys::paths::Dir::Game).map(|g| g.join("modcache").join("js"));
        Self { cache, ..Self::default() }
    }

    /// A compiler with its cache in `dir` (`None`: no cache).
    #[must_use]
    pub fn with_cache(dir: Option<PathBuf>) -> Self {
        Self { cache: dir, ..Self::default() }
    }

    /// A system mod's module `rel` compiled now from bytes its folder's verified hash covers, kept in memory for the
    /// run: a trusted compile of the same path and bytes finds it. Any thread.
    pub fn prepare(&self, rel: &str, src: &str) {
        if !crate::modules::is_ts(rel) {
            return;
        }
        let tsx = rel.ends_with(".tsx");
        let key = key_of(rel, tsx, src);
        {
            let p = self.prepared.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
            if p.contains_key(&key) || p.len() >= PREPARED_MAX {
                return;
            }
        }
        // (a module that does not compile is compiled again at its start, which says why)
        if let Ok((code, map)) = transform_caught(src, rel, tsx) {
            let mut p = self.prepared.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
            if p.len() < PREPARED_MAX {
                p.entry(key).or_insert((code, map));
            }
        }
    }

    /// The module `rel` compiled from `src`, from the cache when it was before (never for `trusted`, a system mod's);
    /// why not ("src/main.ts:3:7: <message>").
    pub fn compile(&self, rel: &str, src: &str, trusted: bool) -> Result<Compiled, String> {
        let tsx = rel.ends_with(".tsx");
        let key = key_of(rel, tsx, src);
        if trusted {
            let p = self.prepared.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
            if let Some((code, map)) = p.get(&key) {
                return Ok(Compiled { code: code.clone(), map: map.clone(), compile_ns: 0 });
            }
        }
        let path = self.cache.as_ref().filter(|_| !trusted).map(|d| d.join(&key));
        if let Some(p) = &path
            && let Some((code, map)) = std::fs::read(p).ok().and_then(|b| read_record(&b, &key))
        {
            return Ok(Compiled { code, map, compile_ns: 0 });
        }
        let t0 = host_sys::time::thread_user_ns();
        let (code, map) = transform_caught(src, rel, tsx)?;
        let compile_ns = host_sys::time::thread_user_ns() - t0;
        if let Some(p) = &path {
            self.write(p, &key, &code, &map);
        }
        Ok(Compiled { code, map, compile_ns })
    }

    /// The record written beside itself and moved over `path`: a reader sees the old one or this one.
    fn write(&self, path: &Path, key: &str, code: &str, map: &str) {
        let Some(dir) = path.parent() else { return };
        let _ = std::fs::create_dir_all(dir);
        let n = self.seq.fetch_add(1, Ordering::Relaxed) + 1;
        let tmp = dir.join(format!("{key}.{:x}-{n:x}.new", std::process::id()));
        if std::fs::write(&tmp, record(key, code, map)).is_err() || std::fs::rename(&tmp, path).is_err() {
            let _ = std::fs::remove_file(&tmp);
        }
    }
}

/// Files a reload's check looks at, at most, and how many folders deep.
const CHECK_FILES: usize = 4096;
const CHECK_DEPTH: usize = 8;

/// Each TypeScript module of a mod's folder `root` compiled (a reload's check, before the running instance stops):
/// not its `test/`, `node_modules`, `.` names or links; a file too big or not UTF-8 is left to the start. The first
/// error, as a module's compile gives it ("src/main.ts:3:7: <message>").
pub fn check_folder(compiler: &Compiler, root: &Path, trusted: bool) -> Result<(), String> {
    let mut stack = vec![(root.to_path_buf(), String::new(), 0usize)];
    let mut seen = 0usize;
    while let Some((dir, rel, depth)) = stack.pop() {
        let Ok(entries) = std::fs::read_dir(&dir) else { continue };
        let mut entries: Vec<_> = entries.flatten().collect();
        entries.sort_by_key(std::fs::DirEntry::file_name);
        for e in entries {
            let Ok(name) = e.file_name().into_string() else { continue };
            if name.starts_with('.') || name == "node_modules" || (rel.is_empty() && name == "test") {
                continue;
            }
            let Ok(ft) = e.file_type() else { continue };
            let sub = if rel.is_empty() { name } else { format!("{rel}/{name}") };
            if ft.is_dir() {
                if depth < CHECK_DEPTH {
                    stack.push((e.path(), sub, depth + 1));
                }
                continue;
            }
            if !ft.is_file() || !crate::modules::is_ts(&sub) {
                continue;
            }
            seen += 1;
            if seen > CHECK_FILES {
                return Ok(());
            }
            let Ok(bytes) = std::fs::read(e.path()) else { continue };
            if bytes.len() > CACHE_MAX {
                continue;
            }
            let Ok(src) = String::from_utf8(bytes) else { continue };
            compiler.compile(&sub, &src, trusted)?;
        }
    }
    Ok(())
}

/// A TypeScript module of mod `m` (`name`: "/src/main.ts") compiled, then compiled again as a module: the time it took
/// counts in no budget (its deadline moved on by it), and its map kept for its stack lines.
pub(crate) fn compile_for(m: &ModState, name: &str, src: &str) -> JsResult<Val> {
    let rel = &name[1..];
    let w0 = host_sys::time::now_ns();
    let compiler = std::sync::Arc::clone(&m.shared.ts);
    match compiler.compile(rel, src, m.system) {
        Err(why) => Err(m.cx.throw_syntax(&why)),
        Ok(c) => {
            if c.compile_ns > 0 {
                m.ts_ns.set(m.ts_ns.get() + c.compile_ns);
                m.deadline_push(c.compile_ns, host_sys::time::now_ns() - w0);
            }
            if !c.map.is_empty() {
                m.srcmaps.borrow_mut().put(&m.label, rel, &c.map);
            }
            m.cx.compile_module(&c.code, name)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_folders_check_finds_a_module_that_does_not_compile() {
        let dir = std::env::temp_dir().join(format!("longshot-ts-check-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(dir.join("src")).unwrap();
        std::fs::create_dir_all(dir.join("test")).unwrap();
        std::fs::write(dir.join("src/main.ts"), "export const x: number = 1;\n").unwrap();
        std::fs::write(dir.join("test/a.test.ts"), "this is not ( typescript").unwrap();
        let c = Compiler::with_cache(None);
        assert_eq!(check_folder(&c, &dir, false), Ok(()), "test/ is not the mod's code");
        std::fs::write(dir.join("src/ui.tsx"), "export const v = <box;\n").unwrap();
        let err = check_folder(&c, &dir, false).unwrap_err();
        assert!(err.starts_with("src/ui.tsx:"), "{err}");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn types_are_stripped_and_jsx_imports_the_ui_runtime() {
        let (code, map) = transform("const x: number = 1;\nexport default x;\n", "a.ts", false, true).unwrap();
        assert!(code.contains("const x = 1"));
        assert!(map.is_some());
        let (code, _) = transform("export const v = <box />;\n", "a.tsx", false, false).unwrap();
        assert!(code.contains("longshot/ui/jsx-runtime"));
    }

    #[test]
    fn an_error_names_the_file_line_and_column() {
        let e = transform("let a = ;\n", "src/main.ts", false, false).unwrap_err();
        assert!(e.starts_with("src/main.ts:1:9: "), "{e}");
    }

    #[test]
    fn a_record_reads_back_only_whole_and_of_its_key() {
        let key = key_of("src/a.ts", false, "let a = 1");
        let r = record(&key, "code", "map");
        assert_eq!(read_record(&r, &key), Some(("code".into(), "map".into())));
        assert_eq!(read_record(&r, "other"), None);
        assert_eq!(read_record(&r[..r.len() - 1], &key), None);
        let mut bad = r.clone();
        *bad.last_mut().unwrap() = b'X';
        assert_eq!(read_record(&bad, &key), None);
        assert_ne!(key, key_of("src/a.tsx", true, "let a = 1"));
    }

    #[test]
    fn the_helper_is_served_and_the_version_names_oxc() {
        assert!(helper("@oxc-project/runtime/helpers/usingCtx").is_some());
        assert!(helper("@oxc-project/runtime/helpers/other").is_none());
        assert!(VERSION.contains("oxc 0.157.0"));
    }
}
