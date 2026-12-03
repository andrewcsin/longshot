//! The renderer process's stand-ins (tests/render_process.rs), no game in either:
//!
//! - `rp-stand-in renderer-role`: the role, dispatched as the builder's `main` dispatches it
//!   (build_core::render_proc::role_main), loading the tests' `longshot_render.so`;
//! - `rp-stand-in game <what>`: the game. It writes what it was given to `RP_STANDIN_OUT` (`split=1` with the split's
//!   handles, each mapped and written), then `exit`s, `wait`s (up to 30 s, for the builder to end it) or `crash`es;
//! - `rp-stand-in builder <lib> <out>`: the builder, starting itself as the game (`wait`) with the split asked for,
//!   `<lib>` its longshot_render.so; once both children run it writes `game=<pid> renderer=<pid>` to `<out>` and waits
//!   (the test kills it: both children must end with it).

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.first().is_some_and(|a| a == build_core::render_proc::ROLE_ARG) {
        std::process::exit(build_core::render_proc::role_main());
    }
    #[cfg(target_os = "linux")]
    if args.first().is_some_and(|a| a == "builder") {
        builder(&args[1], &args[2]);
        return;
    }
    #[cfg(target_os = "linux")]
    game(args.get(1).map_or("exit", String::as_str));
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

#[cfg(target_os = "linux")]
fn builder(lib: &str, out: &str) {
    let me = std::env::current_exe().expect("its own program");
    build_core::render_proc::set_role_exe(me.clone());
    build_core::render_proc::set_lib(lib.into());
    let mut c = std::process::Command::new(&me);
    c.args(["game", "wait"])
        .env(build_core::render_proc::SWITCH, "1")
        .env("HOS_SANDBOX", "0")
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
