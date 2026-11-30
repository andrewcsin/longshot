//! The plan gather makes for a command, its folders made in the temporary folder (a command made, never started).

use super::*;
use crate::sandbox_windows::{Access, same};

/// A game folder of its own under the temporary folder, and its command (the environment's diagnostic switches
/// cleared: the test's own decide).
fn game(name: &str) -> (PathBuf, std::process::Command) {
    let d = std::env::temp_dir().join(format!("ls-diag-{name}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(d.join("game")).unwrap();
    let mut cmd = std::process::Command::new(d.join("game").join("longshot-game.exe"));
    cmd.current_dir(d.join("game"));
    for n in DIAGNOSTIC_DIRS_TEST {
        cmd.env_remove(n);
    }
    cmd.env_remove("HOS_ENV_FILE").env_remove("LONGSHOT_PROFILE");
    (d, cmd)
}

const DIAGNOSTIC_DIRS_TEST: [&str; 5] =
    ["RX_VK_SHOTS", "HOS_PROFILE_DIR", "HOS_SHADER_DUMP", "RX_VK_DUMP", "RX_VK_HANG_DUMP"];

fn written(plan: &Plan, dir: &Path) -> bool {
    let dir = dir.to_string_lossy();
    plan.roots.iter().any(|(a, p, _)| *a == Access::Write && same(p, &dir))
}

/// A diagnostic switch's folder set in the real environment is written, as on Linux (the renderer's shots, the
/// profiler's runs, the dumps); one at or above the player's own folders, a drive's root, or one a file of switches
/// names is not.
#[test]
fn a_diagnostic_folder_the_environment_names_is_written_and_no_wider_one() {
    for n in DIAGNOSTIC_DIRS_TEST {
        let (d, mut cmd) = game(&n.to_ascii_lowercase());
        let dir = d.join("out").join(n.to_ascii_lowercase());
        cmd.env(n, &dir);
        let plan = plan_for(&cmd).unwrap();
        assert!(written(&plan, &dir), "{n}={}: {:?}", dir.display(), plan.roots);
        let _ = std::fs::remove_dir_all(&d);
    }
    // (never the player's own folder, nor a drive's root)
    let (d, mut cmd) = game("wide");
    let profile = std::env::var("USERPROFILE").unwrap();
    for wide in [profile.as_str(), "C:\\"] {
        cmd.env("RX_VK_SHOTS", wide);
        let plan = plan_for(&cmd).unwrap();
        let named =
            plan.roots.iter().any(|(_, p, _)| same(p, wide)) || plan.grants.iter().any(|(_, _, p)| same(p, wide));
        assert!(!named, "{wide}: {:?} {:?}", plan.roots, plan.grants);
    }
    // (nor from a file of switches, which a confined run may be able to write)
    let file = d.join("switches.txt");
    let named = d.join("from-a-file");
    std::fs::write(&file, format!("RX_VK_SHOTS={}\n", named.display())).unwrap();
    cmd.env_remove("RX_VK_SHOTS").env("HOS_ENV_FILE", &file);
    let plan = plan_for(&cmd).unwrap();
    assert!(!written(&plan, &named), "{:?}", plan.roots);
    let _ = std::fs::remove_dir_all(&d);
}
