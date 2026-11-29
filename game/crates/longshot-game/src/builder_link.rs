//! The game's side of its channel to the builder that started it (docs/dev/reference/mod-ops.md, host/builder_channel.h):
//! one client holds the channel for the whole run. It says `hello`, then sends the mod operations the Mods tab asks for
//! (`set_mods`, `sources`, `search`, `details`, `installed`, `check_updates`, `install`, `update`, `remove`,
//! `request_trust`, `resolve`) and the builder's own `restart_to_apply`, each `{"id", "op", "args"}`; a reader thread
//! matches each answer to its request by id and keeps the events (`progress`, `done`, `profile_changed`) for the page
//! to take.
//!
//! The builder checks everything the game sends (the game is untrusted on its channel), and the game holds itself to
//! the same rules first, so a refusal is the player's to see at once and not a round trip: no op outside the game's
//! list, never a URL or a source of its own, and an `install` or `update` only of a release (id, source, version,
//! sha256) a `search` or `details` answer listed.
//!
//! Every message is a JSON text in `BUILDER_JSON` frames (host/broker_frame.h's format, [`frame`]): one datagram each on
//! Linux's SOCK_SEQPACKET socket, a header then its payload on Windows' pipes, a run of them past 16 KiB. Without a channel ([`link`] is `None`: the game was not started by a
//! builder) nothing can be installed, and the Mods tab writes the profile itself, as before.

use std::collections::{HashMap, HashSet, VecDeque};
use std::io::{Read, Write};
use std::sync::{Arc, Condvar, Mutex, OnceLock, PoisonError};
use std::time::Duration;

use serde_json::{Value, json};

/// The protocol's version (`build_driver::channel::VERSION`).
pub const VERSION: u64 = 1;
/// The most bytes of a message either way (`build_driver::channel::LINE_MAX`): a longer answer closes the channel.
pub const LINE_MAX: usize = frame::MESSAGE_MAX;

/// The channel's frames: build-core's own module, the same file (it is plain std), so both ends frame alike.
#[allow(dead_code)]
#[path = "../../../../builder/crates/build-core/src/frame.rs"]
pub(crate) mod frame;
/// The ops the game may send (mod-ops.md, the "Game" column, and the builder's own `restart_to_apply` and `cancel`).
pub const GAME_OPS: [&str; 16] = [
    "set_mods",
    "sources",
    "search",
    "details",
    "installed",
    "check_updates",
    "install",
    "update",
    "remove",
    "request_trust",
    "resolve",
    "restart_to_apply",
    "cancel",
    "open",
    "trust",
    "perf_send",
];
/// How long a blocking call ([`Link::call`]) waits for its answer.
const CALL_WAIT: Duration = Duration::from_secs(30);

/// Why a request was not answered with a result: the builder's code and sentence, or the game's own refusal before
/// sending (`refused`, `read_only`, `closed`).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Refusal {
    /// The stable code (mod-ops.md's errors, or `read_only` / `closed` here).
    pub code: String,
    /// The sentence the player is shown.
    pub text: String,
}

impl Refusal {
    fn new(code: &str, text: impl Into<String>) -> Self {
        Self { code: code.into(), text: text.into() }
    }

    /// The refusal of an op that changes the mods when the game has no channel to a builder.
    #[must_use]
    pub fn read_only() -> Self {
        Self::new(
            "read_only",
            "Mods can be installed, updated and removed only when Longshot starts the game: start it from Longshot",
        )
    }
}

impl std::fmt::Display for Refusal {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{} ({})", self.text, self.code)
    }
}

/// An answer to one request.
#[derive(Debug, Clone, PartialEq)]
pub struct Answer {
    /// The request's id.
    pub id: u64,
    /// Its op.
    pub op: String,
    /// The result, or why not.
    pub result: Result<Value, Refusal>,
}

/// A release the game may install: what a `search` or `details` answer listed.
#[derive(Debug, Clone, PartialEq, Eq, Hash)]
pub struct Release {
    /// The mod's id.
    pub id: String,
    /// The source it is from, as the builder named it.
    pub source: String,
    /// Its version.
    pub version: String,
    /// Its content hash.
    pub sha256: String,
}

impl Release {
    /// The `install` / `update` arguments for it.
    #[must_use]
    pub fn args(&self) -> Value {
        json!({"id": self.id, "source": self.source, "version": self.version, "sha256": self.sha256})
    }
}

/// What the reader thread keeps for the page.
#[derive(Default)]
struct State {
    /// Each request waiting: its op.
    pending: HashMap<u64, String>,
    answers: VecDeque<Answer>,
    /// A long request's last progress: its text and how far (0 to 1).
    progress: HashMap<u64, (String, f64)>,
    /// `profile_changed` came, and whether any said a code mod changed.
    profile_changed: Option<bool>,
    releases: HashSet<Release>,
    /// Requests a [`Link::call`] waits for: their answers are its, not [`Link::take_answers`]'.
    calls: HashSet<u64>,
    closed: bool,
}

struct Shared {
    writer: Mutex<Box<dyn Write + Send>>,
    state: Mutex<State>,
    answered: Condvar,
    next_id: Mutex<u64>,
}

/// The client of the builder's channel. Cheap to clone; any thread.
#[derive(Clone)]
pub struct Link {
    shared: Arc<Shared>,
    /// The ops the builder serves (its `hello`).
    ops: Arc<Vec<String>>,
}

impl std::fmt::Debug for Link {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Link").field("ops", &self.ops).finish_non_exhaustive()
    }
}

/// The next message, at most [`LINE_MAX`] bytes: `None` at the end of the stream, an error, a frame that breaks the
/// rules or a message too long.
fn read_message(r: &mut frame::MessageReader<impl Read>) -> Option<String> {
    String::from_utf8(r.next_message().ok()??).ok()
}

/// `msg` sent as its frames.
fn write_message(mut w: &mut (impl Write + ?Sized), msg: &str) -> std::io::Result<()> {
    frame::write_message(&mut w, frame::BUILDER_JSON, msg.as_bytes())
}

impl Link {
    /// The channel over `reader` (the builder's answers) and `writer` (the game's requests): `hello` sent and
    /// answered, then a thread of its own reads the rest. Why not, when the builder does not answer `hello` with this
    /// protocol's version.
    pub fn connect(reader: impl Read + Send + 'static, writer: impl Write + Send + 'static) -> Result<Link, String> {
        Self::connect_then(reader, writer, || {})
    }

    /// [`Link::connect`], `closed` called on the reader thread once the builder's end closes.
    pub fn connect_then(
        reader: impl Read + Send + 'static,
        writer: impl Write + Send + 'static,
        closed: impl FnOnce() + Send + 'static,
    ) -> Result<Link, String> {
        let mut reader = frame::MessageReader::new(reader, true);
        let mut writer: Box<dyn Write + Send> = Box::new(writer);
        // (with the stamp of the builder that built this game: the one that starts it refuses another's)
        let hello = json!({"id": 1, "op": "hello", "v": VERSION, "stamp": host_sys::info::build_stamp()}).to_string();
        write_message(&mut *writer, &hello).map_err(|e| format!("hello: {e}"))?;
        let ops = loop {
            let line = read_message(&mut reader).ok_or("the builder closed the channel before answering hello")?;
            let v: Value = serde_json::from_str(&line).map_err(|_| "the builder's answer to hello is no JSON")?;
            if v.get("event").is_some() {
                continue;
            }
            if v["id"] != 1 || v["ok"] != true || v["result"]["v"] != VERSION {
                return Err(format!("the builder did not take hello: {line}"));
            }
            break v["result"]["ops"]
                .as_array()
                .map(|a| a.iter().filter_map(Value::as_str).map(str::to_owned).collect::<Vec<_>>())
                .unwrap_or_default();
        };
        let shared = Arc::new(Shared {
            writer: Mutex::new(writer),
            state: Mutex::new(State::default()),
            answered: Condvar::new(),
            next_id: Mutex::new(1),
        });
        let s = Arc::clone(&shared);
        std::thread::Builder::new()
            .name("builder-link".into())
            .spawn(move || {
                while let Some(line) = read_message(&mut reader) {
                    s.take(&line);
                }
                s.close();
                closed();
            })
            .map_err(|e| format!("its reader thread: {e}"))?;
        Ok(Link { shared, ops: Arc::new(ops) })
    }

    /// Whether the builder serves `op` (its `hello` named it).
    #[must_use]
    pub fn serves(&self, op: &str) -> bool {
        self.ops.iter().any(|o| o == op)
    }

    /// Whether the channel is closed (the builder ended, or a message was too long or broke the framing).
    #[must_use]
    pub fn closed(&self) -> bool {
        self.shared.lock().closed
    }

    /// Sends `op` with `args` (an object): its id, or the game's own refusal ([`check`]), `unknown_op` for an op the
    /// builder did not name, `closed` when the channel is.
    pub fn request(&self, op: &str, args: Value) -> Result<u64, Refusal> {
        {
            let st = self.shared.lock();
            check(op, &args, &st.releases)?;
            if st.closed {
                return Err(Refusal::new("closed", "the builder's channel is closed"));
            }
        }
        if !self.serves(op) {
            return Err(Refusal::new("mod_tooling_missing", format!("this builder does not serve {op}")));
        }
        let id = {
            let mut n = self.shared.next_id.lock().unwrap_or_else(PoisonError::into_inner);
            *n += 1;
            *n
        };
        let line = json!({"id": id, "op": op, "args": args}).to_string();
        if line.len() > LINE_MAX {
            return Err(Refusal::new("bad_args", format!("{op}'s arguments are too long")));
        }
        self.shared.lock().pending.insert(id, op.to_owned());
        let sent = {
            let mut w = self.shared.writer.lock().unwrap_or_else(PoisonError::into_inner);
            write_message(&mut **w, &line)
        };
        if sent.is_err() {
            self.shared.lock().pending.remove(&id);
            self.shared.close();
            return Err(Refusal::new("closed", "the builder's channel is closed"));
        }
        Ok(id)
    }

    /// Sends `op` and waits for its answer (at most half a minute): for the builder's own `restart_to_apply`.
    pub fn call(&self, op: &str, args: Value) -> Result<Value, Refusal> {
        self.call_for(op, args, CALL_WAIT)
    }

    /// [`Link::call`], waiting up to `wait` for the answer.
    pub fn call_for(&self, op: &str, args: Value, wait: Duration) -> Result<Value, Refusal> {
        let id = self.request(op, args)?;
        let mut st = self.shared.lock();
        st.calls.insert(id);
        let deadline = std::time::Instant::now() + wait;
        loop {
            if let Some(at) = st.answers.iter().position(|a| a.id == id) {
                st.calls.remove(&id);
                return st.answers.remove(at).map_or_else(|| Err(Refusal::new("failed", "lost")), |a| a.result);
            }
            if st.closed {
                st.calls.remove(&id);
                return Err(Refusal::new("closed", "the builder's channel is closed"));
            }
            let left = deadline.saturating_duration_since(std::time::Instant::now());
            if left.is_zero() {
                st.pending.remove(&id);
                st.calls.remove(&id);
                return Err(Refusal::new("failed", format!("the builder did not answer {op}")));
            }
            st = self.shared.answered.wait_timeout(st, left).unwrap_or_else(PoisonError::into_inner).0;
        }
    }

    /// The answers that came since the last call, in their order.
    #[must_use]
    pub fn take_answers(&self) -> Vec<Answer> {
        let mut st = self.shared.lock();
        let (calls, rest): (VecDeque<Answer>, VecDeque<Answer>) =
            std::mem::take(&mut st.answers).into_iter().partition(|a| st.calls.contains(&a.id));
        st.answers = calls;
        rest.into()
    }

    /// `Some` when `profile_changed` came since the last call: whether any of them said a code mod changed.
    #[must_use]
    pub fn take_profile_changed(&self) -> Option<bool> {
        self.shared.lock().profile_changed.take()
    }

    /// The last progress of request `id`: its text and how far (0 to 1).
    #[must_use]
    pub fn progress(&self, id: u64) -> Option<(String, f64)> {
        self.shared.lock().progress.get(&id).cloned()
    }

    /// Whether `id` waits for its answer.
    #[must_use]
    pub fn pending(&self, id: u64) -> bool {
        self.shared.lock().pending.contains_key(&id)
    }
}

impl Shared {
    fn lock(&self) -> std::sync::MutexGuard<'_, State> {
        self.state.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn close(&self) {
        let mut st = self.lock();
        st.closed = true;
        // (each request waiting is answered: the page stops waiting)
        let ids: Vec<(u64, String)> = st.pending.drain().collect();
        for (id, op) in ids {
            st.answers.push_back(Answer {
                id,
                op,
                result: Err(Refusal::new("closed", "the builder's channel closed")),
            });
        }
        drop(st);
        self.answered.notify_all();
    }

    /// One message from the builder: an answer to a request waiting, or an event. Anything else is left out (the
    /// builder's messages are data from another program).
    fn take(&self, line: &str) {
        let Ok(Value::Object(v)) = serde_json::from_str::<Value>(line) else { return };
        let mut st = self.lock();
        if let Some(event) = v.get("event").and_then(Value::as_str) {
            let id = v.get("id").and_then(Value::as_u64);
            match (event, id) {
                ("progress", Some(id)) if st.pending.contains_key(&id) => {
                    let text = v.get("text").and_then(Value::as_str).unwrap_or_default().chars().take(200).collect();
                    let fraction = v.get("fraction").and_then(Value::as_f64).or_else(|| {
                        let (d, t) = (v.get("done")?.as_f64()?, v.get("total")?.as_f64()?);
                        (t > 0.0).then(|| d / t)
                    });
                    st.progress.insert(id, (text, fraction.unwrap_or(0.0).clamp(0.0, 1.0)));
                }
                ("profile_changed", _) => {
                    let code = v.get("code_changed").and_then(Value::as_bool).unwrap_or(false);
                    st.profile_changed = Some(st.profile_changed.unwrap_or(false) || code);
                }
                _ => {}
            }
            return;
        }
        let Some(id) = v.get("id").and_then(Value::as_u64) else { return };
        let Some(op) = st.pending.remove(&id) else { return };
        st.progress.remove(&id);
        let result = if v.get("ok") == Some(&Value::Bool(true)) {
            let r = v.get("result").cloned().unwrap_or(Value::Null);
            learn(&mut st.releases, &op, &r);
            Ok(r)
        } else {
            let s =
                |k: &str| v.get(k).and_then(Value::as_str).unwrap_or_default().chars().take(400).collect::<String>();
            Err(Refusal { code: s("code"), text: s("text") })
        };
        st.answers.push_back(Answer { id, op, result });
        drop(st);
        self.answered.notify_all();
    }
}

/// The releases a `search` (`mods[].latest`) or `details` (`versions[]`) answer lists: what the game may install.
fn learn(releases: &mut HashSet<Release>, op: &str, r: &Value) {
    let s = |v: &Value, k: &str| v.get(k).and_then(Value::as_str).map(str::to_owned);
    let mut add = |id: Option<String>, source: Option<String>, v: &Value| {
        if let (Some(id), Some(source), Some(version), Some(sha256)) = (id, source, s(v, "version"), s(v, "sha256")) {
            releases.insert(Release { id, source, version, sha256 });
        }
    };
    match op {
        "search" => {
            for m in r.get("mods").and_then(Value::as_array).into_iter().flatten() {
                if let Some(latest) = m.get("latest") {
                    add(s(m, "id"), s(m, "source"), latest);
                }
            }
        }
        "details" => {
            for v in r.get("versions").and_then(Value::as_array).into_iter().flatten() {
                add(s(r, "id"), s(r, "source"), v);
            }
        }
        _ => {}
    }
}

/// The game's own rules for what it sends (mod-ops.md, "What the game may not do"): `refused` with why.
pub fn check(op: &str, args: &Value, releases: &HashSet<Release>) -> Result<(), Refusal> {
    let refused = |why: String| Err(Refusal::new("refused", why));
    if !GAME_OPS.contains(&op) {
        return refused(format!("the game does not send {op}"));
    }
    let Some(a) = args.as_object() else { return refused(format!("{op}'s arguments are not an object")) };
    let urlish = |v: &Value| v.as_str().is_some_and(|s| s.contains("://") || s.starts_with("git@"));
    match op {
        "install" | "update" => {
            let s = |k: &str| a.get(k).and_then(Value::as_str).map(str::to_owned);
            let (Some(id), Some(source), Some(version), Some(sha256)) =
                (s("id"), s("source"), s("version"), s("sha256"))
            else {
                return refused(format!("{op} names the release whole: id, source, version and sha256"));
            };
            if a.len() != 4 {
                return refused(format!("{op} takes id, source, version and sha256 alone"));
            }
            if !releases.contains(&Release { id: id.clone(), source, version: version.clone(), sha256 }) {
                return refused(format!("{id} {version} is no release the builder listed"));
            }
        }
        "remove" if a.keys().any(|k| k != "id") => return refused("remove takes the mod's id alone".into()),
        "set_mods" if a.keys().any(|k| k != "mods") => return refused("set_mods takes mods alone".into()),
        "open" if a.len() != 1 || !a.get("what").is_some_and(Value::is_string) => {
            return refused("open takes what alone, a link or a path".into());
        }
        "trust" if a.len() != 3 || ["id", "key", "value"].iter().any(|k| !a.get(*k).is_some_and(Value::is_string)) => {
            return refused("trust takes id, key and value alone, three strings".into());
        }
        "perf_send" if a.len() != 1 || !a.get("path").is_some_and(Value::is_string) => {
            return refused("perf_send takes path alone, a summary's file".into());
        }
        "request_trust" if a.keys().any(|k| k != "id" && k != "permissions") => {
            return refused("request_trust takes the mod's id and the permissions to grant".into());
        }
        "search" | "details" if a.get("source").is_some_and(urlish) => {
            return refused(format!("{op} names a source the builder has, never a URL"));
        }
        _ => {}
    }
    Ok(())
}

/// The builder's `open` (a link under Longshot's pages, or a log or bug report's file or folder; the builder's rule,
/// build_driver::broker): 1 opened, 0 not (refused, busy or failed), -1 when the game has no channel to a builder.
/// `host/broker.h` `hos_broker_open`, any thread but a frame's (it waits for the answer).
///
/// # Safety
///
/// `what` is null or a NUL-terminated string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_builder_open(what: *const core::ffi::c_char) -> core::ffi::c_int {
    let Some(l) = link() else { return -1 };
    if what.is_null() {
        return 0;
    }
    // SAFETY: the caller's contract.
    let Ok(what) = unsafe { core::ffi::CStr::from_ptr(what) }.to_str() else { return 0 };
    match l.call("open", json!({ "what": what })) {
        Ok(_) => 1,
        Err(r) if r.code == "mod_tooling_missing" => -1,
        Err(r) => {
            host_sys::log::info(&format!("open: not opened ({}: {})", r.code, r.text));
            0
        }
    }
}

/// The builder's `trust` (build_driver::broker: kept only when it narrows the profile's `trust.json`, a grant taken
/// back): 1 kept, 0 not, -1 when the game has no channel to a builder. `host/game_host.h` `hos_trust_set`, any thread
/// but a frame's (it waits for the answer).
///
/// # Safety
///
/// `id`, `key` and `value` are each null or a NUL-terminated string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_builder_trust(
    id: *const core::ffi::c_char,
    key: *const core::ffi::c_char,
    value: *const core::ffi::c_char,
) -> core::ffi::c_int {
    let Some(l) = link() else { return -1 };
    // SAFETY: the caller's contract.
    let text = |p: *const core::ffi::c_char| (!p.is_null()).then(|| unsafe { core::ffi::CStr::from_ptr(p) }.to_str().ok()).flatten();
    let (Some(id), Some(key), Some(value)) = (text(id), text(key), text(value)) else { return 0 };
    match l.call("trust", json!({ "id": id, "key": key, "value": value })) {
        Ok(_) => 1,
        Err(r) if r.code == "mod_tooling_missing" => -1,
        Err(r) => {
            host_sys::log::info(&format!("trust: {id}: {key} not kept ({}: {})", r.code, r.text));
            0
        }
    }
}

/// The builder's `perf_send` (build_driver::broker: a summary of the game folder's `perf_pending/` posted to the
/// stamp's address): the HTTP status, 0 none (refused, busy or no answer), -1 when the game has no channel to a builder
/// or the stamp names no address. `host/broker.h` `hos_broker_perf_send`, the renderer's sender thread (it waits up to
/// 45 s: curl's 30 and the channel's).
///
/// # Safety
///
/// `path` is null or a NUL-terminated string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_builder_perf_send(path: *const core::ffi::c_char) -> core::ffi::c_int {
    let Some(l) = link() else { return -1 };
    if path.is_null() {
        return 0;
    }
    // SAFETY: the caller's contract.
    let Ok(path) = unsafe { core::ffi::CStr::from_ptr(path) }.to_str() else { return 0 };
    match l.call_for("perf_send", json!({ "path": path }), Duration::from_secs(45)) {
        Ok(v) => v.get("status").and_then(Value::as_u64).and_then(|s| core::ffi::c_int::try_from(s).ok()).unwrap_or(0),
        Err(r) if r.code == "mod_tooling_missing" || r.code == "none" => -1,
        Err(r) => {
            host_sys::log::info(&format!("perf_send: not sent ({}: {})", r.code, r.text));
            0
        }
    }
}

static LINK: OnceLock<Option<Link>> = OnceLock::new();

/// The run's channel to its builder, opened once (`game_init`): the ends the host claimed at the start, `hello` said.
/// `None` when the game has none, or it could not be used (said in the log).
pub fn start() -> Option<&'static Link> {
    LINK.get_or_init(|| {
        let (rd, wr) = host_sys::builder::take_ends()?;
        // (the builder is the game: its end closing means it ended, and the game ends with it, its saves already
        // written as nn_fs writes them)
        let opened = ends(rd, wr).and_then(|(r, w)| {
            Link::connect_then(r, w, || {
                host_sys::log::info("the builder ended: the game ends with it");
                host_sys::run::quit(0);
            })
        });
        match opened {
            Ok(l) => {
                host_sys::log::info(&format!("mods: the builder's channel is open ({} ops)", l.ops.len()));
                Some(l)
            }
            Err(why) => {
                host_sys::log::info(&format!("mods: the builder's channel cannot be used ({why}): mods are read only"));
                None
            }
        }
    })
    .as_ref()
}

/// The run's channel, `None` when it has none or [`start`] did not run.
#[must_use]
pub fn link() -> Option<&'static Link> {
    LINK.get().and_then(Option::as_ref)
}

/// The host's end as files, the caller's from now on: the one socket (the host hands it as both values), and a
/// copy of it to write on.
#[cfg(unix)]
fn ends(rd: i64, wr: i64) -> Result<(std::fs::File, std::fs::File), String> {
    use std::os::fd::FromRawFd as _;
    let Ok(fd) = i32::try_from(rd) else { return Err("not a descriptor".into()) };
    if rd != wr {
        return Err("not one socket".into());
    }
    // SAFETY: the host handed the descriptor over (bc_take) and keeps no copy: it is owned by this File from now.
    let rd = unsafe { std::fs::File::from_raw_fd(fd) };
    let wr = rd.try_clone().map_err(|e| format!("its copy: {e}"))?;
    Ok((rd, wr))
}

/// The host's ends as files, the caller's from now on.
#[cfg(windows)]
fn ends(rd: i64, wr: i64) -> Result<(std::fs::File, std::fs::File), String> {
    use std::os::windows::io::{FromRawHandle as _, RawHandle};
    let handle = |h: i64| -> Result<RawHandle, String> {
        isize::try_from(h).map(|h| h as RawHandle).map_err(|_| "not handles".to_string())
    };
    let (rd, wr) = (handle(rd)?, handle(wr)?);
    // SAFETY: the host handed both handles over (bc_take) and keeps no copy: each is owned by one File from now.
    Ok(unsafe { (std::fs::File::from_raw_handle(rd), std::fs::File::from_raw_handle(wr)) })
}

#[cfg(test)]
pub(crate) mod testing;
#[cfg(test)]
mod tests;
