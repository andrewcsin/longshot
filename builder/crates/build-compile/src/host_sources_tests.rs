//! The host's C files the game compiles ([`host_sources`]): any C of the game's, game/ beside host/, among them, on both
//! OSes. The checkout's own game/ has none: the game side is Rust (game/crates, linked as liblongshot_rs.a).

use super::*;

#[test]
fn the_game_compiles_game_s_files_on_both_oses() {
    let d = crate::testdir("host-sources");
    let (host, posix) = (d.join("host"), d.join("host/posix"));
    for f in [
        "host/hos_main.c",
        "host/pgo_rt.c",
        "host/display.c",
        "host/dav1d_av1.c",
        "host/hos.h",
        "game/phases.c",
        "game/phases.h",
        "game/menu/rows.c",
    ] {
        let p = d.join(f);
        std::fs::create_dir_all(p.parent().unwrap()).unwrap();
        std::fs::write(p, "").unwrap();
    }
    let names = |linux, dav1d| -> Vec<String> {
        host_sources(&host, &posix, linux, dav1d)
            .iter()
            .map(|p| p.strip_prefix(&d).unwrap().to_string_lossy().replace('\\', "/"))
            .collect()
    };
    assert_eq!(names(false, false), ["host/display.c", "host/hos_main.c", "game/phases.c"]);
    assert_eq!(names(false, true), ["host/dav1d_av1.c", "host/display.c", "host/hos_main.c", "game/phases.c"]);
    assert_eq!(
        names(true, false),
        [
            "host/hos_main.c",
            "game/phases.c",
            "host/posix/win32_posix.c",
            "host/posix/display_sdl.c",
            "host/posix/linux_stubs.c",
            "host/posix/prof.c"
        ]
    );
    // (the checkout's own: the host's C, none of the game's)
    let real = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../host");
    for linux in [false, true] {
        let srcs = host_sources(&real, &real.join("posix"), linux, false);
        assert!(
            srcs.iter().any(|p| p.ends_with("host/hos_main.c")),
            "host/hos_main.c is not compiled (linux: {linux})"
        );
        assert!(
            !srcs.iter().any(|p| p.parent().is_some_and(|d| d.ends_with("game"))),
            "C of game/ is compiled, but the game side is Rust (linux: {linux})"
        );
    }
}
