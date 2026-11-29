//! Mods' network for the game, the builder's (docs/dev/reference/net-channel.md, "The builder's engine"): the game's
//! `net_channel` op is answered with a channel of its own (Linux a SOCK_SEQPACKET socket beside the reply, Windows a
//! message-mode pipe's end duplicated into the game), which [`net_broker::FrameLink`] serves on a thread of the
//! builder's with every rule of the engine, each grant held to its mod's own manifest ([`Bounds`]). One at a time, as
//! the C broker served it.
//!
//! The manifests are read where the loader finds mods: the profile's `mods/` (one to four folders down: a folder
//! directly in it holds any id, one in an owner's folder `<owner>/<name>`), and the development mods
//! `LONGSHOT_DEV_MODS` names. A packaged mod (a `.lsmod`, or a `.zip` with `mod.toml` at its root) has its manifest
//! read out of the package (`mod_archive`, the loader's reader). A system mod's (`system/<name>`, its `"ipc"` too) is
//! the one the build embeds in the program ([`api::system_manifests`]), as the loader reads it: the game folder holds
//! none.

use net_broker::{Bound, GrantBounds};
use std::path::{Path, PathBuf};

/// A manifest's bytes at most.
const MANIFEST_MAX: usize = 1 << 20;
/// How deep a mod sits under the mods folder at most (the loader's walk).
const DEPTH: usize = 4;

/// The grants' bounds, read from the mods' manifests at each grant.
pub struct Bounds {
    /// The profile's `mods/`.
    pub mods: Option<PathBuf>,
    /// System mods' manifests from the build ([`api::system_manifests`]); `false`: none (tests).
    pub system: bool,
    /// The development mods' folders.
    pub dev: Vec<PathBuf>,
}

/// `text` (a manifest as JSON) for `id`: what its required permissions bound (and a system mod's `"ipc"`).
fn take(text: &[u8], id: &str, system: bool, b: &mut Bound) -> bool {
    use api::bindings::Permission;
    use api::manifest::Reader;
    let Ok(m) = api::manifest::parse(text, if system { Reader::System } else { Reader::Player }) else { return false };
    if m.id != id {
        return false;
    }
    for p in &m.permissions {
        let p_text = p.to_string();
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

/// A folder's manifest as JSON, when it has one that reads.
fn manifest_json(dir: &Path) -> Option<Vec<u8>> {
    let f = api::manifest::file::read(dir, MANIFEST_MAX).ok()??;
    f.json().ok()
}

/// A package's manifest as JSON, when it has one that reads.
fn package_json(path: &Path) -> Option<Vec<u8>> {
    let a = mod_archive::Archive::open(path, None).ok()?;
    let text = a.read(a.find(api::manifest::file::NAME)?, MANIFEST_MAX).ok()?;
    api::manifest::file::to_json(&text).ok()
}

/// Whether a file's name is a package's (`.lsmod`, `.zip`, any case).
fn package_name(name: &str) -> bool {
    let n = name.to_ascii_lowercase();
    n.ends_with(".lsmod") || n.ends_with(".zip")
}

/// A folder at `rel` under the mods folder may hold `id`: directly in it, any; deeper, at `<owner>/<name>` of it.
fn folder_matches(rel: &str, id: &str) -> bool {
    !rel.contains('/') || rel == id || rel.ends_with(&format!("/{id}"))
}

fn walk(dir: &Path, rel: &str, depth: usize, id: &str, b: &mut Bound, found: &mut bool) {
    if api::manifest::file::has(dir) {
        if !rel.is_empty()
            && folder_matches(rel, id)
            && let Some(t) = manifest_json(dir)
        {
            *found |= take(&t, id, false, b);
        }
        return;
    }
    if depth >= DEPTH {
        return;
    }
    let Ok(rd) = std::fs::read_dir(dir) else { return };
    for e in rd.flatten() {
        let Some(name) = e.file_name().to_str().map(str::to_owned) else { continue };
        // (no link followed; not a hidden or set-aside folder)
        let kind = e.file_type();
        let is_dir = kind.as_ref().is_ok_and(std::fs::FileType::is_dir);
        if name.starts_with(['.', '-', '_']) {
            continue;
        }
        if !is_dir {
            if kind.is_ok_and(|t| t.is_file())
                && package_name(&name)
                && let Some(t) = package_json(&e.path())
            {
                *found |= take(&t, id, false, b);
            }
            continue;
        }
        let sub = if rel.is_empty() { name.clone() } else { format!("{rel}/{name}") };
        walk(&e.path(), &sub, depth + 1, id, b, found);
    }
}

impl GrantBounds for Bounds {
    fn bound_of(&self, id: &str) -> Option<Bound> {
        let mut b = Bound::default();
        let mut found = false;
        if let Some(name) = id.strip_prefix("system/") {
            if self.system
                && let Some(t) = api::system_manifests::of(name).and_then(|t| api::manifest::file::to_json(t).ok())
            {
                found |= take(&t, id, true, &mut b);
            }
        } else {
            if let Some(m) = &self.mods {
                walk(m, "", 0, id, &mut b, &mut found);
            }
            for d in &self.dev {
                if let Some(t) = manifest_json(d) {
                    found |= take(&t, id, false, &mut b);
                }
            }
        }
        found.then_some(b)
    }
}

impl Bounds {
    /// The bounds of the profile `profile` (its mods, the development mods and the build's system mods).
    #[must_use]
    pub fn of(profile: &Path) -> Bounds {
        let dev = std::env::var_os("LONGSHOT_DEV_MODS")
            .map(|v| std::env::split_paths(&v).filter(|p| p.is_absolute()).collect())
            .unwrap_or_default();
        Bounds {
            mods: Some(profile.join(launcher_profile::MODS)),
            system: true,
            dev,
        }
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
pub fn serve(cfg: net_broker::Config, mut read: impl FnMut(&mut [u8]) -> std::io::Result<usize>, put: net_broker::PutFrame) {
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

    #[test]
    fn a_grant_is_bounded_by_its_own_manifest_where_the_loader_finds_it() {
        let d = std::env::temp_dir().join(format!("build-driver-net-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        let put = |rel: &str, text: &str| {
            std::fs::create_dir_all(d.join(rel)).unwrap();
            std::fs::write(d.join(rel).join("mod.toml"), text).unwrap();
        };
        let manifest = |id: &str, perms: &str| {
            format!("id = \"{id}\"\nname = \"X\"\nversion = \"1.0.0\"\napi = \"0.3\"\nruntime = \"js\"\nentry = \"main.js\"\npermissions = [{perms}]\n")
        };
        put("profile/mods/chat", &manifest("mooki/chat", r#""net:https://chat.example.org", "net.lan""#));
        put("profile/mods/other/mooki/deep", &manifest("mooki/deep", r#""net:*""#));
        put("profile/mods/other/wrong", &manifest("mooki/wrong", r#""net:*""#));
        let b = Bounds::of(&d.join("profile"));
        let chat = b.bound_of("mooki/chat").expect("its manifest");
        assert!(chat.lan && !chat.any && chat.origins == vec!["https://chat.example.org".to_owned()], "{chat:?}");
        assert!(b.bound_of("mooki/deep").is_some_and(|x| x.any), "at <owner>/<name>");
        assert!(b.bound_of("mooki/wrong").is_none(), "a deep folder whose path is not its id");
        assert!(b.bound_of("mooki/none").is_none());
        // (a packaged mod: its manifest read out of its package, as the loader reads it)
        let packed = manifest("mooki/packed", r#""net:https://api.example.org""#);
        std::fs::write(
            d.join("profile/mods/mooki.packed_1.0.0.lsmod"),
            mod_archive::stored_zip(&[("mod.toml", packed.as_bytes()), ("main.js", b"1")]),
        )
        .unwrap();
        let p = b.bound_of("mooki/packed").expect("a packaged mod's manifest");
        assert_eq!(p.origins, vec!["https://api.example.org".to_owned()]);
        std::fs::write(d.join("profile/mods/broken.zip"), b"not a zip").unwrap();
        assert!(b.bound_of("mooki/packed").is_some(), "a broken package beside it is skipped");
        // (a system mod: the manifest the build embeds, never a folder of the game's)
        for (name, _) in api::system_manifests::SYSTEM_MANIFESTS {
            assert!(b.bound_of(&format!("system/{name}")).is_some(), "system/{name}: the build's manifest");
        }
        assert!(b.bound_of("system/none-such").is_none());
        let _ = std::fs::remove_dir_all(&d);
    }
}
