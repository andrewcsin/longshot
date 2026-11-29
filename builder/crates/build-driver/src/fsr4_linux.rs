//! AMD FSR 4 on Linux: a native Vulkan library made on the player's own PC (`--build-fsr4-linux`, off unless asked).
//!
//! AMD publishes FSR 4's Vulkan runtime as a Windows DLL only (FSR SDK 2.4: amd_fidelityfx_upscaler_vk.dll), so a
//! Linux game folder has no FSR 4 unless a library is put beside the game (gpu/vk/vk_fsr4.cpp looks for
//! amd_fidelityfx_upscaler_vk.so). fsr4up-vk (github.com/auz466/fsr4up-vk, MIT) is an independent library for that
//! place: it answers the same FSR API calls on Linux, with AMD's own SPIR-V shaders and network data, which its build
//! reads out of AMD's DLL as data. Nothing taken from AMD's file is in fsr4up-vk's repository, and nothing made from
//! it is in Longshot's or in a download: the library exists only on the PC that built it.
//!
//! The steps, once AMD's license is accepted (`--accept-licenses amd`):
//!
//! 1. AMD's DLL and license from AMD's repository, at [`crate::runtimes`]' pin and SHA-256 (the file a Windows build
//!    puts beside the game);
//! 2. fsr4up-vk's sources at one pinned commit, each file by its SHA-256 ([`FILES`]);
//! 3. its `tools/setup.py`, which packs the shaders and data it finds in the DLL (`assets.bin`, `assets_gen.h`). It
//!    is Python and the builder carries none, so the system's `python3` runs it: a PC without one is told so and
//!    builds without the library;
//! 4. one compile and link with the builder's own compiler, sysroot and Vulkan headers: no CMake, nothing installed;
//! 5. the library, fsr4up-vk's license and notices and AMD's license into the game folder, with the build's other
//!    files ([`crate::folder::install`]).
//!
//! It is not AMD's library and AMD does not support it. AMD's FSR SDK license lists amd_fidelityfx_upscaler_vk.dll
//! among the files under its MIT terms, which is what allows reading it; the license has to be accepted first all the
//! same, as for the Windows runtime. A library in the game folder that the builder did not put there (the player's
//! own: fsr4-vk's, another fsr4up-vk) is never replaced.

use crate::runtimes::{self, File, f};
use build_compile::Settings;
use build_core::report::Reporter;
use build_core::{IoContext, Result, fsx};
use std::path::{Path, PathBuf};

/// The library's name, the one gpu/vk/vk_fsr4.cpp loads on Linux.
pub const LIBRARY: &str = "amd_fidelityfx_upscaler_vk.so";
/// fsr4up-vk's notices and license beside the library (its license asks for them).
pub const NOTICES: &str = "THIRD-PARTY-FSR4UP-VK.md";
/// fsr4up-vk's license.
pub const LICENSE: &str = "LICENSE-FSR4UP-VK.txt";

/// fsr4up-vk, 2026-11-16: FSR 4.1.2 for Linux, from the DLL of [`crate::runtimes`]' FSR pin.
const REPO: (&str, &str) = ("auz466/fsr4up-vk", "bef010431d775de1d07e1145d387798ecf84c47b");

/// What the build reads of fsr4up-vk, each file by its SHA-256 (its place in the sources' folder is its path).
const FILES: &[File] = &[
    f("src/fsr4up.cpp", "da0c77910101ce773869e9e176c5e98ea2b9688f73efcf4f11a334e1d017c877", "src/fsr4up.cpp"),
    f("src/assets.S", "96793b9657bd700c19e41932e672ac8a458b1f047fa7759d123d3c96f376aa82", "src/assets.S"),
    f("tools/setup.py", "c6c60d3200bb5850a63d1d0be0abe4a54c2c3d4742fcb1ae08b0872057729d2e", "tools/setup.py"),
    f("tools/carve.py", "0dd334c52ce0191e6fef32eed24bc4c082e32fc84abfbbd654156c52134f14b9", "tools/carve.py"),
    f("tools/reflect.py", "fa2099433afe78ba8ee82d53a36219945b18a4a1adf51fcc02743789f049f101", "tools/reflect.py"),
    f("data/model.json", "0c7b678814148208a9e638bc6ac255618eff475ebaa6d812f2ff8ab01ca4f12f", "data/model.json"),
    f(
        "third_party/amd-fidelityfx-api/ffx/api/include/ffx_api.h",
        "4d9dcf243ef5efbf03340a02f16b51a22053243a22e8a9a0b3ce91c26982b4bf",
        "third_party/amd-fidelityfx-api/ffx/api/include/ffx_api.h",
    ),
    f(
        "third_party/amd-fidelityfx-api/ffx/api/include/ffx_api_types.h",
        "53f07c113a9ba493f297656e4481b6539aed0afc9f3cc8da682aa477d270c46c",
        "third_party/amd-fidelityfx-api/ffx/api/include/ffx_api_types.h",
    ),
    f(
        "third_party/amd-fidelityfx-api/ffx/api/include/vk/ffx_api_vk.h",
        "09ac1855bc4c2f711243d6982909385072ca3f8d30db44d1a82ee5bd637832ad",
        "third_party/amd-fidelityfx-api/ffx/api/include/vk/ffx_api_vk.h",
    ),
    f(
        "third_party/amd-fidelityfx-api/ffx/upscalers/include/ffx_upscale.h",
        "13091e7fe5fd9c82b1fb7c044b9f08f664d9653f599d2ea500738709236fca4d",
        "third_party/amd-fidelityfx-api/ffx/upscalers/include/ffx_upscale.h",
    ),
    f(
        "third_party/amd-fidelityfx-api/LICENSE.md",
        "562b4c82ca28f9a3dca40414d3e05ad3cd3323e56c2b5709da44dba8c81b4c52",
        "third_party/amd-fidelityfx-api/LICENSE.md",
    ),
    f("LICENSE", "cd6b12adcb7529641653ad714a92b275b8487b07bea42e0d35f47f8cb36b6cf3", "LICENSE"),
    f(
        "THIRD_PARTY_NOTICES.md",
        "146eca9641dd75b4d91d111a893f5d83663ff157a2e6db05b8134caddfc2cc94",
        "THIRD_PARTY_NOTICES.md",
    ),
];

/// What the player is told before anything is downloaded.
pub const NOTICE: &str = "AMD FSR 4 on Linux: AMD publishes FSR 4 for Vulkan as a Windows DLL only. This makes a Linux \
library on this PC with fsr4up-vk (github.com/auz466/fsr4up-vk), an independent project that is not AMD's and that AMD \
does not support. It downloads AMD's amd_fidelityfx_upscaler_vk.dll (FSR SDK v2.4.0) from AMD's own repository; \
fsr4up-vk's build reads AMD's shaders and network data out of that DLL and puts them in the library it makes. The \
library stays in your game folder. It carries AMD's data: do not pass it on without AMD's license and fsr4up-vk's \
notices, which are put beside it.";

/// The places in the game folder the builder puts this library's files (the library, fsr4up-vk's notices and license;
/// AMD's license, which a Windows build's FSR 4 has under the same name).
pub fn game_folder_files(out: &Path) -> Vec<PathBuf> {
    [LIBRARY, NOTICES, LICENSE, runtimes::FSR_LICENSE.dest].iter().map(|n| out.join(n)).collect()
}

/// fsr4up-vk's notices and license as the game folder has them: (their name there, the SHA-256 of [`FILES`]' pin).
/// AMD's license is [`crate::runtimes`]' own pinned file.
pub(crate) fn pinned() -> [(&'static str, &'static str); 2] {
    let sha_of = |name: &str| FILES.iter().find(|f| f.path == name).map_or("", |f| f.sha256);
    [(NOTICES, sha_of("THIRD_PARTY_NOTICES.md")), (LICENSE, sha_of("LICENSE"))]
}

/// The files of [`game_folder_files`] that are the player's own: there, not put there by the builder (the installed
/// note) and not a pinned notices or license file. One of them, the library or a text beside it, and the build puts
/// none of the set there: a library is never installed without its licenses, and no file of the player's is replaced.
pub fn players(out: &Path) -> Vec<String> {
    runtimes::players(out, game_folder_files(out).into_iter())
}

/// What a built library is made from: fsr4up-vk's commit, AMD's DLL and the compiler. Another one of the three, and
/// it is built again.
pub fn stamp_text(commit: &str, dll_sha256: &str, compiler: &str) -> String {
    format!("fsr4up-vk {commit}\namd_fidelityfx_upscaler_vk.dll {dll_sha256}\n{}\n", compiler.trim())
}

/// fsr4up-vk's own asset step: AMD's shaders and network data out of the DLL (read as data) into `gen`. `-I`: the
/// script's own folder and the environment's Python settings are not on the module path.
pub fn setup_args(src: &Path, dll: &Path, generated: &Path) -> Vec<std::ffi::OsString> {
    vec![
        "-I".into(),
        src.join("tools").join("setup.py").into(),
        "--dll".into(),
        dll.into(),
        "--out".into(),
        generated.into(),
    ]
}

/// The library in one compile and link, as fsr4up-vk's CMakeLists.txt builds it (C++20, hidden symbols, no fused
/// multiply-adds: its constants are computed as AMD's are), with the C++ runtime inside as longshot_vk.so has it, so
/// the game folder runs where the builder's sysroot is older than the system.
pub fn compile_args(
    target: &[String],
    src: &Path,
    generated: &Path,
    vulkan_include: &Path,
    so: &Path,
) -> Vec<std::ffi::OsString> {
    let mut a: Vec<std::ffi::OsString> = target.iter().map(Into::into).collect();
    a.extend(
        [
            "-std=c++20",
            "-O2",
            "-fPIC",
            "-shared",
            "-fvisibility=hidden",
            "-fvisibility-inlines-hidden",
            "-ffp-contract=off",
            "-Wno-missing-field-initializers",
            "-Wno-deprecated-declarations",
            "-Wno-unknown-pragmas",
        ]
        .map(Into::into),
    );
    for inc in [&src.join("third_party").join("amd-fidelityfx-api"), generated, vulkan_include] {
        a.push("-I".into());
        a.push(inc.into());
    }
    let mut asm = std::ffi::OsString::from("-Wa,-I");
    asm.push(generated);
    a.push(asm);
    a.push(src.join("src").join("fsr4up.cpp").into());
    a.push(src.join("src").join("assets.S").into());
    a.extend(
        [
            "-fuse-ld=lld",
            "-Wl,--no-undefined",
            "-Wl,-z,defs",
            "-static-libstdc++",
            "-static-libgcc",
            "-ldl",
            "-lm",
            "-o",
        ]
        .map(Into::into),
    );
    a.push(so.into());
    a
}

/// A step's command run; its output when it failed.
fn run(what: &str, cmd: &mut std::process::Command) -> std::result::Result<(), String> {
    match build_core::child::output(cmd) {
        Ok(o) if o.status.success() => Ok(()),
        Ok(o) => {
            let mut text = String::from_utf8_lossy(&o.stdout).into_owned();
            text.push_str(&String::from_utf8_lossy(&o.stderr));
            Err(format!("{what} failed ({}):\n{}", o.status, text.trim()))
        }
        Err(e) => Err(format!("{what} did not start ({e})")),
    }
}

/// What the game folder gets: `(files, pins)`, as [`crate::runtimes::Fetched`] has them.
pub type Made = (Vec<(PathBuf, PathBuf)>, Vec<(PathBuf, &'static str)>);

/// The library made (or the one the last build made from the same files), and what the game folder gets with it:
/// `(files, pins)` as [`crate::runtimes::Fetched`] has them. `None`, said in the log, when the game folder holds a
/// file of the player's own where one of the set goes ([`players`]: the library, or a license or notices file), when
/// the PC has no `python3`, or when a step failed: the build goes on without it. A download that fails is the build's
/// failure, as any vendor file's is.
pub fn make(s: &Settings, root: &Path, work: &Path, cache: &Path, out: &Path, r: &Reporter) -> Result<Option<Made>> {
    let lib = out.join(LIBRARY);
    // (before anything is downloaded or made: every place the set goes, not the library's alone)
    let theirs = players(out);
    if !theirs.is_empty() {
        let (is, as_it_is, it) = if theirs.len() == 1 { ("is", "it is", "it") } else { ("are", "they are", "them") };
        r.log(format!(
            "AMD FSR 4 for Linux: {} in the game folder {is} not this builder's: left as {as_it_is}, and nothing of \
             fsr4up-vk's is put there (delete {it} to get fsr4up-vk's library and its licenses)",
            theirs.join(", ")
        ));
        return Ok(None);
    }
    r.log(NOTICE);
    // ---- 1, 2: AMD's DLL and license, fsr4up-vk's sources (the cache's files, linked into the sources' layout)
    let dir = cache.join("runtimes");
    let dll = runtimes::cached(&dir, runtimes::FSR_REPO, &runtimes::FSR_UPSCALER, out, r)?;
    let amd_license = runtimes::cached(&dir, runtimes::FSR_REPO, &runtimes::FSR_LICENSE, out, r)?;
    let src = dir.join(format!("fsr4up-vk-{}", &REPO.1[..12]));
    for file in FILES {
        let from = runtimes::cached(&dir, REPO, file, out, r)?;
        let to = src.join(file.dest);
        if crate::sha256_file(&to).ok().map(|h| h.0).as_deref() != Some(file.sha256) {
            fsx::link_or_copy(&from, &to)?;
        }
    }
    let mut files = vec![
        (PathBuf::new(), lib.clone()),
        (src.join("THIRD_PARTY_NOTICES.md"), out.join(NOTICES)),
        (src.join("LICENSE"), out.join(LICENSE)),
        (amd_license, out.join(runtimes::FSR_LICENSE.dest)),
    ];
    let mut pins: Vec<(PathBuf, &'static str)> = pinned().iter().map(|&(name, sha)| (out.join(name), sha)).collect();
    pins.push((out.join(runtimes::FSR_LICENSE.dest), runtimes::FSR_LICENSE.sha256));

    // ---- the compiler, and whether the last build's library is this one
    let skipped = |why: String| {
        r.warn(
            "fsr4_linux_not_built",
            format!("AMD FSR 4 for Linux was not built: {why} The build goes on without it."),
        );
        Ok(None)
    };
    let tc = build_compile::toolchain::Toolchain::find(s, work, &|line| r.log(line))?;
    let version = build_core::child::output(build_compile::toolchain::clang(&tc.cxx).arg("--version"))
        .ok()
        .and_then(|o| String::from_utf8_lossy(&o.stdout).lines().next().map(str::to_string))
        .unwrap_or_else(|| tc.cxx.display().to_string());
    let stamp = stamp_text(REPO.1, runtimes::FSR_UPSCALER.sha256, &version);
    let made_dir = work.join("fsr4up-vk");
    let (so, mark) = (made_dir.join(LIBRARY), made_dir.join(format!("{LIBRARY}.stamp")));
    files[0].0 = so.clone();
    if so.is_file() && std::fs::read_to_string(&mark).is_ok_and(|m| m == stamp) {
        r.log("AMD FSR 4 for Linux: the library the last build made from the same files: not made again");
        return Ok(Some((files, pins)));
    }

    // ---- 3: fsr4up-vk's asset step, with the system's python3 (never one in the game folder or beside the builder)
    let exe = std::env::current_exe().ok().and_then(|e| e.parent().map(Path::to_path_buf));
    let avoid: Vec<&Path> = [Some(out), exe.as_deref()].into_iter().flatten().collect();
    let Some(python) = runtimes::downloader("python3", std::env::var_os("PATH"), &avoid) else {
        return skipped(
            "fsr4up-vk's build reads AMD's DLL with a Python script and this PC has no python3. Install Python 3 and \
             build again."
                .into(),
        );
    };
    let generated = made_dir.join("gen");
    std::fs::create_dir_all(&generated).at(&generated)?;
    r.log("AMD FSR 4 for Linux: reading AMD's shaders and network data from its DLL");
    if let Err(why) = run(
        "reading AMD's DLL (fsr4up-vk's tools/setup.py)",
        build_core::child::command(&python).args(setup_args(&src, &dll, &generated)),
    ) {
        return skipped(why);
    }

    // ---- 4: the compile and link
    let dirs = build_compile::packages::cpm_dirs(s, root, work);
    let Some(vulkan) = build_compile::packages::header_package(
        &build_compile::packages::VK_HEADERS[0],
        s.header_dirs[0].as_deref(),
        &dirs,
    ) else {
        return skipped(
            "no Vulkan headers to build it with (the renderer's own: RX_CPM or LONGSHOT_VULKAN_HEADERS).".into(),
        );
    };
    r.log("AMD FSR 4 for Linux: compiling the library");
    let part = fsx::temporary(&so);
    let mut target = tc.cxx_mode.clone();
    target.extend(tc.target.iter().cloned());
    if let Err(why) = run(
        "compiling the library",
        build_compile::toolchain::clang(&tc.cxx).args(compile_args(
            &target,
            &src,
            &generated,
            &vulkan.join("include"),
            &part,
        )),
    ) {
        let _ = std::fs::remove_file(&part);
        return skipped(why);
    }
    fsx::rename(&part, &so).at(&so)?;
    fsx::write_atomic(&mark, stamp.as_bytes())?;
    r.log(format!(
        "AMD FSR 4 for Linux: {LIBRARY} made on this PC by fsr4up-vk from AMD's DLL; it carries AMD's shaders and data, \
         under AMD's license beside it"
    ));
    Ok(Some((files, pins)))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_stamp_names_its_three_inputs() {
        let a = stamp_text("c1", "d1", " clang version 21.1.0 \n");
        assert_eq!(a, "fsr4up-vk c1\namd_fidelityfx_upscaler_vk.dll d1\nclang version 21.1.0\n");
        for other in [stamp_text("c2", "d1", "clang version 21.1.0"), stamp_text("c1", "d2", "clang version 21.1.0")] {
            assert_ne!(a, other);
        }
        assert_ne!(a, stamp_text("c1", "d1", "clang version 22.0.0"));
    }

    #[test]
    fn the_asset_step_reads_the_dll_as_an_isolated_python() {
        let a = setup_args(Path::new("/s"), Path::new("/c/amd.dll"), Path::new("/w/gen"));
        let a: Vec<String> = a.iter().map(|x| x.to_string_lossy().replace('\\', "/")).collect();
        assert_eq!(a, ["-I", "/s/tools/setup.py", "--dll", "/c/amd.dll", "--out", "/w/gen"]);
    }

    #[test]
    fn the_compile_is_fsr4up_vk_s_own_with_the_runtime_inside() {
        let target = vec!["--driver-mode=g++".to_string(), "--sysroot=/t/sysroot".to_string()];
        let a =
            compile_args(&target, Path::new("/s"), Path::new("/w/gen"), Path::new("/v/include"), Path::new("/w/x.so"));
        let a: Vec<String> = a.iter().map(|x| x.to_string_lossy().replace('\\', "/")).collect();
        assert_eq!(a[..2], ["--driver-mode=g++", "--sysroot=/t/sysroot"], "the builder's target first");
        for flag in
            ["-std=c++20", "-shared", "-fvisibility=hidden", "-ffp-contract=off", "-static-libstdc++", "-Wl,-z,defs"]
        {
            assert!(a.iter().any(|x| x == flag), "{flag}");
        }
        for pair in
            [["-I", "/s/third_party/amd-fidelityfx-api"], ["-I", "/w/gen"], ["-I", "/v/include"], ["-o", "/w/x.so"]]
        {
            assert!(a.windows(2).any(|w| w == pair), "{pair:?}");
        }
        assert!(a.iter().any(|x| x == "-Wa,-I/w/gen"), "assets.S includes the generated assets");
        assert!(a.iter().any(|x| x == "/s/src/fsr4up.cpp") && a.iter().any(|x| x == "/s/src/assets.S"));
    }

    #[test]
    fn every_source_file_is_pinned_and_keeps_its_path() {
        for file in FILES {
            assert_eq!(file.path, file.dest);
            assert!(file.sha256.len() == 64 && file.sha256.bytes().all(|c| matches!(c, b'0'..=b'9' | b'a'..=b'f')));
            assert!(fsx::relative_ok(file.dest), "{}", file.dest);
        }
        assert_eq!(REPO.1.len(), 40);
        for needed in ["src/fsr4up.cpp", "src/assets.S", "tools/setup.py", "LICENSE", "THIRD_PARTY_NOTICES.md"] {
            assert!(FILES.iter().any(|f| f.path == needed), "{needed}");
        }
    }

    #[test]
    fn the_game_folder_gets_the_library_with_both_licenses() {
        let got = game_folder_files(Path::new("/g"));
        let names: Vec<String> = got.iter().map(|p| p.file_name().unwrap().to_string_lossy().into_owned()).collect();
        assert_eq!(names, [LIBRARY, NOTICES, LICENSE, "LICENSE-AMD-FSR-SDK.md"]);
    }

    #[test]
    fn a_file_of_the_player_s_at_any_place_of_the_set_is_the_player_s() {
        let d = crate::scratch("fsr4-linux-theirs");
        let (src, out) = (d.join("src"), d.join("out"));
        std::fs::create_dir_all(&src).unwrap();
        std::fs::create_dir_all(&out).unwrap();
        assert!(players(&out).is_empty(), "an empty game folder");
        // (the set as a build put it there: the installed note says each is the builder's)
        let dsts = game_folder_files(&out);
        let files: Vec<(PathBuf, PathBuf)> = dsts
            .iter()
            .map(|dst| {
                let f = src.join(dst.file_name().unwrap());
                std::fs::write(&f, b"the builder's").unwrap();
                (f, dst.clone())
            })
            .collect();
        crate::folder::install(&out, &files, &[], &[]).unwrap();
        assert!(players(&out).is_empty(), "the builder's own set is replaced by the next build's");
        // (each place in turn the player's: the library, and each of the three texts beside it)
        for (i, name) in [LIBRARY, NOTICES, LICENSE, "LICENSE-AMD-FSR-SDK.md"].into_iter().enumerate() {
            let kept = std::fs::read(&dsts[i]).unwrap();
            std::fs::remove_file(&dsts[i]).unwrap();
            std::fs::write(&dsts[i], b"the player's own, of another length").unwrap();
            assert_eq!(players(&out), [name], "{name}");
            std::fs::remove_file(&dsts[i]).unwrap();
            crate::folder::install(&out, &files, &[], &[]).unwrap();
            assert_eq!(std::fs::read(&dsts[i]).unwrap(), kept);
            assert!(players(&out).is_empty(), "{name} put back by the builder");
        }
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn the_notices_and_license_are_pinned_files_of_the_builder_s() {
        for (name, sha) in pinned() {
            assert_eq!(sha.len(), 64, "{name}");
            assert!(runtimes::pinned_files().any(|(n, h)| n == name && h == sha), "{name}");
        }
        assert!(
            runtimes::pinned_files().any(|(n, h)| n == runtimes::FSR_LICENSE.dest && h == runtimes::FSR_LICENSE.sha256)
        );
    }
}
