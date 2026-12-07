//! The engine port (`RX_VK_ENGINE`): the game's graphics layer, its functions that spoke to the console's graphics API,
//! ported to the renderer's engine API (`gpu/vk/engine_api.h`), each a callback at the site of the function it
//! replaces.
//!
//! - [`engine`]: the engine API as a Rust [`engine::Backend`], the renderer's table behind it, and the way each port
//!   reaches it ([`engine::Port`]): with no table a port answers 0 and the lifted body runs.
//! - [`parts`]: the groups, each a closed unit of the port that runs whole or not at all (`RX_VK_ENGINE_PARTS`).
//! - [`trace`]: the trace backend, the engine API on no renderer, whose effect the differential checks compare with
//!   the original functions' (`gpu/vk/draw_tuple.h`'s encoding).
//! - `layout`: build e0f3ccfa's offsets the ports read.
//!
//! `RX_VK_ENGINE` unset or 0 installs no callback: the game runs as without the port. Its sites' rows are
//! `game/sites/sites.toml`'s "engine port" block; the named locations a port reads come through [`Locations`] (the
//! core's table: game-core depends on this crate, not this crate on it).

mod layout;
mod mem;

pub mod binds;
pub mod binds19;
pub mod capture;
pub mod compute;
pub mod engine;
pub mod events;
pub mod objects;
pub mod parts;
pub mod program;
pub mod trace;

#[cfg(test)]
mod diff;

use core::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::OnceLock;

use game_sites::SiteFn;

use crate::parts::Parts;

/// The game's named locations (game-core's `locations`) by name.
pub trait Locations: Sync {
    /// The location `name` as a function of the game's: its address, `None` when this build has none there.
    fn func(&self, name: &str) -> Option<u64>;
    /// The location `name` as a datum of the game's: its address, `None` when this build has none there.
    fn data(&self, _name: &str) -> Option<u64> {
        None
    }
}

/// The named locations [`callbacks`] was given.
static LOCATIONS: OnceLock<&'static dyn Locations> = OnceLock::new();

/// The named locations, once [`callbacks`] has run (at start, before any site's call).
#[must_use]
pub fn locations() -> Option<&'static dyn Locations> {
    LOCATIONS.get().copied()
}

/// Each group's sites, by [`parts::GROUPS`]' order.
const SITES: [&[(&str, SiteFn)]; parts::GROUPS.len()] = [compute::SITES];

static COMPUTE_ACTIVE: AtomicBool = AtomicBool::new(false);
static ACTIVE_COMPUTE_PRESENTS: AtomicU64 = AtomicU64::new(0);

const SWITCH: &str = "RX_VK_ENGINE";
const PARTS: &str = "RX_VK_ENGINE_PARTS";

/// A value by the switches' one rule: "", "0", "false", "off" or "no" (any case) is off.
fn value_on(v: &str) -> bool {
    let t = v.trim_matches([' ', '\t']);
    !(t.is_empty() || ["0", "false", "off", "no"].iter().any(|w| t.eq_ignore_ascii_case(w)))
}

/// The sites of the groups `parts` runs, the groups in `table`'s order.
fn sites(parts: Parts, table: &[&[(&'static str, SiteFn)]]) -> Vec<(&'static str, SiteFn)> {
    table.iter().enumerate().filter(|(i, _)| parts.on_index(*i)).flat_map(|(_, s)| s.iter().copied()).collect()
}

/// The port's engine callbacks, installed at start (`game_core::engine`): none unless `RX_VK_ENGINE` is on, then the
/// sites of every group `RX_VK_ENGINE_PARTS` runs (plus any capture-only sites from `RX_VK_ENGINE_CAPTURE`).
#[must_use]
pub fn callbacks(locs: &'static dyn Locations) -> Vec<(&'static str, SiteFn)> {
    let _ = LOCATIONS.set(locs);
    capture::init();
    let mut out = if host_sys::paths::switch(SWITCH).is_some_and(|v| value_on(&v)) {
        let parts = Parts::parse(host_sys::paths::switch(PARTS).as_deref());
        COMPUTE_ACTIVE.store(parts.on("compute"), Ordering::Release);
        sites(parts, &SITES)
    } else {
        COMPUTE_ACTIVE.store(false, Ordering::Release);
        Vec::new()
    };
    for (site, f) in capture::sites() {
        if !out.iter().any(|(s, _)| *s == site) {
            out.push((site, f));
        }
    }
    out
}

/// Present-end maintenance when engine groups are active: advances the recording epoch (without touching
/// another thread's active command pools) and logs the E1 summary once at 300 active compute presents.
pub fn on_present() {
    if !COMPUTE_ACTIVE.load(Ordering::Acquire) {
        return;
    }
    objects::bump_epoch();
    let (submitted, fallbacks, first_site) = compute::life::stats();
    if submitted == 0 && fallbacks == 0 {
        return;
    }
    let presents = ACTIVE_COMPUTE_PRESENTS.fetch_add(1, Ordering::Relaxed) + 1;
    if presents == 300 {
        if let Some(site) = first_site
            && fallbacks > 0
        {
            host_sys::log::info(&format!(
                "engine: compute: {submitted} lists submitted, {fallbacks} fallbacks (first: {site})"
            ));
        } else {
            host_sys::log::info(&format!("engine: compute: {submitted} lists submitted, {fallbacks} fallbacks"));
        }
    }
}

#[cfg(test)]
mod tests;
