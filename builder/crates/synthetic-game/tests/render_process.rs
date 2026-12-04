//! The renderer's process (`LONGSHOT_RENDER_PROCESS`, build_core::render_proc), game-free: the builder's start of
//! the role, its handshake, the fallback to an in-process game and the death rules of the renderer-process plan's 8.5,
//! with `rp-stand-in` as the role (dispatched as the builder's main does) and as the game, and `gpu/proc/rp_main.c`
//! built here with its test hooks (`RP_TEST_HOOKS`: `RP_TEST_IMPORT` answers the self-test without a GPU, `RP_TEST_ACT`
//! refuses, hangs, crashes or sends the death notice at a step). Linux only; needs a C compiler (`cc`) and the
//! Vulkan headers, else it says so and passes.
#![cfg(target_os = "linux")]

use build_core::render_proc::{self, RendererEnd};
use std::os::unix::process::ExitStatusExt;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::{Mutex, OnceLock};

static ONE_AT_A_TIME: Mutex<()> = Mutex::new(());

/// The tests' longshot_render.so, built once (None: no compiler or headers here).
fn lib() -> Option<&'static Path> {
    static LIB: OnceLock<Option<PathBuf>> = OnceLock::new();
    LIB.get_or_init(|| {
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..");
        let out = Path::new(env!("CARGO_TARGET_TMPDIR")).join("render_process");
        std::fs::create_dir_all(&out).ok()?;
        let so = out.join("longshot_render.so");
        let built = Command::new(std::env::var("CC").unwrap_or_else(|_| "cc".into()))
            .args(["-std=gnu11", "-O1", "-g", "-fPIC", "-shared", "-fvisibility=hidden", "-DRP_TEST_HOOKS", "-o"])
            .arg(&so)
            .arg(root.join("gpu/proc/rp_main.c"))
            .arg(root.join("host/hos_crash_record.c"))
            .arg(root.join("host/hos_report_run.c"))
            .arg("-ldl")
            .status();
        match built {
            Ok(s) if s.success() => Some(so),
            other => {
                eprintln!("render_process: longshot_render.so not built ({other:?}): skipped");
                None
            }
        }
    })
    .as_deref()
}

struct Run {
    status: std::process::ExitStatus,
    report: String,
    end: Option<RendererEnd>,
    fallback: Option<String>,
    /// From the game's start to its end: the time waiting for the other tests' runs (ONE_AT_A_TIME) left out.
    took: std::time::Duration,
}

/// The stand-in game started as the builder starts the game, the split asked for; `env` the game's (and so the
/// renderer's) variables.
fn run(what: &str, env: &[(&str, &str)]) -> Option<Run> {
    run_lib(lib()?, what, env)
}

/// As [`run`], `lib` the library the builder is given (set once, by the first run); `(SWITCH, "unset")` in `env`
/// leaves the switch unset.
fn run_lib(lib: &Path, what: &str, env: &[(&str, &str)]) -> Option<Run> {
    let _one = ONE_AT_A_TIME.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
    render_proc::set_role_exe(PathBuf::from(env!("CARGO_BIN_EXE_rp-stand-in")));
    render_proc::set_lib(lib.to_path_buf());
    let out = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("render_process/report-{what}.txt"));
    let _ = std::fs::remove_file(&out);
    let mut c = Command::new(env!("CARGO_BIN_EXE_rp-stand-in"));
    // (in a folder of the test's own: a confined start makes the user folder where it runs)
    c.current_dir(out.parent().unwrap_or(Path::new(".")));
    c.args(["game", what]).env(render_proc::SWITCH, "1").env("RP_STANDIN_OUT", &out).env("HOS_SANDBOX", "0");
    for (k, v) in env {
        if *k == render_proc::SWITCH && *v == "unset" {
            c.env_remove(k);
        } else {
            c.env(k, v);
        }
    }
    let _ = render_proc::take_end();
    let _ = render_proc::take_fallback();
    let t = std::time::Instant::now();
    let status = build_core::run_game_with(&mut c, &mut |_| {}, None, None).expect("the stand-in game started");
    Some(Run {
        status,
        report: std::fs::read_to_string(&out).unwrap_or_default(),
        end: render_proc::take_end(),
        fallback: render_proc::take_fallback(),
        took: t.elapsed(),
    })
}

#[test]
fn ready_then_split_then_the_renderer_ends_with_the_game() {
    let Some(r) = run("exit", &[("RP_TEST_IMPORT", "host")]) else { return };
    assert!(r.status.success(), "{:?}", r.status);
    assert!(r.fallback.is_none(), "{:?}", r.fallback);
    assert_eq!(r.report, "split=1\nguest=1\ncontrol=1\narena=1\n");
    let end = r.end.expect("the renderer's end");
    assert!(!end.first && end.status.is_some_and(|s| s.success()) && end.fatal.is_none(), "{end:?}");
}

#[test]
fn the_split_is_on_by_default() {
    let Some(r) = run("exit", &[(render_proc::SWITCH, "unset"), ("RP_TEST_IMPORT", "host")]) else { return };
    assert!(r.status.success(), "{:?}", r.status);
    assert!(r.fallback.is_none(), "{:?}", r.fallback);
    assert_eq!(r.report, "split=1\nguest=1\ncontrol=1\narena=1\n");
}

#[test]
fn zero_turns_it_off_with_no_fallback() {
    for off in ["0", "off", "no"] {
        let Some(r) = run("exit", &[(render_proc::SWITCH, off), ("RP_TEST_IMPORT", "host")]) else { return };
        assert!(r.status.success(), "{off}: {:?}", r.status);
        assert!(r.fallback.is_none() && r.end.is_none(), "{off}: {:?}", r.fallback);
        assert_eq!(r.report, "split=0\nguest=0\ncontrol=0\narena=0\n", "{off}");
    }
}

#[test]
fn no_library_starts_the_game_in_process_at_once() {
    // (on by default, a game folder with no longshot_render.so: an older build, a copy without it. In a process of its
    // own, the builder's library being set once: rp-stand-in's `fallback`, as tests/test_rp_fallback_wine.py on Windows)
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR")).join("render_process");
    let _ = std::fs::create_dir_all(&dir);
    let out = dir.join("fallback-none.txt");
    let _ = std::fs::remove_file(&out);
    let status = Command::new(env!("CARGO_BIN_EXE_rp-stand-in"))
        .arg("fallback")
        .arg(dir.join("none/longshot_render.so"))
        .arg(&out)
        .arg("unset")
        .current_dir(&dir)
        .env_remove(render_proc::SWITCH)
        .status()
        .expect("rp-stand-in started");
    assert!(status.success(), "{status:?}");
    let got = std::fs::read_to_string(&out).unwrap_or_default();
    assert!(got.contains("fallback=no longshot_render.so") && got.contains("ok=1") && got.contains("split=0"), "{got}");
    let ms: u64 = got.lines().find_map(|l| l.strip_prefix("ms=")).and_then(|v| v.parse().ok()).unwrap_or(u64::MAX);
    assert!(ms < 5000, "the start waited {ms} ms");
}

#[test]
fn a_refused_import_starts_the_game_in_process() {
    let Some(r) = run("exit", &[("RP_TEST_IMPORT", "none")]) else { return };
    assert!(r.status.success());
    let why = r.fallback.expect("a fallback");
    assert!(why.contains("refused") && why.contains("cannot read the shared guest memory"), "{why}");
    assert_eq!(r.report, "split=0\nguest=0\ncontrol=0\narena=0\n");
    assert!(r.end.is_none());
}

#[test]
fn a_refusal_a_death_or_silence_before_ready_falls_back() {
    for (act, said) in [
        ("selftest:refuse", "the test refused"),
        ("start:crash", "before ready"),
        ("start:exit", "before ready"),
        ("selftest:fatal", "the test's device lost"),
        ("start:hang", "did not answer ready"),
    ] {
        let Some(r) = run("exit", &[("RP_TEST_IMPORT", "host"), ("RP_TEST_ACT", act)]) else { return };
        assert!(r.status.success(), "{act}");
        let why = r.fallback.unwrap_or_else(|| panic!("{act}: no fallback"));
        assert!(why.contains(said), "{act}: {why}");
        assert!(r.report.starts_with("split=0"), "{act}: {}", r.report);
    }
}

#[test]
fn the_renderer_s_death_notice_ends_the_game() {
    let Some(r) = run("wait", &[("RP_TEST_IMPORT", "host"), ("RP_TEST_ACT", "game:fatal")]) else { return };
    // (the game told, then ended by the builder after its grace: SIGTERM)
    assert_eq!(r.status.signal(), Some(libc::SIGTERM), "{:?}", r.status);
    // (the run's own time: the clock once started before run() also counted the wait for the other tests' runs, ten
    // seconds and more behind a hang test, and failed about one run in three of the whole file)
    assert!(r.took < std::time::Duration::from_secs(20), "{:?}", r.took);
    let end = r.end.expect("the renderer's end");
    assert!(end.first, "{end:?}");
    assert_eq!(end.fatal.as_deref(), Some("the test's device lost"));
    assert_eq!(end.status.and_then(|s| s.code()), Some(70));
}

#[test]
fn the_renderer_s_crash_ends_the_game() {
    let Some(r) = run("wait", &[("RP_TEST_IMPORT", "host"), ("RP_TEST_ACT", "game:crash")]) else { return };
    assert_eq!(r.status.signal(), Some(libc::SIGTERM), "{:?}", r.status);
    let end = r.end.expect("the renderer's end");
    assert!(end.first && end.status.and_then(|s| s.signal()) == Some(libc::SIGSEGV), "{end:?}");
    // (its own handler filled its own block, which the builder read while it stopped)
    assert!(end.crash.as_ref().is_some_and(|c| c.seen.is_some()), "the renderer's crash block: {:?}", end.crash);
}

#[test]
fn the_game_s_crash_ends_the_renderer() {
    let Some(r) = run("crash", &[("RP_TEST_IMPORT", "host")]) else { return };
    assert_eq!(r.status.signal(), Some(libc::SIGSEGV));
    let end = r.end.expect("the renderer's end");
    assert!(!end.first && end.status.is_some_and(|s| s.success()), "{end:?}");
}

#[test]
fn a_renderer_that_stays_after_the_game_is_killed() {
    let Some(r) = run("exit", &[("RP_TEST_IMPORT", "host"), ("RP_TEST_ACT", "game:hang")]) else { return };
    assert!(r.status.success());
    let end = r.end.expect("the renderer's end");
    assert_eq!(end.status.and_then(|s| s.signal()), Some(libc::SIGKILL), "{end:?}");
}

#[test]
fn the_confined_renderer_is_ready() {
    if build_core::sandbox_linux::landlock_abi() < 1 {
        eprintln!("render_process: no Landlock here: skipped");
        return;
    }
    // (the renderer confined by its own profile; the game too, as always)
    let Some(r) = run("exit", &[("RP_TEST_IMPORT", "host"), ("HOS_SANDBOX", "1")]) else { return };
    assert!(r.fallback.is_none(), "{:?}", r.fallback);
    assert!(r.end.is_some_and(|e| e.status.is_some_and(|s| s.success())));
}

/// The import self-test on this PC's GPU, confined as a player's run is (`--ignored`: it needs a GPU whose driver
/// imports the shared guest window: host pointers on NVIDIA, udmabuf on AMD and Intel). `LONGSHOT_RP_IMPORT`
/// (host, dmabuf) tries one way alone.
#[test]
#[ignore = "needs a GPU"]
fn the_import_self_test_on_this_gpu() {
    let import = std::env::var("LONGSHOT_RP_IMPORT").unwrap_or_default();
    let mut env = vec![("HOS_SANDBOX", "1")];
    if !import.is_empty() {
        env.push(("LONGSHOT_RP_IMPORT", import.as_str()));
    }
    let Some(r) = run("exit", &env) else { return };
    assert!(r.fallback.is_none(), "refused: {:?}", r.fallback);
    // (the confined stand-in game cannot write its report here: the renderer's clean end says it all)
    assert!(r.end.is_some_and(|e| !e.first && e.status.is_some_and(|s| s.success())));
}

/// The builder's death ends both children (PR_SET_PDEATHSIG: the game's from the thread that waits for it, the
/// renderer's from its own waiter): a stand-in builder killed with SIGKILL while both run.
#[test]
fn the_builder_s_death_ends_both_children() {
    let Some(lib) = lib() else { return };
    let out = Path::new(env!("CARGO_TARGET_TMPDIR")).join("render_process/builder-pids.txt");
    let _ = std::fs::remove_file(&out);
    let mut b = Command::new(env!("CARGO_BIN_EXE_rp-stand-in"))
        .arg("builder")
        .arg(lib)
        .arg(&out)
        .spawn()
        .expect("the stand-in builder");
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(15);
    let text = loop {
        if let Ok(t) = std::fs::read_to_string(&out)
            && t.ends_with('\n')
        {
            break t;
        }
        assert!(std::time::Instant::now() < deadline, "the stand-in builder never started both");
        std::thread::sleep(std::time::Duration::from_millis(50));
    };
    let pid = |k: &str| -> u32 {
        text.split_whitespace().find_map(|w| w.strip_prefix(k)?.strip_prefix('=')?.parse().ok()).unwrap_or(0)
    };
    let (game, renderer) = (pid("game"), pid("renderer"));
    assert!(game > 0 && renderer > 0, "{text}");
    let alive = |p: u32| {
        std::fs::read_to_string(format!("/proc/{p}/stat"))
            .is_ok_and(|s| s.rsplit_once(") ").is_some_and(|(_, rest)| !rest.starts_with('Z')))
    };
    assert!(alive(game) && alive(renderer));
    b.kill().unwrap();
    let _ = b.wait();
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(5);
    while (alive(game) || alive(renderer)) && std::time::Instant::now() < deadline {
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
    assert!(!alive(game), "the game outlived the builder");
    assert!(!alive(renderer), "the renderer outlived the builder");
}
