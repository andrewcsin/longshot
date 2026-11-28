//! What the sandbox's broker asks of the game side (`host/broker.c`, `host/broker_windows.c`, `host/broker_grants.c`;
//! `docs/dev/reference/sandbox.md#the-broker`): the mod's id rule, what a manifest declares of mods' network, a
//! mod folder's, a package's or a system mod's manifest (`mod.toml` or `mod.json`, as JSON text), and a confined game's change of the
//! trust file. The broker is the game's own executable started again (`longshot --broker`), so these run in a process
//! where `game_init` never ran: none touches the host's state, the guest or the mod runtime, and each is safe from any
//! thread.

use core::ffi::{CStr, c_char, c_int, c_void};
use std::ffi::CString;
use std::path::Path;

use api::loader::trust;
use api::manifest::{self, Reader};
use content::archive::Archive;

/// A `game_manifest_net` call back's kind: a required permission that is a network one.
pub const GAME_NET_PERMISSION: c_int = 0;
/// A `game_manifest_net` call back's kind: a system mod's `"ipc"` pattern.
pub const GAME_NET_IPC: c_int = 1;

/// A manifest's bytes at most, as the loader reads it.
const MANIFEST_MAX: usize = 1 << 20;

/// Whether a permission is one of mods' network: `net:*`, `net.lan`, `net:<origin>` or `ipc`.
fn is_net(p: &str) -> bool {
    p == "net.lan" || p == "ipc" || p.starts_with("net:")
}

/// What `text` (a manifest as JSON text: [`folder_manifest`], [`package_manifest`]) declares of mods' network when it
/// is `id`'s manifest: its required permissions that are network ones (an optional one is the player's to grant when
/// the mod asks, so it is never in the bound), and, for a system mod (`system`, embedded in the program:
/// [`system_manifest`]) that requires `ipc`, its `"ipc"` patterns. `None` when it does not parse or names another id.
#[must_use]
pub fn manifest_net(text: &[u8], id: &str, system: bool) -> Option<(Vec<String>, Vec<String>)> {
    let m = manifest::parse(text, if system { Reader::System } else { Reader::Player }).ok()?;
    if m.id != id {
        return None;
    }
    let permissions = m.permissions.iter().filter(|p| is_net(p)).cloned().collect();
    let ipc = if system && m.lists("ipc") { m.ipc.clone() } else { Vec::new() };
    Some((permissions, ipc))
}

/// A package's (`.lsmod`, or a `.zip` with `mod.toml` or `mod.json` at its root) manifest as JSON text, when it has
/// one that can be read.
#[must_use]
pub fn package_manifest(path: &Path) -> Option<Vec<u8>> {
    let a = Archive::open(path, None).ok()?;
    let format = a.manifest().ok()??;
    let text = a.read(a.find(format.name())?, MANIFEST_MAX).ok()?;
    Some(manifest::file::to_json(format, &text).ok()?.into_owned())
}

/// A mod folder's manifest (`mod.toml` or `mod.json`, as the loader finds it) as JSON text: `None` when the folder
/// has no manifest, `Some(None)` when it has one that cannot be read (both files, too large, a `mod.toml` that is not
/// TOML; a `mod.json`'s text is handed as it is, for the manifest's reader to judge).
#[must_use]
pub fn folder_manifest(dir: &Path) -> Option<Option<Vec<u8>>> {
    if !manifest::file::has(dir) {
        return None;
    }
    let file = manifest::file::read(dir, MANIFEST_MAX).ok().flatten();
    Some(file.and_then(|f| f.json().ok().map(std::borrow::Cow::into_owned)))
}

/// A script system mod's manifest (`mod.toml` or `mod.json` of the files embedded in the program,
/// [`api::system_disk::built`]) as JSON text, as the loader reads it: `None` when `name` is none of them or its manifest
/// cannot be read.
#[must_use]
pub fn system_manifest(name: &str) -> Option<Vec<u8>> {
    let (_, files) = api::system_disk::built().into_iter().find(|(n, _)| *n == name)?;
    let file = |f: manifest::file::Format| files.iter().find(|(r, _)| *r == f.name()).map(|(_, b)| (f, *b));
    let (format, text) = match (file(manifest::file::Format::Toml), file(manifest::file::Format::Json)) {
        (Some(one), None) | (None, Some(one)) => one,
        _ => return None,
    };
    Some(manifest::file::to_json(format, text).ok()?.into_owned())
}

/// A confined game's request to change the trust file at `path` (`trust::request`'s form), kept when it narrows what
/// the file holds, written in place (the sandbox's rule names the file as it is): 0 kept, 1 refused, 2 the file could
/// not be read or written; and what was done, for the broker's error output.
#[must_use]
pub fn trust_record(path: &Path, payload: &[u8]) -> (c_int, String) {
    if path.as_os_str().is_empty() {
        return (2, "no trust file was named at the start".into());
    }
    let text = match std::fs::read(path) {
        Ok(t) if t.len() >= api::loader::list::LIST_MAX => {
            return (2, "the trust file is too large for a list".into());
        }
        Ok(t) => Some(t),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => None,
        Err(_) => return (2, "the trust file cannot be read".into()),
    };
    match trust::record(text.as_deref(), payload) {
        Ok((id, key, out)) => {
            if api::disk::Disk::write_in_place(&api::disk::OsDisk, path, out.as_bytes()) {
                (0, format!("{id}: {key} kept"))
            } else {
                (2, "the trust file cannot be written".into())
            }
        }
        Err(e @ trust::RecordError::NotAList(_)) => (2, e.to_string()),
        Err(e) => (1, e.to_string()),
    }
}

/// A C string as UTF-8; `None` for null or anything else.
///
/// # Safety
///
/// `p` is null or a NUL-terminated string that outlives the call.
unsafe fn utf8<'a>(p: *const c_char) -> Option<&'a str> {
    if p.is_null() {
        return None;
    }
    // SAFETY: the caller's contract: a NUL-terminated string that outlives the call.
    unsafe { CStr::from_ptr(p) }.to_str().ok()
}

/// Whether `id` is a mod's id (`"owner/name"`, as the loader takes one): 1 or 0.
///
/// # Safety
///
/// `id` is null or a NUL-terminated string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_mod_id_valid(id: *const c_char) -> c_int {
    // SAFETY: the caller's contract.
    c_int::from(unsafe { utf8(id) }.is_some_and(manifest::id_valid))
}

/// What a `mod.json`'s text declares of mods' network, when it is `id`'s manifest ([`manifest_net`]): each network
/// permission to `each(ctx, GAME_NET_PERMISSION, it)`, then each `"ipc"` pattern to `each(ctx, GAME_NET_IPC, it)`.
/// 1, or 0 (nothing called) when it does not parse or is another id's.
///
/// # Safety
///
/// `text` points at `len` readable bytes (or is null with `len` 0); `id` is null or a NUL-terminated string; `each`
/// is null or a function that may be called with `ctx` and a NUL-terminated string valid for the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_manifest_net(
    text: *const c_char,
    len: usize,
    id: *const c_char,
    system: c_int,
    each: Option<unsafe extern "C" fn(*mut c_void, c_int, *const c_char)>,
    ctx: *mut c_void,
) -> c_int {
    // SAFETY: the caller's contract.
    let Some(id) = (unsafe { utf8(id) }) else { return 0 };
    if text.is_null() {
        return 0;
    }
    // SAFETY: the caller's contract: len readable bytes at text.
    let bytes = unsafe { core::slice::from_raw_parts(text.cast::<u8>(), len) };
    let Some((permissions, ipc)) = manifest_net(bytes, id, system != 0) else { return 0 };
    if let Some(each) = each {
        let lists = [(GAME_NET_PERMISSION, permissions), (GAME_NET_IPC, ipc)];
        for (kind, item) in lists.iter().flat_map(|(k, l)| l.iter().map(move |s| (*k, s))) {
            let Ok(c) = CString::new(item.as_str()) else { continue };
            // SAFETY: the caller's contract for each and ctx; c lives until the call returns.
            unsafe { each(ctx, kind, c.as_ptr()) };
        }
    }
    1
}

/// A package's manifest as JSON text ([`package_manifest`]): its text, freed with `game_free`; null when it has none,
/// it cannot be read, or it holds a 0 byte.
///
/// # Safety
///
/// `path` is null or a NUL-terminated UTF-8 path.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_package_manifest(path: *const c_char) -> *mut c_char {
    // SAFETY: the caller's contract.
    let Some(path) = (unsafe { utf8(path) }) else { return core::ptr::null_mut() };
    package_manifest(Path::new(path))
        .and_then(|b| CString::new(b).ok())
        .map_or(core::ptr::null_mut(), CString::into_raw)
}

/// A mod folder's manifest as JSON text ([`folder_manifest`]): its text, freed with `game_free`; null when it has none,
/// it cannot be read, or it holds a 0 byte. `*found` (when not null) is 1 when the folder has a manifest file at all
/// (it is a mod's folder, read or not), else 0.
///
/// # Safety
///
/// `dir` is null or a NUL-terminated UTF-8 path; `found` is null or points at a writable `c_int`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_folder_manifest(dir: *const c_char, found: *mut c_int) -> *mut c_char {
    // SAFETY: the caller's contract.
    let got = unsafe { utf8(dir) }.and_then(|d| folder_manifest(Path::new(d)));
    if !found.is_null() {
        // SAFETY: the caller's contract: found points at a writable c_int.
        unsafe { *found = c_int::from(got.is_some()) };
    }
    got.flatten().and_then(|b| CString::new(b).ok()).map_or(core::ptr::null_mut(), CString::into_raw)
}

/// A script system mod's manifest as JSON text ([`system_manifest`]): its text, freed with `game_free`; null when
/// `name` is none of the program's, its manifest cannot be read, or it holds a 0 byte.
///
/// # Safety
///
/// `name` is null or a NUL-terminated UTF-8 string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_system_manifest(name: *const c_char) -> *mut c_char {
    // SAFETY: the caller's contract.
    let Some(name) = (unsafe { utf8(name) }) else { return core::ptr::null_mut() };
    system_manifest(name).and_then(|b| CString::new(b).ok()).map_or(core::ptr::null_mut(), CString::into_raw)
}

/// The broker's `BROKER_TRUST`: a confined game's request (`payload`, `n` bytes) to change the trust file at `path`,
/// kept when it narrows what the file holds ([`trust_record`]): 0 kept, 1 refused, 2 the file could not be read or
/// written; `why` (`cap` bytes, NUL-terminated, cut to fit) says which.
///
/// # Safety
///
/// `path` is null or a NUL-terminated UTF-8 path; `payload` points at `n` readable bytes (or is null with `n` 0);
/// `why` is null or points at `cap` writable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_trust_record(
    path: *const c_char,
    payload: *const c_void,
    n: usize,
    why: *mut c_char,
    cap: usize,
) -> c_int {
    // SAFETY: the caller's contract.
    let path = unsafe { utf8(path) }.unwrap_or_default();
    let bytes: &[u8] = if payload.is_null() {
        &[]
    } else {
        // SAFETY: the caller's contract: n readable bytes at payload.
        unsafe { core::slice::from_raw_parts(payload.cast::<u8>(), n) }
    };
    let (result, said) = trust_record(Path::new(path), bytes);
    if !why.is_null() && cap > 0 {
        let k = said.len().min(cap - 1);
        // SAFETY: the caller's contract: cap writable bytes at why; k + 1 <= cap.
        unsafe {
            core::ptr::copy_nonoverlapping(said.as_ptr(), why.cast::<u8>(), k);
            *why.add(k) = 0;
        }
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_manifest_bounds_the_grant_by_its_required_network_permissions() {
        let text = br#"{"id": "mooki/chat", "name": "Chat", "version": "1.0.0", "api": "0.3", "runtime": "js",
            "entry": "main.js", "permissions": ["net.lan", "storage"], "optionalPermissions": ["net:*"]}"#;
        let (perms, ipc) = manifest_net(text, "mooki/chat", false).expect("its manifest");
        assert_eq!(perms, vec!["net.lan".to_owned()], "an optional permission is never in the bound");
        assert!(ipc.is_empty());
        assert!(manifest_net(text, "mooki/other", false).is_none(), "another id's");
        assert!(manifest_net(b"not json", "mooki/chat", false).is_none());
    }

    #[test]
    fn a_folders_manifest_is_its_mod_toml_or_its_mod_json_as_json() {
        let dir = std::env::temp_dir().join(format!("longshot-broker-manifest-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        assert_eq!(folder_manifest(&dir), None, "no manifest: not a mod's folder");
        let toml = "id = \"mooki/chat\"\nname = \"Chat\"\nversion = \"1.0.0\"\napi = \"0.3\"\nruntime = \"js\"\n\
                    entry = \"main.js\"\npermissions = [\"net.lan\"]\n";
        std::fs::write(dir.join("mod.toml"), toml).unwrap();
        let json = folder_manifest(&dir).expect("a mod's folder").expect("read");
        let (perms, _) = manifest_net(&json, "mooki/chat", false).expect("its manifest, as JSON");
        assert_eq!(perms, vec!["net.lan".to_owned()]);
        std::fs::write(dir.join("mod.json"), "{}").unwrap();
        assert_eq!(folder_manifest(&dir), Some(None), "both files: a mod's folder that does not read");
        std::fs::remove_file(dir.join("mod.toml")).unwrap();
        assert_eq!(folder_manifest(&dir), Some(Some(b"{}".to_vec())), "a mod.json as it is");
        std::fs::write(dir.join("mod.json"), "{").unwrap();
        let text = folder_manifest(&dir).expect("a mod's folder").expect("a mod.json's text, as it is");
        assert!(manifest_net(&text, "mooki/chat", false).is_none(), "not JSON: the manifest's reader refuses it");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn the_trust_file_is_narrowed_in_place_and_never_widened() {
        let dir = std::env::temp_dir().join(format!("longshot-broker-trust-{}", std::process::id()));
        let _ = std::fs::create_dir_all(&dir);
        let path = dir.join("trust.json");
        let had = trust::edit(None, "mooki/x", "granted", "[\"memory.read\",\"memory.write\"]").unwrap();
        std::fs::write(&path, &had).unwrap();
        let (r, why) = trust_record(&path, &trust::request("mooki/x", "granted", "[\"memory.read\"]"));
        assert_eq!(r, 0, "{why}");
        let (r, _) = trust_record(&path, &trust::request("mooki/x", "granted", "[\"hooks.unsafe\"]"));
        assert_eq!(r, 1);
        let (r, _) = trust_record(Path::new(""), &trust::request("mooki/x", "granted", "[]"));
        assert_eq!(r, 2);
        let _ = std::fs::remove_dir_all(&dir);
    }
}
