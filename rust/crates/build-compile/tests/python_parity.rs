//! What this crate ports from the old builder, against the old builder's own functions (`nx2/`), on the tree's
//! sources and synthetic text: no game. Needs Python, so it is not run by default:
//! `cargo test -p build-compile --test python_parity -- --ignored`.

use std::path::{Path, PathBuf};
use std::process::Command;

fn root() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..").canonicalize().unwrap()
}

fn scratch(name: &str) -> PathBuf {
    let d = Path::new(env!("CARGO_TARGET_TMPDIR")).join(name);
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    d
}

/// `code` run by Python with nx2/ on its path; its stdout.
fn python(code: &str) -> String {
    let out = Command::new("python3")
        .arg("-I")
        .arg("-c")
        .arg(format!("import sys; sys.path.insert(0, {:?})\n{code}", root().join("nx2").display().to_string()))
        .output()
        .expect("python3");
    assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
    String::from_utf8(out.stdout).unwrap().trim().to_string()
}

#[test]
#[ignore]
fn the_shader_stamp_is_translator_files_s() {
    let vk = root().join("gpu/vk");
    let want =
        python(&format!("import translator_files; print(translator_files.stamp({:?}))", vk.display().to_string()));
    assert_eq!(build_compile::generated::shader_stamp::stamp(&vk).unwrap(), want);
}

#[test]
#[ignore]
fn generated_files_are_the_old_builder_s() {
    let root = root();
    let d = scratch("generated");
    let logo = build_compile::generated::logo_header(&root.join("assets/longshot.png")).unwrap();
    python(&format!("import logo_rgba; logo_rgba.write({:?})", d.join("logo.h").display().to_string()));
    assert_eq!(std::fs::read_to_string(d.join("logo.h")).unwrap(), logo);
    let fonts = build_compile::generated::fonts_cpp(&root.join("third_party/fonts/libertinus")).unwrap();
    python(&format!("import ui_fonts; ui_fonts.write({:?})", d.join("fonts.cpp").display().to_string()));
    assert_eq!(std::fs::read_to_string(d.join("fonts.cpp")).unwrap(), fonts);
    let pre = build_compile::generated::reshade_preprocessor(&root.join("third_party/reshade_fx/source")).unwrap();
    python(&format!(
        "import reshade_fx; reshade_fx.write_preprocessor({:?}, {:?})",
        root.join("third_party/reshade_fx/source").display().to_string(),
        d.join("pre.cpp").display().to_string()
    ));
    assert_eq!(std::fs::read_to_string(d.join("pre.cpp")).unwrap(), pre);
    let res = build_compile::generated::res::manifest_res();
    python(&format!("import win_manifest; win_manifest.write({:?})", d.join("m.res").display().to_string()));
    assert_eq!(std::fs::read(d.join("m.res")).unwrap(), res);
    let ico = std::fs::read(root.join("builder/setup/longshot.ico")).unwrap();
    let icon = build_compile::generated::res::icon_res(&build_compile::generated::res::ico_images(&ico).unwrap());
    let want = python(&format!(
        "import make_icon; print(make_icon.res_of(make_icon.images_of_ico(open({:?}, 'rb').read())).hex())",
        root.join("builder/setup/longshot.ico").display().to_string()
    ));
    assert_eq!(icon.iter().map(|b| format!("{b:02x}")).collect::<String>(), want);
}
