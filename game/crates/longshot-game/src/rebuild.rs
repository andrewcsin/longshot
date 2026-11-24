//! A restart that needs a build: the Mods tab's changes include a mod whose code waits for one (a code mod turned on,
//! its code accepted or changed: `api::loader::Loader::rebuild_needed`), and the game was started by the builder. The
//! menu's Restart now then ends the game with [`REBUILD_EXIT`] instead of starting it again (`game_restart_exit`,
//! asked by `host/hos_relaunch.c`): the builder updates the game folder and starts the game again. Switching a mod of
//! data-only patches (a switch), a mod's own sites, files or scripts needs no build: such a restart starts the game
//! again as before.

use core::ffi::c_int;

/// The exit status that asks the builder for an update and a new start: #2286's `host/longshot_exit.h` value ("rebuild
/// needed"), named here until that header is in this tree.
pub const REBUILD_EXIT: c_int = 122;

/// The environment variable the builder sets when it starts the game.
pub const STARTED_BY: &str = "LONGSHOT_STARTED_BY";
/// The value the builder sets [`STARTED_BY`] to.
pub const STARTED_BY_BUILDER: &str = "builder";

/// The exit status a restart ends the game with: [`REBUILD_EXIT`] when mods `rebuild` wait for a build and the builder
/// started the game (`by_builder`: it updates and starts the game again), else `None` (the game starts itself again;
/// started any other way, the mods wait for the next build, as the Mods tab says).
#[must_use]
pub fn restart_exit(rebuild: &[String], by_builder: bool) -> Option<c_int> {
    (by_builder && !rebuild.is_empty()).then_some(REBUILD_EXIT)
}

/// The exit status a restart asked now ends the game with (0: start it again as before). The host's close of the window
/// for a restart (`host/hos_relaunch.c`), any thread.
#[unsafe(no_mangle)]
pub extern "C" fn game_restart_exit() -> c_int {
    let rebuild = crate::mods_page::latest(false).rebuild.clone();
    let by_builder = host_sys::paths::switch(STARTED_BY).is_some_and(|v| v == STARTED_BY_BUILDER);
    match restart_exit(&rebuild, by_builder) {
        Some(code) => {
            host_sys::log::info(&format!(
                "mods: the restart needs a build ({}): the game exits with {code} for the builder to update it",
                rebuild.join(", ")
            ));
            code
        }
        None => 0,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_restart_exits_for_the_builder_only_when_a_build_is_needed_and_it_started_the_game() {
        let code = vec!["a/code".to_owned()];
        assert_eq!(restart_exit(&code, true), Some(REBUILD_EXIT));
        assert_eq!(restart_exit(&code, false), None, "started any other way: started again as before");
        assert_eq!(restart_exit(&[], true), None, "switches, sites, files, scripts: no build");
    }
}
