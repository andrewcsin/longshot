//! A second installation can reuse completed preparation only while its inputs and shader cache match.
use build_driver::{CompileShaders, GameSource, folder, shaders};
use std::{fs, path::Path, process::Command};

fn instance(dir: &Path) {
    fs::create_dir_all(dir).unwrap();
    let mut record = folder::Record::new("builder", &GameSource::Nup(dir.join("example.nup")), &[]);
    record.stamp = Some(folder::Stamp {
        builder: "builder".into(), profile: "profile".into(), game: "game".into(), mods: None, patches: String::new(),
    });
    record.write(dir).unwrap();
    fs::write(dir.join("longshot_version.txt"), "translator_stamp=abcd1234\n").unwrap();
    for name in shaders::key_files(cfg!(windows)) {
        fs::write(dir.join(name), name.as_bytes()).unwrap();
    }
}

#[test]
fn a_second_instance_reuses_only_matching_successful_shader_preparation() {
    if !cfg!(any(windows, target_os = "linux")) {
        return;
    }
    let flag = "LONGSHOT_TEST_SHARED_PREPARATION";
    let Some(root) = std::env::var_os(flag).map(std::path::PathBuf::from) else {
        let root = std::env::temp_dir().join(format!("longshot-instance-preparation-{}", std::process::id()));
        fs::create_dir(&root).unwrap();
        let status = Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "a_second_instance_reuses_only_matching_successful_shader_preparation", "--nocapture"])
            .env(flag, &root)
            .env("LONGSHOT_CACHE", root.join("cache"))
            .env("LONGSHOT_SHADER_STORE", root.join("store"))
            .env_remove("LONGSHOT_NO_PREPARE")
            .status().unwrap();
        fs::remove_dir_all(root).unwrap();
        assert!(status.success());
        return;
    };
    let (first, second) = (root.join("first"), root.join("second"));
    instance(&first);
    instance(&second);
    let get = |k: &str| std::env::var(k).ok();
    let cache = shaders::shared_dir(&first, get).unwrap();
    assert_eq!(shaders::shared_dir(&second, get), Some(cache.clone()));
    fs::create_dir_all(&cache).unwrap();
    fs::create_dir_all(root.join("store")).unwrap();
    for (name, magic) in [("spirv.pack", b"LSPK"), ("spirv.idx", b"LSPI")] {
        let mut head = [0; 16];
        head[..4].copy_from_slice(magic);
        head[4..8].copy_from_slice(&1u32.to_le_bytes());
        head[8..12].copy_from_slice(&7u32.to_le_bytes());
        fs::write(root.join("store").join(name), head).unwrap();
    }
    let mut programs = [0u8; 16];
    programs[..4].copy_from_slice(b"HSP1");
    programs[4..8].copy_from_slice(&7u32.to_le_bytes());
    fs::write(cache.join("longshot_programs.bin"), programs).unwrap();
    fs::write(cache.join("longshot_prepared.bin"), [1; 48]).unwrap();
    fs::write(cache.join("longshot_vk_pipelines.bin"), b"pipelines").unwrap();
    let stale = |dir: &Path| shaders::would_prepare(dir, cfg!(windows), CompileShaders::Most, get);
    assert!(stale(&second));
    shaders::remember(&first, cfg!(windows), CompileShaders::Most, get);
    assert!(!stale(&second), "a fresh folder with identical inputs and completed shared caches should skip preparation");
    assert!(shaders::would_prepare(&second, cfg!(windows), CompileShaders::All, get));
    let renderer = second.join(shaders::key_files(cfg!(windows))[0]);
    fs::write(&renderer, b"a different renderer").unwrap();
    assert!(stale(&second));
    fs::copy(first.join(shaders::key_files(cfg!(windows))[0]), &renderer).unwrap();
    fs::remove_file(cache.join("longshot_vk_pipelines.bin")).unwrap();
    assert!(stale(&second));
}
