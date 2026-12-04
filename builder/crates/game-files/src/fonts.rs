//! The menu's fonts the renderer's own process reads at its start (build_core::render_proc::FontSource): the files
//! [`build_core::render_proc::is_font_file`] names, read through the game folder's RomFS index (`longshot_romfs.idx`,
//! in the folder's `data/` when it is an organized game folder, as a built one is). The game is never asked: the
//! renderer's process reads no file the game hands it.

use crate::romfs::{Index, INDEX_FILE};
use std::path::Path;

/// (path in the RomFS, bytes) of every font file the index of `game_dir` holds; none when it has no index.
#[must_use]
pub fn renderer_fonts(game_dir: &Path) -> Vec<(String, Vec<u8>)> {
    let found = [build_core::game_layout::data(game_dir).join(INDEX_FILE), game_dir.join(INDEX_FILE)]
        .into_iter()
        .find_map(|p| Index::open(&p).ok());
    let Some(index) = found else { return Vec::new() };
    let names: Vec<String> = index
        .entries()
        .iter()
        .filter(|e| build_core::render_proc::is_font_file(e.name.trim_start_matches('/')))
        .map(|e| e.name.clone())
        .collect();
    names
        .into_iter()
        .filter_map(|n| index.read(&n).ok().map(|b| (n.trim_start_matches('/').to_owned(), b)))
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::nup::tests::{sample, scratch};
    use crate::nup::Nup;

    /// The renderer's font load (gpu/vk/vk_game_font.h Reader, from vk_ui.cpp tell_fonts and vk_paint.cpp): the paths
    /// it reads, from its source: the dictionary's pack, and each font name with each extension it tries
    fn asked() -> Vec<String> {
        let vk = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../gpu/vk");
        let font = std::fs::read_to_string(vk.join("vk_game_font.h")).unwrap();
        let mut out = Vec::new();
        for lit in font.split("read_file(\"").skip(1) {
            out.push(lit.split('"').next().unwrap().to_owned());
        }
        let exts: Vec<String> = font
            .split('"')
            .filter(|s| s.starts_with(".Nin_Ounce_NVN2.") && s.ends_with(".zs"))
            .map(str::to_owned)
            .collect();
        assert!(!exts.is_empty() && !out.is_empty(), "vk_game_font.h's reads not found");
        for e in &exts {
            out.push(format!("Font2/Scalable/ClarimoUDPE-Regular{e}"));
        }
        out
    }

    #[test]
    fn every_file_the_renderer_s_font_load_reads_is_a_font_file() {
        for rel in asked() {
            assert!(build_core::render_proc::is_font_file(&rel), "{rel} is read by vk_game_font.h but not handed over");
        }
    }

    #[test]
    fn an_organized_game_folder_s_index_gives_the_renderer_its_fonts() {
        let d = scratch("renderer-fonts");
        let mut s = sample();
        for rel in asked() {
            if !s.titles[1].3.iter().any(|f| f.0 == rel) {
                s.titles[1].3.push((rel.clone(), format!("bytes of {rel}").into_bytes(), 0));
            }
        }
        s.titles[1].3.sort_by(|a, b| a.0.cmp(&b.0));   // (a .nup lists its names in order)
        let p = d.join("game.nup");
        std::fs::write(&p, s.build()).unwrap();
        let nup = Nup::open(&p).unwrap();
        let t = nup.pick_title(None).unwrap().clone();
        // (as a built game folder: data/image.bin, the index in data/)
        let game = d.join("game");
        std::fs::create_dir_all(game.join("data")).unwrap();
        std::fs::write(game.join("data/image.bin"), b"x").unwrap();
        crate::romfs::index(&nup, &t, &game.join("data"), &mut |_| {}).unwrap();
        let got = renderer_fonts(&game);
        let names: Vec<&str> = got.iter().map(|(n, _)| n.as_str()).collect();
        for rel in asked() {
            assert!(names.contains(&rel.as_str()), "{rel} not in the renderer's fonts: {names:?}");
        }
        assert!(!names.contains(&"Pack/Other.pack.zs"), "only the fonts: {names:?}");
        let pack = build_core::render_proc::font_pack(&got);
        assert!(pack.windows(18).any(|w| w == b"Pack/ZsDic.pack.zs"), "the pack holds the dictionary's pack");
        std::fs::remove_dir_all(&d).unwrap();
    }
}
