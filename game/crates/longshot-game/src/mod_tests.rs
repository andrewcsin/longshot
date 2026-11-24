//! The game's test mode (testing.c's batch run; assets/modding/docs/testing.md): `longshot --mod-tests <folder>` (or
//! `HOS_MOD_TESTS=<folder>`) starts the game with the mod in that folder, or every mod of a folder of them, in dev
//! mode, runs each mod's own tests in the game in turn, writes the results and quits with an exit code.
//!
//! - **The start**, [`game_start_args`]: before the options file, the sandbox and the mods are looked at, the folder is
//!   made whole and the switches the rest of the start follows are set from it ([`plan`]): `HOS_MODS` (the folder of
//!   mods, or the mod's parent with `HOS_MOD_TESTS_ONLY` its folder's name), `HOS_MODS_LIST` (a list of the run's own,
//!   written empty, so the player's `mods.json` is never read or written), `HOS_MOD_TESTS_PLAYER_LIST` (the list the
//!   run was started with, whose trust file grants the unsafe tier). The results' folder (`HOS_MOD_TESTS_OUT`, else
//!   `logs/mod-tests/`) is made and emptied. A path too long is refused, exit 2, before any switch is set.
//! - **Each mod**, [`frame`] at the acquire phase after the loader's frame: the loader's tested rows in turn
//!   (`Loader::test_row`); a mod that started gets a runner (`tests:<id>`, granted `testing::RUNNER_GRANTS`) over the
//!   live run's (`QuickJsHost::start_batch_tests`, one at a time), and its report is kept; a mod that did not start,
//!   has no test file, or whose runner stopped before its report is one error (`testing::Batch`).
//! - **The end**: `junit.xml`, then `results.json`, each written whole; a line in the log; then the exit code (0 all
//!   passed, 1 one failed, 2 the run did not finish: no mod found, `HOS_MOD_TESTS_TIMEOUT` seconds passed (3600 unset),
//!   or the report not written), which `runtime::frame` hands to `hos_quit` once it lets the runtime go.

use core::ffi::{CStr, c_char, c_int};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicI32, Ordering};
use std::sync::{Mutex, OnceLock, PoisonError};

use api::ModId;
use api::loader::TestRow;
use api::perms::Grants;
use game_sites::MainThread;
use host_sys::paths::{self, Dir};
use script::ReportPoll;
use script::testing::{Batch, EXIT_UNFINISHED, RUN_TIMEOUT_S, RUNNER_GRANTS};

use crate::runtime::Runtime;

/// The folder to test, at most (its `mod.json` within the start's 1024 bytes).
pub const FOLDER_MAX: usize = 1024 - "/mod.json".len() - 1;
/// The game folder, at most (its `modcache/mod-tests` within the start's 1000 bytes).
pub const GAME_DIR_MAX: usize = 1000 - "/modcache/mod-tests".len() - 1;
/// `HOS_MOD_TESTS_OUT`, at most.
pub const OUT_MAX: usize = 999;
/// The run's own list, as written at the start: no mod named.
const EMPTY_LIST: &str = "{\n  \"mods\": []\n}\n";

/// The results' folder, as the start made it.
static OUT: OnceLock<PathBuf> = OnceLock::new();
/// The start's arguments were read (once a process).
static ARGS_READ: AtomicBool = AtomicBool::new(false);
/// The run's exit code once it ended (-1 before; -2 once handed to the host).
static EXIT: AtomicI32 = AtomicI32::new(-1);
static RUN: Mutex<Option<Run>> = Mutex::new(None);

/// Whether the game runs its test mode (`HOS_MOD_TESTS` set, not empty, not 0).
#[must_use]
pub fn on() -> bool {
    paths::switch("HOS_MOD_TESTS").is_some_and(|v| !v.is_empty() && v != "0")
}

/// What the start sets for a test run: the switches in the order set, the run's own list, the results' folder.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Plan {
    /// Each switch and its value.
    pub switches: Vec<(&'static str, String)>,
    /// The run's own `mods.json`, written empty.
    pub list: PathBuf,
    /// The results' folder, made and emptied.
    pub out: PathBuf,
}

/// A path the start cannot keep as asked: the test run does not start (exit 2).
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
#[error("longshot: mod tests: {what} is too long ({} bytes, {most} at most): the test run did not start\n  {path}", .path.len())]
pub struct TooLong {
    /// What it is.
    pub what: &'static str,
    /// The path.
    pub path: String,
    /// Its most bytes.
    pub most: usize,
}

impl TooLong {
    /// A stable number for the error.
    #[must_use]
    pub fn code(&self) -> u32 {
        1
    }
}

fn is_sep(c: char) -> bool {
    c == '/' || (cfg!(windows) && c == '\\')
}

/// A folder's path without the separators it ends with (a root's one kept).
fn trimmed(p: &str) -> &str {
    let mut s = p;
    while s.len() > 1 && s.ends_with(['/', '\\']) {
        s = &s[..s.len() - 1];
    }
    s
}

/// The switches a test run of `whole` sets (testing.c's `modrt_tests_args`): `whole` the folder made whole; `is_mod`
/// whether it holds `mod.json` (one mod: its parent is the mods folder, and only its folder is looked at there);
/// `game_dir` the game folder; `own_out` `HOS_MOD_TESTS_OUT`; `player_list` the `HOS_MODS_LIST` the run was started
/// with; `kept_player` a `HOS_MOD_TESTS_PLAYER_LIST` already set. Every path is checked before anything is set.
pub fn plan(
    whole: &str,
    is_mod: bool,
    game_dir: &str,
    own_out: Option<&str>,
    player_list: Option<&str>,
    kept_player: Option<&str>,
) -> Result<Plan, TooLong> {
    let whole = trimmed(whole);
    if whole.len() > FOLDER_MAX {
        return Err(TooLong { what: "the folder to test", path: whole.into(), most: FOLDER_MAX });
    }
    let game_dir = trimmed(game_dir);
    if game_dir.len() > GAME_DIR_MAX {
        return Err(TooLong { what: "the game's folder", path: game_dir.into(), most: GAME_DIR_MAX });
    }
    let own_out = own_out.filter(|o| !o.is_empty());
    if let Some(o) = own_out
        && o.len() > OUT_MAX
    {
        return Err(TooLong { what: "HOS_MOD_TESTS_OUT", path: o.into(), most: OUT_MAX });
    }
    let game = Path::new(if game_dir.is_empty() { "." } else { game_dir });
    let mut switches = vec![("HOS_MOD_TESTS", whole.to_owned())];
    if is_mod {
        if let Some(at) = whole.rfind(is_sep).filter(|&at| at > 0) {
            switches.push(("HOS_MODS", whole[..at].to_owned()));
            switches.push(("HOS_MOD_TESTS_ONLY", whole[at + 1..].to_owned()));
        }
    } else {
        switches.push(("HOS_MODS", whole.to_owned()));
    }
    let list = game.join("modcache").join("mod-tests").join("mods.json");
    let list_text = list.to_string_lossy().into_owned();
    if let Some(p) = player_list.filter(|p| !p.is_empty() && *p != list_text)
        && kept_player.is_none_or(str::is_empty)
    {
        switches.push(("HOS_MOD_TESTS_PLAYER_LIST", p.to_owned()));
    }
    switches.push(("HOS_MODS_LIST", list_text));
    let out = own_out.map_or_else(|| game.join("logs").join("mod-tests"), PathBuf::from);
    Ok(Plan { switches, list, out })
}

/// The folder asked for made whole (absolute; its links resolved where the system can), else as asked.
fn made_whole(asked: &str) -> String {
    #[cfg(not(windows))]
    {
        if let Ok(p) = std::fs::canonicalize(asked) {
            return p.to_string_lossy().into_owned();
        }
    }
    std::path::absolute(asked).map_or_else(|_| asked.to_owned(), |p| p.to_string_lossy().into_owned())
}

/// The start's own arguments (testing.c's `modrt_tests_args`, dev.c's `modrt_dev_args`), after the launcher profile's
/// switches are set (`LONGSHOT_PROFILE`: [`crate::profile::expand`]): `--mod-dev` is dev mode;
/// `--mod-tests <folder>` (else `HOS_MOD_TESTS`) sets the test mode's switches ([`plan`]), writes the run's own empty
/// list and makes and empties the results' folder. -1: the game starts; 2: a path too long (said on stderr), the run
/// did not start. Once a process; a later call answers -1.
///
/// # Safety
///
/// `argv` must be null or hold `argc` pointers, each null or a NUL-terminated string (UTF-8).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_start_args(argc: c_int, argv: *const *const c_char) -> c_int {
    if ARGS_READ.swap(true, Ordering::AcqRel) {
        return -1;
    }
    let n = if argv.is_null() { 0 } else { usize::try_from(argc).unwrap_or(0) };
    let args: Vec<String> = (0..n)
        .map(|i| {
            // SAFETY: the caller's contract: argc pointers, each null or a C string.
            let p = unsafe { *argv.add(i) };
            if p.is_null() {
                String::new()
            } else {
                // SAFETY: as above.
                unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned()
            }
        })
        .collect();
    start(&args)
}

/// [`game_start_args`] over the arguments read.
fn start(args: &[String]) -> c_int {
    // (the launcher profile's switches first: the test mode's own list wins over its list, as any explicit switch)
    for line in crate::profile::expand() {
        eprintln!("{line}");
    }
    if args.iter().skip(1).any(|a| a == "--mod-dev") {
        crate::runtime::set_dev_mode(true);
    }
    let asked = args
        .iter()
        .skip(1)
        .zip(args.iter().skip(2))
        .filter(|(a, _)| *a == "--mod-tests")
        .map(|(_, v)| v.clone())
        .next_back()
        .or_else(|| paths::switch("HOS_MOD_TESTS"));
    let Some(asked) = asked.filter(|a| !a.is_empty() && a != "0") else { return -1 };
    let whole = made_whole(&asked);
    let is_mod = Path::new(trimmed(&whole)).join("mod.json").is_file();
    let game_dir = paths::dir(Dir::Game).map_or_else(String::new, |g| g.to_string_lossy().into_owned());
    let planned = plan(
        &whole,
        is_mod,
        &game_dir,
        paths::switch("HOS_MOD_TESTS_OUT").as_deref(),
        paths::switch("HOS_MODS_LIST").as_deref(),
        paths::switch("HOS_MOD_TESTS_PLAYER_LIST").as_deref(),
    );
    let p = match planned {
        Ok(p) => p,
        Err(e) => {
            eprintln!("{e}");
            return EXIT_UNFINISHED;
        }
    };
    for (name, value) in &p.switches {
        if !host_sys::run::switch_set(name, value) {
            eprintln!("--mod-tests: {name} could not be set");
        }
    }
    if let Some(dir) = p.list.parent() {
        let _ = std::fs::create_dir_all(dir);
    }
    let _ = std::fs::write(&p.list, EMPTY_LIST);
    let _ = std::fs::create_dir_all(&p.out);
    // (an earlier run's results are not this one's)
    for name in ["results.json", "junit.xml"] {
        let _ = std::fs::remove_file(p.out.join(name));
    }
    let _ = OUT.set(p.out);
    -1
}

/// The results' folder: the start's, else as it would have made it.
fn out_dir() -> PathBuf {
    OUT.get().cloned().unwrap_or_else(|| {
        paths::switch("HOS_MOD_TESTS_OUT").filter(|o| !o.is_empty()).map_or_else(
            || paths::dir(Dir::Game).unwrap_or_else(|| PathBuf::from(".")).join("logs").join("mod-tests"),
            PathBuf::from,
        )
    })
}

/// A system mod's setting this run in the test mode: Skip title screen is on (`skip_title_screen`), so the newest save
/// loads and the tests start in play. `None`: the setting's own.
#[must_use]
pub fn setting_switch(id: &str, setting: &str) -> Option<String> {
    (id == "system/skip-title" && setting == sysmod_skip_title::KEY && on()).then(|| "1".to_owned())
}

/// The batch run's state, on the main thread.
struct Run {
    started_ns: i64,
    /// The next tested row.
    k: usize,
    /// The mod whose runner runs now.
    runner: Option<String>,
    batch: Batch,
    finished: bool,
}

/// The test mode's step, at the acquire phase after the loader's frame: the timeout, the runner's report, then the
/// next tested mods until one runner runs or one still starts; at the last, the end.
pub fn frame(main: &MainThread, rt: &mut Runtime) {
    if !on() {
        return;
    }
    let mut g = RUN.lock().unwrap_or_else(PoisonError::into_inner);
    let run =
        g.get_or_insert_with(|| Run { started_ns: 0, k: 0, runner: None, batch: Batch::default(), finished: false });
    if run.finished {
        return;
    }
    let now = host_sys::time::now_ns();
    if run.started_ns == 0 {
        run.started_ns = now;
        host_sys::log::info(&format!(
            "mod tests: on (HOS_MOD_TESTS={}): each mod's tests run once it started and the game is in play; the results go \
             to {}",
            paths::switch("HOS_MOD_TESTS").unwrap_or_default(),
            out_dir().display()
        ));
    }
    let secs = paths::switch("HOS_MOD_TESTS_TIMEOUT")
        .and_then(|v| v.trim().parse::<i64>().ok())
        .filter(|&s| s > 0)
        .unwrap_or(RUN_TIMEOUT_S);
    if now - run.started_ns > secs.saturating_mul(1_000_000_000) {
        let why = format!("the run took over {secs} s (HOS_MOD_TESTS_TIMEOUT)");
        if let Some(id) = run.runner.take() {
            run.batch.keep_error(&id, "(the run)", &why);
            rt.scripts.cancel_tests();
        }
        finish(run, Some(&why));
        return;
    }
    if let Some(id) = run.runner.clone() {
        rt.scripts.tests_frame();
        match rt.scripts.poll_report() {
            ReportPoll::Running => return,
            ReportPoll::Done(report) => run.batch.keep(&report),
            ReportPoll::Failed(why) => run.batch.keep_error(&id, "(the runner)", &why),
            ReportPoll::None => {
                run.batch.keep_error(&id, "(the runner)", "the test runner went before its tests ended")
            }
        }
        run.runner = None;
    }
    loop {
        match rt.loader.test_row(run.k) {
            TestRow::End => {
                let why = (run.batch.kept() == 0)
                    .then_some("no mod to test was found (a folder with mod.json, or a folder of them)");
                finish(run, why);
                return;
            }
            // (its entry runs at a frame of its own)
            TestRow::Starting => return,
            TestRow::Failed { id, why } => {
                run.k += 1;
                run.batch.keep_error(&id, "(the start)", &format!("the mod did not start: {why}"));
            }
            TestRow::Started { id, root } => {
                run.k += 1;
                let Runtime { services, scripts, .. } = &mut *rt;
                services
                    .perms
                    .get_mut()
                    .started(&format!("tests:{id}"), Grants::from_names(RUNNER_GRANTS.iter().copied()));
                match scripts.start_batch_tests(
                    main,
                    services,
                    &ModId::new(id.as_str()),
                    &root,
                    crate::runtime::test_hooks(),
                ) {
                    Ok(()) => {
                        run.runner = Some(id);
                        return;
                    }
                    Err(why) => run.batch.keep_error(&id, "(the tests)", &why),
                }
            }
        }
    }
}

/// The run's end: `junit.xml`, then `results.json` (a `results.json` there says the report is whole), a line in the
/// log, and the exit code kept for `runtime::frame` (2 when the report could not be written).
fn finish(run: &mut Run, why: Option<&str>) {
    run.finished = true;
    let f = run.batch.finish(why);
    let out = out_dir();
    let wrote = host_sys::files::atomic_write(&out.join("junit.xml"), f.junit.as_bytes())
        && host_sys::files::atomic_write(&out.join("results.json"), f.results.as_bytes());
    let code = if wrote { f.exit } else { EXIT_UNFINISHED };
    let (passed, failed, skipped) = run.batch.counts();
    let line = format!(
        "mod tests: {passed} passed, {failed} failed, {skipped} skipped{}: {}{}/results.json (exit {code})",
        why.map_or(String::new(), |w| format!(": {w}")),
        if wrote { "" } else { "NOT written to " },
        out.display()
    );
    if code == 0 {
        host_sys::log::info(&line);
    } else {
        host_sys::log::warn(&line);
    }
    EXIT.store(code, Ordering::Release);
}

/// The run's exit code once it ended, handed over once (the game then quits with it: `hos_quit`).
#[must_use]
pub fn take_exit() -> Option<i32> {
    let code = EXIT.load(Ordering::Acquire);
    if code < 0 || EXIT.compare_exchange(code, -2, Ordering::AcqRel, Ordering::Acquire).is_err() {
        return None;
    }
    Some(code)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_folder_of_mods_is_the_mods_folder() {
        let p = plan("/t/suite/", false, "/g", None, Some("/u/mods.json"), None).unwrap();
        assert_eq!(
            p.switches,
            [
                ("HOS_MOD_TESTS", "/t/suite".to_owned()),
                ("HOS_MODS", "/t/suite".to_owned()),
                ("HOS_MOD_TESTS_PLAYER_LIST", "/u/mods.json".to_owned()),
                ("HOS_MODS_LIST", Path::new("/g").join("modcache/mod-tests/mods.json").to_string_lossy().into_owned()),
            ]
        );
        assert_eq!(p.out, Path::new("/g").join("logs").join("mod-tests"));
    }

    #[test]
    fn one_mod_is_its_parents_only_folder_and_a_kept_player_list_stays() {
        let p =
            plan("/t/mods/hud", true, "/g", Some("/runs/7"), Some("/u/mods.json"), Some("/first/mods.json")).unwrap();
        let names: Vec<&str> = p.switches.iter().map(|(n, _)| *n).collect();
        assert_eq!(names, ["HOS_MOD_TESTS", "HOS_MODS", "HOS_MOD_TESTS_ONLY", "HOS_MODS_LIST"]);
        assert_eq!(p.switches[1].1, "/t/mods");
        assert_eq!(p.switches[2].1, "hud");
        assert_eq!(p.out, PathBuf::from("/runs/7"));
    }

    #[test]
    fn a_path_too_long_is_refused_before_anything_is_set() {
        let long = format!("/{}", "x".repeat(FOLDER_MAX));
        let e = plan(&long, false, "/g", None, None, None).unwrap_err();
        assert_eq!((e.what, e.most), ("the folder to test", FOLDER_MAX));
        assert!(e.to_string().starts_with("longshot: mod tests: the folder to test is too long ("));
        let out = "o".repeat(OUT_MAX + 1);
        assert_eq!(plan("/t", false, "/g", Some(&out), None, None).unwrap_err().what, "HOS_MOD_TESTS_OUT");
        assert!(plan(&format!("/{}", "x".repeat(FOLDER_MAX - 1)), false, "/g", None, None, None).is_ok());
    }

    #[test]
    fn skip_title_is_on_only_in_the_test_mode() {
        host_sys::fake::reset();
        assert_eq!(setting_switch("system/skip-title", sysmod_skip_title::KEY), None);
        host_sys::fake::set_switch("HOS_MOD_TESTS", "/t");
        assert_eq!(setting_switch("system/skip-title", sysmod_skip_title::KEY).as_deref(), Some("1"));
        assert_eq!(setting_switch("system/other", sysmod_skip_title::KEY), None);
    }
}
