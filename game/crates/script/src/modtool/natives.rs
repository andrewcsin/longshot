//! `longshot:native`: the system calls under the mod tool's JavaScript, which `shim.js` alone imports and makes into
//! `node:fs`, `node:os`, `node:zlib`, `node:crypto`, `node:child_process` and `process` (the C's host/modtool/natives.c,
//! function for function: the same names, arguments and answers).
//!
//! Paths and text are UTF-8. A refusal of the system is an `Error` with Node's `.code` (`ENOENT`, `EEXIST`, `ENOTDIR`,
//! `EISDIR`, `EACCES`, `EPERM`, `ENOTEMPTY`, `EINVAL`, `ECONNREFUSED`, else `EIO`), `.errno`, `.syscall` and `.path`, so
//! the tools' `catch (e) { if (e.code === "ENOENT") ... }` works as in Node.
//!
//! Each file native works only inside the command's folders once it is confined ([`super::fence`]): a path outside is
//! an `Error` whose `.code` is `ERR_ACCESS_DENIED` (Node's permission model's), `.reason` the refusal's stable code
//! (`modtool.fence.outside`, `.dotdot`, `.link`, `.loop`), `.permission` `FileSystemRead` or `FileSystemWrite` and
//! `.resource` the path. `confine(write, read)` confines it, once; `confined()` says to what; `tmpdir()` is the run's
//! scratch folder, inside it always.

use std::io::{self, BufRead, IsTerminal, Write};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::rc::Rc;
use std::time::{Duration, Instant, UNIX_EPOCH};

use super::fence::{FenceError, Op};
use super::state::Tool;
use super::sys;
use crate::qjs::sys::JS_PROP_C_W_E;
use crate::qjs::{Context, JsResult, ModuleDef, ModuleKind, Thrown, Val};

/// A native of the tool: the tool, the context it is called in, its arguments.
pub(super) type Native = fn(&Rc<Tool>, &Context, &[Val]) -> JsResult<Val>;

/// An object of natives, each a function holding the tool weakly (a function outliving the run says so).
pub(super) fn object_of(tool: &Rc<Tool>, cx: &Context, list: &[(&str, i32, Native)]) -> JsResult<Val> {
    let obj = cx.new_object()?;
    for &(name, length, f) in list {
        let weak = Rc::downgrade(tool);
        let func = cx.new_function(name, length, move |cx, _this, args| {
            let Some(t) = weak.upgrade() else { return Err(cx.throw_internal("longshot mod: the tool has ended")) };
            f(&t, cx, args)
        })?;
        cx.define(&obj, name, func, JS_PROP_C_W_E)?;
    }
    Ok(obj)
}

/// A module made of an object's members (each an export, and the object as `default`).
pub(super) fn module_of(cx: &Context, name: &str, obj: Val) -> JsResult<ModuleDef> {
    let mut names = Vec::new();
    for k in cx.own_keys(&obj)? {
        if let Ok(n) = k.name {
            names.push(n);
        }
    }
    cx.new_module(name, ModuleKind::Members, obj, &names)
}

// ---- arguments ----

/// The argument `i`, `undefined` when not given.
pub(super) fn arg(cx: &Context, args: &[Val], i: usize) -> Val {
    args.get(i).cloned().unwrap_or_else(|| cx.undefined())
}

/// Whether the argument `i` is given and neither `undefined` nor `null`.
pub(super) fn given(cx: &Context, args: &[Val], i: usize) -> bool {
    args.get(i).is_some_and(|v| !cx.is_undefined(v) && !cx.is_null(v))
}

/// The argument `i` as a string, a `TypeError` naming `what` when it is not one.
pub(super) fn str_arg(cx: &Context, args: &[Val], i: usize, what: &str) -> JsResult<String> {
    let v = arg(cx, args, i);
    if !cx.is_string(&v) {
        return Err(cx.throw_type(&format!("{what}: a string")));
    }
    cx.to_string_lossy(&v)
}

/// A value's bytes: a string's UTF-8, an `ArrayBuffer`'s or a typed array's (a Buffer's); a `TypeError` else.
pub(super) fn bytes_of(cx: &Context, v: &Val, what: &str) -> JsResult<Vec<u8>> {
    if cx.is_string(v) {
        return Ok(cx.to_string_lossy(v)?.into_bytes());
    }
    match cx.view_bytes_of(v)? {
        Some(b) => Ok(b),
        None => Err(cx.throw_type(&format!("{what}: a string, a Buffer or an ArrayBuffer"))),
    }
}

/// The argument `i` as an int32 (`v | 0`), `default` when not given.
pub(super) fn int_arg(cx: &Context, args: &[Val], i: usize, default: i32) -> JsResult<i32> {
    if given(cx, args, i) { cx.to_i32(&args[i]) } else { Ok(default) }
}

/// `obj[name] = v`, defined.
pub(super) fn set(cx: &Context, obj: &Val, name: &str, v: Val) -> JsResult<()> {
    cx.define(obj, name, v, JS_PROP_C_W_E)
}

/// An array of strings.
pub(super) fn string_array(cx: &Context, items: impl IntoIterator<Item = String>) -> JsResult<Val> {
    let a = cx.new_array()?;
    for (i, s) in items.into_iter().enumerate() {
        cx.define_index(&a, i as u32, cx.string(&s)?, JS_PROP_C_W_E)?;
    }
    Ok(a)
}

/// An array's elements as strings (`String(x)`), `[]` for a value that is not an array.
fn strings_of(cx: &Context, v: &Val) -> JsResult<Vec<String>> {
    if !cx.is_array(v) {
        return Ok(Vec::new());
    }
    let n = cx.length(v)?;
    let mut out = Vec::with_capacity(usize::try_from(n).unwrap_or(0));
    for i in 0..n {
        out.push(cx.to_string_lossy(&cx.get_index(v, i)?)?);
    }
    Ok(out)
}

/// An object's own string-valued members as `(name, value)`, `undefined` ones left out.
fn pairs_of(cx: &Context, v: &Val) -> JsResult<Vec<(String, String)>> {
    let mut out = Vec::new();
    for k in cx.own_keys(v)? {
        let Ok(name) = k.name else { continue };
        let value = cx.get_atom(v, &k.atom)?;
        if cx.is_undefined(&value) {
            continue;
        }
        out.push((name, cx.to_string_lossy(&value)?));
    }
    Ok(out)
}

// ---- errors, as Node's ----

/// Node's code, errno and words for a Unix errno, `None` for one the table does not name.
#[cfg(unix)]
fn errno_code(e: &io::Error) -> Option<(&'static str, i32, &'static str)> {
    Some(match e.raw_os_error()? {
        1 => ("EPERM", -1, "operation not permitted"),
        2 => ("ENOENT", -2, "no such file or directory"),
        13 => ("EACCES", -13, "permission denied"),
        17 => ("EEXIST", -17, "file already exists"),
        20 => ("ENOTDIR", -20, "not a directory"),
        21 => ("EISDIR", -21, "illegal operation on a directory"),
        22 => ("EINVAL", -22, "invalid argument"),
        39 => ("ENOTEMPTY", -39, "directory not empty"),
        111 => ("ECONNREFUSED", -111, "connection refused"),
        _ => return None,
    })
}

/// (Windows' errors are read by their kind alone)
#[cfg(not(unix))]
fn errno_code(_: &io::Error) -> Option<(&'static str, i32, &'static str)> {
    None
}

/// Node's code, errno and words for an I/O error.
#[must_use]
pub(super) fn node_code(e: &io::Error) -> (&'static str, i32, &'static str) {
    if let Some(c) = errno_code(e) {
        return c;
    }
    match e.kind() {
        io::ErrorKind::NotFound => ("ENOENT", -2, "no such file or directory"),
        io::ErrorKind::AlreadyExists => ("EEXIST", -17, "file already exists"),
        io::ErrorKind::NotADirectory => ("ENOTDIR", -20, "not a directory"),
        io::ErrorKind::IsADirectory => ("EISDIR", -21, "illegal operation on a directory"),
        io::ErrorKind::PermissionDenied => ("EACCES", -13, "permission denied"),
        io::ErrorKind::DirectoryNotEmpty => ("ENOTEMPTY", -39, "directory not empty"),
        io::ErrorKind::InvalidInput => ("EINVAL", -22, "invalid argument"),
        io::ErrorKind::ConnectionRefused => ("ECONNREFUSED", -111, "connection refused"),
        _ => ("EIO", -5, "i/o error"),
    }
}

fn io_error(cx: &Context, e: &io::Error, syscall: &str, path: Option<&str>) -> JsResult<Val> {
    let (code, errno, words) = node_code(e);
    let err = cx.new_error()?;
    let message = format!("{code}: {words}, {syscall} '{}'", path.unwrap_or(""));
    set(cx, &err, "message", cx.string(&message)?)?;
    set(cx, &err, "code", cx.string(code)?)?;
    set(cx, &err, "errno", cx.int32(errno))?;
    set(cx, &err, "syscall", cx.string(syscall)?)?;
    if let Some(p) = path {
        set(cx, &err, "path", cx.string(p)?)?;
    }
    Ok(err)
}

/// An I/O error thrown as Node's.
pub(super) fn throw_io(cx: &Context, e: &io::Error, syscall: &str, path: Option<&str>) -> Thrown {
    match io_error(cx, e, syscall, path) {
        Ok(v) => cx.throw(v),
        Err(t) => t,
    }
}

/// An `Error` with a message and a `.code`, thrown.
pub(super) fn throw_coded(cx: &Context, message: &str, code: &str) -> Thrown {
    let made = (|| -> JsResult<Val> {
        let err = cx.new_error()?;
        set(cx, &err, "message", cx.string(message)?)?;
        set(cx, &err, "code", cx.string(code)?)?;
        Ok(err)
    })();
    match made {
        Ok(v) => cx.throw(v),
        Err(t) => t,
    }
}

/// A refusal of the command's folders thrown as Node's permission model throws one (`ERR_ACCESS_DENIED`), with the
/// refusal's own code as `.reason`.
pub(super) fn throw_fence(cx: &Context, e: &FenceError, path: &str, op: Op, syscall: &str) -> Thrown {
    let made = (|| -> JsResult<Val> {
        let err = cx.new_error()?;
        set(cx, &err, "message", cx.string(&e.to_string())?)?;
        set(cx, &err, "code", cx.string("ERR_ACCESS_DENIED")?)?;
        set(cx, &err, "reason", cx.string(e.code())?)?;
        set(cx, &err, "permission", cx.string(if op.writes() { "FileSystemWrite" } else { "FileSystemRead" })?)?;
        set(cx, &err, "resource", cx.string(path)?)?;
        set(cx, &err, "syscall", cx.string(syscall)?)?;
        set(cx, &err, "path", cx.string(path)?)?;
        Ok(err)
    })();
    match made {
        Ok(v) => cx.throw(v),
        Err(t) => t,
    }
}

/// A path as Node writes it: Windows' verbatim prefix (`\\?\C:\...`, what canonicalize gives) taken off.
#[must_use]
pub(super) fn plain_path(p: &Path) -> String {
    let s = p.to_string_lossy();
    match s.strip_prefix(r"\\?\") {
        Some(rest) if rest.as_bytes().get(1) == Some(&b':') => rest.to_string(),
        Some(rest) if rest.starts_with("UNC\\") => format!(r"\\{}", &rest[4..]),
        _ => s.into_owned(),
    }
}

// ---- the file system ----

fn read_file(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let path = str_arg(cx, args, 0, "readFile")?;
    let file = tool.fenced(cx, &path, Op::Read, true, "open")?;
    match std::fs::read(&file) {
        Ok(b) => cx.array_buffer(&b),
        Err(e) => Err(throw_io(cx, &e, "open", Some(&path))),
    }
}

fn write_file(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let path = str_arg(cx, args, 0, "writeFile")?;
    let file = tool.fenced(cx, &path, Op::Write, true, "open")?;
    let data = bytes_of(cx, &arg(cx, args, 1), "writeFile: data")?;
    let append = cx.to_bool(&arg(cx, args, 2))?;
    let opened = std::fs::OpenOptions::new().write(true).create(true).append(append).truncate(!append).open(&file);
    let written = opened.and_then(|mut f| f.write_all(&data).and_then(|()| f.flush()));
    match written {
        Ok(()) => Ok(cx.undefined()),
        Err(e) => Err(throw_io(cx, &e, "open", Some(&path))),
    }
}

/// `{type: "file" | "dir" | "link" | "other", size, mtimeMs, mode}`, or `null` when there is nothing at the path.
fn stat(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let path = str_arg(cx, args, 0, "stat")?;
    let follow = !args.get(1).is_some_and(|v| !cx.is_undefined(v)) || cx.to_bool(&args[1])?;
    let file = tool.fenced(cx, &path, Op::Look, follow, if follow { "stat" } else { "lstat" })?;
    let meta = if follow { std::fs::metadata(&file) } else { std::fs::symlink_metadata(&file) };
    let Ok(m) = meta else { return Ok(cx.null()) };
    let ty = if m.file_type().is_symlink() {
        "link"
    } else if m.is_dir() {
        "dir"
    } else if m.is_file() {
        "file"
    } else {
        "other"
    };
    let mtime =
        m.modified().ok().and_then(|t| t.duration_since(UNIX_EPOCH).ok()).map_or(0.0, |d| d.as_secs_f64() * 1000.0);
    #[cfg(unix)]
    let mode = {
        use std::os::unix::fs::MetadataExt;
        m.mode() as i32
    };
    #[cfg(not(unix))]
    let mode = if m.permissions().readonly() { 0o444 } else { 0o666 };
    let o = cx.new_object()?;
    set(cx, &o, "type", cx.string(ty)?)?;
    set(cx, &o, "size", cx.float64(m.len() as f64))?;
    set(cx, &o, "mtimeMs", cx.float64(mtime))?;
    set(cx, &o, "mode", cx.int32(mode))?;
    Ok(o)
}

fn readdir(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let path = str_arg(cx, args, 0, "readdir")?;
    let dir = tool.fenced(cx, &path, Op::Read, true, "scandir")?;
    let names = std::fs::read_dir(&dir).and_then(|d| {
        d.map(|e| e.map(|e| e.file_name().to_string_lossy().into_owned())).collect::<io::Result<Vec<_>>>()
    });
    match names {
        Ok(n) => string_array(cx, n),
        Err(e) => Err(throw_io(cx, &e, "scandir", Some(&path))),
    }
}

/// One path's call, checked for `op` (`follow`: a link at its end followed), its error Node's naming `what`.
fn path_op(
    tool: &Tool,
    cx: &Context,
    args: &[Val],
    what: &str,
    op: Op,
    follow: bool,
    call: fn(&Path) -> io::Result<()>,
) -> JsResult<Val> {
    let path = str_arg(cx, args, 0, what)?;
    let file = tool.fenced(cx, &path, op, follow, what)?;
    match call(&file) {
        Ok(()) => Ok(cx.undefined()),
        Err(e) => Err(throw_io(cx, &e, what, Some(&path))),
    }
}

fn mkdir(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    path_op(tool, cx, args, "mkdir", Op::MakeDir, false, |p| std::fs::create_dir(p))
}
fn rmdir(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    path_op(tool, cx, args, "rmdir", Op::Write, false, |p| std::fs::remove_dir(p))
}
fn unlink(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    path_op(tool, cx, args, "unlink", Op::Write, false, |p| std::fs::remove_file(p))
}
fn chdir(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    path_op(tool, cx, args, "chdir", Op::Read, true, |p| std::env::set_current_dir(p))
}

/// Two paths' call: the first checked for `a` (`follow_a`), the second for writing (`follow_b`).
fn two_op(
    tool: &Tool,
    cx: &Context,
    args: &[Val],
    what: &str,
    (a_op, follow_a, follow_b): (Op, bool, bool),
    call: fn(&Path, &Path) -> io::Result<()>,
) -> JsResult<Val> {
    let a = str_arg(cx, args, 0, what)?;
    let b = str_arg(cx, args, 1, what)?;
    let from = tool.fenced(cx, &a, a_op, follow_a, what)?;
    let to = tool.fenced(cx, &b, Op::Write, follow_b, what)?;
    match call(&from, &to) {
        Ok(()) => Ok(cx.undefined()),
        Err(e) => Err(throw_io(cx, &e, what, Some(&a))),
    }
}

fn rename(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    two_op(tool, cx, args, "rename", (Op::Write, false, false), |a, b| std::fs::rename(a, b))
}
fn copy_file(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    // (the bytes and the permissions, as the C's copy did)
    two_op(tool, cx, args, "copyfile", (Op::Read, true, true), |a, b| std::fs::copy(a, b).map(|_| ()))
}

fn realpath(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let path = str_arg(cx, args, 0, "realpath")?;
    let file = tool.fenced(cx, &path, Op::Read, true, "realpath")?;
    match std::fs::canonicalize(&file) {
        Ok(p) => cx.string(&plain_path(&p)),
        Err(e) => Err(throw_io(cx, &e, "realpath", Some(&path))),
    }
}

/// confine(write, read): the command confined to these folders (each a path; `write`'s read and written, `read`'s
/// read only), besides the SDK's and the scratch folder: once, before the mod's code runs. A second call, or a folder
/// that is the file system's root, is refused (an Error whose `.code` is the refusal's: `modtool.fence.sealed`,
/// `modtool.fence.too_wide`).
fn confine(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let paths = |v: Vec<String>| v.into_iter().map(PathBuf::from).collect::<Vec<_>>();
    let write = paths(strings_of(cx, &arg(cx, args, 0))?);
    let read = paths(strings_of(cx, &arg(cx, args, 1))?);
    let cwd = std::env::current_dir().unwrap_or_default();
    let sealed = tool.fence.borrow_mut().seal(&cwd, &write, &read);
    sealed.map_err(|e| throw_coded(cx, &e.to_string(), e.code()))?;
    Ok(cx.undefined())
}

/// confined(): `null` while the command is not confined; else its folders, `[[path, writable], ...]` (resolved).
fn confined(tool: &Rc<Tool>, cx: &Context, _: &[Val]) -> JsResult<Val> {
    let fence = tool.fence.borrow();
    if !fence.is_sealed() {
        return Ok(cx.null());
    }
    let a = cx.new_array()?;
    for (i, r) in fence.roots().enumerate() {
        let pair = cx.new_array()?;
        cx.define_index(&pair, 0, cx.string(&plain_path(&r.path))?, JS_PROP_C_W_E)?;
        cx.define_index(&pair, 1, cx.bool(r.write), JS_PROP_C_W_E)?;
        cx.define_index(&a, i as u32, pair, JS_PROP_C_W_E)?;
    }
    Ok(a)
}

/// tmpdir(): the run's scratch folder (`<system temp>/longshot-mod-<pid>-<random>`, this user's alone), made at the
/// first call and removed with what is in it at the command's end; inside the command's folders always.
fn tmpdir(tool: &Rc<Tool>, cx: &Context, _: &[Val]) -> JsResult<Val> {
    if !tool.scratch_made.get() {
        let made = std::fs::create_dir_all(&tool.scratch);
        #[cfg(unix)]
        let made = made.and_then(|()| {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(&tool.scratch, std::fs::Permissions::from_mode(0o700))
        });
        let shown = plain_path(&tool.scratch);
        made.map_err(|e| throw_io(cx, &e, "mkdtemp", Some(&shown)))?;
        tool.scratch_made.set(true);
    }
    cx.string(&plain_path(&tool.scratch))
}

fn cwd(_: &Rc<Tool>, cx: &Context, _: &[Val]) -> JsResult<Val> {
    let dir = std::env::current_dir().map_or_else(|_| ".".to_string(), |p| plain_path(&p));
    cx.string(&dir)
}

// ---- text ----

fn utf8_encode(_: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let s = cx.to_string_lossy(&arg(cx, args, 0))?;
    cx.array_buffer(s.as_bytes())
}

/// Bytes as text: UTF-8, each broken sequence's longest start one U+FFFD (WHATWG's decoder, as Node's toString).
fn utf8_decode(_: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let b = bytes_of(cx, &arg(cx, args, 0), "utf8Decode")?;
    cx.string(&String::from_utf8_lossy(&b))
}

// ---- deflate, CRC-32, SHA-256, random bytes ----

/// deflate(bytes, level, zlib): raw deflate, or with zlib's header and Adler-32.
fn deflate(_: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let data = bytes_of(cx, &arg(cx, args, 0), "zlib")?;
    let level = int_arg(cx, args, 1, 6)?;
    let level = if level < 0 { 6 } else { level.min(9) } as u8;
    let zlib = cx.to_bool(&arg(cx, args, 2))?;
    cx.array_buffer(&deflated(&data, level, zlib))
}

/// The deflate of `data`: nothing is one empty last block (with zlib's header and the Adler-32 of nothing), as zlib
/// writes it.
#[must_use]
pub(super) fn deflated(data: &[u8], level: u8, zlib: bool) -> Vec<u8> {
    if data.is_empty() {
        return if zlib { vec![0x78, 0x9c, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01] } else { vec![0x03, 0x00] };
    }
    if zlib {
        miniz_oxide::deflate::compress_to_vec_zlib(data, level)
    } else {
        miniz_oxide::deflate::compress_to_vec(data, level)
    }
}

/// inflate(bytes, zlib): an Error with `.code` `Z_DATA_ERROR` when the bytes are not a whole stream.
fn inflate(_: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let data = bytes_of(cx, &arg(cx, args, 0), "zlib")?;
    let zlib = cx.to_bool(&arg(cx, args, 1))?;
    let out = if zlib {
        miniz_oxide::inflate::decompress_to_vec_zlib(&data)
    } else {
        miniz_oxide::inflate::decompress_to_vec(&data)
    };
    match out {
        Ok(b) => cx.array_buffer(&b),
        Err(_) => Err(throw_coded(cx, "invalid compressed data", "Z_DATA_ERROR")),
    }
}

/// CRC-32 (zlib's), continued from `start`.
#[must_use]
pub(super) fn crc32(data: &[u8], start: u32) -> u32 {
    let mut table = [0u32; 256];
    for (i, t) in table.iter_mut().enumerate() {
        let mut c = i as u32;
        for _ in 0..8 {
            c = if c & 1 != 0 { 0xEDB8_8320 ^ (c >> 1) } else { c >> 1 };
        }
        *t = c;
    }
    let mut c = !start;
    for &b in data {
        c = table[((c ^ u32::from(b)) & 0xFF) as usize] ^ (c >> 8);
    }
    !c
}

fn crc32_native(_: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let data = bytes_of(cx, &arg(cx, args, 0), "crc32")?;
    let start = if given(cx, args, 1) { cx.to_f64(&args[1])? as u32 } else { 0 };
    Ok(cx.uint32(crc32(&data, start)))
}

fn zstd(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let data = bytes_of(cx, &arg(cx, args, 0), "zstd")?;
    let dict = if given(cx, args, 1) { Some(bytes_of(cx, &args[1], "zstd: the dictionary")?) } else { None };
    match tool.host.zstd(&data, dict.as_deref()) {
        Ok(b) => cx.array_buffer(&b),
        Err(why) => Err(throw_coded(cx, &why, "Z_DATA_ERROR")),
    }
}

fn sha256(_: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let data = bytes_of(cx, &arg(cx, args, 0), "sha256")?;
    cx.string(&crate::sha256::hex(&[&data]))
}

fn random_bytes(_: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let n = int_arg(cx, args, 0, 0)?;
    let Ok(n) = usize::try_from(n) else { return Err(cx.throw_range("randomBytes: 0 to 1 MB")) };
    if n > 1 << 20 {
        return Err(cx.throw_range("randomBytes: 0 to 1 MB"));
    }
    match sys::random_bytes(n) {
        Ok(b) => cx.array_buffer(&b),
        Err(e) => Err(throw_io(cx, &e, "randomBytes", None)),
    }
}

// ---- the process ----

fn write(_: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let fd = int_arg(cx, args, 0, 1)?;
    let data = bytes_of(cx, &arg(cx, args, 1), "write")?;
    // (a closed pipe is not the command's failure: what it wrote goes nowhere, as Node's EPIPE is ignored there)
    if fd == 2 {
        let mut e = io::stderr().lock();
        let _ = e.write_all(&data).and_then(|()| e.flush());
    } else {
        let mut o = io::stdout().lock();
        let _ = o.write_all(&data).and_then(|()| o.flush());
    }
    Ok(cx.undefined())
}

fn isatty(_: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let fd = int_arg(cx, args, 0, 1)?;
    let tty = match fd {
        0 => io::stdin().is_terminal(),
        1 => io::stdout().is_terminal(),
        2 => io::stderr().is_terminal(),
        _ => false,
    };
    Ok(cx.bool(tty))
}

/// readLine(fd): a line of the standard input (what the person types at the terminal) without its end; `null` at the
/// input's end. `longshot mod allow`'s question.
fn read_line(_: &Rc<Tool>, cx: &Context, _: &[Val]) -> JsResult<Val> {
    let mut line = Vec::new();
    match io::stdin().lock().read_until(b'\n', &mut line) {
        Ok(0) | Err(_) => Ok(cx.null()),
        Ok(_) => {
            while line.last().is_some_and(|&c| c == b'\n' || c == b'\r') {
                line.pop();
            }
            cx.string(&String::from_utf8_lossy(&line))
        }
    }
}

/// exit(code): the command ends with that code. The interpreter is stopped (the tool's interrupt), not the process:
/// [`super::run`] gives the code back to the game's main, which returns it.
fn exit(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let code = int_arg(cx, args, 0, 0)?;
    let _ = io::stdout().flush();
    let _ = io::stderr().flush();
    tool.exit.set(Some(code));
    Err(cx.throw_internal("process.exit"))
}

fn env(_: &Rc<Tool>, cx: &Context, _: &[Val]) -> JsResult<Val> {
    let o = cx.new_object()?;
    for (k, v) in std::env::vars_os() {
        let k = k.to_string_lossy();
        // (Windows' per-drive folders, "=C:", are not variables)
        if k.is_empty() || k.starts_with('=') {
            continue;
        }
        set(cx, &o, &k, cx.string(&v.to_string_lossy())?)?;
    }
    Ok(o)
}

fn system(_: &Rc<Tool>, cx: &Context, _: &[Val]) -> JsResult<Val> {
    let o = cx.new_object()?;
    let (platform, home_var, home_default) = if cfg!(windows) {
        ("win32", "USERPROFILE", "C:\\")
    } else if cfg!(target_os = "macos") {
        ("darwin", "HOME", "/")
    } else {
        ("linux", "HOME", "/")
    };
    let home = std::env::var(home_var).ok().filter(|h| !h.is_empty()).unwrap_or_else(|| home_default.to_string());
    let tmp = plain_path(&std::env::temp_dir());
    let tmp = if tmp.len() > 1 { tmp.trim_end_matches(['/', '\\']).to_string() } else { tmp };
    set(cx, &o, "platform", cx.string(platform)?)?;
    set(cx, &o, "homedir", cx.string(&home)?)?;
    set(cx, &o, "tmpdir", cx.string(&tmp)?)?;
    set(cx, &o, "hostname", cx.string(&sys::hostname())?)?;
    set(cx, &o, "pid", cx.uint32(std::process::id()))?;
    set(cx, &o, "arch", cx.string(if cfg!(target_arch = "aarch64") { "arm64" } else { "x64" })?)?;
    Ok(o)
}

fn sleep(_: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let ms = int_arg(cx, args, 0, 0)?;
    if let Ok(ms) = u64::try_from(ms) {
        std::thread::sleep(Duration::from_millis(ms));
    }
    Ok(cx.undefined())
}

fn pid_alive(_: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let pid = int_arg(cx, args, 0, 0)?;
    Ok(cx.bool(u32::try_from(pid).is_ok_and(|p| p > 0 && sys::pid_alive(p))))
}

// ---- processes ----

/// A command of (file, args, cwd, env): `env` an object replaces the environment, `undefined` keeps this one's.
fn command_of(cx: &Context, args: &[Val], what: &str) -> JsResult<(String, Command)> {
    let file = str_arg(cx, args, 0, &format!("{what}: the file"))?;
    let mut cmd = Command::new(&file);
    cmd.args(strings_of(cx, &arg(cx, args, 1))?);
    if args.get(2).is_some_and(|v| cx.is_string(v)) {
        cmd.current_dir(cx.to_string_lossy(&args[2])?);
    }
    if args.get(3).is_some_and(|v| cx.is_object(v)) {
        cmd.env_clear();
        cmd.envs(pairs_of(cx, &args[3])?);
    }
    Ok((file, cmd))
}

/// An exit status as Node gives it: the code, or 128 and the signal that ended it.
fn status_of(s: std::process::ExitStatus) -> i32 {
    if let Some(c) = s.code() {
        return c;
    }
    #[cfg(unix)]
    {
        use std::os::unix::process::ExitStatusExt;
        128 + s.signal().unwrap_or(0)
    }
    #[cfg(not(unix))]
    {
        128
    }
}

/// spawnSync(file, args, cwd, env, inherit, input): `{status, stdout, stderr}` (ArrayBuffers, empty when inherited),
/// or `{error, status: null}` when it could not start.
fn spawn_sync(_: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let (_, mut cmd) = command_of(cx, args, "spawnSync")?;
    let inherit = cx.to_bool(&arg(cx, args, 4))?;
    let input = if given(cx, args, 5) { Some(bytes_of(cx, &args[5], "spawnSync: input")?) } else { None };
    cmd.stdin(if input.is_some() { Stdio::piped() } else { Stdio::inherit() });
    let out_mode = || if inherit { Stdio::inherit() } else { Stdio::piped() };
    cmd.stdout(out_mode()).stderr(out_mode());
    let o = cx.new_object()?;
    let child = cmd.spawn();
    let mut child = match child {
        Ok(c) => c,
        Err(e) => {
            set(cx, &o, "error", cx.string(node_code(&e).0)?)?;
            set(cx, &o, "status", cx.null())?;
            set(cx, &o, "stdout", cx.array_buffer(&[])?)?;
            set(cx, &o, "stderr", cx.array_buffer(&[])?)?;
            return Ok(o);
        }
    };
    // (the input written from a thread of its own: a child that fills its output pipe before reading all of its input
    //  would wait on us while we wait on it)
    let writer = match (child.stdin.take(), input) {
        (Some(mut stdin), Some(input)) => Some(std::thread::spawn(move || {
            let _ = stdin.write_all(&input);
        })),
        _ => None,
    };
    let output = child.wait_with_output();
    if let Some(w) = writer {
        let _ = w.join();
    }
    match output {
        Ok(out) => {
            set(cx, &o, "status", cx.int32(status_of(out.status)))?;
            set(cx, &o, "stdout", cx.array_buffer(&out.stdout)?)?;
            set(cx, &o, "stderr", cx.array_buffer(&out.stderr)?)?;
        }
        Err(e) => {
            set(cx, &o, "error", cx.string(node_code(&e).0)?)?;
            set(cx, &o, "status", cx.null())?;
            set(cx, &o, "stdout", cx.array_buffer(&[])?)?;
            set(cx, &o, "stderr", cx.array_buffer(&[])?)?;
        }
    }
    Ok(o)
}

/// spawnDetached(file, args, cwd, env, log): the process started on its own (its own process group, no window of
/// ours), its output into the file `log` names (or nowhere); its pid.
fn spawn_detached(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let (file, mut cmd) = command_of(cx, args, "spawn")?;
    let log = if args.get(4).is_some_and(|v| cx.is_string(v)) { Some(cx.to_string_lossy(&args[4])?) } else { None };
    cmd.stdin(Stdio::null());
    match &log {
        Some(path) => {
            let at = tool.fenced(cx, path, Op::Write, true, "open")?;
            let f = std::fs::File::create(&at).map_err(|e| throw_io(cx, &e, "open", Some(path)))?;
            let g = f.try_clone().map_err(|e| throw_io(cx, &e, "open", Some(path)))?;
            cmd.stdout(f).stderr(g);
        }
        None => {
            cmd.stdout(Stdio::null()).stderr(Stdio::null());
        }
    }
    sys::detach(&mut cmd);
    match cmd.spawn() {
        // (the child is not waited for: it is the game, which outlives the command)
        Ok(child) => Ok(cx.float64(f64::from(child.id()))),
        Err(e) => Err(throw_io(cx, &e, "spawn", Some(&file))),
    }
}

// ---- the control bridge's client: a local socket (Linux) or named pipe (Windows), a line at a time ----

/// Connections open at once, at most.
const SOCKS: usize = 8;

/// One open connection and what came in of it past the last line taken.
pub(super) struct Sock {
    stream: sys::Stream,
    pending: Vec<u8>,
}

fn connect(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let path = str_arg(cx, args, 0, "connect")?;
    let slot = {
        let socks = tool.socks.borrow();
        (0..SOCKS).find(|&k| socks.get(k).is_none_or(Option::is_none))
    };
    let Some(k) = slot else { return Err(cx.throw_range(&format!("connect: {SOCKS} connections at most"))) };
    let stream = sys::Stream::connect(&path).map_err(|e| throw_io(cx, &e, "connect", Some(&path)))?;
    let mut socks = tool.socks.borrow_mut();
    if socks.len() <= k {
        socks.resize_with(k + 1, || None);
    }
    socks[k] = Some(Sock { stream, pending: Vec::new() });
    Ok(cx.int32(k as i32))
}

fn sock_index(tool: &Tool, cx: &Context, v: &Val) -> JsResult<Option<usize>> {
    let k = cx.to_i32(v)?;
    let socks = tool.socks.borrow();
    Ok(usize::try_from(k).ok().filter(|&k| socks.get(k).is_some_and(Option::is_some)))
}

fn send(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let Some(k) = sock_index(tool, cx, &arg(cx, args, 0))? else {
        return Err(cx.throw_range("send: not a connection"));
    };
    let line = cx.to_string_lossy(&arg(cx, args, 1))?;
    let mut socks = tool.socks.borrow_mut();
    let Some(s) = socks[k].as_mut() else { return Ok(cx.bool(false)) };
    Ok(cx.bool(s.stream.write_all(line.as_bytes()).is_ok()))
}

/// What one look at a connection gave.
enum Line {
    /// A whole line.
    Text(String),
    /// None in the time given.
    Timeout,
    /// The connection ended.
    End,
}

fn take_line(pending: &mut Vec<u8>) -> Option<String> {
    let at = pending.iter().position(|&b| b == b'\n')?;
    let mut line: Vec<u8> = pending.drain(..=at).collect();
    line.pop();
    if line.last() == Some(&b'\r') {
        line.pop();
    }
    Some(String::from_utf8_lossy(&line).into_owned())
}

fn next_line(s: &mut Sock, ms: i32) -> Line {
    let start = Instant::now();
    let mut chunk = vec![0u8; 65536];
    loop {
        if let Some(line) = take_line(&mut s.pending) {
            return Line::Text(line);
        }
        let left = if ms < 0 {
            None
        } else {
            let spent = start.elapsed().as_millis();
            let ms = u128::from(ms.unsigned_abs());
            if spent >= ms {
                return Line::Timeout;
            }
            Some(Duration::from_millis((ms - spent) as u64))
        };
        match s.stream.read_some(&mut chunk, left) {
            Ok(Some(0)) | Err(_) => return Line::End,
            Ok(Some(n)) => s.pending.extend_from_slice(&chunk[..n]),
            Ok(None) => {}
        }
    }
}

/// recvLine(k, ms): the next line (without its end); `null` when none came in `ms` (below 0: wait for it); `false` at
/// the connection's end.
fn recv_line(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    let Some(k) = sock_index(tool, cx, &arg(cx, args, 0))? else {
        return Err(cx.throw_range("recvLine: not a connection"));
    };
    let ms = int_arg(cx, args, 1, -1)?;
    let got = {
        let mut socks = tool.socks.borrow_mut();
        let Some(s) = socks[k].as_mut() else { return Ok(cx.bool(false)) };
        next_line(s, ms)
    };
    match got {
        Line::Text(t) => cx.string(&t),
        Line::Timeout => Ok(cx.null()),
        Line::End => Ok(cx.bool(false)),
    }
}

fn close(tool: &Rc<Tool>, cx: &Context, args: &[Val]) -> JsResult<Val> {
    if let Some(k) = sock_index(tool, cx, &arg(cx, args, 0))? {
        tool.socks.borrow_mut()[k] = None;
    }
    Ok(cx.undefined())
}

const NATIVES: &[(&str, i32, Native)] = &[
    ("readFile", 1, read_file),
    ("writeFile", 3, write_file),
    ("stat", 2, stat),
    ("readdir", 1, readdir),
    ("mkdir", 1, mkdir),
    ("rmdir", 1, rmdir),
    ("unlink", 1, unlink),
    ("chdir", 1, chdir),
    ("rename", 2, rename),
    ("copyFile", 2, copy_file),
    ("realpath", 1, realpath),
    ("confine", 2, confine),
    ("confined", 0, confined),
    ("tmpdir", 0, tmpdir),
    ("cwd", 0, cwd),
    ("utf8Encode", 1, utf8_encode),
    ("utf8Decode", 1, utf8_decode),
    ("deflate", 3, deflate),
    ("inflate", 2, inflate),
    ("crc32", 2, crc32_native),
    ("zstdDecompress", 2, zstd),
    ("sha256", 1, sha256),
    ("randomBytes", 1, random_bytes),
    ("write", 2, write),
    ("isatty", 1, isatty),
    ("readLine", 1, read_line),
    ("exit", 1, exit),
    ("env", 0, env),
    ("system", 0, system),
    ("sleep", 1, sleep),
    ("pidAlive", 1, pid_alive),
    ("spawnSync", 6, spawn_sync),
    ("spawnDetached", 5, spawn_detached),
    ("connect", 1, connect),
    ("send", 2, send),
    ("recvLine", 2, recv_line),
    ("close", 1, close),
];

/// The object `longshot:native` is made of: its functions and `argv` (the exe's command line).
pub(super) fn object(tool: &Rc<Tool>, cx: &Context) -> JsResult<Val> {
    let o = object_of(tool, cx, NATIVES)?;
    set(cx, &o, "argv", string_array(cx, tool.argv.iter().cloned())?)?;
    Ok(o)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn crc32_is_zlibs() {
        assert_eq!(crc32(b"", 0), 0);
        assert_eq!(crc32(b"123456789", 0), 0xCBF4_3926);
        // (continued: the CRC of the whole is that of its second part from the first's)
        assert_eq!(crc32(b"6789", crc32(b"12345", 0)), 0xCBF4_3926);
    }

    #[test]
    fn deflate_round_trips_and_nothing_is_one_block() {
        let data = b"the quick brown fox jumps over the lazy dog, the quick brown fox".repeat(8);
        for zlib in [false, true] {
            let d = deflated(&data, 6, zlib);
            let back = if zlib {
                miniz_oxide::inflate::decompress_to_vec_zlib(&d)
            } else {
                miniz_oxide::inflate::decompress_to_vec(&d)
            };
            assert_eq!(back.unwrap(), data);
        }
        assert_eq!(deflated(b"", 6, false), [3, 0]);
        assert!(miniz_oxide::inflate::decompress_to_vec_zlib(&deflated(b"", 6, true)).unwrap().is_empty());
    }

    #[test]
    fn io_errors_get_nodes_codes() {
        let e = io::Error::from(io::ErrorKind::NotFound);
        assert_eq!(node_code(&e).0, "ENOENT");
        let e = io::Error::from(io::ErrorKind::AlreadyExists);
        assert_eq!(node_code(&e).0, "EEXIST");
        let e = io::Error::other("x");
        assert_eq!(node_code(&e).0, "EIO");
    }

    #[test]
    fn lines_are_taken_whole_without_their_end() {
        let mut p = b"one\r\ntwo\nthr".to_vec();
        assert_eq!(take_line(&mut p).as_deref(), Some("one"));
        assert_eq!(take_line(&mut p).as_deref(), Some("two"));
        assert_eq!(take_line(&mut p), None);
        assert_eq!(p, b"thr");
    }

    #[test]
    fn verbatim_paths_lose_their_prefix() {
        assert_eq!(plain_path(Path::new(r"\\?\C:\Games\x")), r"C:\Games\x");
        assert_eq!(plain_path(Path::new(r"\\?\UNC\srv\share")), r"\\srv\share");
        assert_eq!(plain_path(Path::new("/home/x")), "/home/x");
    }
}
