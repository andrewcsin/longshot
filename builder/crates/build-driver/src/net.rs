//! Mods' network for the game, the builder's (docs/dev/reference/net-engine.md, "The builder's engine"): the game's
//! `net_channel` op is answered with a channel of its own (Linux a SOCK_SEQPACKET socket beside the reply, Windows a
//! message-mode pipe's end duplicated into the game), which [`net_broker::FrameLink`] serves on a thread of the
//! builder's with every rule of the engine, each grant held to its mod's own manifest ([`Bounds`]). One at a time, as
//! the C broker served it.
//!
//! A player's mod is bounded only when the game's start loads it, as the game's own loader decides it
//! ([`modtool::loading_mods`]: installed, switched on in the builder's own copy of `profile.json`, taken when the
//! game started and changed only by the builder's `set_mods`; not held, its code accepted in `trust.json`; the
//! development mods `LONGSHOT_DEV_MODS` names too), by the manifest of the one copy the loader chose, and only as far
//! as the player confirmed its network in the builder's own window (the trust file's `"net"`,
//! `api::loader::trust::net_confirmed`, which the game cannot write). An id two copies claim is refused, never added
//! together; a disabled or untrusted mod's manifest bounds nothing. The mods are read once a run and again after the
//! profile's mods change (the `mods_watch` events, [`Bounds::stale`]), never at each grant. A system mod's (`system/<name>`, its `"ipc"` too) is the one the build
//! embeds in the program ([`api::system_manifests`]), as the loader reads it: the game folder holds none.

use net_broker::{Bound, GrantBounds};
use std::path::{Path, PathBuf};
use std::sync::Arc;

/// A player's mods as the game's next start loads them: each id, its manifest (`None`: refused, two copies).
pub type Loading = Vec<(String, Option<std::sync::Arc<api::manifest::ModManifest>>)>;

/// What says the network permissions the player confirmed for a mod.
type Confirmed = dyn Fn(&str) -> Vec<String> + Send + Sync;

/// The grants' bounds: the mods the start loads, read once and again when they change.
pub struct Bounds {
    /// What reads the mods the start loads ([`modtool::loading_mods`] for a profile).
    read: Box<dyn Fn() -> Loading + Send + Sync>,
    /// The last reading (`None`: not read yet, or stale).
    cached: std::sync::Mutex<Option<Loading>>,
    /// System mods' manifests from the build ([`api::system_manifests`]); `false`: none (tests).
    pub system: bool,
    /// The network permissions the player confirmed for a mod (the trust file's `"net"`).
    confirmed: Box<Confirmed>,
}

/// `text` (a manifest as JSON) for `id`: what its required permissions bound (and a system mod's `"ipc"`).
fn take(text: &[u8], id: &str, system: bool, b: &mut Bound) -> bool {
    use api::manifest::Reader;
    let Ok(m) = api::manifest::parse(text, if system { Reader::System } else { Reader::Player }) else { return false };
    take_manifest(&m, id, system, None, b)
}

/// A manifest for `id`: what its required permissions bound (and a system mod's `"ipc"`), of a player's mod only
/// those `confirmed` names.
fn take_manifest(
    m: &api::manifest::ModManifest,
    id: &str,
    system: bool,
    confirmed: Option<&[String]>,
    b: &mut Bound,
) -> bool {
    use api::bindings::Permission;
    if m.id != id {
        return false;
    }
    for p in &m.permissions {
        let p_text = p.to_string();
        if confirmed.is_some_and(|c| !c.contains(&p_text)) {
            continue;
        }
        if *p == Permission::NetAny {
            b.any = true;
        } else if *p == Permission::NetLan {
            b.lan = true;
        } else if p.is_origin()
            && let Some(o) = p_text.strip_prefix("net:").and_then(net_broker::policy::grant_origin)
            && !b.origins.contains(&o)
        {
            b.origins.push(o);
        }
    }
    if system && m.lists(Permission::Ipc) {
        for p in &m.ipc {
            if !b.ipc.contains(p) {
                b.ipc.push(p.clone());
            }
        }
    }
    true
}

impl GrantBounds for Bounds {
    fn bound_of(&self, id: &str) -> Option<Bound> {
        let mut b = Bound::default();
        if let Some(name) = id.strip_prefix("system/") {
            let t = api::system_manifests::of(name).and_then(|t| api::manifest::file::to_json(t).ok())?;
            return (self.system && take(&t, id, true, &mut b)).then_some(b);
        }
        let mut cached = self.cached.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
        let loading = cached.get_or_insert_with(|| (self.read)());
        let (_, m) = loading.iter().find(|(i, _)| i == id)?;
        // (two copies of one id: refused, whichever the game would say it loads)
        let m = m.as_ref()?;
        let confirmed = (self.confirmed)(id);
        take_manifest(m, id, false, Some(&confirmed), &mut b).then_some(b)
    }
}

impl Bounds {
    /// The bounds of the profile `profile` (the mods its next start loads, the development mods and the build's system
    /// mods), the game's version folder `version` and the builder's cache `cache`.
    #[must_use]
    pub fn of(profile: &Path, version: &Path, cache: &Path, list: Arc<std::sync::Mutex<Option<Vec<u8>>>>) -> Bounds {
        let dev: Vec<PathBuf> = std::env::var_os("LONGSHOT_DEV_MODS")
            .map(|v| std::env::split_paths(&v).filter(|p| p.is_absolute()).collect())
            .unwrap_or_default();
        let trust = api::loader::trust::path(profile);
        let (profile, version, cache) = (profile.to_path_buf(), version.to_path_buf(), cache.to_path_buf());
        let confirmed = move |id: &str| {
            let text = std::fs::read(&trust).ok().filter(|t| t.len() < api::loader::list::LIST_MAX);
            api::loader::trust::net_confirmed(text.as_deref(), id)
        };
        Bounds::with(
            move || {
                let play = |_: modtool::PlayRequest| std::process::ExitCode::FAILURE;
                let confirm = |_: &modtool::Confirmation| false;
                let cx = modtool::BuilderCx {
                    profile_dir: Some(profile.clone()),
                    game_input: None,
                    version_dir: Some(version.clone()).filter(|v| v.is_dir()),
                    cache_dir: cache.clone(),
                    output: modtool::OutputMode::Text,
                    play: &play,
                    confirm: &confirm,
                };
                let list = list.lock().unwrap_or_else(std::sync::PoisonError::into_inner).clone();
                modtool::loading_mods(&cx, dev.clone(), list)
            },
            confirmed,
            true,
        )
    }

    /// Bounds over what `read` says the start loads.
    pub fn with(
        read: impl Fn() -> Loading + Send + Sync + 'static,
        confirmed: impl Fn(&str) -> Vec<String> + Send + Sync + 'static,
        system: bool,
    ) -> Bounds {
        Bounds { read: Box::new(read), cached: std::sync::Mutex::new(None), system, confirmed: Box::new(confirmed) }
    }

    /// The profile's mods changed (a `mods_changed` event): the next grant reads them again.
    pub fn stale(&self) {
        *self.cached.lock().unwrap_or_else(std::sync::PoisonError::into_inner) = None;
    }

    /// The `"ipc"` patterns the build's system mods declare: the only local endpoints the engine opens.
    #[must_use]
    pub fn system_ipc(&self) -> Vec<String> {
        let mut out = Vec::new();
        if !self.system {
            return out;
        }
        for (_, text) in api::system_manifests::SYSTEM_MANIFESTS {
            let Ok(t) = api::manifest::file::to_json(text) else { continue };
            let Ok(m) = api::manifest::parse(&t, api::manifest::Reader::System) else { continue };
            if m.lists(api::bindings::Permission::Ipc) {
                for p in m.ipc {
                    if !out.contains(&p) {
                        out.push(p);
                    }
                }
            }
        }
        out
    }
}

/// The builder's end of one net channel served until the game closes it (or breaks its framing): its frames into the
/// engine, the engine's out. `read` gives one frame a call (a datagram; a pipe's message), 0 at the end.
pub fn serve(
    cfg: net_broker::Config,
    mut read: impl FnMut(&mut [u8]) -> std::io::Result<usize>,
    put: net_broker::PutFrame,
) {
    let mut link = net_broker::FrameLink::new(cfg, put);
    let mut buf = vec![0u8; net_broker::wire::FRAME_MAX + 1];
    loop {
        match read(&mut buf) {
            Ok(0) | Err(_) => break,
            Ok(n) if n > net_broker::wire::FRAME_MAX => break,
            Ok(n) => {
                if !link.feed(&buf[..n]) {
                    break;
                }
            }
        }
    }
    link.engine().stop_all("the game closed its net channel");
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A grant is bounded by the manifest of the copy the game's loader would load, and only for a mod the start
    /// loads: switched on in profile.json; a disabled mod, an id two copies claim and a mod no longer there bound
    /// nothing; the mods are read once and again after [`Bounds::stale`].
    #[test]
    fn a_grant_is_bounded_only_by_a_mod_the_start_loads() {
        let d = std::env::temp_dir().join(format!("build-driver-net-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        let put = |rel: &str, text: &str| {
            std::fs::create_dir_all(d.join(rel)).unwrap();
            std::fs::write(d.join(rel).join("mod.toml"), text).unwrap();
            std::fs::write(d.join(rel).join("main.js"), "1").unwrap();
        };
        let manifest = |id: &str, perms: &str| {
            let api = api::bindings::API_VERSION;
            format!(
                "id = \"{id}\"\nname = \"X\"\nversion = \"1.0.0\"\napi = \"{api}\"\nruntime = \"js\"\nentry = \"main.js\"\npermissions = [{perms}]\n"
            )
        };
        let list = |on: &[(&str, bool)]| {
            let mods: Vec<String> = on.iter().map(|(id, on)| format!("{{\"id\":\"{id}\",\"on\":{on}}}")).collect();
            std::fs::write(d.join("profile/profile.json"), format!("{{\"v\":1,\"mods\":[{}]}}", mods.join(",")))
                .unwrap();
        };
        put("profile/mods/chat", &manifest("mooki/chat", r#""net:https://chat.example.org", "net.lan""#));
        put("profile/mods/off", &manifest("mooki/off", r#""net:*""#));
        put("profile/mods/dup", &manifest("mooki/dup", r#""net:https://a.example.org""#));
        put("profile/mods/dup2", &manifest("mooki/dup", r#""net:*""#));
        let packed = manifest("mooki/packed", r#""net:https://api.example.org""#);
        std::fs::write(
            d.join("profile/mods/mooki.packed_1.0.0.lsmod"),
            mod_archive::stored_zip(&[("mod.toml", packed.as_bytes()), ("main.js", b"1")]),
        )
        .unwrap();
        list(&[("mooki/chat", true), ("mooki/off", false), ("mooki/dup", true), ("mooki/packed", true)]);
        // (the trust file: the player confirmed each mod's network but mooki/off's net:*, asked below)
        let confirm = |id: &str, net: &str| {
            let t = std::fs::read(d.join("profile/trust.json")).ok();
            let out = api::loader::trust::edit(t.as_deref(), id, "net", net).unwrap();
            std::fs::write(d.join("profile/trust.json"), out).unwrap();
        };
        confirm("mooki/chat", r#"["net:https://chat.example.org","net.lan"]"#);
        confirm("mooki/dup", r#"["net:*"]"#);
        confirm("mooki/packed", r#"["net:https://api.example.org"]"#);
        // (the builder's copy of the list: what the bounds read, never the file the game may have written since)
        let snapshot = || Arc::new(std::sync::Mutex::new(std::fs::read(d.join("profile/profile.json")).ok()));
        let copy = snapshot();
        let b = Bounds::of(&d.join("profile"), &d.join("version"), &d.join("cache"), copy.clone());
        let chat = b.bound_of("mooki/chat").expect("an enabled mod's manifest");
        assert!(chat.lan && !chat.any && chat.origins == vec!["https://chat.example.org".to_owned()], "{chat:?}");
        assert!(b.bound_of("mooki/off").is_none(), "a disabled mod bounds nothing");
        assert!(b.bound_of("mooki/dup").is_none(), "two copies of one id: refused, never added together");
        assert!(b.bound_of("mooki/none").is_none());
        let p = b.bound_of("mooki/packed").expect("a packaged mod's manifest");
        assert_eq!(p.origins, vec!["https://api.example.org".to_owned()]);
        // (the file written behind the builder's back changes nothing, even read again)
        list(&[("mooki/chat", false), ("mooki/off", true)]);
        b.stale();
        assert!(b.bound_of("mooki/chat").is_some() && b.bound_of("mooki/off").is_none(), "the builder's copy counts");
        // (the builder's own set_mods: its copy follows, read again)
        *copy.lock().unwrap() = std::fs::read(d.join("profile/profile.json")).ok();
        b.stale();
        assert!(b.bound_of("mooki/chat").is_none(), "switched off");
        let none = |x: Option<Bound>| x.is_none_or(|x| !x.any && !x.lan && x.origins.is_empty());
        assert!(none(b.bound_of("mooki/off")), "switched on, its network not confirmed: none");
        confirm("mooki/off", r#"["net:*"]"#);
        assert!(b.bound_of("mooki/off").is_some_and(|x| x.any), "confirmed in the builder's window: its network");
        confirm("mooki/off", "[]");
        assert!(b.bound_of("mooki/off").is_some_and(|x| !x.any), "taken back");
        // (a system mod: the manifest the build embeds, never a folder of the game's)
        for (name, _) in api::system_manifests::SYSTEM_MANIFESTS {
            assert!(b.bound_of(&format!("system/{name}")).is_some(), "system/{name}: the build's manifest");
        }
        assert!(b.bound_of("system/none-such").is_none());
        let _ = std::fs::remove_dir_all(&d);
    }
}
