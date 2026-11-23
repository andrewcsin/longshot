//! `longshot/hooks` (hooks.c): a mod's own hook sites, the unsafe tier. A mod declares its sites in its `sites.toml`;
//! the build gives each built one a slot of game-sites' pool and says what it did in the game folder's
//! `mod_sites.txt` (a line a site: mod, hash, site, slot, thread, shape, at, can_return, rule, args, engine, note; a
//! line `*` for a mod left out whole). [`Services::sites_read`] reads it once at start.
//!
//! **Where a listener runs.** Every visit is recorded, on whatever thread reached the site (at most [`HOOKS_RING`] a
//! frame, the rest counted), and told to the site's listeners at the next frame's hooks point, frozen; the site answers
//! 0 and changes nothing. A data rule (`mul_f32`, `scale_f32`) has no listener: `setValue` stores the factor the slot's
//! value holds, which the game's C reads on any thread; the mod's stop sets it back to 0 (off).
//!
//! Changed from the C: a serial site reached on the main thread no longer runs its listener there and then (inside the
//! game's code, with the answer and the registers written back): no script runs off the acquire phase in the Rust
//! design (game/DESIGN.md, "Threads"). Its visits are told at the next frame like a worker site's. A row that hooks one
//! of the game's own sites by name (its engine column) is listed but not hooked: the engine chain's handler for it
//! comes with that same rule, as a data rule of the core's (see the report).

use std::sync::{Arc, Mutex};

use game_sites::modsite::{self, Arg, ArgType, Visit};

use game_sites::MainThread;

use crate::bindings::{HooksApi, SiteInfo, SiteShape, SiteThread};
use crate::call::{CallCx, ModId};
use crate::error::{ApiError, ApiResult, ErrorClass};
use crate::script::ScriptHost;
use crate::value::{CallbackId, Value};

use super::Services;

/// Site lines kept from the list.
pub const HOOKS_ROWS: usize = 320;
/// The list's most bytes.
pub const HOOKS_LIST_MAX: usize = 1 << 20;
/// Visits recorded a frame.
pub const HOOKS_RING: usize = 256;
/// Listeners of one mod's site.
pub const HOOKS_LISTENERS: usize = 8;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Shape {
    Event,
    Filter,
    Data,
}

/// One site of the list.
#[derive(Debug, Clone)]
struct Row {
    owner: String,
    hash: String,
    name: String,
    slot: Option<u32>,
    engine: String,
    worker: bool,
    shape: Shape,
    args: Vec<(Arg, String)>,
    /// Each argument's place in its slot's visit (two mods' sites sharing a slot read its registers together).
    arg_index: Vec<usize>,
    note: String,
    place: usize,
    chain: usize,
    listeners: Vec<(ModId, CallbackId)>,
}

impl Row {
    fn built(&self) -> bool {
        self.slot.is_some() || !self.engine.is_empty()
    }
}

#[derive(Default)]
struct Ring {
    visits: Vec<Visit>,
    dropped: u32,
}

/// The hooks service's state.
#[derive(Default)]
pub(crate) struct HooksService {
    rows: Vec<Row>,
    read: bool,
    ring: Arc<Mutex<Ring>>,
    handler_set: bool,
    told_lost: i64,
}

fn arg_type(t: &str) -> Option<ArgType> {
    Some(match t {
        "ptr" => ArgType::Ptr,
        "u64" => ArgType::U64,
        "i64" => ArgType::I64,
        "u32" => ArgType::U32,
        "i32" => ArgType::I32,
        "u16" => ArgType::U16,
        "i16" => ArgType::I16,
        "u8" => ArgType::U8,
        "i8" => ArgType::I8,
        "bool" => ArgType::Bool,
        "f32" => ArgType::F32,
        "f64" => ArgType::F64,
        _ => return None,
    })
}

/// `"x19:ptr:anim"`: its register, number, type and name; `None` when it is not one the build allows.
fn parse_arg(s: &str) -> Option<(Arg, String)> {
    let mut it = s.split(':');
    let (reg, ty, name) = (it.next()?, it.next()?, it.next()?);
    if it.next().is_some() {
        return None;
    }
    let r = reg.as_bytes().first().copied()?;
    let num = &reg[1..];
    if !b"xwsd".contains(&r) || num.is_empty() || num.len() > 2 || !num.bytes().all(|c| c.is_ascii_digit()) {
        return None;
    }
    let n: u8 = num.parse().ok()?;
    let allowed: &[&str] = match r {
        b'x' => &["ptr", "u64", "i64"],
        b'w' => &["u32", "i32", "u16", "i16", "u8", "i8", "bool"],
        b's' => &["f32"],
        _ => &["f64"],
    };
    if !allowed.contains(&ty) || n > if matches!(r, b'x' | b'w') { 30 } else { 31 } {
        return None;
    }
    if name.len() >= 32 || !name.starts_with(|c: char| c.is_ascii_lowercase()) || !name.chars().all(|c| c.is_ascii_alphanumeric()) {
        return None;
    }
    Some((Arg { reg: r, n, ty: arg_type(ty)? }, name.to_owned()))
}

/// One line of the list (tab-separated: 11 fields in format 1, 12 with the engine column in format 2).
fn parse_line(line: &str, format: u8) -> Option<Row> {
    let f: Vec<&str> = line.split('\t').collect();
    let want = if format >= 2 { 12 } else { 11 };
    if f.len() != want {
        return None;
    }
    let note = f[want - 1];
    let engine = if want == 12 { f[10] } else { "-" };
    if f[0].is_empty() || f[0].len() >= 160 || f[1].len() >= 80 || f[2].is_empty() || f[2].len() >= 64 || engine.len() >= 64 {
        return None;
    }
    let mut r = Row {
        owner: f[0].into(),
        hash: f[1].into(),
        name: f[2].into(),
        slot: None,
        engine: String::new(),
        worker: false,
        shape: Shape::Event,
        args: Vec::new(),
        arg_index: Vec::new(),
        note: note.into(),
        place: 0,
        chain: 0,
        listeners: Vec::new(),
    };
    if r.name == "*" {
        return Some(r);
    }
    if f[3] != "-" {
        let s: u32 = f[3].parse().ok()?;
        if s as usize >= modsite::SLOTS {
            return None;
        }
        r.slot = Some(s);
    }
    if engine != "-" {
        if r.slot.is_some() || engine.is_empty() {
            return None;
        }
        r.engine = engine.into();
    }
    r.worker = match f[4] {
        "serial" => false,
        "worker" => true,
        _ => return None,
    };
    r.shape = match f[5] {
        "event" => Shape::Event,
        "filter" => Shape::Filter,
        "data" => Shape::Data,
        _ => return None,
    };
    if !r.engine.is_empty() && r.shape == Shape::Data {
        return None;
    }
    let answers = f[7] == "1" || f[6] == "branch" || f[6] == "allow";
    if (r.shape == Shape::Data) != (f[8] == "mul_f32" || f[8] == "scale_f32") || (r.shape != Shape::Data && f[8] != "-") {
        return None;
    }
    if r.worker && (r.shape == Shape::Filter || (r.shape == Shape::Event && answers)) {
        return None;
    }
    if f[9] != "-" {
        for a in f[9].split(',') {
            if r.args.len() >= modsite::ARGS {
                return None;
            }
            r.args.push(parse_arg(a)?);
        }
    }
    r.arg_index = (0..r.args.len()).collect();
    Some(r)
}

/// The rows of a list, the slots' arguments joined (a row that cannot join its slot is left out).
fn read_list(text: &str) -> Option<(Vec<Row>, usize)> {
    let format = if text.starts_with("# mod_sites.txt 1:") {
        1
    } else if text.starts_with("# mod_sites.txt 2:") {
        2
    } else {
        return None;
    };
    let mut rows = Vec::new();
    let mut bad = 0;
    for line in text.lines().skip(1) {
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        match parse_line(line, format) {
            Some(r) if rows.len() < HOOKS_ROWS => rows.push(r),
            _ => bad += 1,
        }
    }
    let mut slot_args: Vec<Vec<Arg>> = vec![Vec::new(); modsite::SLOTS];
    let mut first: Vec<Option<usize>> = vec![None; modsite::SLOTS];
    for i in 0..rows.len() {
        let Some(s) = rows[i].slot.map(|s| s as usize) else { continue };
        let ok = (|| {
            if let Some(f) = first[s] {
                let (a, b) = (&rows[f], &rows[i]);
                if a.worker != b.worker || a.shape == Shape::Data || b.shape == Shape::Data {
                    return false;
                }
            }
            let mut idx = Vec::new();
            for (a, _) in &rows[i].args {
                let gp = matches!(a.reg, b'x' | b'w');
                let k = slot_args[s].iter().position(|x| matches!(x.reg, b'x' | b'w') == gp && x.n == a.n);
                match k {
                    Some(k) if slot_args[s][k].reg != a.reg || slot_args[s][k].ty != a.ty => return false,
                    Some(k) => idx.push(k),
                    None if slot_args[s].len() >= modsite::ARGS => return false,
                    None => {
                        slot_args[s].push(*a);
                        idx.push(slot_args[s].len() - 1);
                    }
                }
            }
            rows[i].arg_index = idx;
            true
        })();
        if ok {
            first[s].get_or_insert(i);
        } else {
            rows[i].slot = None;
            rows[i].note = "the build's list gives its slot to a site of another form".into();
            bad += 1;
        }
    }
    for (s, args) in slot_args.iter().enumerate() {
        if first[s].is_some() {
            let _ = modsite::define(s as u32, args);
        }
    }
    // (the places in each chain: a slot's rows, or the rows of one of the game's sites, in the list's order)
    for i in 0..rows.len() {
        if !rows[i].built() || rows[i].place != 0 {
            continue;
        }
        let same = |a: &Row, b: &Row| b.built() && if a.slot.is_some() { a.slot == b.slot } else { a.engine == b.engine };
        let members: Vec<usize> = (i..rows.len()).filter(|&k| same(&rows[i], &rows[k])).collect();
        let chain = members.len();
        for (p, k) in members.into_iter().enumerate() {
            rows[k].place = p + 1;
            rows[k].chain = chain;
        }
    }
    Some((rows, bad))
}

/// A visit's argument as a script's value: a pointer a number, a 64-bit integer as text (a BigInt's digits), a float
/// a number, a bool a boolean.
fn arg_value(ty: ArgType, v: u64) -> Value {
    match ty {
        ArgType::Ptr => Value::Int((v & ((1 << 53) - 1)) as i64),
        ArgType::U64 => Value::String(v.to_string()),
        ArgType::I64 => Value::String((v as i64).to_string()),
        ArgType::U32 | ArgType::U16 | ArgType::U8 => Value::Int(v as i64),
        ArgType::I32 | ArgType::I16 | ArgType::I8 => Value::Int(v as i64),
        ArgType::Bool => Value::Bool(v != 0),
        ArgType::F32 => Value::Number(f64::from(f32::from_bits(v as u32))),
        ArgType::F64 => Value::Number(f64::from_bits(v)),
    }
}

impl Services {
    /// The build's list of the mods' sites read (once; `mod_sites.txt` in the game folder): how many lines it kept.
    pub fn sites_read(&self, path: &std::path::Path) -> usize {
        let mut h = self.hooks.borrow_mut();
        if h.read {
            return h.rows.len();
        }
        h.read = true;
        let Ok(bytes) = self.disk.read(path, HOOKS_LIST_MAX) else { return 0 };
        let text = String::from_utf8_lossy(&bytes);
        let Some((rows, bad)) = read_list(&text) else {
            host_sys::log::warn(&format!("mods: {} is not a list this Longshot reads: no mod's own sites are used", path.display()));
            return 0;
        };
        if bad > 0 {
            host_sys::log::warn(&format!("mods: {}: {bad} line(s) left out (not the build's format)", path.display()));
        }
        h.rows = rows;
        h.rows.len()
    }

    /// Whether a mod's sites are built for its code now (its code's hash): `Err` with why it waits.
    pub fn sites_built(&self, id: &str, hash: &str) -> Result<(), String> {
        let h = self.hooks.borrow();
        let mine: Vec<&Row> = h.rows.iter().filter(|r| r.owner == id).collect();
        let old = mine.iter().any(|r| r.hash != hash);
        if let Some(left) = mine.iter().find(|r| r.name == "*")
            && !old
        {
            return Err(format!(
                "waits for a build: the last build left its sites out ({})",
                if left.note.is_empty() { "not taken" } else { &left.note }
            ));
        }
        if mine.is_empty() || old {
            return Err(format!(
                "waits for a build: the game is not built with {} sites yet (Rebuild for mods, in Longshot Builder)",
                if mine.is_empty() { "its" } else { "its new" }
            ));
        }
        if let Some(r) = mine.iter().find(|r| r.name != "*" && !r.built()) {
            return Err(format!(
                "not available for your game version: {}",
                if r.note.is_empty() { "its sites were not found" } else { &r.note }
            ));
        }
        Ok(())
    }

    fn slot_listened(h: &HooksService, slot: u32) -> bool {
        h.rows.iter().any(|r| r.slot == Some(slot) && !r.listeners.is_empty())
    }

    fn hook_drop(&self, id: &ModId, site: &str, cb: CallbackId) {
        let mut h = self.hooks.borrow_mut();
        let Some(i) = h.rows.iter().position(|r| r.owner == id.as_str() && r.name == site) else { return };
        h.rows[i].listeners.retain(|(m, c)| !(m == id && *c == cb));
        if let Some(s) = h.rows[i].slot
            && !Self::slot_listened(&h, s)
        {
            modsite::enable(s, false);
        }
    }

    /// The visits recorded since the last frame told to their sites' listeners (after the actors' events).
    pub(crate) fn hooks_step(&mut self, main: &MainThread, scripts: &mut dyn ScriptHost) {
        let (visits, lost) = {
            let h = self.hooks.get_mut();
            let mut ring = h.ring.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
            (std::mem::take(&mut ring.visits), std::mem::take(&mut ring.dropped))
        };
        let any = self.hooks.get_mut().rows.iter().any(|r| !r.listeners.is_empty());
        if !any {
            return;
        }
        for v in visits {
            let rows: Vec<Row> = self.hooks.get_mut().rows.iter().filter(|r| r.slot == Some(v.slot)).cloned().collect();
            for r in rows {
                let args = Value::Record(
                    r.args
                        .iter()
                        .zip(&r.arg_index)
                        .map(|((a, name), &k)| (name.clone(), arg_value(a.ty, v.v.get(k).copied().unwrap_or(0))))
                        .collect(),
                );
                let at = format!("longshot/hooks listener of site {}", r.name);
                for (m, cb) in &r.listeners {
                    if self.runs(m) && scripts.callback_live(m, *cb) {
                        let _ = scripts.call_kept(main, self, m, *cb, &[args.clone(), Value::Bool(false)], &at);
                    }
                }
            }
        }
        let now = host_sys::time::now_ns();
        let h = self.hooks.get_mut();
        if lost > 0 && now - h.told_lost > 10_000_000_000 {
            h.told_lost = now;
            host_sys::log::warn(&format!(
                "mod runtime: the mods' sites were reached more than {HOOKS_RING} times in a frame: {lost} visits were not told"
            ));
        }
        // (listeners whose subscription ended let go, their slots off)
        let ended: Vec<(ModId, String, CallbackId)> = h
            .rows
            .iter()
            .flat_map(|r| r.listeners.iter().map(move |(m, c)| (m.clone(), r.name.clone(), *c)))
            .filter(|(m, _, c)| !scripts.callback_live(m, *c))
            .collect();
        for (m, site, c) in ended {
            self.hook_drop(&m, &site, c);
        }
    }

    /// A stopped mod's listeners let go and its data rules set back to off.
    pub(crate) fn hooks_gone(&self, id: &ModId) {
        let mut h = self.hooks.borrow_mut();
        let mut off = Vec::new();
        for r in &mut h.rows {
            r.listeners.retain(|(m, _)| m != id);
            if r.owner == id.as_str()
                && r.shape == Shape::Data
                && let Some(s) = r.slot
            {
                modsite::set_value(s, 0.0);
            }
            if let Some(s) = r.slot {
                off.push(s);
            }
        }
        for s in off {
            if !Self::slot_listened(&h, s) {
                modsite::enable(s, false);
            }
        }
    }

    fn row_unknown(r: Option<&Row>, site: &str) -> ApiError {
        let m = match r {
            Some(r) if !r.built() => format!(
                "the game was not built with site {site:?}: {}",
                if r.note.is_empty() { "it did not resolve" } else { &r.note }
            ),
            _ => format!("no site {:?} in this game's build of the mod's sites.toml", site.chars().take(64).collect::<String>()),
        };
        ApiError::new(ErrorClass::UnknownName, m)
    }
}

impl HooksApi for Services {
    fn listen(&self, cx: &mut CallCx<'_>, site: &str, r#fn: CallbackId) -> ApiResult<()> {
        let mut h = self.hooks.borrow_mut();
        let Some(i) = h.rows.iter().position(|r| r.owner == cx.mod_id.as_str() && r.name == site) else {
            return Err(Self::row_unknown(None, site));
        };
        let r = &h.rows[i];
        if !r.built() || r.slot.is_none() {
            // (one of the game's sites by name: not hooked by this port, see the module's doc)
            return Err(Self::row_unknown(Some(r), site));
        }
        if r.shape == Shape::Data {
            return Err(ApiError::argument(format!("site {:?} is a data rule: it has no listener (setValue sets what it applies)", r.name)));
        }
        if r.listeners.len() >= HOOKS_LISTENERS {
            return Err(ApiError::limit(format!(
                "site {:?} has {HOOKS_LISTENERS} listeners already, as many as a site takes (off() one first)",
                r.name
            )));
        }
        if !h.handler_set {
            h.handler_set = true;
            let ring = Arc::clone(&h.ring);
            modsite::set_handler(Some(Arc::new(move |v: &mut Visit, _g: &mut guest::GuestCtx<'_>| {
                let mut r = ring.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
                if r.visits.len() < HOOKS_RING {
                    r.visits.push(*v);
                } else {
                    r.dropped = r.dropped.saturating_add(1);
                }
                modsite::Answer::default()
            })));
        }
        h.rows[i].listeners.push((cx.mod_id.clone(), r#fn));
        if let Some(s) = h.rows[i].slot {
            modsite::enable(s, true);
        }
        Ok(())
    }

    fn sites(&self, cx: &mut CallCx<'_>) -> ApiResult<Vec<SiteInfo>> {
        let h = self.hooks.borrow();
        Ok(h.rows
            .iter()
            .filter(|r| r.owner == cx.mod_id.as_str() && r.name != "*")
            .map(|r| {
                let b = r.built();
                SiteInfo {
                    name: r.name.clone(),
                    thread: if r.worker { SiteThread::Worker } else { SiteThread::Serial },
                    shape: match r.shape {
                        Shape::Event => SiteShape::Event,
                        Shape::Filter => SiteShape::Filter,
                        Shape::Data => SiteShape::Data,
                    },
                    built: b,
                    why: if b { String::new() } else { r.note.clone() },
                    engine: r.engine.clone(),
                    place: if b { r.place as i64 } else { 0 },
                    chain: if b { r.chain as i64 } else { 0 },
                }
            })
            .collect())
    }

    fn set_value(&self, cx: &mut CallCx<'_>, site: &str, value: f64) -> ApiResult<()> {
        let h = self.hooks.borrow();
        let r = h.rows.iter().find(|r| r.owner == cx.mod_id.as_str() && r.name == site);
        let Some(r) = r.filter(|r| r.built()) else { return Err(Self::row_unknown(r, site)) };
        if r.shape != Shape::Data {
            return Err(ApiError::argument(format!(
                "site {:?} is not a data rule (its sites.toml gives it no rule): listen() to it instead",
                r.name
            )));
        }
        if !(value > -3.4e38 && value < 3.4e38) {
            return Err(ApiError::argument(format!("the factor is a finite number a float holds, not {value}")));
        }
        if let Some(s) = r.slot {
            modsite::set_value(s, value as f32);
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn arguments_read_as_the_build_allows() {
        assert!(parse_arg("x19:ptr:anim").is_some());
        assert!(parse_arg("w2:bool:on").is_some());
        assert!(parse_arg("x2:bool:on").is_none(), "a bool is a w register's");
        assert!(parse_arg("s31:f32:k").is_some());
        assert!(parse_arg("x31:u64:k").is_none());
        assert!(parse_arg("x1:u64:Big").is_none(), "names start lower case");
    }

    #[test]
    fn a_list_is_read_and_its_slots_chained() {
        let text = "# mod_sites.txt 2: test\n\
            a/x\tsha256:1\tone\t3\tworker\tevent\tafter\t0\t-\tx0:ptr:p\t-\t\n\
            b/y\tsha256:2\ttwo\t3\tworker\tevent\tafter\t0\t-\tx0:ptr:q,w1:u32:n\t-\t\n\
            b/y\tsha256:2\tthree\t-\tworker\tevent\tafter\t0\t-\t-\t-\tnot found\n\
            bad line\n";
        let (rows, bad) = read_list(text).unwrap();
        assert_eq!((rows.len(), bad), (3, 1));
        assert_eq!((rows[0].place, rows[0].chain, rows[1].place), (1, 2, 2));
        assert_eq!(rows[1].arg_index, vec![0, 1]);
        assert!(!rows[2].built());
    }
}
