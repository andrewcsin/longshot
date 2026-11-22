//! longshot_ts: the game's TypeScript compiler (Modding API spec 7.2). A script mod ships its TypeScript sources and the
//! game compiles each module to JavaScript as it loads it (host/modapi/ts.c), so a mod needs no build step: oxc's parser,
//! transformer and code generator, with the options below, behind the C ABI of longshot_ts.h.
//!
//! What it does to a module, and nothing else:
//! - strips TypeScript's types (enums and namespaces are compiled, as oxc does in single-file mode);
//! - compiles JSX (a .tsx) for the automatic runtime of `longshot/ui/jsx-runtime` (spec 11.2), as mod-tools' tsc config did;
//! - lowers what is newer than ES2023 (`target: "es2023"`), the language QuickJS-ng runs;
//! - writes a source map, which host/modapi/sourcemap.c reads for a fault's stack (the output's lines are oxc's own).
//! A feature lowered with one of oxc's runtime helpers imports it (`import _usingCtx from
//! "@oxc-project/runtime/helpers/usingCtx"`, for `using`): the game provides the helpers of [`HELPERS`]
//! (third_party/oxc-runtime, served by host/modapi/ts.c) and refuses a module that needs another, naming it.
//!
//! The fake game (assets/modding/packages/mod-tools/lib/compile.js) compiles with oxc-transform, the npm build of the same oxc
//! release, with the same options: tests/test_modapi_ts.py checks the two give the same bytes for every example's sources.
//! Keep [`options`] and compile.js's `OXC_OPTIONS` together, and change [`VERSION`] with either: the game's cache of
//! compiled modules (modcache/js/) is keyed by it.
//!
//! Built by scripts/longshot_ts.py (a pinned Rust, the crates of third_party/oxc/vendor, offline) into a static library a
//! player's build links into the game. A panic inside oxc is caught here and comes back as an error.

use std::{
    ffi::{CStr, c_char, c_int},
    panic::{AssertUnwindSafe, catch_unwind},
    path::Path,
    ptr,
};

use oxc_allocator::Allocator;
use oxc_codegen::{Codegen, CodegenOptions};
use oxc_diagnostics::OxcDiagnostic;
use oxc_parser::Parser;
use oxc_semantic::SemanticBuilder;
use oxc_span::SourceType;
use oxc_transformer::{EnvOptions, JsxOptions, JsxRuntime, TransformOptions, Transformer};

/// The compiler and its options, as the cache key and the log name them. Changed with oxc's version, options() or
/// HELPERS.
pub const VERSION: &CStr = c"longshot_ts 2 (oxc 0.157.0; es2023, jsx automatic longshot/ui, source map, helpers usingCtx)";

/// The runtime helpers the game provides as modules (host/modapi/ts.c, third_party/oxc-runtime): mod-tools' OXC_HELPERS
pub const HELPERS: &[&str] = &["usingCtx"];

/// The transform options: mod-tools' OXC_OPTIONS (lib/compile.js) as oxc-transform turns them into these
/// (napi/transform's TryFrom<TransformOptions>): `{ target: "es2023", jsx: { runtime: "automatic", importSource:
/// "longshot/ui" }, sourcemap: true }`, every other option its default.
fn options() -> Result<TransformOptions, String> {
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

/// The source type oxc-transform gives `lang` and `sourceType: "module"` (oxc_napi's get_source_type): .ts, .mts and .cts
/// TypeScript, .tsx (or tsx) TypeScript with JSX, .jsx JavaScript with JSX, anything else JavaScript; always a module
fn source_type(filename: &str, tsx: bool) -> SourceType {
    let ext = Path::new(filename).extension().and_then(|e| e.to_str()).unwrap_or("");
    let ts = tsx || matches!(ext, "ts" | "mts" | "cts" | "tsx");
    let jsx = tsx || matches!(ext, "tsx" | "jsx");
    SourceType::unambiguous().with_typescript(ts).with_jsx(jsx).with_module(true)
}

/// "<file>:<line>:<col>: <message>" of a diagnostic (line and column 1-based, the column in characters), or "<file>:
/// <message>" when it names no place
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

/// What oxc's own pipeline (oxc::CompilerInterface::compile, which oxc-transform runs) does with these options: parse,
/// semantic (its errors stop it), transform (its errors stop it), code generation. Any error is the module's: the game
/// runs no module that did not compile cleanly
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

/// A copy the caller frees with lsts_free: the bytes and a NUL after them
fn give(s: &str) -> *mut c_char {
    let mut v = Vec::with_capacity(s.len() + 1);
    v.extend_from_slice(s.as_bytes());
    v.push(0);
    let b = v.into_boxed_slice();
    // (the length is found again at the free from the NUL: no NUL is inside a string this returns, see lsts_free)
    Box::into_raw(b) as *mut c_char
}

/// # Safety
/// As longshot_ts.h says: src is len bytes, filename a NUL-terminated string, the out pointers writable or NULL.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn lsts_transform(
    src: *const c_char,
    len: usize,
    filename: *const c_char,
    is_tsx: c_int,
    out: *mut *mut c_char,
    out_len: *mut usize,
    map: *mut *mut c_char,
    map_len: *mut usize,
    err: *mut *mut c_char,
) -> c_int {
    unsafe {
        for p in [out, map, err] {
            if !p.is_null() {
                *p = ptr::null_mut();
            }
        }
        for p in [out_len, map_len] {
            if !p.is_null() {
                *p = 0;
            }
        }
    }
    let fail = |msg: &str| -> c_int {
        if !err.is_null() {
            unsafe { *err = give(msg) };
        }
        0
    };
    if src.is_null() && len != 0 {
        return fail("no source");
    }
    let name = if filename.is_null() { "module.ts".to_string() } else {
        unsafe { CStr::from_ptr(filename) }.to_string_lossy().into_owned()
    };
    let bytes = if len == 0 { &[][..] } else { unsafe { std::slice::from_raw_parts(src as *const u8, len) } };
    let Ok(text) = std::str::from_utf8(bytes) else {
        return fail(&format!("{name}: not UTF-8 text"));
    };
    if text.contains('\0') {
        return fail(&format!("{name}: a NUL byte in the source"));
    }
    let want_map = !map.is_null();
    match catch_unwind(AssertUnwindSafe(|| transform(text, &name, is_tsx != 0, want_map))) {
        Ok(Ok((code, m))) => {
            if code.contains('\0') || m.as_deref().is_some_and(|m| m.contains('\0')) {
                return fail(&format!("{name}: the compiled module holds a NUL byte"));
            }
            unsafe {
                if !out.is_null() {
                    *out = give(&code);
                }
                if !out_len.is_null() {
                    *out_len = code.len();
                }
                if let (false, Some(m)) = (map.is_null(), m) {
                    if !map_len.is_null() {
                        *map_len = m.len();
                    }
                    *map = give(&m);
                }
            }
            1
        }
        Ok(Err(e)) => fail(&e),
        Err(_) => fail(&format!("{name}: the compiler failed on it (an internal error of oxc)")),
    }
}

/// # Safety
/// p is NULL or a string lsts_transform returned, freed once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn lsts_free(p: *mut c_char) {
    if p.is_null() {
        return;
    }
    unsafe {
        let n = CStr::from_ptr(p).to_bytes().len() + 1;
        drop(Box::from_raw(ptr::slice_from_raw_parts_mut(p as *mut u8, n)));
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn lsts_version() -> *const c_char {
    VERSION.as_ptr()
}
