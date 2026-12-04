//! The renderer process's stand-ins (tests/render_process.rs), no game in either:
//!
//! - `rp-stand-in renderer-role`: the role, dispatched as the builder's `main` dispatches it
//!   (build_core::render_proc::role_main), loading the tests' `longshot_render.so`;
//! - `rp-stand-in game <what>`: the game. It writes what it was given to `RP_STANDIN_OUT` (`split=1` with the split's
//!   handles, each mapped and written), then `exit`s, `wait`s (up to 30 s, for the builder to end it) or `crash`es;
//! - `rp-stand-in builder <lib> <out>`: the builder, starting itself as the game (`wait`) with the split asked for,
//!   `<lib>` its longshot_render.so; once both children run it writes `game=<pid> renderer=<pid>` to `<out>` and waits
//!   (the test kills it: both children must end with it);
//! - `rp-stand-in fallback <lib> <out> <switch>`: the builder's start of the game (`exit`, unconfined) with
//!   `LONGSHOT_RENDER_PROCESS` as `<switch>` (`unset`: not set, the default), `<lib>` its library; it writes the
//!   fallback's reason (`fallback=` none if none), the game's report and the start's time to `<out>`
//!   (tests/test_rp_fallback_wine.py: a refusal never blocks the start on Windows).

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.first().is_some_and(|a| a == build_core::render_proc::ROLE_ARG) {
        std::process::exit(build_core::render_proc::role_main());
    }
    #[cfg(any(target_os = "linux", windows))]
    if args.first().is_some_and(|a| a == "fallback") {
        fallback(&args[1], &args[2], &args[3]);
        return;
    }
    #[cfg(any(target_os = "linux", windows))]
    if args.first().is_some_and(|a| a == "builder") {
        builder(&args[1], &args[2]);
        return;
    }
    #[cfg(target_os = "linux")]
    game(args.get(1).map_or("exit", String::as_str));
    #[cfg(windows)]
    game_windows(args.get(1).map_or("exit", String::as_str));
}

/// Windows: the game's handles named in its environment (the split's sections, events and the renderer's handle),
/// each section mapped and written.
#[cfg(windows)]
#[allow(unsafe_code)]
fn game_windows(what: &str) {
    use build_core::render_proc::{ENV_ARENA, ENV_CONTROL, ENV_GUEST, ENV_PEER, ENV_WAKE, parse_handle};
    let h = |n: &str| std::env::var(n).ok().and_then(|v| parse_handle(&v));
    let mapped = |x: Option<std::os::windows::io::RawHandle>| {
        x.is_some_and(|x| {
            use windows_sys::Win32::System::Memory::{
                FILE_MAP_WRITE, MEM_COMMIT, MapViewOfFile, PAGE_READWRITE, UnmapViewOfFile, VirtualAlloc,
            };
            // SAFETY: a view of an inherited section, a page of it committed and written, unmapped at once.
            unsafe {
                let v = MapViewOfFile(x as _, FILE_MAP_WRITE, 0, 0, 1 << 16);
                if v.Value.is_null() || VirtualAlloc(v.Value, 1 << 16, MEM_COMMIT, PAGE_READWRITE).is_null() {
                    return false;
                }
                *v.Value.cast::<u8>() = 1;
                UnmapViewOfFile(v);
                true
            }
        })
    };
    let (g, a, c) = (h(ENV_GUEST), h(ENV_ARENA), h(ENV_CONTROL));
    let wake = std::env::var(ENV_WAKE).unwrap_or_default().split(',').filter_map(parse_handle).count();
    // (the renderer's window, as its input pages say it: 1 up, 2 none, 0 not said within 10 s)
    let window = c.map_or(0, |c| {
        use windows_sys::Win32::System::Memory::{FILE_MAP_READ, MapViewOfFile};
        let off = build_core::render_proc::layout::INPUT_OFF as usize;
        // SAFETY: a read view of the control arena's first pages, read with atomics; left mapped (the process ends).
        let v = unsafe { MapViewOfFile(c as _, FILE_MAP_READ, 0, 0, off + 4096) };
        if v.Value.is_null() {
            return 0;
        }
        let word = |at: usize| {
            // SAFETY: inside the view.
            unsafe { &*(v.Value.cast::<u8>().add(off + at).cast::<std::sync::atomic::AtomicU32>()) }
                .load(std::sync::atomic::Ordering::Acquire)
        };
        for _ in 0..1000 {
            if word(0) == 0x4e49_5052 && word(8) != 0 {
                return word(8);
            }
            std::thread::sleep(std::time::Duration::from_millis(10));
        }
        0
    });
    let report = format!(
        "split={}\nguest={}\ncontrol={}\narena={}\nwake={wake}\npeer={}\nwindow={window}\n",
        u8::from(g.is_some() && a.is_some() && c.is_some()),
        u8::from(mapped(g)),
        u8::from(mapped(c)),
        u8::from(mapped(a)),
        u8::from(h(ENV_PEER).is_some()),
    );
    if let Some(out) = std::env::var_os("RP_STANDIN_OUT") {
        let _ = std::fs::write(out, report);
    }
    if what == "wait" {
        std::thread::sleep(std::time::Duration::from_secs(30));
    }
}

#[cfg(target_os = "linux")]
#[allow(unsafe_code)]
fn game(what: &str) {
    use build_core::render_proc::{ENV_ARENA, ENV_CONTROL, ENV_GUEST};
    let fd = |n: &str| std::env::var(n).ok().and_then(|v| v.parse::<i32>().ok());
    // (each handle mapped shared and written: the game's are read-write)
    let mapped = |f: Option<i32>| {
        f.is_some_and(|f| {
            // SAFETY: a new shared mapping of the descriptor given, unmapped at once.
            unsafe {
                let p = libc::mmap(
                    std::ptr::null_mut(),
                    1 << 16,
                    libc::PROT_READ | libc::PROT_WRITE,
                    libc::MAP_SHARED,
                    f,
                    0,
                );
                if p == libc::MAP_FAILED {
                    return false;
                }
                *p.cast::<u8>() = 1;
                libc::munmap(p, 1 << 16);
                true
            }
        })
    };
    let (g, a, c) = (fd(ENV_GUEST), fd(ENV_CONTROL), fd(ENV_ARENA));
    let report = format!(
        "split={}\nguest={}\ncontrol={}\narena={}\n",
        u8::from(g.is_some() && a.is_some() && c.is_some()),
        u8::from(mapped(g)),
        u8::from(mapped(a)),
        u8::from(mapped(c)),
    );
    if let Some(out) = std::env::var_os("RP_STANDIN_OUT") {
        let _ = std::fs::write(out, report);
    }
    match what {
        "wait" => std::thread::sleep(std::time::Duration::from_secs(30)),
        // SAFETY: the stand-in ends itself as a crash would.
        "crash" => unsafe {
            libc::signal(libc::SIGSEGV, libc::SIG_DFL);
            libc::raise(libc::SIGSEGV);
        },
        _ => {}
    }
}

#[cfg(any(target_os = "linux", windows))]
fn fallback(lib: &str, out: &str, switch: &str) {
    let me = std::env::current_exe().expect("its own program");
    build_core::render_proc::set_role_exe(me.clone());
    build_core::render_proc::set_lib(lib.into());
    let game_out = format!("{out}.game");
    let mut c = std::process::Command::new(&me);
    c.args(["game", "exit"]).env("HOS_SANDBOX", "0").env("RP_STANDIN_OUT", &game_out);
    if switch == "unset" {
        c.env_remove(build_core::render_proc::SWITCH);
    } else {
        c.env(build_core::render_proc::SWITCH, switch);
    }
    let _ = build_core::render_proc::take_fallback();
    let t = std::time::Instant::now();
    let status = build_core::run_game_with(&mut c, &mut |_| {}, None, None);
    let took = t.elapsed().as_millis();
    let why = build_core::render_proc::take_fallback().unwrap_or_else(|| "none".into());
    let ok = status.as_ref().is_ok_and(std::process::ExitStatus::success);
    let game = std::fs::read_to_string(&game_out).unwrap_or_default();
    let _ = std::fs::write(out, format!("fallback={why}\nok={}\nms={took}\n{game}", u8::from(ok)));
}

#[cfg(any(target_os = "linux", windows))]
fn builder(lib: &str, out: &str) {
    let me = std::env::current_exe().expect("its own program");
    build_core::render_proc::set_role_exe(me.clone());
    build_core::render_proc::set_lib(lib.into());
    build_core::render_proc::accept_no_window(); // (the tests' role may have no window module: rp_main.c RP_NO_WINDOW)
    let mut c = std::process::Command::new(&me);
    c.args(["game", "wait"])
        .env(build_core::render_proc::SWITCH, "1")
        .env("HOS_SANDBOX", std::env::var("RP_STANDIN_SANDBOX").unwrap_or_else(|_| "0".into()))
        .env("RP_TEST_IMPORT", "host")
        .current_dir(std::path::Path::new(out).parent().unwrap_or(std::path::Path::new(".")));
    let out = out.to_owned();
    let _ = build_core::run_game_with(
        &mut c,
        &mut |game| {
            let r = build_core::render_proc::Split::running();
            let _ = std::fs::write(&out, format!("game={game} renderer={r}\n"));
        },
        None,
        None,
    );
}
