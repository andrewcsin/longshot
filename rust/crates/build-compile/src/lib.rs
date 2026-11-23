//! The builder's compile stage: the lift's output and the tree's sources into the game's executable and the renderer's
//! module.
//!
//! [`run`] does a compile as [`Options`] ask: it finds the tools ([`toolchain`]), writes the files the build makes
//! itself ([`generated`]), plans every unit with its flags ([`plan`]), works out each unit's key ([`key`]) and takes
//! what the object store already holds ([`store`], [`prebuilt`]), compiles the rest under the memory gate, the longest
//! first ([`schedule`], [`compile`]), and links ([`link`]). It says what it does through the build's [`Reporter`]:
//! a `compile_plan` event, a `unit` event per unit, `eta` as the work goes, the log.
//!
//! An unchanged rebuild compiles nothing and links nothing: each object's key is found by its source's recorded hash
//! and its headers' ([`state`]), and each link's record matches. One changed source compiles that unit and relinks its
//! module. No build-wide input is in a unit's key: a mod, a hook or a patch that changes one lifted unit changes that
//! unit's key alone, and a new builder release that writes the same units and the same tree reuses every object
//! (bar `host/version.c` and `gpu/vk/vk_version.cpp`, which carry the version line).

pub mod compile;
pub mod generated;
pub mod kept;
pub mod key;
pub mod lifted;
pub mod link;
pub mod options;
pub mod packages;
pub mod plan;
pub mod prebuilt;
pub mod schedule;
pub mod state;
pub mod store;
pub mod toolchain;

pub use options::{Mode, Options, Settings};

use build_core::report::{Event, Reporter, UnitResult};
use build_core::{Error, IoContext, Result};
use compile::{Keys, Made};
use plan::{Kind, Layout, Module, Unit};
use std::collections::{BTreeMap, HashMap};
use std::path::{Path, PathBuf};
use std::time::Instant;

/// A unit that did not compile.
#[derive(Clone, Debug)]
pub struct FailedUnit {
    /// Its source's name.
    pub name: String,
    /// Whether the lift wrote it (the driver may lift again; a tree source's failure is not the lift's).
    pub from_lift: bool,
    /// The compiler's last words.
    pub text: String,
}

/// Where a build that did not finish stopped.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stopped {
    /// Units did not compile, even alone.
    Compile,
    /// The game's link (or its check).
    GameLink,
    /// The renderer's link or its check, after the game linked.
    RendererLink,
}

/// A build that did not finish, and what the driver needs to decide what to keep.
#[derive(Clone, Debug)]
pub struct Failure {
    /// Where.
    pub stopped: Stopped,
    /// The units that did not compile.
    pub units: Vec<FailedUnit>,
    /// What the link said, or the check.
    pub text: String,
    /// The objects of the link that failed, by key (the driver may [`store::Store::forget`] them).
    pub objects: Vec<String>,
}

impl Failure {
    /// The error the player reads.
    pub fn error(&self) -> Error {
        match self.stopped {
            Stopped::Compile => Error::player(
                "compile_failed",
                format!(
                    "{} file(s) did not compile: {}",
                    self.units.len(),
                    self.units.iter().map(|u| u.name.as_str()).collect::<Vec<_>>().join(", ")
                ),
            ),
            Stopped::GameLink => {
                Error::player("link_failed", format!("The game did not link: {}", first_line(&self.text)))
            }
            Stopped::RendererLink => {
                Error::player("renderer_link_failed", format!("The renderer did not link: {}", first_line(&self.text)))
            }
        }
    }
}

fn first_line(t: &str) -> &str {
    t.lines().find(|l| !l.trim().is_empty()).unwrap_or("").trim()
}

/// A compile that finished.
#[derive(Clone, Debug, Default)]
pub struct Built {
    /// Units in all.
    pub units: usize,
    /// Units compiled now.
    pub compiled: usize,
    /// Of those, compiled again alone after failing among others.
    pub retried: usize,
    /// The compilers' seconds, summed over the units (game, renderer).
    pub compiler_seconds: (f64, f64),
    /// The compile's own time, start to end.
    pub seconds: f64,
    /// The game's executable, when linked.
    pub game: Option<PathBuf>,
    /// The renderer's module, when linked.
    pub renderer: Option<PathBuf>,
    /// The keys of every object this build used: what a store's clean-up of this work folder keeps.
    pub keys: Vec<String>,
}

/// How a compile ended (an `Err` from [`run`] is a reason the compile could not run at all: a tool missing, a file
/// that cannot be written).
#[derive(Clone, Debug)]
pub enum Outcome {
    /// Every unit compiled and every module linked.
    Built(Built),
    /// The dry run's answer: the units it would compile, the files they read that are missing, and how many of the
    /// third-party units the prebuilt set holds (of how many).
    DryRun {
        /// Units planned.
        units: usize,
        /// Sources missing.
        missing: Vec<PathBuf>,
        /// (held, third-party units).
        prebuilt: (usize, usize),
    },
    /// The release's third-party set written.
    ThirdPartySet {
        /// Objects in it.
        objects: usize,
        /// Their bytes.
        bytes: u64,
    },
    /// The kept lift does not fit this build (its objects are gone, or another compiler, other flags or headers): the
    /// driver lifts again. Nothing was compiled.
    KeptLiftStale {
        /// The lifted files whose objects were not found (empty: no usable list).
        files: Vec<String>,
    },
    /// The compile or a link failed.
    Failed(Failure),
}

#[cfg(test)]
pub(crate) fn testdir(name: &str) -> PathBuf {
    let d = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../target/test-scratch").join(format!(
        "{name}-{}-{:?}",
        std::process::id(),
        std::thread::current().id()
    ));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    d
}

/// Whether the compiler takes the light passes' flags (`-opt-disable` is LLVM 22's; a Linux system's older clang
/// would fail every light chunk): one tiny compile.
fn light_flags_work(cc: &Path) -> bool {
    use std::io::Write;
    use std::process::{Command, Stdio};
    let Ok(mut child) = Command::new(cc)
        .args(["-x", "c", "-O1", "-Wno-everything", "-S", "-o", "-", "-"])
        .args(plan::light_flags())
        .stdin(Stdio::piped())
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .spawn()
    else {
        return false;
    };
    if let Some(mut i) = child.stdin.take() {
        let _ = i.write_all(b"int f(int x) { return x + 1; }\n");
    }
    child.wait().is_ok_and(|s| s.success())
}

/// The folders a key names instead of spelling them ([`key::Anchors`]).
fn anchors(o: &Options, tc: &toolchain::Toolchain, p: &plan::Plan) -> key::Anchors {
    let mut a = key::Anchors::new();
    a.add("root", &o.root);
    a.add("work", &o.work);
    for (name, cc) in [("cc", &tc.cc), ("cxx", &tc.cxx)] {
        // (the compiler's install: its own headers, wherever the tools were unpacked)
        if let Some(prefix) = std::fs::canonicalize(cc).ok().and_then(|c| c.parent()?.parent().map(Path::to_path_buf)) {
            a.add(name, &prefix);
        }
    }
    let s = &o.settings;
    for (name, dir) in [("sysroot", &s.sysroot), ("mingw", &s.mingw), ("ffmpeg", &s.ffmpeg)] {
        if let Some(d) = dir {
            a.add(name, d);
        }
    }
    if let Some([v, sp, vma]) = &p.vk_headers {
        a.add("vulkan", v);
        a.add("spirv", sp);
        a.add("vma", vma);
    }
    for (name, dir) in [("ffmpeg_windows", &p.ffmpeg_windows), ("dav1d", &p.dav1d), ("ngx", &p.ngx)] {
        if let Some(d) = dir {
            a.add(name, d);
        }
    }
    a
}

fn object_name(u: &Unit) -> String {
    u.object.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default()
}

/// What a compile works out before it compiles anything.
struct Prepared {
    l: Layout,
    state: state::State,
    tc: toolchain::Toolchain,
    kept: BTreeMap<String, plan::KeptFile>,
    lifted_on_disk: bool,
    p: plan::Plan,
    store: store::Store,
    set: Option<prebuilt::Prebuilt>,
    compilers: HashMap<PathBuf, String>,
    anchors: key::Anchors,
}

/// The tools found, the build's own files written, the plan made, the store opened.
fn prepare(o: &Options, r: &Reporter) -> Result<Prepared> {
    let l = Layout::of(o);
    for d in [&l.obj, &l.made, &l.gen_dir] {
        std::fs::create_dir_all(d).at(d)?;
    }
    let state = state::State::load(&l.out);
    let log = |s: &str| r.log(s);
    let tc = toolchain::Toolchain::find(&o.settings, &o.work, &log)?;

    // ---- the files the build writes
    generated::rt64::write(&o.root.join("third_party/a64-kit/rt"), &l.rt64)?;
    let describe = generated::version::describe(&o.root, o.settings.version.as_deref());
    r.log(format!("version: {describe}"));
    let version = generated::version::define(&describe);
    let renderer = !matches!(o.mode, Mode::GameOnly);
    let shader_stamp = if renderer {
        generated::write(
            &l.made.join("longshot_logo.h"),
            generated::logo_header(&o.root.join("assets/longshot.png"))?.as_bytes(),
        )?;
        generated::write(
            &l.made.join("ui_fonts.cpp"),
            generated::fonts_cpp(&o.root.join("third_party/fonts/libertinus"))?.as_bytes(),
        )?;
        let pre = generated::reshade_preprocessor(&o.root.join("third_party/reshade_fx/source"))?;
        generated::write(&l.made.join("reshade_preprocessor.cpp"), pre.as_bytes())?;
        Some(generated::shader_stamp::stamp(&o.root.join("gpu/vk"))?)
    } else {
        None
    };

    // ---- the kept lift
    let kept = if o.kept_lift { kept::read(&l.gen_dir) } else { BTreeMap::new() };
    let lifted_on_disk = std::fs::read_dir(&l.gen_dir)
        .map(|d| {
            d.flatten().any(|e| {
                let n = e.file_name().to_string_lossy().into_owned();
                (n.starts_with("code_") && n.ends_with(".c")) || (n.starts_with("lifted_") && n.ends_with(".ll"))
            })
        })
        .unwrap_or(false);

    // ---- the compilers, and the plan
    let mut compilers = HashMap::new();
    for cc in [&tc.cc, &tc.cxx] {
        let id = state.compiler(cc, || key::compiler_identity(cc))?;
        compilers.insert(cc.clone(), id);
    }
    let cc_id = compilers[&tc.cc].clone();
    let light_ok = match state.light_ok(&cc_id) {
        Some(ok) => ok,
        None => {
            let ok = light_flags_work(&tc.cc);
            state.set_light_ok(&cc_id, ok);
            ok
        }
    };
    if !light_ok && o.settings.light_passes_kb.is_some() {
        r.log("this compiler does not take the light passes' flags: every lifted chunk keeps -O1's module passes");
    }
    let largest = |p: &Path| state.largest(p, |t| lifted::largest_function(t) as u64);
    let inputs = plan::Inputs {
        options: o,
        tc: &tc,
        layout: &l,
        kept: &kept,
        light_ok,
        largest: &largest,
        version,
        shader_stamp,
    };
    let p = plan::plan(&inputs)?;
    for n in &p.notes {
        r.log(n.as_str());
    }
    let store = store::Store::open(&o.store_dir());
    let set_dir = match o.mode {
        Mode::ThirdPartySet(_) => None,
        _ => prebuilt::folder(&o.settings.third_party_objects, &o.root),
    };
    let set = set_dir.as_deref().and_then(prebuilt::Prebuilt::open);
    let anchors = anchors(o, &tc, &p);
    Ok(Prepared { l, state, tc, kept, lifted_on_disk, p, store, set, compilers, anchors })
}

/// What a unit would come to, as [`preview`] tells it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Fate {
    /// Its object is the one in the build already.
    UpToDate,
    /// Its object would be taken from the store (or the prebuilt set).
    Stored,
    /// It would be compiled.
    Compile,
}

/// One unit of a preview.
#[derive(Clone, Debug)]
pub struct Preview {
    /// The unit, with its flags.
    pub unit: Unit,
    /// Its base key.
    pub base: String,
    /// Its object key, when known now.
    pub key: Option<String>,
    /// What it would come to.
    pub fate: Fate,
}

/// What [`run`] would compile, and every unit's flags and keys, compiling nothing and linking nothing (the build's own
/// generated files are written; the prebuilt set's objects found are copied into the store).
pub fn preview(o: &Options, r: &Reporter) -> Result<Vec<Preview>> {
    let pr = prepare(o, r)?;
    let keys = Keys::new(pr.anchors.clone(), &pr.state, &pr.store, pr.set.as_ref(), pr.compilers.clone());
    let mut out = Vec::new();
    for u in &pr.p.units {
        let base = keys.base(u)?;
        let key = keys.find(&base, u.third_party);
        let fate = match &key {
            Some(k) if compile::up_to_date(&u.object, k) => Fate::UpToDate,
            Some(_) => Fate::Stored,
            None => Fate::Compile,
        };
        out.push(Preview { unit: u.clone(), base, key, fate });
    }
    let _ = pr.state.save();
    Ok(out)
}

/// Does the compile [`Options`] ask for, saying what it does through `r`.
pub fn run(o: &Options, r: &Reporter) -> Result<Outcome> {
    let t0 = Instant::now();
    let pr = prepare(o, r)?;
    if o.kept_lift && !pr.lifted_on_disk && pr.kept.is_empty() {
        r.log("the list of the kept translation is empty or from another translation: translating the game again");
        return Ok(Outcome::KeptLiftStale { files: Vec::new() });
    }
    let Prepared { l, state, tc, kept, lifted_on_disk, p, store, set, compilers, anchors } = pr;
    let keys = Keys::new(anchors, &state, &store, set.as_ref(), compilers);
    let units = &p.units;

    if o.mode == Mode::DryRun {
        let missing: Vec<PathBuf> = units.iter().filter(|u| !u.source.is_file()).map(|u| u.source.clone()).collect();
        let tp: Vec<&Unit> = units.iter().filter(|u| u.third_party && u.source.is_file()).collect();
        let held = match &set {
            Some(s) => tp.iter().filter(|u| keys.base(u).is_ok_and(|b| s.holds(&b, |h| keys.header(h)))).count(),
            None => 0,
        };
        r.log(format!("dry run: {} files to compile besides the lift's, {} missing", units.len(), missing.len()));
        for m in &missing {
            r.log(format!("    missing: {}", m.display()));
        }
        let _ = state.save();
        return Ok(Outcome::DryRun { units: units.len(), missing, prebuilt: (held, tp.len()) });
    }

    // ---- each unit's key, what the store holds, and the compile of the rest
    let jobs = build_core::jobs::chosen(o.jobs, o.settings.jobs_env.as_deref())?;
    let costs =
        std::fs::read_to_string(l.gen_dir.join("chunk_costs.txt")).map(|t| lifted::chunk_costs(&t)).unwrap_or_default();
    let gate = o.settings.mem_gate.then(build_core::memory::Gate::from_env);
    let compdb_dir = l.out.clone();
    let lift_dir = l.gen_dir.clone();
    let c = compile_all(
        units,
        &keys,
        &Session { jobs, gate: gate.as_ref(), costs: &costs, reporter: r, compdb: Some((&compdb_dir, &lift_dir)) },
    )?;
    if !c.stale.is_empty() {
        r.log(format!(
            "the translation kept from the last build does not fit this one ({} of {} files: {}): translating the game again",
            c.stale.len(),
            kept.len(),
            c.stale.iter().take(4).cloned().collect::<Vec<_>>().join(", ")
        ));
        let _ = state.save();
        return Ok(Outcome::KeptLiftStale { files: c.stale });
    }
    if !kept.is_empty() && !lifted_on_disk {
        r.log(format!("the translation kept from the last build: {} files, their objects cached", kept.len()));
    }
    state.save()?;
    if !c.failed.is_empty() {
        return Ok(Outcome::Failed(Failure {
            stopped: Stopped::Compile,
            units: c.failed,
            text: String::new(),
            objects: Vec::new(),
        }));
    }
    let (key, base, compiled, retried, seconds_by) = (c.keys, c.bases, c.compiled, c.retried, c.seconds_by);
    let used: Vec<String> = key.iter().flatten().cloned().collect();

    if let Mode::ThirdPartySet(out) = &o.mode {
        let made: Vec<(&Unit, String, String)> =
            units.iter().enumerate().filter_map(|(i, u)| key[i].clone().map(|k| (u, base[i].clone(), k))).collect();
        let objects = prebuilt::write(out, &o.root, &store, &made)?;
        let bytes = objects.values().map(|h| h.size).sum();
        r.log(format!("the third-party objects: {} in {} ({} MB)", objects.len(), out.display(), bytes >> 20));
        return Ok(Outcome::ThirdPartySet { objects: objects.len(), bytes });
    }

    // ---- the kept list, for an update that lets the lifted code go
    if matches!(o.mode, Mode::Game | Mode::GameOnly) && !p.cut && lifted_on_disk {
        let mut files = BTreeMap::new();
        for u in units
            .iter()
            .filter(|u| matches!(u.kind, Kind::LiftedC | Kind::LiftedHotC | Kind::LiftedIr | Kind::LiftedHotIr))
        {
            let sha1 = state.sha1(&u.source)?;
            let largest = if u.kind == Kind::LiftedC {
                state.largest(&u.source, |t| lifted::largest_function(t) as u64)?
            } else {
                0
            };
            files.insert(
                u.name.clone(),
                plan::KeptFile { sha1, size: std::fs::metadata(&u.source).at(&u.source)?.len(), largest },
            );
        }
        kept::write(&l.gen_dir, &files)?;
    }

    // ---- the links
    let linked = links(o, r, &tc, &l, &p, &keys.compilers[&tc.cc], jobs)?;
    let _ = state.save();
    match linked {
        Err(mut f) => {
            let module = if f.stopped == Stopped::RendererLink { Module::Renderer } else { Module::Game };
            f.objects = units
                .iter()
                .enumerate()
                .filter(|(_, u)| u.module == module)
                .filter_map(|(i, _)| key[i].clone())
                .collect();
            Ok(Outcome::Failed(f))
        }
        Ok((game, renderer)) => Ok(Outcome::Built(Built {
            units: units.len(),
            compiled: compiled + retried,
            retried,
            compiler_seconds: seconds_by,
            seconds: compile::since(t0),
            game,
            renderer,
            keys: used,
        })),
    }
}

/// How the compile of a list of units is run.
pub struct Session<'a> {
    /// Compilers at once.
    pub jobs: usize,
    /// The memory gate (`None`: the job count alone).
    pub gate: Option<&'a build_core::memory::Gate>,
    /// The lift's cost estimates (`chunk_costs.txt`), by file name.
    pub costs: &'a HashMap<String, u64>,
    /// Where events go.
    pub reporter: &'a Reporter,
    /// Where to write `compile_commands.json`, and the lift's folder it leaves out.
    pub compdb: Option<(&'a Path, &'a Path)>,
}

/// What [`compile_all`] made of the units.
#[derive(Debug, Default)]
pub struct Compiled {
    /// Each unit's base key.
    pub bases: Vec<String>,
    /// Each unit's object key (`None`: compiled but not stored, or failed).
    pub keys: Vec<Option<String>>,
    /// Units compiled now (retried ones included).
    pub compiled: usize,
    /// Units compiled again alone after failing among others.
    pub retried: usize,
    /// Units that did not compile, alone either.
    pub failed: Vec<FailedUnit>,
    /// Kept lifted units whose objects were not found (then nothing was compiled).
    pub stale: Vec<String>,
    /// The compilers' seconds, summed (game, renderer).
    pub seconds_by: (f64, f64),
}

/// Every unit's key worked out, what the store holds taken, and the rest compiled under the gate, the longest first;
/// a unit that failed among others (out of memory, most likely) compiled again alone at the end.
pub fn compile_all(units: &[Unit], keys: &Keys, s: &Session) -> Result<Compiled> {
    let (r, state, store, jobs) = (s.reporter, keys.state, keys.store, s.jobs);
    let bases = parallel(units.len(), jobs, |i| keys.base(&units[i]));
    let mut base = Vec::with_capacity(units.len());
    for b in bases {
        base.push(b?);
    }
    let mut key: Vec<Option<String>> = vec![None; units.len()];
    let mut work = Vec::new();
    let mut stale = Vec::new();
    for (i, u) in units.iter().enumerate() {
        if let Some(k) = keys.find(&base[i], u.third_party) {
            if compile::up_to_date(&u.object, &k) {
                store.used(&k);
                key[i] = Some(k);
                continue;
            }
            if compile::take(u, &k, store)? {
                key[i] = Some(k);
                continue;
            }
        }
        if u.kept.is_some() && !u.source.exists() {
            stale.push(u.name.clone());
        }
        work.push(i);
    }
    if !stale.is_empty() {
        return Ok(Compiled { bases: base, keys: key, stale, ..Compiled::default() });
    }
    for (i, u) in units.iter().enumerate() {
        if key[i].is_some() {
            r.send(Event::Unit { name: u.name.clone(), seconds: 0.0, result: UnitResult::Cached });
        }
    }
    r.send(Event::CompilePlan { changed: work.len(), total: units.len() });
    if let Some((dir, lift_dir)) = s.compdb {
        let compdb: Vec<(Vec<String>, PathBuf, PathBuf)> = units
            .iter()
            .filter(|u| u.source.parent() != Some(lift_dir))
            .map(|u| (compile::command(u), u.source.clone(), u.object.clone()))
            .collect();
        link::write_compdb(dir, &compdb);
    }

    let size = |u: &Unit| match &u.kept {
        Some(k) if !u.source.exists() => k.size,
        _ => std::fs::metadata(&u.source).map_or(0, |m| m.len()),
    };
    let mut expect = vec![0.0; units.len()];
    let mut need = vec![0u64; units.len()];
    for &i in &work {
        let u = &units[i];
        let n = object_name(u);
        expect[i] = compile::seconds(u, size(u), s.costs.get(&u.name).copied(), state.seconds(&n));
        let largest = matches!(u.kind, Kind::LiftedC)
            .then(|| state.largest(&u.source, |t| lifted::largest_function(t) as u64).ok())
            .flatten();
        need[i] = compile::mem_need(u, size(u), largest, state.peak_mb(&n));
    }
    // (the longest first: no long one starts late and runs alone at the end)
    work.sort_by(|&a, &b| expect[b].total_cmp(&expect[a]).then(a.cmp(&b)));
    let eta_workers = s.gate.map_or(jobs, |g| g.expected(jobs, 1500));
    let mut pending: HashMap<usize, f64> = work.iter().map(|&i| (i, expect[i])).collect();
    let eta = |pending: &HashMap<usize, f64>| {
        let v: Vec<f64> = pending.values().copied().collect();
        schedule::eta(&v, eta_workers).round() as u64
    };
    r.send(Event::Eta { seconds: eta(&pending) });
    r.log(format!("{} units, {} to compile, {jobs} jobs", units.len(), work.len()));
    let t_compile = Instant::now();
    let mut failed: Vec<(usize, String, bool)> = Vec::new();
    let mut fatal: Option<Error> = None;
    let mut seconds_by = (0.0, 0.0);
    let mut compiled = 0usize;
    let one = |i: usize, ticket: Option<&build_core::memory::Ticket<'_>>| {
        let t = Instant::now();
        let mut peak = 0;
        let made = compile::compile(&units[i], &base[i], keys, ticket, &mut peak);
        (made, compile::since(t), peak)
    };
    let mut record = |i: usize, made: &Made, secs: f64, peak: u64, again: bool| {
        let u = &units[i];
        if u.module == Module::Renderer {
            seconds_by.1 += secs
        } else {
            seconds_by.0 += secs
        };
        let n = object_name(u);
        if !matches!(made, Made::Failed { .. }) {
            state.set_seconds(&n, secs);
            if peak > 0 {
                state.set_peak_mb(&n, peak);
            }
        }
        let mb = size(u) >> 20;
        let result = match (made, again) {
            (Made::Failed { .. }, _) => UnitResult::Failed,
            (_, true) => UnitResult::Retried,
            _ => UnitResult::Compiled,
        };
        r.send(Event::Unit { name: u.name.clone(), seconds: secs, result });
        if result != UnitResult::Failed {
            r.log(format!(
                "  {:<24} {mb:>4} MB  {secs:>6.0}s  ({:.0}s){}",
                u.name,
                compile::since(t_compile),
                if again { ", alone" } else { "" }
            ));
        }
    };
    schedule::run(jobs, s.gate, &work, &need, one, |i, (made, secs, peak)| match made {
        Ok(m) => {
            record(i, &m, secs, peak, false);
            match m {
                Made::Compiled(k) => {
                    key[i] = Some(k);
                    compiled += 1;
                }
                Made::Unstored => compiled += 1,
                Made::Failed { text, killed } => {
                    r.log(format!(
                        "not compiled: {} ({secs:.0}s){}:\n{}",
                        units[i].name,
                        if killed || !cfg!(unix) { ", tried again alone at the end" } else { "" },
                        compile::short(&text, 1500)
                    ));
                    failed.push((i, text, killed));
                    return true;
                }
            }
            pending.remove(&i);
            r.send(Event::Eta { seconds: eta(&pending) });
            true
        }
        Err(e) => {
            // (an object or its stamp not writable, the compiler gone: no more starts, the running ones end)
            fatal.get_or_insert(e);
            false
        }
    });
    if let Some(e) = fatal {
        return Err(e);
    }
    // (a compiler that ran out of memory beside the others dies by a signal: a player's 24 MB chunk did. The units that
    // failed compile again one at a time, with all the memory, before the build gives up)
    let mut still = Vec::new();
    let mut retried = 0;
    for (i, text, killed) in std::mem::take(&mut failed) {
        // (a compile error is said once: only a compiler the system stopped is worth a try alone. Windows does not
        // always tell an out-of-memory end from another, so there every failure is tried again)
        if !killed && cfg!(unix) {
            r.send(Event::Unit { name: units[i].name.clone(), seconds: 0.0, result: UnitResult::Failed });
            r.log(format!("FAILED {}:\n{text}", units[i].name));
            still.push(FailedUnit { name: units[i].name.clone(), from_lift: units[i].kind.from_lift(), text });
            continue;
        }
        let (made, secs, peak) = one(i, None);
        let made = made?;
        record(i, &made, secs, peak, true);
        match made {
            Made::Compiled(k) => {
                key[i] = Some(k);
                retried += 1;
            }
            Made::Unstored => retried += 1,
            Made::Failed { text, .. } => {
                r.log(format!("FAILED {} ({secs:.0}s, alone too):\n{text}", units[i].name));
                still.push(FailedUnit { name: units[i].name.clone(), from_lift: units[i].kind.from_lift(), text });
                continue;
            }
        }
        pending.remove(&i);
        r.send(Event::Eta { seconds: eta(&pending) });
    }
    r.log(format!("compiled in {:.0}s, {} failed", compile::since(t_compile), still.len()));
    r.log(format!(
        "compiler time (summed across parallel jobs): host and game {:.1}s, renderer {:.1}s",
        seconds_by.0, seconds_by.1
    ));
    Ok(Compiled { bases: base, keys: key, compiled, retried, failed: still, stale: Vec::new(), seconds_by })
}

/// `f` over `0..n`, on up to `jobs` threads, the results in order.
fn parallel<T: Send>(n: usize, jobs: usize, f: impl Fn(usize) -> T + Sync) -> Vec<T> {
    let next = std::sync::atomic::AtomicUsize::new(0);
    let out: std::sync::Mutex<Vec<Option<T>>> = std::sync::Mutex::new((0..n).map(|_| None).collect());
    std::thread::scope(|s| {
        for _ in 0..jobs.clamp(1, n.max(1)) {
            s.spawn(|| {
                loop {
                    let i = next.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                    if i >= n {
                        break;
                    }
                    let v = f(i);
                    out.lock().unwrap_or_else(|p| p.into_inner())[i] = Some(v);
                }
            });
        }
    });
    out.into_inner().unwrap_or_else(|p| p.into_inner()).into_iter().flatten().collect()
}

/// The game's Windows resources: Longshot's icon (`builder/setup/longshot.ico`, icon 1 the window loads), and the
/// name Windows shows for the exe when the driver wrote it (`<work>/longshot_game.res`; a resource of an older
/// builder with a game icon in it is kept without the icon); and the manifest.
fn exe_resources(o: &Options, l: &Layout) -> Result<Vec<PathBuf>> {
    use generated::res;
    let mut out = Vec::new();
    if let Ok(ico) = std::fs::read(o.root.join("builder/setup/longshot.ico")) {
        let brand = o.work.join("longshot_brand.res");
        generated::write(&brand, &res::icon_res(&res::ico_images(&ico)?))?;
        out.push(brand);
    }
    let named = o.work.join("longshot_game.res");
    if let Ok(cached) = std::fs::read(&named) {
        let mut use_named = named.clone();
        if !out.is_empty() {
            let title_only = res::without_icons(&cached)?;
            if title_only != cached {
                if title_only == res::icon_res(&[]) {
                    use_named = PathBuf::new();
                } else {
                    use_named = o.work.join("longshot_game_title_only.res");
                    generated::write(&use_named, &title_only)?;
                }
            }
        }
        if !use_named.as_os_str().is_empty() {
            out.push(use_named);
        }
    }
    let manifest = l.out.join("longshot_manifest.res");
    generated::write(&manifest, &res::manifest_res())?;
    out.push(manifest);
    Ok(out)
}

/// A file copied beside the game when it is not there with the same size.
fn beside(from: &Path, to: &Path) -> Result<()> {
    if from.is_file() && std::fs::metadata(to).map(|m| m.len()).ok() != std::fs::metadata(from).map(|m| m.len()).ok() {
        std::fs::copy(from, to).at(to)?;
    }
    Ok(())
}

type Links = std::result::Result<(Option<PathBuf>, Option<PathBuf>), Failure>;

fn link_failure(stopped: Stopped, text: String) -> Links {
    Err(Failure { stopped, units: Vec::new(), text, objects: Vec::new() })
}

/// The game's executable and the renderer's module, linked (or found as the last links left them).
fn links(
    o: &Options,
    r: &Reporter,
    tc: &toolchain::Toolchain,
    l: &Layout,
    p: &plan::Plan,
    cc_id: &str,
    jobs: usize,
) -> Result<Links> {
    let s = &o.settings;
    let linux = !tc.windows;
    let log = |t: &str| r.log(t);
    let objs = |m: Module| p.units.iter().filter(|u| u.module == m).map(|u| u.object.clone()).collect::<Vec<_>>();
    let vk_objs = objs(Module::Renderer);
    // (lld's own threads: the link runs alone, after the compile, with the build's workers)
    let threads = tc.linker(&[if linux { format!("--threads={jobs}") } else { format!("/threads:{jobs}") }]);
    let hot_order = || -> Vec<String> {
        let f = o.work.join("hot_order.txt");
        if !f.exists() || s.no_order {
            return vec![];
        }
        if linux {
            tc.linker(&[format!("--symbol-ordering-file={}", f.display()), "--no-warn-symbol-ordering".into()])
        } else {
            tc.linker(&[format!("/order:@{}", f.display().to_string().replace('\\', "/")), "/ignore:4037".into()])
        }
    };
    let host_libs: Vec<String> = if linux {
        ["-lpthread", "-ldl", "-lm"].map(String::from).to_vec()
    } else {
        // (the last three: host/pad_switch2.c, the Switch 2 Pro Controller over USB)
        [
            "-lwinhttp",
            "-luser32",
            "-lwinmm",
            "-ladvapi32",
            "-lole32",
            "-lshell32",
            "-lgdi32",
            "-ldbghelp",
            "-lsetupapi",
            "-lwinusb",
            "-lhid",
        ]
        .map(String::from)
        .to_vec()
    };
    let mut game = None;
    if p.link_game {
        let exe = l.out.join(if linux { "longshot" } else { "longshot.exe" });
        let rsp = l.out.join("objs.rsp");
        link::response_file(&rsp, &objs(Module::Game))?;
        let mut cmd: Vec<String>;
        if linux {
            // (Tracy's client is C++: the C++ driver links, its runtime inside, its C API exported for the renderer)
            cmd = vec![if s.tracy { &tc.cxx } else { &tc.cc }.display().to_string()];
            cmd.extend(tc.target.iter().cloned());
            cmd.extend(["-fuse-ld=lld".into(), "-o".into(), exe.display().to_string()]);
            cmd.extend(tc.linker(&[format!("-Map={}.map", exe.display())]));
            // (--export-dynamic-symbol: the window's state, which the renderer's own Win32 calls read by name)
            cmd.extend([
                "-Wl,--gc-sections".into(),
                "-Wl,--export-dynamic-symbol=hos_posix_*".into(),
                format!("@{}", rsp.display()),
            ]);
            cmd.extend(hot_order());
            if s.tracy {
                cmd.extend(
                    ["-Wl,--export-dynamic-symbol=___tracy_*", "-static-libstdc++", "-static-libgcc"].map(String::from),
                );
            }
            if s.pgo == options::Pgo::Generate {
                cmd.push("-fprofile-instr-generate".into());
            }
            cmd.extend(p.ffmpeg_linux_libs.iter().cloned());
            cmd.extend(host_libs.iter().cloned());
        } else {
            cmd = vec![tc.cc.display().to_string()];
            cmd.extend(tc.native_target.iter().cloned());
            cmd.extend(tc.native_link.iter().cloned());
            cmd.extend(["-o".into(), exe.display().to_string()]);
            cmd.extend(tc.linker(&[format!("/map:{}", exe.with_extension("map").display())]));
            cmd.extend([tc.link_opt("/stack:8388608"), format!("@{}", rsp.display())]);
            cmd.extend(hot_order());
            cmd.extend(host_libs.iter().cloned());
            if s.pgo == options::Pgo::Generate {
                cmd.push(tc.link_opt("/nodefaultlib:clang_rt.profile.lib"));
            }
            cmd.extend(exe_resources(o, l)?.iter().map(|p| p.display().to_string()));
            if s.release {
                // (no console window)
                cmd.extend([tc.link_opt("/subsystem:windows"), tc.link_opt("/entry:mainCRTStartup")]);
            }
            if let Some(ff) = &p.ffmpeg_windows {
                cmd.extend(
                    packages::FFMPEG_LIBS
                        .iter()
                        .map(|lib| ff.join("lib").join(format!("{lib}.lib")).display().to_string()),
                );
                cmd.extend(["-lbcrypt", "-lmfplat", "-lmfuuid", "-lstrmiids", "-lole32"].map(String::from));
            }
            if let Some(d) = &p.dav1d {
                cmd.push(d.join("lib/libdav1d.a").display().to_string());
            }
            if tc.mingw.is_some() {
                cmd.extend(["-lc++".into(), "-lunwind".into()]); // (llvm-mingw: the C++ parts' runtime, linked in)
            }
            if s.tracy {
                // (the client's sockets, the user name it shows the viewer, and its C API's import library for the renderer)
                cmd.extend(["-lws2_32".into(), "-lsecur32".into()]);
                cmd.extend(tc.linker(&[format!("/implib:{}", l.out.join("longshot_tracy.lib").display())]));
            }
        }
        cmd.extend(threads.iter().cloned());
        let t = Instant::now();
        let res = link::run(&cmd, &exe, cc_id, &log)?;
        if !res.ok {
            let undefined = res.undefined();
            r.log(format!("link FAILED ({:.0}s), {} undefined symbols", compile::since(t), undefined.len()));
            let text = if undefined.is_empty() {
                compile::short(&res.said, 3000)
            } else {
                undefined.iter().take(60).cloned().collect::<Vec<_>>().join("\n")
            };
            r.log(text.as_str());
            return Ok(link_failure(Stopped::GameLink, text));
        }
        if let Some(too_big) = link::image_too_big(&exe) {
            r.log(too_big.as_str());
            return Ok(link_failure(Stopped::GameLink, too_big));
        }
        if !res.skipped {
            let mb = std::fs::metadata(&exe).map_or(0, |m| m.len() >> 20);
            r.log(format!("linked {}: {mb} MB ({:.0}s)", exe.display(), compile::since(t)));
        }
        if linux {
            if let Some(sdl) = s.sdl2.as_ref().filter(|p| p.exists()) {
                std::fs::copy(sdl, l.out.join("libSDL2-2.0.so.0")).at(sdl)?; // (the AppImage's)
            }
            beside(&o.root.join("third_party/renhdrum/renhdrum.so"), &l.out.join("renhdrum.so"))?;
        } else {
            // (a shared FFmpeg's DLLs beside it; the static one needs none)
            if let Some(bin) = p.ffmpeg_windows.as_ref().map(|f| f.join("bin")).filter(|b| b.is_dir()) {
                for e in std::fs::read_dir(&bin).at(&bin)?.flatten() {
                    let n = e.file_name().to_string_lossy().into_owned();
                    if n.ends_with(".dll") && packages::FFMPEG_LIBS.iter().any(|lib| n.starts_with(&format!("{lib}-")))
                    {
                        std::fs::copy(e.path(), l.out.join(&n)).at(l.out.join(&n))?;
                    }
                }
            }
            // (SDL2.dll is sdl2-compat over SDL3, the controllers' library: host/pad_sdl.c)
            for f in ["SDL2.dll", "SDL3.dll"] {
                beside(&o.root.join("third_party/sdl2").join(f), &l.out.join(f))?;
            }
            beside(&o.root.join("third_party/renhdrum/renhdrum.dll"), &l.out.join("renhdrum.dll"))?;
        }
        game = Some(exe);
    }
    let mut module = None;
    if !vk_objs.is_empty() {
        let vdll = l.out.join(if linux { "longshot_vk.so" } else { "longshot_vk.dll" });
        let vrsp = l.out.join("vk_objs.rsp");
        link::response_file(&vrsp, &vk_objs)?;
        let mut cmd: Vec<String>;
        if linux {
            // (its C++ runtime inside: the game folder runs where the AppImage's sysroot is older than the system)
            cmd = vec![tc.cxx.display().to_string()];
            cmd.extend(tc.target.iter().cloned());
            cmd.extend(["-fuse-ld=lld".into(), "-shared".into(), "-o".into(), vdll.display().to_string()]);
            cmd.extend(tc.linker(&[format!("-Map={}.map", vdll.display())]));
            cmd.extend(
                ["-Wl,-Bsymbolic", "-Wl,--gc-sections", "-static-libstdc++", "-static-libgcc"].map(String::from),
            );
            cmd.push(format!("@{}", vrsp.display()));
            if let Some(sdk) = &p.ngx {
                cmd.push(packages::ngx_library(sdk, true).display().to_string());
            }
            cmd.extend(["-ldl", "-lpthread", "-lm"].map(String::from));
        } else {
            cmd = vec![tc.cc.display().to_string()];
            cmd.extend(tc.native_target.iter().cloned());
            cmd.extend(tc.native_link.iter().cloned());
            cmd.extend(["-shared".into(), "-o".into(), vdll.display().to_string()]);
            cmd.extend(tc.linker(&[format!("/map:{}", vdll.with_extension("map").display())]));
            cmd.extend([format!("@{}", vrsp.display()), "-luser32".into()]);
            if s.vk_pgo == options::Pgo::Generate {
                cmd.extend(tc.linker(&["/nodefaultlib:clang_rt.profile.lib".into()]));
            }
            if tc.mingw.is_some() {
                cmd.extend(["-lc++".into(), "-lunwind".into()]);
            }
            if let Some(sdk) = &p.ngx {
                // (NVIDIA's library and the registry calls it makes; with llvm-mingw not the C++ runtime it names:
                // vk_ngx_msvc_rt.cpp has what it needs of it)
                cmd.extend([packages::ngx_library(sdk, false).display().to_string(), "-ladvapi32".into()]);
                if tc.mingw.is_some() {
                    cmd.push("-Wl,-Xlink=/nodefaultlib:libcpmt".into());
                }
            }
            if s.tracy {
                cmd.push(l.out.join("longshot_tracy.lib").display().to_string());
            }
        }
        cmd.extend(threads.iter().cloned());
        let t = Instant::now();
        let res = link::run(&cmd, &vdll, cc_id, &log)?;
        let name = vdll.file_name().unwrap_or_default().to_string_lossy().into_owned();
        if !res.ok {
            let undefined = res.undefined();
            r.log(format!("{name} link FAILED, {} undefined symbols", undefined.len()));
            let text = if undefined.is_empty() {
                compile::short(&res.said, 3000)
            } else {
                undefined.iter().take(60).cloned().collect::<Vec<_>>().join("\n")
            };
            r.log(text.as_str());
            return Ok(link_failure(Stopped::RendererLink, text));
        }
        if linux && let Some(bad) = link::vk_unresolved(tc.nm.as_deref(), &vdll, s.tracy)? {
            let text = format!(
                "{name} has {} unresolved symbol(s); it would not load:\n    {}\n  a host function wants \
                     __attribute__((weak)); one of our own globals wants an extern at namespace scope, not inside an \
                     anonymous namespace",
                bad.len(),
                bad.iter().take(20).cloned().collect::<Vec<_>>().join("\n    ")
            );
            r.log(text.as_str());
            // (the module stays: its record would skip the next link, so it goes too, and the check runs again)
            let _ = std::fs::remove_file(format!("{}.linkkey", vdll.display()));
            return Ok(link_failure(Stopped::RendererLink, text));
        }
        if !res.skipped {
            let mb = std::fs::metadata(&vdll).map_or(0, |m| m.len() >> 20);
            r.log(format!("linked {}: {mb} MB ({:.0}s)", vdll.display(), compile::since(t)));
        }
        module = Some(vdll);
    }
    Ok(Ok((game, module)))
}
