//! Where the banner is published, at the driver's own end: the game folder the launcher reads, never the finish's
//! staging folder, and a banner already there is never touched.

use build_assets::raster::Image;
use build_core::report::{Format, Reporter};
use build_driver::assets::FinishAssets;
use build_driver::stages::{AssetPlaces, Assets};
use std::path::{Path, PathBuf};

fn scratch(name: &str) -> PathBuf {
    let d = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("banner-{name}"));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    d
}

fn reporter() -> Reporter {
    Reporter::to(Format::Text, Box::new(Vec::new()))
}

/// The game folder and the finish's staging folder, the romfs holding the movie the recipe names.
fn places<'a>(out: &'a Path, into: &'a Path, work: &'a Path, root: &'a Path) -> AssetPlaces<'a> {
    AssetPlaces { out, into, work, root, jobs: 1 }
}

#[test]
fn the_banner_is_published_in_the_game_folder_and_never_in_the_staging_one() {
    let d = scratch("where");
    let out = d.join("game");
    let into = d.join("finish");
    let work = d.join("work");
    std::fs::create_dir_all(out.join("romfs/Event/Movie")).unwrap();
    std::fs::create_dir_all(&into).unwrap();
    std::fs::create_dir_all(&work).unwrap();
    // (a WebM of VP9 for the recipe's movie; four 64x64 frames, enough to say where a whole banner would have gone)
    let movie =
        std::fs::read(Path::new(env!("CARGO_MANIFEST_DIR")).join("../build-assets/tests/fixtures/vp9-4.webm")).unwrap();
    std::fs::write(out.join("romfs/Event/Movie/Dm_StaffCredit_0005.webm"), &movie).unwrap();
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..");

    // a whole banner already in the game folder: it is the player's, and the step must leave it exactly as it is
    // (the old fault read the staging folder, so this would try to decode and fail on the 64x64 frames)
    let whole = Image::new(1920, 620, 4, &[7, 7, 7, 255]).png();
    std::fs::write(out.join("longshot_hero.png"), &whole).unwrap();
    FinishAssets.game_banner(&places(&out, &into, &work, &root), &reporter()).unwrap();
    assert_eq!(std::fs::read(out.join("longshot_hero.png")).unwrap(), whole, "the player's banner is untouched");
    assert!(!into.join("longshot_hero.png").exists(), "and the staging folder never holds one");

    // without one, the step reads the movie out of the game folder's romfs (it is not in the staging folder, so a
    // step that looked there would find no movie and say so instead of failing) and fails on the short fixture, and
    // still publishes nothing anywhere: no half banner is staged
    std::fs::remove_file(out.join("longshot_hero.png")).unwrap();
    let err = FinishAssets.game_banner(&places(&out, &into, &work, &root), &reporter()).unwrap_err();
    assert!(format!("{err}").contains("no frame 829"), "the fault names the frame: {err}");
    assert!(!out.join("longshot_hero.png").exists() && !into.join("longshot_hero.png").exists());
}
