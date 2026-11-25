//! The native mods' registry, made by this crate's `build.rs` from `game/mods/*/` (each folder with a `Cargo.toml` is
//! a built-in Rust mod): [`NATIVE_MODS`], each mod's folder's name, its embedded `mod.json`, that file parsed once
//! into the `&'static Manifest` the loader, the menu and the input read, and its constructor, which only the loader's
//! start of the mod calls; and [`NATIVE_ENGINE`], the engine callbacks of the crates that have them
//! (`hooks::ENGINE_CALLBACKS`). A bad `mod.json` fails the build, naming the mod and the reader's error.
//!
//! This is the one place that makes the native mods (`tests/registry.rs` holds the crate to it). Adding a built-in
//! Rust mod is its folder (`mod.json`, `Cargo.toml` as `sysmod-<name>`, its `lib.rs` with one `api::native_mod!`
//! line) and its crate in the workspace's members and `[workspace.dependencies]` and this crate's `[dependencies]`
//! (`assets/modding/docs/system-mods.md`).

include!(concat!(env!("OUT_DIR"), "/registry.rs"));

#[cfg(test)]
mod tests {
    use super::*;

    /// Every built-in mod's `mod.json` parses (the build checked it already) into a manifest of its folder's id, and
    /// its text is the one the registry embedded.
    #[test]
    fn every_built_in_mod_is_in_the_registry_by_its_folder() {
        assert!(!NATIVE_MODS.is_empty());
        for m in &NATIVE_MODS {
            let n = api::manifest::native::parse(m.json).unwrap();
            assert_eq!(n.manifest, *m.manifest(), "{}", m.name);
            assert_eq!(m.manifest().id, format!("system/{}", m.name));
            for d in m.manifest().settings.iter() {
                assert!(api::manifest::native::declares(m.json, &d.key), "{}: {}", m.name, d.key);
            }
        }
    }
}
