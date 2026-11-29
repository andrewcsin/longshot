//! The game's broker ops the builder serves itself on the game's channel ([`crate::channel`]; docs/dev/reference/
//! sandbox.md, "The broker"): the builder runs unconfined, as the player, so each op holds to a rule of its own and
//! nothing the game says widens it.
//!
//! - `open` `{"what": "<a link or a path>"}`: an https link under Longshot's pages or the stamp's `crash_issue=`
//!   address opened in the browser; a folder, or a `.txt`/`.json`/`.log` file, under the game folder's `logs/` and
//!   `bug-reports/` (an organized folder's `diagnostics/` ones) opened with what the system opens it with. A file is
//!   copied first into the builder's own folder, so a link the game swaps in after the check is never what the viewer
//!   opens. One a second (`busy` sooner); a refusal is `refused` and does not count.
//! - `trust` `{"id": "<mod>", "key": "accepted" | "granted", "value": "<text>"}`: a change of the profile's
//!   `trust.json` kept only when it narrows what the file holds, a grant taken back (`api::loader::trust::record`,
//!   the game's own rule), written in place under the profile's edit lock. Code accepted and an unsafe grant added are
//!   `refused`: the game may have been taken over. At most [`TRUST_MAX`] kept a run (`busy` after).

use crate::channel::OpError;
use serde_json::{Value, json};
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use std::time::{Duration, Instant};

/// The longest link or path `open` takes (host/broker_frame.h `BROKER_URL_MAX`).
pub const URL_MAX: usize = 4096;
/// Longshot's own pages: a link under them is always allowed.
pub const LONGSHOT_PAGES: &str = "https://git.magicbean.dev/MagicBeanDev/Longshot/";
/// The largest file `open` copies.
const COPY_MAX: u64 = 64 << 20;
/// How many copies are kept at once (the oldest removed first: time enough for the viewer to read it).
const COPIES: usize = 4;
/// The least time between two opens.
const OPEN_EVERY: Duration = Duration::from_secs(1);

/// The `trust` changes kept a run, at most (`api::loader::trust::RECORDS_MAX`).
pub const TRUST_MAX: usize = api::loader::trust::RECORDS_MAX;
/// How long `trust` waits for another edit of the profile to finish.
const TRUST_WAIT: Duration = if cfg!(test) { Duration::from_millis(150) } else { Duration::from_secs(2) };

/// The ops' state for one run of the game.
#[derive(Default)]
pub struct Broker {
    opened_at: Mutex<Option<Instant>>,
    trusted: Mutex<usize>,
    copies: Mutex<Copies>,
}

#[derive(Default)]
struct Copies {
    dir: Option<PathBuf>,
    made: std::collections::VecDeque<PathBuf>,
    seq: u32,
}

impl Drop for Copies {
    fn drop(&mut self) {
        if let Some(d) = &self.dir {
            let _ = std::fs::remove_dir_all(d);
        }
    }
}

/// Whether `s` holds no control character, no space and no quote or bracket a shell or a viewer may read otherwise,
/// and is at most [`URL_MAX`] bytes (`broker_url_clean`).
#[must_use]
pub fn clean(s: &str) -> bool {
    !s.is_empty()
        && s.len() <= URL_MAX
        && s.bytes().all(|c| c > 0x20 && c != 0x7f && !matches!(c, b'"' | b'\'' | b'\\' | b'`' | b'<' | b'>'))
}

/// Whether the path after a prefix (up to its query or fragment) stays under it: no `.` or `..` segment, and no
/// `.`, `/` or `\` percent-encoded (`%2e`, `%2f`, `%5c`), which a browser would read as one.
fn rest_ok(rest: &str) -> bool {
    let path = &rest[..rest.find(['?', '#']).unwrap_or(rest.len())];
    let lower = path.to_ascii_lowercase();
    path.split('/').all(|seg| seg != "." && seg != "..") && !["%2e", "%2f", "%5c"].iter().any(|e| lower.contains(e))
}

/// Whether `url` is an https link under one of `prefixes` (each an https address; a prefix not ending in `/` is
/// followed by the end, `/`, `?` or `#`), clean ([`clean`]) and staying under it (`broker_url_allowed`).
#[must_use]
pub fn url_allowed(url: &str, prefixes: &[&str]) -> bool {
    if !clean(url) || url.len() < 9 || !url.starts_with("https://") {
        return false;
    }
    prefixes.iter().any(|p| {
        p.len() >= 9
            && p.starts_with("https://")
            && url.starts_with(p)
            && (p.ends_with('/') || url.len() == p.len() || matches!(url.as_bytes()[p.len()], b'/' | b'?' | b'#'))
            && rest_ok(&url[p.len()..])
    })
}

/// Whether `real` (made whole, links followed) is a folder (`is_dir`), or a `.txt`/`.json`/`.log` file, under one of
/// `roots` (`broker_path_allowed`): never anything else, as the system would run a program for a `.desktop` file, a
/// script or an `.exe`.
#[must_use]
pub fn path_allowed(real: &Path, is_dir: bool, roots: &[PathBuf]) -> bool {
    let Some(text) = real.to_str() else { return false };
    // (Linux: no space either, as a link; Windows' folders have spaces, never a control character or a quote)
    let plain = if cfg!(windows) {
        // (canonicalize's \\?\ form; a ':' only the drive's: no alternate stream)
        let t = text.strip_prefix(r"\\?\").unwrap_or(text);
        t.bytes().all(|c| c >= 0x20 && c != 0x7f && c != b'"') && t.match_indices(':').all(|(i, _)| i == 1)
    } else {
        clean(text)
    };
    if !real.is_absolute() || !plain {
        return false;
    }
    if real.components().any(|c| matches!(c, std::path::Component::ParentDir | std::path::Component::CurDir)) {
        return false;
    }
    roots.iter().any(|r| real.starts_with(r))
        && (is_dir
            || real.extension().and_then(|e| e.to_str()).is_some_and(|e| {
                ["txt", "json", "log"].iter().any(|k| if cfg!(windows) { e.eq_ignore_ascii_case(k) } else { e == *k })
            }))
}

/// The game folder's folders `open` allows, made whole: its `logs/` and `bug-reports/` (an organized folder's under
/// `diagnostics/`, `data/image.bin` being there), each made when it is not there.
#[must_use]
pub fn open_roots(game: &Path) -> Vec<PathBuf> {
    let base = if game.join("data").join("image.bin").exists() { game.join("diagnostics") } else { game.to_path_buf() };
    ["logs", "bug-reports"]
        .iter()
        .filter_map(|leaf| {
            let p = base.join(leaf);
            let _ = std::fs::create_dir_all(&p);
            std::fs::canonicalize(&p).ok().filter(|r| r.is_dir())
        })
        .collect()
}

/// The stamp's `crash_issue=` address, its query and fragment cut: the issue page a crash's report links to.
fn issue_prefix(game: &Path) -> Option<String> {
    let mut stamp = String::new();
    use std::io::Read;
    std::fs::File::open(game.join("longshot_version.txt")).ok()?.take(16 << 10).read_to_string(&mut stamp).ok()?;
    let a = crash::names::stamp_address(&stamp, "crash_issue")?;
    Some(a[..a.find(['?', '#']).unwrap_or(a.len())].to_owned())
}

impl Broker {
    /// `trust`: see the module's text. `profile` is the profile folder the game plays.
    pub fn trust(&self, profile: &Path, args: &Value) -> Result<Value, OpError> {
        use api::loader::trust;
        let field = |k: &str| args.get(k).and_then(Value::as_str);
        let (Some(id), Some(key), Some(value)) = (field("id"), field("key"), field("value")) else {
            return Err(OpError::new("bad_args", "trust takes args.id, args.key and args.value, three strings"));
        };
        if args.as_object().is_some_and(|a| a.len() != 3) {
            return Err(OpError::new("bad_args", "trust takes id, key and value alone"));
        }
        let mut kept = self.trusted.lock().unwrap_or_else(|p| p.into_inner());
        if *kept >= TRUST_MAX {
            return Err(OpError::new("busy", "no more changes of the trust file this run"));
        }
        let _lock = match launcher_profile::EditGuard::take(profile, TRUST_WAIT) {
            Ok(l) => l,
            Err(launcher_profile::LockError::Busy) => {
                return Err(OpError::new("busy", "another change to the profile is going on"));
            }
            Err(e) => return Err(OpError::new("failed", e.to_string())),
        };
        let path = trust::path(profile);
        let text = match std::fs::read(&path) {
            Ok(t) if t.len() >= api::loader::list::LIST_MAX => {
                return Err(OpError::new("failed", "the trust file is too large for a list"));
            }
            Ok(t) => Some(t),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => None,
            Err(e) => return Err(OpError::new("failed", format!("the trust file cannot be read ({e})"))),
        };
        match trust::record(text.as_deref(), &trust::request(id, key, value)) {
            Ok((_, _, out)) => {
                // (in place: the file stays the one the game's start named)
                launcher_profile::write_in_place(&path, out.as_bytes())
                    .map_err(|e| OpError::new("failed", format!("the trust file cannot be written ({e})")))?;
                *kept += 1;
                Ok(json!({}))
            }
            Err(e @ trust::RecordError::NotAList(_)) => Err(OpError::new("failed", e.to_string())),
            Err(e) => Err(OpError::new("refused", e.to_string())),
        }
    }

    /// `open`: see the module's text. `game` is the game folder, `None` when the builder does not know it.
    pub fn open(&self, game: Option<&Path>, args: &Value) -> Result<Value, OpError> {
        let refused = |why: &str| Err(OpError::new("refused", why));
        let Some(what) = args.get("what").and_then(Value::as_str) else {
            return Err(OpError::new("bad_args", "open takes args.what, a link or a path"));
        };
        if args.as_object().is_some_and(|a| a.len() != 1) {
            return Err(OpError::new("bad_args", "open takes what alone"));
        }
        if what.is_empty() || what.len() > URL_MAX || what.contains('\0') {
            return Err(OpError::new("bad_args", "open's what is a link or a path of at most 4096 bytes"));
        }
        let Some(game) = game else { return refused("the builder does not know the game folder") };
        if self.opened_at.lock().unwrap_or_else(|p| p.into_inner()).is_some_and(|t| t.elapsed() < OPEN_EVERY) {
            return Err(OpError::new("busy", "one open a second"));
        }
        let target = if what.starts_with("https://") {
            let issue = issue_prefix(game);
            let mut prefixes = vec![LONGSHOT_PAGES];
            prefixes.extend(issue.as_deref());
            if !url_allowed(what, &prefixes) {
                return refused("that link is not one of Longshot's pages");
            }
            what.to_owned()
        } else {
            let p = Path::new(what);
            let Ok(real) = std::fs::canonicalize(p) else { return refused("no such file or folder") };
            let Ok(meta) = std::fs::metadata(&real) else { return refused("no such file or folder") };
            if !path_allowed(&real, meta.is_dir(), &open_roots(game)) || !(meta.is_dir() || meta.is_file()) {
                return refused("only the game's logs and bug reports are opened");
            }
            self.mark();
            if meta.is_dir() {
                // (Windows: a folder's own name has no '.', so one swapped for a .lnk or .url after the check is a
                // name no program is bound to)
                let plain =
                    !cfg!(windows) || real.file_name().and_then(|n| n.to_str()).is_some_and(|n| !n.contains('.'));
                if !plain || !still_same(&real, &meta) {
                    return refused("the folder changed while it was checked");
                }
                shown(&real)
            } else {
                match self.copy(&real, &meta) {
                    Some(c) => shown(&c),
                    None => return refused("the file changed while it was checked, or it is too large"),
                }
            }
        };
        self.mark();
        if crash::desk::open(&target) {
            Ok(json!({}))
        } else {
            Err(OpError::new("failed", "the system did not open it"))
        }
    }

    fn mark(&self) {
        *self.opened_at.lock().unwrap_or_else(|p| p.into_inner()) = Some(Instant::now());
    }

    /// `real` (a file `meta` describes) copied into the builder's own folder, under a name of the builder's: opened
    /// without following a link and checked to be the file `meta` saw.
    fn copy(&self, real: &Path, meta: &std::fs::Metadata) -> Option<PathBuf> {
        let mut from = open_nofollow(real)?;
        let now = from.metadata().ok()?;
        if !now.is_file() || !same_file(meta, &now) || now.len() > COPY_MAX {
            return None;
        }
        let mut c = self.copies.lock().unwrap_or_else(|p| p.into_inner());
        if c.dir.is_none() {
            let base = std::env::var_os("XDG_RUNTIME_DIR")
                .map(PathBuf::from)
                .filter(|b| b.is_absolute())
                .unwrap_or_else(std::env::temp_dir);
            let dir = base.join(format!("longshot-open-{}-{:x}", std::process::id(), rand_word()));
            make_private_dir(&dir).ok()?;
            c.dir = Some(dir);
        }
        while c.made.len() >= COPIES {
            if let Some(old) = c.made.pop_front() {
                let _ = std::fs::remove_file(old);
            }
        }
        let ext = real.extension()?.to_str()?.to_ascii_lowercase();
        let target = c.dir.as_ref()?.join(format!("open-{}.{ext}", c.seq));
        c.seq += 1;
        let mut to = std::fs::OpenOptions::new().write(true).create_new(true).open(&target).ok()?;
        use std::io::Read;
        let copied = std::io::copy(&mut (&mut from).take(COPY_MAX), &mut to);
        if copied.is_err() || to.sync_all().is_err() {
            let _ = std::fs::remove_file(&target);
            return None;
        }
        c.made.push_back(target.clone());
        Some(target)
    }
}

/// A path as the system's opener takes it (Windows: no `\\?\` prefix).
fn shown(p: &Path) -> String {
    let s = p.to_string_lossy();
    s.strip_prefix(r"\\?\").unwrap_or(&s).to_owned()
}

fn rand_word() -> u64 {
    use std::hash::{BuildHasher, Hasher};
    let mut h = std::collections::hash_map::RandomState::new().build_hasher();
    h.write_u128(std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default().as_nanos());
    h.finish()
}

#[cfg(unix)]
fn make_private_dir(dir: &Path) -> std::io::Result<()> {
    use std::os::unix::fs::DirBuilderExt;
    std::fs::DirBuilder::new().mode(0o700).create(dir)
}
#[cfg(not(unix))]
fn make_private_dir(dir: &Path) -> std::io::Result<()> {
    std::fs::create_dir(dir)
}

#[cfg(unix)]
fn open_nofollow(p: &Path) -> Option<std::fs::File> {
    use std::os::unix::fs::OpenOptionsExt;
    std::fs::OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK).open(p).ok()
}
#[cfg(windows)]
fn open_nofollow(p: &Path) -> Option<std::fs::File> {
    use std::os::windows::fs::OpenOptionsExt;
    // (FILE_FLAG_OPEN_REPARSE_POINT: a link is opened as itself, never followed; it is no file and is refused)
    let f = std::fs::OpenOptions::new().read(true).custom_flags(0x0020_0000).open(p).ok()?;
    let m = f.metadata().ok()?;
    use std::os::windows::fs::MetadataExt;
    (m.file_attributes() & 0x400 == 0).then_some(f)
}

#[cfg(unix)]
fn same_file(a: &std::fs::Metadata, b: &std::fs::Metadata) -> bool {
    use std::os::unix::fs::MetadataExt;
    a.dev() == b.dev() && a.ino() == b.ino()
}
#[cfg(windows)]
fn same_file(a: &std::fs::Metadata, b: &std::fs::Metadata) -> bool {
    // (std has no file index on stable: the size and the times the check saw)
    a.len() == b.len() && a.modified().ok() == b.modified().ok() && a.created().ok() == b.created().ok()
}

/// Whether `real` (a folder, links followed) is walked again a part at a time with no part a link, to the folder
/// `meta` saw: a link swapped in after the check is refused. (What the file manager opens later, in that window, can
/// only be a folder, never a program run.)
fn still_same(real: &Path, meta: &std::fs::Metadata) -> bool {
    let mut at = PathBuf::new();
    for part in real.components() {
        at.push(part);
        if matches!(part, std::path::Component::Normal(_))
            && std::fs::symlink_metadata(&at).map_or(true, |m| m.file_type().is_symlink())
        {
            return false;
        }
    }
    std::fs::symlink_metadata(real).is_ok_and(|m| m.is_dir() && dir_same(meta, &m))
}

#[cfg(unix)]
fn dir_same(a: &std::fs::Metadata, b: &std::fs::Metadata) -> bool {
    same_file(a, b)
}
#[cfg(windows)]
fn dir_same(_: &std::fs::Metadata, _: &std::fs::Metadata) -> bool {
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn trust_keeps_a_grant_taken_back_and_refuses_a_widening() {
        let dir = std::env::temp_dir().join(format!("build-driver-trust-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let had = api::loader::trust::edit(None, "mooki/x", "granted", "[\"memory.read\",\"memory.write\"]").unwrap();
        std::fs::write(dir.join("trust.json"), &had).unwrap();
        let b = Broker::default();
        let ask = |v: &str| json!({"id": "mooki/x", "key": "granted", "value": v});
        b.trust(&dir, &ask("[\"memory.read\"]")).expect("a narrowing is kept");
        let now = std::fs::read_to_string(dir.join("trust.json")).unwrap();
        assert!(now.contains("memory.read") && !now.contains("memory.write"), "{now}");
        assert_eq!(b.trust(&dir, &ask("[\"hooks.unsafe\"]")).unwrap_err().code, "refused");
        let code = json!({"id": "mooki/x", "key": "accepted", "value": format!("sha256:{}", "a".repeat(64))});
        assert_eq!(b.trust(&dir, &code).unwrap_err().code, "refused", "code is never accepted");
        assert_eq!(b.trust(&dir, &json!({"id": "mooki/x"})).unwrap_err().code, "bad_args");
        assert!(!dir.join(launcher_profile::EDIT_LOCK).exists(), "the lock is let go");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_link_is_opened_only_under_longshots_pages_or_the_issue() {
        let issue = "https://git.magicbean.dev/MagicBeanDev/Longshot/issues/new";
        let p = [LONGSHOT_PAGES, issue];
        assert!(url_allowed("https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Mods", &p));
        assert!(url_allowed("https://git.magicbean.dev/MagicBeanDev/Longshot/issues/new?title=x", &p));
        assert!(!url_allowed("https://git.magicbean.dev/MagicBeanDev/Longshot/../Other", &p), "a .. out");
        assert!(!url_allowed("https://git.magicbean.dev/MagicBeanDev/Longshot/%2E%2e/Other", &p), "an encoded .. out");
        assert!(!url_allowed("https://git.magicbean.dev/MagicBeanDev/Longshot/a%2fb", &p), "an encoded /");
        assert!(
            url_allowed("https://git.magicbean.dev/MagicBeanDev/Longshot/issues/new?body=%2e", &p),
            "the query's own"
        );
        assert!(!url_allowed("https://git.magicbean.dev/MagicBeanDev/Longshot2", &p), "a sibling's prefix");
        assert!(!url_allowed("http://git.magicbean.dev/MagicBeanDev/Longshot/", &p), "not https");
        assert!(!url_allowed("https://example.org/", &p));
        assert!(!url_allowed("https://git.magicbean.dev/MagicBeanDev/Longshot/a b", &p), "a space");
        assert!(!url_allowed("https://git.magicbean.dev/MagicBeanDev/Longshot/\"x", &p), "a quote");
        assert!(!url_allowed(&format!("{LONGSHOT_PAGES}{}", "a".repeat(URL_MAX)), &p), "too long");
        assert!(url_allowed(
            "https://git.magicbean.dev/MagicBeanDev/Longshot/issues/new#x",
            &["https://git.magicbean.dev/MagicBeanDev/Longshot/issues/new"]
        ));
        assert!(!url_allowed(
            "https://git.magicbean.dev/MagicBeanDev/Longshot/issues/newer",
            &["https://git.magicbean.dev/MagicBeanDev/Longshot/issues/new"]
        ));
    }

    #[cfg(unix)]
    #[test]
    fn a_path_is_opened_only_under_the_logs_and_bug_reports() {
        let roots = [PathBuf::from("/g/logs"), PathBuf::from("/g/bug-reports")];
        assert!(path_allowed(Path::new("/g/logs/longshot.txt"), false, &roots));
        assert!(path_allowed(Path::new("/g/bug-reports/r1/report.json"), false, &roots));
        assert!(path_allowed(Path::new("/g/logs"), true, &roots));
        assert!(path_allowed(Path::new("/g/logs/a.log"), false, &roots));
        assert!(!path_allowed(Path::new("/g/logs/run.sh"), false, &roots), "a script");
        assert!(!path_allowed(Path::new("/g/logs/x.desktop"), false, &roots), "a .desktop file");
        assert!(!path_allowed(Path::new("/g/logs2/a.txt"), false, &roots), "a sibling with the root's prefix");
        assert!(!path_allowed(Path::new("/g/save/a.txt"), false, &roots));
        assert!(!path_allowed(Path::new("logs/a.txt"), false, &roots), "a relative path");
    }

    #[cfg(unix)]
    #[test]
    fn open_refuses_what_the_rule_does_not_allow_and_counts_no_refusal() {
        let d = std::env::temp_dir().join(format!("longshot-broker-open-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(d.join("logs")).unwrap();
        std::fs::write(d.join("secret.txt"), "x").unwrap();
        std::os::unix::fs::symlink(d.join("secret.txt"), d.join("logs/link.txt")).unwrap();
        let b = Broker::default();
        let open = |what: &str| b.open(Some(&d), &json!({ "what": what })).map_err(|e| e.code);
        assert_eq!(open("https://example.org/").unwrap_err(), "refused");
        assert_eq!(open(d.join("secret.txt").to_str().unwrap()).unwrap_err(), "refused");
        assert_eq!(open(d.join("logs/link.txt").to_str().unwrap()).unwrap_err(), "refused", "a link out of logs/");
        assert_eq!(open("relative.txt").unwrap_err(), "refused");
        assert_eq!(b.open(Some(&d), &json!({})).unwrap_err().code, "bad_args");
        assert_eq!(b.open(Some(&d), &json!({"what": "x", "and": 1})).unwrap_err().code, "bad_args");
        assert_eq!(b.open(None, &json!({"what": "https://x/"})).unwrap_err().code, "refused");
        assert!(b.opened_at.lock().unwrap().is_none(), "no refusal counts");
        // (a file under logs/: copied into the builder's own folder, the same bytes; the second within the second busy)
        std::fs::write(d.join("logs/longshot.txt"), "log text").unwrap();
        let copy =
            b.copy(&d.join("logs/longshot.txt"), &std::fs::metadata(d.join("logs/longshot.txt")).unwrap()).unwrap();
        assert_eq!(std::fs::read_to_string(&copy).unwrap(), "log text");
        assert!(!copy.starts_with(&d));
        b.mark();
        assert_eq!(open(d.join("logs/longshot.txt").to_str().unwrap()).unwrap_err(), "busy");
        drop(b);
        assert!(!copy.exists(), "the copies go with the run");
        let _ = std::fs::remove_dir_all(&d);
    }
}
