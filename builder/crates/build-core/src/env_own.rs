//! The environment variables only the real environment may set: the sandbox's switches and what the builder hands
//! the game (its pipes, its notes, its fds). Never from a player's `longshot_env.txt`, nor from the file `HOS_ENV_FILE`
//! names (which a confined run may be able to write): a run must not be able to turn the next run's sandbox off, or
//! hand it another builder's pipes, through a file (docs/dev/reference/sandbox.md).
//!
//! One list for the builder's Linux and Windows confinement ([`own`]) and the game's C (`host/env_own.h`, written
//! from [`OWN`] by [`c_header`]; a test checks the two match).

/// The names, each whole.
pub const OWN: [&str; 13] = [
    "HOS_SANDBOX",
    "LONGSHOT_BUILDER_PIPES",
    "LONGSHOT_PADS_FD",
    "LONGSHOT_CRASH_BY_BUILDER",
    "LONGSHOT_CRASH_DUMP",
    "LONGSHOT_SANDBOX_NOTE",
    "LONGSHOT_SANDBOX_USER",
    "LONGSHOT_NUP_HANDLE",
    "LONGSHOT_SANDBOX_NEEDS",
    "LONGSHOT_SANDBOX_BY_BUILDER",
    "LONGSHOT_SANDBOX_PRIVATE",
    "LONGSHOT_LOG_PATH",
    "LONGSHOT_CONTROL_BY_BUILDER",
];

/// And every name that starts with this.
pub const OWN_PREFIX: &str = "LONGSHOT_SANDBOX_";

/// Whether `name` is one only the real environment may set.
#[must_use]
pub fn own(name: &str) -> bool {
    OWN.contains(&name) || name.starts_with(OWN_PREFIX)
}

/// `host/env_own.h`'s text, as [`OWN`] and [`OWN_PREFIX`] make it.
#[must_use]
pub fn c_header() -> String {
    let mut s = String::from(
        "/* SPDX-License-Identifier: GPL-3.0-or-later */\n\
         /* (longshot) The environment variables only the real environment may set (host/hos_main.c env_sandbox_own).\n   \
         Written from builder/crates/build-core/src/env_own.rs (build_core::env_own::c_header): change the list there, then\n   \
         copy c_header()'s text here; its test fails while the two differ. */\n\
         #pragma once\n\n",
    );
    s.push_str(&format!("#define HOS_ENV_OWN_PREFIX \"{OWN_PREFIX}\"\n"));
    s.push_str("static const char *const hos_env_own[] = {\n");
    for n in OWN {
        s.push_str(&format!("    \"{n}\",\n"));
    }
    s.push_str("    0,\n};\n");
    s
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_game_s_c_has_the_same_list() {
        let header = include_str!("../../../../host/env_own.h");
        assert_eq!(header, c_header(), "host/env_own.h differs from build_core::env_own: write c_header()'s text there");
    }

    #[test]
    fn the_names() {
        assert!(own("HOS_SANDBOX") && own("LONGSHOT_SANDBOX_ANYTHING") && own("LONGSHOT_PADS_FD"));
        assert!(!own("HOS_CONTROL") && !own("RX_VK_NOOPT") && !own("LONGSHOT_PROFILE"));
    }
}
