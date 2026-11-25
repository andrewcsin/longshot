//! `game/game.h`'s functions, `extern "C"`: what the game side gives the host and the renderer (game/DESIGN.md).
//!
//! This crate wires the others together: it starts the game side (`game_init`), runs its frame, and exports each
//! function the host's and the renderer's C call, each a thin layer over the crate that owns the work. It also
//! holds the compile-time list of the native system mods ([`NATIVE_MODS`]).
//!
//! - [`runtime`]: the services, the loader and the script engine, made at the first acquire phase and stepped there;
//! - [`hosts`], [`host`], [`post`], [`world`], [`reader`], [`packages`]: what the services and the loader
//!   are given of the host and the renderer;
//! - [`ui`]: the mods' UI for the renderer (`game_ui_snapshot`, `game_ui_post`);
//! - [`options`], [`menu`]: the options file's game lines and the Insert menu's game rows;
//! - [`mods_page`]: the Insert menu's Mods tab (the loader's rows as C, the menu's edits); [`mods_store`]: its Get
//!   mods page; [`builder_link`]: the channel to the builder that started the game, which the mod operations and a
//!   restart through the builder (`game_restart_via_builder`, [`rebuild`]) go over;
//! - [`net`]: the build's system mods' IPC endpoints, for the network engine (`game_system_ipc`);
//! - [`control`], [`control_mods`]: the control bridge's game commands and mod commands;
//! - [`cheats`]: the Debug tab's actions, the live input's `!cheat`, the Mods tab's cheats;
//! - [`input`]: the flight shortcut, the frame's numbers, the input movie's hooks;
//! - [`perf`]: the performance summary's map line and pose;
//! - [`sysmods`]: Sprint and Walk's reads, the widescreen picture, its present tick and the HUD's toggle and screens;
//! - [`romfs`], [`tables`], [`layout`], [`modtool`]: the RomFS layers and the damaged files, the inline sites' tables,
//!   the game folder's layout, `longshot --version` and `--help`;
//! - [`broker`]: what the sandbox's broker process asks of the game side (manifests, packages, the trust file);
//! - [`mod_tests`]: the game's test mode (`--mod-tests`): its start's switches, each mod's tests, the results and the
//!   exit;
#![allow(unsafe_code)]

pub mod broker;
pub mod builder_link;
pub mod cheats;
pub mod control;
pub mod control_mods;
pub mod debug_tab;
pub mod host;
pub mod hosts;
pub mod input;
pub mod inspect;
pub mod layout;
pub mod menu;
pub mod menu_fallback;
pub mod mod_tests;
pub mod mods_host;
pub mod mods_page;
pub mod mods_store;
pub mod modtool;
pub mod net;
pub mod options;
pub mod packages;
pub mod perf;
pub mod post;
pub mod reader;
pub mod rebuild;
pub mod romfs;
pub mod runtime;
pub mod safe_start;
pub mod switches;
pub mod sysmods;
pub mod tables;
pub mod textures;
pub mod ui;
pub mod world;

use core::ffi::c_int;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};

/// The native system mods, compiled in: each its folder's name and its constructor, in the order they load.
///
/// ---- NATIVE SYSTEM MODS: add each `sysmod_<name>::ctor` here when its crate (`game/mods/<name>`) joins the
/// workspace, as `("<name>", sysmod_<name>::ctor),`, and its crate to this crate's `[dependencies]`. The Insert menu's
/// fallback ([`menu_fallback`]) is no mod: engine code of this crate's, run each frame by the runtime. (The menu and
/// the Mods tab are script system mods, `game/mods/menu` and `game/mods/mods-tab`: [`mods_host`].) ----
pub const NATIVE_MODS: &[(&str, api::mods::ModCtor)] = &[
    ("area-names", sysmod_area_names::ctor),
    ("cheats", sysmod_cheats::ctor),
    ("colour-vision", sysmod_colour_vision::ctor),
    ("crt", sysmod_crt::ctor),
    ("damage", sysmod_damage::ctor),
    ("fov", sysmod_fov::ctor),
    ("heart-containers", sysmod_heart_containers::ctor),
    ("settings", sysmod_settings::ctor),
    ("shadows", sysmod_shadows::ctor),
    ("skip-title", sysmod_skip_title::ctor),
    ("sprint-walk", sysmod_sprint_walk::ctor),
    ("text", sysmod_text::ctor),
    ("voice-language", sysmod_voice_language::ctor),
    ("widescreen", sysmod_widescreen::ctor),
];

/// The built-in mods' engine callbacks on their outcome sites (`oot::engine::MOD_OUTCOME_SITES`): nothing may set a
/// handler there at run time, so each is installed at start after the core's, whether its mod runs or not, and reads
/// what the mod sets while it runs.
pub const NATIVE_ENGINE: &[&[(&str, game_sites::SiteFn)]] = &[sysmod_voice_language::hooks::ENGINE_CALLBACKS];

/// Installs [`NATIVE_ENGINE`]: each callback whose site this build has.
fn install_native_engine() {
    for &(site, f) in NATIVE_ENGINE.iter().flat_map(|l| l.iter()) {
        if let Some(id) = game_sites::SiteId::by_name(site) {
            game_sites::chain::install_engine(id, game_sites::Handler::Fn(f));
        }
    }
}

static STARTED: AtomicBool = AtomicBool::new(false);

/// The game side made: the core's engine callbacks installed on their sites, the host's parts worked out, the mods
/// found (the loader's scan: the list, the resolve, the Mods tab's first rows), their content modules run (the content
/// stage) and their RomFS layers published with the files made of their parts (patches, member files, new packs), and
/// the mod runtime's step added to the acquire phase (the runtime itself is made at its first run, on the game's main
/// thread, and starts the mods the scan chose). Once, on the host's main thread, after the RomFS index is read and
/// before the guest's first instruction, so the mods' files are served from the game's first read. 1, or 0 when it
/// was made before.
#[unsafe(no_mangle)]
pub extern "C" fn game_init() -> c_int {
    if host_sys::FAKE {
        // (a check build's staticlib, the stand-in host unified in: it would run the game on no host at all)
        eprintln!(
            "longshot: this game side was built with host-sys's stand-in host (the feature `fake`, unified in by a \
             workspace-wide cargo command): it cannot run the game. Build it alone: cargo build -p longshot-rs"
        );
        std::process::abort();
    }
    if STARTED.swap(true, Ordering::AcqRel) {
        return 0;
    }
    oot::engine::install();
    install_native_engine();
    // (the vslot sites: a thunk in each one's vtable slot, before the guest's first instruction)
    let hooked = game_sites::vslot::install(&host_sys::locations::resolved());
    if !hooked.is_empty() {
        host_sys::log::info(&format!("game: vslot sites hooked in their slots: {}", hooked.join(", ")));
    }
    game_sites::chain::set_clash_handler(Some(hosts::log_clash));
    let game_dir = host_sys::paths::dir(host_sys::paths::Dir::Game).unwrap_or_else(|| std::path::PathBuf::from("."));
    let hosts = hosts::hosts();
    // (the renderer, which hands the options file's lines over, starts after this: its lines are read here first)
    if let Some(path) = host_sys::paths::options_file() {
        options::preload(&path);
    }
    let mut loader = api::loader::Loader::new(runtime::loader_config(&game_dir, &hosts));
    // (the builder's channel, held for the run: with it the Mods tab's switches and order are its set_mods)
    if builder_link::start().is_some() {
        loader.set_list_sink(Box::new(mods_store::set_mods));
    }
    loader.scan();
    // (the save profile before the game reads a save: a mod's own keeps the player's saves unopened)
    let saves = runtime::choose_saves(&loader);
    // (the mods' ExeFS patches built in behind switches: set as their mods are at this start)
    switches::apply(&loader, &game_dir);
    // (the mods' content modules, before the layers: their outputs are served as the mods' own files)
    let rom = content::merge::HostRom::new();
    runtime::content_stage(&mut loader, &rom, &saves);
    loader.publish_layers(
        &content::layers::LAYERS,
        Some(&rom),
        Some((&content::restbl::HostSizes, &game_dir.join("modcache"))),
    );
    // (hot reload: the layers rebuilt while the game runs, from the same RomFS)
    loader.set_layers_host(Box::new(runtime::HotLayers { rom, saves: saves.clone() }));
    // (texture packs and recipes: over the layers just published, before the renderer's first upload)
    textures::start(&game_dir, &loader.texture_packs());
    mods_page::set_tab(loader.tab());
    runtime::prepare(runtime::Start { hosts, game_dir, loader, saves });
    game_sites::phase::add(
        game_sites::Phase::Acquire,
        runtime::ORDER,
        Arc::new(|main, frame| {
            // (the live input's !cheat first: the Cheats mod's command, whether the runtime is made or not)
            cheats::take_live();
            runtime::frame(main, frame);
        }),
    );
    host_sys::log::info(&format!("game: the game side is made ({} native system mods)", NATIVE_MODS.len()));
    1
}

/// The host is quitting: the mods' stores written. Any thread.
#[unsafe(no_mangle)]
pub extern "C" fn game_shutdown() {
    runtime::shutdown();
}

/// Frees memory the game side handed to the host or the renderer (a JSON answer of the control bridge's).
///
/// # Safety
///
/// `p` must be null or a pointer this crate returned as one to free with `game_free`, not freed before.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_free(p: *mut core::ffi::c_void) {
    if !p.is_null() {
        // SAFETY: the caller's contract: p is a CString this crate turned into a raw pointer (into_raw).
        drop(unsafe { std::ffi::CString::from_raw(p.cast()) });
    }
}

#[cfg(test)]
mod native_engine_tests {
    use super::NATIVE_ENGINE;

    #[test]
    fn the_mods_engine_callbacks_are_their_outcome_sites() {
        let mut ours: Vec<&str> = NATIVE_ENGINE.iter().flat_map(|l| l.iter()).map(|(s, _)| *s).collect();
        ours.sort_unstable();
        let mut want = oot::engine::MOD_OUTCOME_SITES.to_vec();
        want.sort_unstable();
        assert_eq!(ours, want, "oot::engine::MOD_OUTCOME_SITES");
    }
}
