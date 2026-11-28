//! The game's own banner for the launcher's Steam tile: one pinned frame of the game's staff-roll movie, from the
//! player's own dump, with Longshot's mark drawn over its left third at build time.
//!
//! Nothing composed ships. The picture exists only in the player's own game folder (`longshot_hero.png`), made from
//! the player's own romfs and the repository's own glyph master and face; the launcher (LongshotLauncher's
//! `SteamShortcuts.GameHero`) prefers it for the tile's detail-page banner and drops its generated logo capsule beside
//! it, which would otherwise be a second mark over this one. A game without the movie, or a PC without a decoder, gets
//! no banner and the launcher's own stands: nothing here stops or fails a build.
//!
//! The recipe is pinned to the dump it was chosen on (the movie, the frame, the 1920x620 band of the 1920x1080 frame,
//! by eye over the two seconds around it), and every step verifies the shape it was promised before using it.
//!
//! - The frame is decoded whole and the band is cut here, not by ffmpeg's crop filter, which clamps an out-of-bounds
//!   band silently and hands back the wrong rows at the right size.
//! - An existing `longshot_hero.png` is never replaced, whole or broken: the game folder is the player's, and a banner
//!   they put there (or one an earlier build made) is theirs.
//! - The mark is drawn from the files the repository already ships, the start-up screen's glyph master and the
//!   Libertinus face its fallback word is set in. The start-up screen's flourish under the wording is deliberately not
//!   drawn: review had the line out of the banner, and it does not creep back.
//! - The mark's ink is measured as it is laid down and kept above the band Steam paints its Play gradient over.
//!
//! Decoding a frame needs an ffmpeg, and the build's own is the one it uses: `tools.lock`'s `ffmpeg-cli`, unpacked with
//! the builder's other tools at `<root>/tools/ffmpeg-cli`. That is not a courtesy to the player's PC: a Windows PC has
//! no ffmpeg at all and a Steam Deck's is whatever its system image ships that month, so a banner that depended on one
//! would simply never appear for most players. `LONGSHOT_FFMPEG_BIN`, then the PATH, are the developer's fallbacks;
//! without any of the three the step says so and leaves no banner. Nothing is staged to disk between runs: the frame
//! travels ffmpeg to memory to the game folder in one call, so a half-finished banner cannot be mistaken for a whole
//! one.

use crate::font::outline::Outline;
use crate::raster::{Filter, Image};
use crate::romfs::Romfs;
use build_core::report::Reporter;
use build_core::{Error, Result, fsx};
use std::path::{Path, PathBuf};

/// The banner's file in the game folder (the launcher's `SteamShortcuts.HeroFile`).
pub const HERO_FILE: &str = "longshot_hero.png";
/// The hero slot's size (Steam's detail page; `3840x1240` is its 2x).
pub const HERO_W: usize = 1920;
/// See [`HERO_W`].
pub const HERO_H: usize = 620;
/// The size of every frame in this dump's romfs: what the decoder must hand over before the band is cut.
pub const FRAME_W: usize = 1920;
/// See [`FRAME_W`].
pub const FRAME_H: usize = 1080;
/// The most a banner PNG may be (one sits near 1 MB; well over reads as broken output).
pub const MAX_HERO_BYTES: usize = 8 << 20;

/// The glyph master, from the repository's own assets (the picture the start-up screen renders).
const GLYPH_PNG: &str = "assets/longshot.png";
/// The face the start-up screen sets its fallback word in (`gpu/vk/vk_menu.cpp`), from `third_party/`.
const WORD_FONT: &str = "third_party/fonts/libertinus/LibertinusSerif-Semibold.ttf";
/// The word under the glyph.
const WORD: &str = "LONGSHOT";
/// `ui::kBannerInk`'s heading colour on the start-up screen, opaque (`paste_colour` takes a value a channel).
const CREAM: [u8; 4] = [246, 232, 204, 255];
/// `ui::spaced`'s gap as a share of the letter size.
const GAP_RATIO: f64 = 0.14;
/// The master's soft edge: below this alpha it is glow haze, not mark.
const GLYPH_HAZE: u8 = 60;
/// The glyph's tall side in px (the word is [`MARK_EM_RATIO`] of it).
const MARK_GLYPH_H: usize = 251;
/// The word's size against the glyph's height (the start-up screen's proportions).
const MARK_EM_RATIO: f64 = 0.15;
/// The mark block's top left: the left third, its foot inside the band Steam paints clean.
const MARK_X: i64 = 254;
/// See [`MARK_X`].
const MARK_Y: i64 = 180;
/// Below this the detail page's Play gradient starts: the mark must end above it.
const MARK_SAFE_BOTTOM: i64 = 498;
/// The word's top below the glyph, as a share of the word size.
const WORD_GAP_RATIO: f64 = 0.30;

/// A title's banner recipe: its movie (`/`-separated under the romfs), the whole-file frame, the band's top row.
pub type Recipe = (&'static str, u32, i32);

/// The recipes by title id: the movie, the frame and the band the project lead chose by eye on a real dump, frame by
/// frame over the two seconds around it (the pedestal chamber's pull, the sword, Link and Navi inside the band, which
/// runs 120 px above the middle to keep its bottom off the source's lower rows).
pub static RECIPES: [(u64, Recipe); 1] = [(0x0400_4860_24DE_C000, ("Event/Movie/Dm_StaffCredit_0005.webm", 829, 110))];

/// The first recipe whose movie this romfs has: a folder built without its .nup, or a game of several titles, still
/// says which it is by the movies it has.
pub fn recipe_in(romfs: &dyn Romfs) -> Option<Recipe> {
    RECIPES.iter().map(|(_, r)| *r).find(|(movie, _, _)| romfs.has(movie))
}

/// The ffmpeg to decode with: `LONGSHOT_FFMPEG_BIN` when it names a file, else `ffmpeg` on the PATH.
pub fn ffmpeg_bin() -> Option<PathBuf> {
    if let Some(p) = std::env::var_os("LONGSHOT_FFMPEG_BIN") {
        let p = PathBuf::from(p);
        return p.is_file().then_some(p);
    }
    let path = std::env::var_os("PATH")?;
    let name = format!("ffmpeg{}", std::env::consts::EXE_SUFFIX);
    std::env::split_paths(&path).map(|d| d.join(&name)).find(|c| c.is_file())
}

/// The decoder this build decodes the banner's frame with: the builder's own ffmpeg first (`tools.lock`'s
/// `ffmpeg-cli`, unpacked at `<root>/tools/ffmpeg-cli`), then this PC's (`LONGSHOT_FFMPEG_BIN`, else the PATH). The
/// builder's own is first because a player is owed it: a Windows PC has no ffmpeg at all, and a Linux one's is
/// whatever its distribution ships that month.
pub fn decoder(root: &Path) -> Option<PathBuf> {
    let own = root.join("tools/ffmpeg-cli/bin").join(format!("ffmpeg{}", std::env::consts::EXE_SUFFIX));
    if own.is_file() {
        return Some(own);
    }
    ffmpeg_bin()
}

/// The movie's `frame` as its whole [`FRAME_W`] x [`FRAME_H`] the way the display shows it (rgb24), decoded by
/// `ffmpeg`: a movie with fewer frames writes nothing at all, which is said rather than papered over (a stale picture
/// from an older run cannot stand in: nothing is read from disk).
pub fn extract(ffmpeg: &Path, movie: &Path, frame: u32) -> Result<Vec<u8>> {
    let out = std::process::Command::new(ffmpeg)
        .args(["-v", "error", "-nostdin", "-i"])
        .arg(movie)
        .args(["-vf", &format!("select=eq(n\\,{frame})"), "-frames:v", "1", "-pix_fmt", "rgb24", "-f", "rawvideo", "-"])
        .output()
        .map_err(|e| Error::io(ffmpeg, e))?;
    if !out.status.success() {
        let why = String::from_utf8_lossy(&out.stderr);
        return Err(Error::format(
            movie.display().to_string(),
            format!("ffmpeg would not read the movie ({})", why.trim()),
        ));
    }
    let want = FRAME_W * FRAME_H * 3;
    match out.stdout.len() {
        0 => Err(Error::format(
            movie.display().to_string(),
            format!("no frame {frame}: the movie is shorter than the recipe says"),
        )),
        n if n == want => Ok(out.stdout),
        n => Err(Error::format(
            movie.display().to_string(),
            format!("frame {frame} came back {n} bytes, not {FRAME_W}x{FRAME_H} rgb24 ({want})"),
        )),
    }
}

/// The hero band: `top`'s [`HERO_H`] rows of a whole [`FRAME_W`] x [`FRAME_H`] frame, as the RGBA picture the tile
/// slot carries (its alpha all opaque; [`Image`] is grey or RGBA). A frame of any other size, or a band off the
/// frame's ends, is refused rather than clamped.
pub fn cut_band(frame: &Image, top: i32) -> Result<Image> {
    if (frame.width, frame.height) != (FRAME_W, FRAME_H) || frame.channels != 4 {
        return Err(Error::format(
            "the banner",
            format!(
                "the frame is {}x{} of {} channels, not {FRAME_W}x{FRAME_H} of 4",
                frame.width, frame.height, frame.channels
            ),
        ));
    }
    if top < 0 || top as usize + HERO_H > FRAME_H {
        return Err(Error::format(
            "the banner",
            format!("the band's top {top} would run off the {FRAME_H}-tall frame"),
        ));
    }
    Ok(frame.crop(0, i64::from(top), HERO_W as i64, i64::from(top) + HERO_H as i64))
}

/// The mark laid out but not yet drawn: the glyph, the word's letters (each a grey mask where it goes), and the box
/// their ink covers.
struct Mark {
    glyph: Image,
    glyph_at: (i64, i64),
    letters: Vec<(Image, i64, i64)>,
    ink: (i64, i64, i64, i64),
}

/// The mark's layout at the recipe's numbers: the glyph at [`MARK_GLYPH_H`] tall, centred over the word, the word
/// [`MARK_EM_RATIO`] of the glyph with [`GAP_RATIO`]'s spacing, the block pulled up when its ink would cross
/// [`MARK_SAFE_BOTTOM`] (the band Steam paints its Play gradient over). The ink box is measured from what is laid
/// down, not from arithmetic about where a pen should land.
fn mark(glyph_master: &Image, face: &ttf_parser::Face<'_>) -> Result<Mark> {
    let mut master = glyph_master.to_rgba();
    for p in master.data.as_chunks_mut::<4>().0 {
        if p[3] < GLYPH_HAZE {
            p[3] = 0;
        }
    }
    let b = master.bbox().ok_or_else(|| Error::format("the mark", format!("{GLYPH_PNG} has no ink above the haze")))?;
    let master = master.crop(b.0 as i64, b.1 as i64, b.2 as i64, b.3 as i64);
    let gw = (MARK_GLYPH_H as f64 * master.width as f64 / master.height as f64).round().max(1.0) as usize;
    let glyph = master.resize(gw, MARK_GLYPH_H, Filter::Lanczos);

    let em = (MARK_GLYPH_H as f64 * MARK_EM_RATIO).max(8.0).floor();
    let scale = em / f64::from(face.units_per_em());
    let gap = em * GAP_RATIO;
    let mut advances = Vec::with_capacity(WORD.chars().count());
    let mut masks: Vec<Option<(Image, f64, f64)>> = Vec::with_capacity(WORD.chars().count());
    for ch in WORD.chars() {
        let gid =
            face.glyph_index(ch).ok_or_else(|| Error::format("the mark", format!("{WORD_FONT} has no {ch:?}")))?;
        advances.push(f64::from(face.glyph_hor_advance(gid).unwrap_or(0)) * scale);
        let outline = Outline::of(face, gid).transformed(scale, 0.0, 0.0);
        let Some((x0, y0, x1, y1)) = outline.bounds() else {
            masks.push(None); // (no ink: a space, were one ever in the word)
            continue;
        };
        // (a pixel of margin each side: the rasterizer draws only inside its box)
        let (left, top) = (x0 - 1.0, y1 + 1.0);
        let (w, h) = ((x1 - x0).ceil() as usize + 2, (y1 - y0).ceil() as usize + 2);
        masks.push(Some((outline.rasterize(1.0, left, top, w, h), left, top)));
    }
    let word_w: f64 = advances.iter().sum::<f64>() + gap * (WORD.chars().count() as f64 - 1.0);
    let block_w = (gw as f64).max(word_w);
    let glyph_at = (MARK_X + ((block_w - gw as f64) / 2.0).round() as i64, MARK_Y);
    let word_top = MARK_Y + MARK_GLYPH_H as i64 + (em * WORD_GAP_RATIO) as i64;
    let baseline = word_top as f64 + f64::from(face.ascender()) * scale;

    let mut letters = Vec::with_capacity(masks.len());
    let mut pen = MARK_X as f64 + (block_w - word_w) / 2.0;
    for (advance, mask) in advances.iter().zip(masks) {
        if let Some((mask, left, top)) = mask {
            letters.push((mask, (pen + left).round() as i64, (baseline - top).round() as i64));
        }
        pen += advance + gap;
    }

    // (the ink's own box: the glyph's ink and every letter's, where they were put)
    let mut ink: Option<(i64, i64, i64, i64)> = None;
    if let Some((x0, y0, x1, y1)) = glyph.bbox() {
        ink = Some((glyph_at.0 + x0 as i64, glyph_at.1 + y0 as i64, glyph_at.0 + x1 as i64, glyph_at.1 + y1 as i64));
    }
    for (mask, x, y) in &letters {
        if let Some((x0, y0, x1, y1)) = mask.bbox() {
            let b = (x + x0 as i64, y + y0 as i64, x + x1 as i64, y + y1 as i64);
            ink = Some(match ink {
                None => b,
                Some((ax0, ay0, ax1, ay1)) => (ax0.min(b.0), ay0.min(b.1), ax1.max(b.2), ay1.max(b.3)),
            });
        }
    }
    let mut ink = ink.ok_or_else(|| Error::format("the mark", "nothing of the mark has ink"))?;
    if ink.3 > MARK_SAFE_BOTTOM {
        let dy = ink.3 - MARK_SAFE_BOTTOM;
        ink = (ink.0, ink.1 - dy, ink.2, ink.3 - dy);
        return Ok(Mark {
            glyph_at: (glyph_at.0, glyph_at.1 - dy),
            letters: letters.into_iter().map(|(m, x, y)| (m, x, y - dy)).collect(),
            ink,
            glyph,
        });
    }
    Ok(Mark { glyph, glyph_at, letters, ink })
}

impl Mark {
    /// The mark drawn onto the hero: the glyph blended in by its own alpha, the word's letters by their coverage.
    fn draw(&self, hero: &mut Image) {
        debug_assert!(
            self.ink.0 >= 0 && self.ink.1 >= 0 && self.ink.2 <= hero.width as i64 && self.ink.3 <= hero.height as i64,
            "the mark's ink box, {:?}, is inside the hero",
            self.ink
        );
        hero.paste(&self.glyph, &self.glyph.channel(3), self.glyph_at.0, self.glyph_at.1);
        for (mask, x, y) in &self.letters {
            hero.paste_colour(&CREAM, mask, *x, *y);
        }
    }
}

/// A file's bytes, its path in the error when it cannot be read.
fn read_bytes(path: &Path) -> Result<Vec<u8>> {
    std::fs::read(path).map_err(|e| Error::io(path, e))
}

/// A whole banner PNG of the hero's exact size (the launcher's `SteamShortcuts.GameHero` reads no less).
pub fn whole_hero(bytes: &[u8]) -> bool {
    bytes.len() <= MAX_HERO_BYTES && Image::from_png(bytes, 4, "a banner").is_ok_and(|im| im.size() == (HERO_W, HERO_H))
}

/// A file removed when it goes out of scope (the movie a decode was handed, never left behind).
struct TempFile(PathBuf);

impl Drop for TempFile {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.0);
    }
}

/// `game`'s [`HERO_FILE`], made from the romfs at `root`'s glyph master and face: whether the game folder has a whole
/// banner after this (made now, or already there). `ffmpeg` is the decoder to use ([`decoder`]'s); `None` says this
/// PC has none, which leaves the launcher's own banner standing with a line saying so. Every other fault ends the
/// step with no banner and no half one: nothing is ever staged beside the destination, and no file at that name is
/// ever replaced, whole or broken.
pub fn make(
    romfs: &dyn Romfs,
    game: &Path,
    root: &Path,
    work: &Path,
    ffmpeg: Option<&Path>,
    r: &Reporter,
) -> Result<bool> {
    let dst = game.join(HERO_FILE);
    match std::fs::read(&dst) {
        Ok(b) if whole_hero(&b) => return Ok(true), // (the recipe the player's or an earlier build's banner stands)
        Ok(_) => {
            r.log(format!(
                "a {HERO_FILE} is already in the game folder and is not a whole {HERO_W}x{HERO_H} banner: left exactly as it is, the tile keeps the launcher's own"
            ));
            return Ok(false);
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
        Err(e) => return Err(Error::io(&dst, e)),
    }
    let Some((movie, frame, top)) = recipe_in(romfs) else {
        r.log("no banner recipe for this game's movies: the tile keeps the launcher's own banner");
        return Ok(false);
    };
    let Some(ffmpeg) = ffmpeg else {
        r.log(format!(
            "no ffmpeg to decode the banner's frame with (the builder's own tools/ffmpeg-cli, LONGSHOT_FFMPEG_BIN, or ffmpeg on the PATH): {HERO_FILE} is not made, the tile keeps the launcher's own banner"
        ));
        return Ok(false);
    };
    let glyph = read_bytes(&root.join(GLYPH_PNG))?;
    let glyph = crate::icon::decode(&glyph, GLYPH_PNG)?;
    let font = read_bytes(&root.join(WORD_FONT))?;
    let face = ttf_parser::Face::parse(&font, 0)
        .map_err(|e| Error::format(WORD_FONT, format!("not a face this reads ({e})")))?;

    // (the movie out of the .nup beside the decode, removed however this step ends)
    std::fs::create_dir_all(work).map_err(|e| Error::io(work, e))?;
    let movie_at = TempFile(work.join("hero-movie.webm"));
    std::fs::write(&movie_at.0, romfs.read(movie)?).map_err(|e| Error::io(&movie_at.0, e))?;

    let raw = extract(ffmpeg, &movie_at.0, frame)?;
    let mut still = Image::new(FRAME_W, FRAME_H, 4, &[0, 0, 0, 255]);
    for (px, rgb) in still.data.as_chunks_mut::<4>().0.iter_mut().zip(raw.as_chunks::<3>().0) {
        px[..3].copy_from_slice(rgb);
    }
    let mut hero = cut_band(&still, top)?;
    mark(&glyph, &face)?.draw(&mut hero);
    if hero.size() != (HERO_W, HERO_H) {
        return Err(Error::format("the banner", format!("the hero came out {}x{}", hero.width, hero.height)));
    }
    let png = hero.png();
    if png.len() > MAX_HERO_BYTES {
        return Err(Error::format(
            "the banner",
            format!("the banner is {} bytes, more than {MAX_HERO_BYTES}: left unmade", png.len()),
        ));
    }
    fsx::write_if_changed(&dst, &png)?;
    r.log(format!(
        "the banner: {HERO_FILE}, from {movie}'s frame {frame}, with Longshot's mark drawn from the repository's own glyph and face"
    ));
    Ok(true)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::romfs::Folder;

    fn scratch(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("build-assets-hero-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    /// The repository the tests stand in: its glyph master and face are the real ones (they are what ships).
    fn root() -> PathBuf {
        Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..")
    }

    fn reporter() -> Reporter {
        Reporter::to(build_core::report::Format::Text, Box::new(Vec::new()))
    }

    fn glyph() -> Image {
        let bytes = std::fs::read(root().join(GLYPH_PNG)).unwrap();
        crate::icon::decode(&bytes, GLYPH_PNG).unwrap()
    }

    #[test]
    fn a_recipe_is_found_by_the_movie_the_romfs_has() {
        let d = scratch("recipe");
        let romfs = Folder::new(&d).unwrap();
        assert!(recipe_in(&romfs).is_none(), "an empty romfs has no recipe");
        let (movie_name, _, _) = RECIPES[0].1;
        let movie = d.join(movie_name);
        std::fs::create_dir_all(movie.parent().unwrap()).unwrap();
        std::fs::write(&movie, b"stand-in").unwrap();
        assert_eq!(recipe_in(&Folder::new(&d).unwrap()), Some(RECIPES[0].1));
    }

    #[test]
    fn the_band_is_cut_from_a_whole_frame_and_any_other_shape_is_refused() {
        let mut frame = Image::rgba(FRAME_W, FRAME_H);
        for y in 0..FRAME_H {
            for x in 0..FRAME_W {
                let p = frame.px_mut(x, y);
                p.copy_from_slice(&[(y >> 4) as u8, (x >> 3) as u8, 7, 255]);
            }
        }
        let band = cut_band(&frame, 110).unwrap();
        assert_eq!(band.size(), (HERO_W, HERO_H));
        assert_eq!(band.channels, 4);
        assert_eq!(band.px(5, 0)[0], (110 >> 4) as u8, "the band's first row is the frame's row 110");
        assert_eq!(band.px(5, HERO_H - 1)[0], ((110 + HERO_H - 1) >> 4) as u8);
        assert!(cut_band(&Image::rgba(1920, 720), 0).is_err(), "not the movie's frame");
        assert!(cut_band(&frame, -1).is_err(), "a band off the top");
        assert!(cut_band(&frame, (FRAME_H - HERO_H + 1) as i32).is_err(), "a band off the foot");
    }

    #[test]
    fn the_mark_is_glyph_over_word_with_nothing_hanging_under_it() {
        // (the review asked the gold rule out from under the wording: the mark's ink must stop at the word's own
        //  box, where the rule's line, curls and diamond all hung. A flat hero, the real master and face)
        let font = std::fs::read(root().join(WORD_FONT)).unwrap();
        let face = ttf_parser::Face::parse(&font, 0).unwrap();
        let mark = mark(&glyph(), &face).unwrap();
        let (x0, _, x1, y1) = mark.ink;
        assert!(x0 >= MARK_X && x1 <= HERO_W as i64 / 2, "the mark stays in the left half");
        assert!(y1 <= MARK_SAFE_BOTTOM, "the ink's foot stays inside the band Steam paints clean");
        let word_top = MARK_Y + MARK_GLYPH_H as i64 + (mark_word_em() * WORD_GAP_RATIO) as i64;
        let word_bottom = word_top + (f64::from(face.ascender()) - f64::from(face.descender())) as i64;
        assert!(y1 <= word_bottom + 2, "nothing of the mark hangs under the word: the rule lived there");

        let mut hero = Image::new(HERO_W, HERO_H, 4, &[128, 128, 128, 255]);
        mark.draw(&mut hero);
        assert_eq!(hero.size(), (HERO_W, HERO_H));
        let (mut cream, mut blended) = (0, 0);
        for y in 0..HERO_H {
            for x in 0..HERO_W {
                let p = hero.px(x, y);
                if p == CREAM {
                    cream += 1;
                } else if p != [128, 128, 128, 255] {
                    blended += 1;
                }
            }
        }
        assert!(cream > 300, "the word's strokes are their cream");
        assert!(blended > 300, "the glyph's and the letters' edges blend into the still, not replace it");
        let below = (y1 + 3) as usize;
        for y in below..HERO_H {
            for x in 0..HERO_W {
                assert_eq!(hero.px(x, y), &[128, 128, 128, 255], "the still under the mark's foot is untouched");
            }
        }
    }

    fn mark_word_em() -> f64 {
        (MARK_GLYPH_H as f64 * MARK_EM_RATIO).max(8.0).floor()
    }

    #[test]
    fn the_builders_own_ffmpeg_comes_first() {
        // (a player's Windows PC has no ffmpeg, and a Linux one's is its distribution's: the build decodes with the
        //  tool tools.lock pins when it is unpacked, and only then with this PC's)
        let d = scratch("decoder");
        let own = d.join("tools/ffmpeg-cli/bin").join(format!("ffmpeg{}", std::env::consts::EXE_SUFFIX));
        std::fs::create_dir_all(own.parent().unwrap()).unwrap();
        std::fs::write(&own, b"stand-in for the program").unwrap();
        assert_eq!(decoder(&d), Some(own), "the builder's own tool, unpacked where tools.lock puts it");
    }

    #[test]
    fn an_existing_file_at_the_banners_name_is_never_replaced() {
        let d = scratch("never");
        let romfs = Folder::new(&d).unwrap();
        let work = d.join("work");
        std::fs::create_dir_all(&work).unwrap();
        let dst = d.join(HERO_FILE);
        let whole = Image::new(HERO_W, HERO_H, 4, &[9, 9, 9, 255]).png();
        std::fs::write(&dst, &whole).unwrap();
        assert!(make(&romfs, &d, &root(), &work, None, &reporter()).unwrap(), "a whole banner already there is one");
        assert_eq!(std::fs::read(&dst).unwrap(), whole, "and it is exactly as it was");

        std::fs::write(&dst, b"my own banner, thanks").unwrap();
        assert!(!make(&romfs, &d, &root(), &work, None, &reporter()).unwrap());
        assert_eq!(std::fs::read(&dst).unwrap(), b"my own banner, thanks", "the player's bytes stay theirs");
    }

    #[test]
    fn no_decoder_makes_no_banner_and_no_fault() {
        let d = scratch("nodecoder");
        let (movie_name, _, _) = RECIPES[0].1;
        let movie = d.join(movie_name);
        std::fs::create_dir_all(movie.parent().unwrap()).unwrap();
        std::fs::write(&movie, b"stand-in").unwrap();
        let work = d.join("work");
        std::fs::create_dir_all(&work).unwrap();
        assert!(!make(&Folder::new(&d).unwrap(), &d, &root(), &work, None, &reporter()).unwrap());
        assert!(!d.join(HERO_FILE).exists(), "nothing is written without a decoder");
    }

    #[test]
    fn a_frame_past_the_movies_end_is_no_banner() {
        // (ffmpeg writes nothing for a number past the end and exits 0: the output is empty, which is said)
        let Some(ffmpeg) = ffmpeg_bin() else { return };
        let d = scratch("short");
        let movie = d.join("short.webm");
        let made = std::process::Command::new(&ffmpeg)
            .args(["-v", "error", "-f", "lavfi", "-i", "color=red:size=1920x1080:rate=10:duration=1"])
            .args(["-c:v", "libx264", "-preset", "ultrafast", "-vf", "format=yuv420p", "-f", "matroska"])
            .arg(&movie)
            .status();
        let Ok(made) = made else { return };
        if !made.success() {
            return; // (no encoder in this ffmpeg: nothing to test with)
        }
        let err = extract(&ffmpeg, &movie, 829).unwrap_err();
        assert!(format!("{err}").contains("no frame 829"), "the reason names the frame: {err}");
        let raw = extract(&ffmpeg, &movie, 3).unwrap();
        assert_eq!(raw.len(), FRAME_W * FRAME_H * 3, "a frame inside the movie is the whole frame, rgb24");
        assert!(raw.iter().any(|&b| b != 0), "and it is the movie's picture, not blank");
    }

    #[test]
    fn the_dump_on_this_pc_makes_the_banner() {
        // (the check that needs the game: `LONGSHOT_HERO_ROMFS` names a real dump's romfs folder. CI has no dump, so
        //  it returns; this PC runs it by hand, the same step the builder runs at the finish)
        let Some(romfs_dir) = std::env::var_os("LONGSHOT_HERO_ROMFS") else { return };
        let Some(ffmpeg) = ffmpeg_bin() else { return };
        let romfs = Folder::new(Path::new(&romfs_dir)).unwrap();
        let d = scratch("dump");
        let work = d.join("work");
        std::fs::create_dir_all(&work).unwrap();
        assert!(make(&romfs, &d, &root(), &work, Some(&ffmpeg), &reporter()).unwrap());
        let bytes = std::fs::read(d.join(HERO_FILE)).unwrap();
        assert!(whole_hero(&bytes), "the banner is a whole {HERO_W}x{HERO_H} PNG");
        let im = Image::from_png(&bytes, 4, "the banner").unwrap();
        let mark =
            mark(&glyph(), &ttf_parser::Face::parse(&std::fs::read(root().join(WORD_FONT)).unwrap(), 0).unwrap())
                .unwrap();
        let (_, _, x1, y1) = mark.ink;
        assert!(x1 <= HERO_W as i64 / 2 && y1 <= MARK_SAFE_BOTTOM, "the mark sits where it was laid out");
        let cream =
            (0..HERO_H).flat_map(|y| (0..HERO_W).map(move |x| (x, y))).filter(|&(x, y)| im.px(x, y) == CREAM).count();
        assert!(cream > 300, "the word is drawn on the player's own still ({cream} of its pixels)");
    }
}
