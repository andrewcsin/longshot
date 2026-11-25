//! `mod sites port [folder] --to IMAGE [--from IMAGE] [--write] [--json]`: an unsafe mod's own hook sites
//! (`sites.toml`, the unsafe tier: assets/modding/docs/unsafe.md) found again in another game build. The port of the
//! old `nx2/mod_sites_port.py`, on the builder's own crates: the table is read by `sites::modsites::parse_mod_table`
//! (the reader the build uses, so a table this reads is one the build takes), and each site is looked for in main's
//! code as the lift looks for it ([`find`]), so a site this finds is one the build will find.
//!
//! IMAGE is what a lift made of a build on this PC from the player's own dump: a folder with `image.json` and
//! `image.bin`, or a lift's work folder (`<work>/sa/image`). Nothing is sent anywhere; only what the table already
//! holds (names, an offset, masked words) and words of the player's own build in a suggestion are printed or written.
//!
//! Each site of the mod's own (a row that names one of the game's sites is the game's table's to find) is:
//!
//! - found: its signature is in the `--to` build's code once (or its `builds` names the place among several) and its
//!   guards hold: the function's name there, which `--write` puts into the site's `builds`;
//! - for a person: not there, or there several times. With `--from` (the image of a build the site is known in), a
//!   longer signature is offered when one finds it once: the site's words, then the words after them in that build, up
//!   to [`sites::MAX_WORDS`].
//!
//! The result (`--output json`, and `--json`'s text): `{"build", "sites": [{"name", "ok", "function", "why",
//! "suggest": {"signature", "function"} | null}]}`. The command fails when a site is not found.

use std::collections::BTreeMap;
use std::ffi::OsString;
use std::path::Path;

use serde_json::{Value, json};
use sites::modsites::{self, ModSite};
use sites::{MAX_WORDS, MaskedWord, Signature, Site, Space};

use crate::args::Args;
use crate::cx::{BuilderCx, OutputMode};
use crate::error::{Error, Result};
use crate::moddir;
use crate::out::Out;

/// Runs `mod sites <subcommand>`.
pub(crate) fn run(args: &[OsString], _cx: &BuilderCx<'_>, out: &mut Out) -> Result<()> {
    let a = Args::parse("sites", args, &["--write", "--json"], &["--to", "--from"])?;
    match a.plain.first().map(String::as_str) {
        Some("port") => {}
        other => {
            return Err(Error::Usage(format!(
                "mod sites: the one subcommand is port{}",
                other.map(|o| format!(", not {o}")).unwrap_or_default()
            )));
        }
    }
    let rest = a.at_most("sites port", 2)?;
    let dir = moddir::folder(rest.get(1..).unwrap_or_default());
    let to = a.value("--to").ok_or_else(|| {
        Error::Usage(
            "mod sites port: --to IMAGE names the build to port to: the image a lift made of it (<work>/sa/image, or \
             the work folder)"
                .into(),
        )
    })?;
    let table = dir.join(modsites::TABLE);
    let text = match std::fs::read_to_string(&table) {
        Ok(t) => t,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            return Err(Error::Failed(format!(
                "{} has no {}: only an unsafe mod has sites of its own",
                dir.display(),
                modsites::TABLE
            )));
        }
        Err(e) => return Err(Error::io(&table, e)),
    };
    let rows =
        modsites::parse_mod_table(&text, &table.display().to_string()).map_err(|e| Error::Failed(e.to_string()))?;
    let new = Build::load(Path::new(to))?;
    let old = a.value("--from").map(|f| Build::load(Path::new(f))).transpose()?;
    let new_space = new.space()?;
    let old_space = old.as_ref().map(Build::space).transpose()?;
    let results =
        port(&rows, (&new_space, new.id.as_str()), old_space.as_ref().zip(old.as_ref().map(|o| o.id.as_str())));
    let doc = json!({"build": new.id, "sites": results.iter().map(Ported::json).collect::<Vec<_>>()});
    if a.has("--json") && out.mode() == OutputMode::Text {
        out.line(serde_json::to_string_pretty(&doc).unwrap_or_default());
    } else {
        out.line(format!(
            "sites port: {} site(s) of {} in build {}",
            results.len(),
            table.display(),
            if new.id.is_empty() { "(no build id)" } else { &new.id }
        ));
        for r in &results {
            match &r.found {
                Ok(f) => out.line(format!("  found  {}: {f}", r.name)),
                Err(why) => {
                    out.line(format!("  needs a person  {}: {why}", r.name));
                    if let Some((sig, f)) = &r.suggest {
                        out.line(format!("    a longer signature finds it once ({f}): signature = \"{sig}\""));
                    }
                }
            }
        }
    }
    if a.has("--write") {
        write(&table, &text, &results, &new.id, out)?;
    }
    out.result(doc);
    let missing = results.iter().filter(|r| r.found.is_err()).count();
    if missing > 0 {
        return Err(Error::Failed(format!("{missing} site(s) not found in build {}: each needs a person", new.id)));
    }
    Ok(())
}

/// A build's image, as a lift wrote it.
struct Build {
    image: image::Image,
    /// main's build id, lower case (as the lift reads it).
    id: String,
}

impl Build {
    /// The image at `path`: the folder itself, or `<path>/sa/image` of a lift's work folder.
    fn load(path: &Path) -> Result<Build> {
        let dir = [path.to_path_buf(), path.join("sa").join("image")]
            .into_iter()
            .find(|d| d.join("image.json").is_file() && d.join("image.bin").is_file())
            .ok_or_else(|| {
                Error::Failed(format!(
                    "{}: no image here (image.json and image.bin of a lift: <work>/sa/image)",
                    path.display()
                ))
            })?;
        let image = image::Image::load(&dir)
            .map_err(|e| Error::Failed(format!("{}: not an image this can read ({e})", dir.display())))?;
        let id = image.module("main").map(|m| m.build_id.to_ascii_lowercase()).unwrap_or_default();
        Ok(Build { image, id })
    }

    fn space(&self) -> Result<Space<'_>> {
        Space::of(&self.image, "main").ok_or_else(|| Error::Failed("the image has no main module with code".into()))
    }
}

/// What became of one site.
#[derive(Debug, Clone, PartialEq, Eq)]
struct Ported {
    name: String,
    /// The function it is in (`f_<address>`), or why it was not found.
    found: std::result::Result<String, String>,
    /// A longer signature that finds it once, and the function it finds.
    suggest: Option<(String, String)>,
}

impl Ported {
    fn json(&self) -> Value {
        json!({
            "name": self.name,
            "ok": self.found.is_ok(),
            "function": self.found.as_ref().ok(),
            "why": self.found.as_ref().err().map_or("", String::as_str),
            "suggest": self.suggest.as_ref().map(|(s, f)| json!({"signature": s, "function": f})),
        })
    }
}

fn function(entry: u64) -> String {
    format!("f_{entry:08x}")
}

/// Where `site` is in `space` (build `build`): its signature's address and its function's entry, or why not. The
/// lift's own search (`sites::modsites`'s `find_one`, which is private to the lift's key: changing that crate makes
/// every player's next build lift again), step for step: the signature found once, or the place its `builds` names
/// for this build among several, then its guards checked.
fn find(
    site: &Site,
    builds: &BTreeMap<String, u64>,
    space: &Space<'_>,
    build: &str,
) -> std::result::Result<(u64, u64), String> {
    let c = site.code().ok_or("not a site in the code")?;
    let sig = c.signature.as_ref().ok_or("no signature")?;
    let hits = sig.find(&space.code, space.base, 8);
    let named = builds.get(build).map(|&f| f.wrapping_add_signed(c.signature_offset));
    let at = match (&hits[..], named) {
        ([hit], None) => *hit,
        ([hit], Some(want)) if *hit == want => *hit,
        (_, Some(want)) if hits.contains(&want) => want,
        ([hit], Some(_)) => {
            return Err(format!(
                "its signature finds {}, its builds name {} for this build",
                function(hit.wrapping_sub_signed(c.signature_offset)),
                function(builds.get(build).copied().unwrap_or_default())
            ));
        }
        ([], _) => return Err("its signature is not in this build's code".into()),
        (_, _) => {
            return Err(format!(
                "its signature is in this build's code {}{} times ({})",
                if hits.len() >= 8 { "at least " } else { "" },
                hits.len(),
                hits.iter()
                    .take(4)
                    .map(|h| function(h.wrapping_sub_signed(c.signature_offset)))
                    .collect::<Vec<_>>()
                    .join(", ")
            ));
        }
    };
    let entry = at.wrapping_sub_signed(c.signature_offset);
    let differs = c
        .guards
        .iter()
        .find(|g| !space.index(entry.wrapping_add(g.offset)).is_some_and(|i| g.signature.matches_at(&space.code, i)));
    if let Some(g) = differs {
        return Err(format!("found at {}, but its guard at +{:#x} of the function differs", function(entry), g.offset));
    }
    Ok((at, entry))
}

/// A signature's text from its words (the format's: `value/mask` where a nibble mask cannot say it).
fn text_of(words: &[MaskedWord]) -> String {
    words
        .iter()
        .map(|w| if w.is_whole() { format!("{:08x}", w.value) } else { format!("{:08x}/{:08x}", w.value, w.mask) })
        .collect::<Vec<_>>()
        .join(" ")
}

/// A signature that finds the site once in `new`: its own words, then the words after them in `old` (where its
/// signature is at `at_old`), whole, up to [`MAX_WORDS`]; `None` when none does.
fn longer(sig: &Signature, at_old: u64, old: &Space<'_>, new: &Space<'_>) -> Option<(Signature, u64)> {
    let mut words = sig.words().to_vec();
    let mut i = old.index(at_old)?.checked_add(words.len())?;
    while words.len() < MAX_WORDS {
        let &w = old.code.get(i)?;
        words.push(MaskedWord { value: w, mask: u32::MAX });
        i += 1;
        let s = Signature::parse(&text_of(&words)).ok()?;
        match s.find(&new.code, new.base, 2)[..] {
            [hit] => return Some((s, hit)),
            [] => return None,
            _ => {}
        }
    }
    None
}

/// Each of the mod's own sites looked for in `new` (its space and build id); with `old`, a longer signature offered
/// for each not found there that `old` has.
fn port(rows: &[ModSite], new: (&Space<'_>, &str), old: Option<(&Space<'_>, &str)>) -> Vec<Ported> {
    let mut out = Vec::new();
    for row in rows {
        let ModSite::Own { site, builds } = row else { continue };
        let found = find(site, builds, new.0, new.1);
        let mut r = Ported { name: site.name.clone(), found: found.map(|(_, e)| function(e)), suggest: None };
        if let (Err(why), Some((space, id))) = (&mut r.found, old) {
            match find(site, builds, space, id) {
                Err(old_why) => {
                    why.push_str(&format!(
                        "; and in the --from build ({}) too: {old_why}",
                        if id.is_empty() { "?" } else { id }
                    ));
                }
                Ok((at_old, _)) => {
                    let code = site.code();
                    if let Some(c) = code
                        && let Some(sig) = &c.signature
                        && let Some((s, hit)) = longer(sig, at_old, space, new.0)
                    {
                        r.suggest = Some((s.to_string(), function(hit.wrapping_sub_signed(c.signature_offset))));
                    }
                }
            }
        }
        out.push(r);
    }
    out
}

/// Whether `id` is a build id a table's `builds` takes: 40 lower-case hex digits.
fn is_build(id: &str) -> bool {
    id.len() == 40 && id.bytes().all(|c| c.is_ascii_digit() || (b'a'..=b'f').contains(&c))
}

/// `--write`: each found site's `builds` given `build`, `table` written again when that changed it.
fn write(table: &Path, text: &str, results: &[Ported], build: &str, out: &mut Out) -> Result<()> {
    if !is_build(build) {
        return Err(Error::Failed("the --to image has no build id a table takes: nothing written".into()));
    }
    let found: BTreeMap<&str, &str> =
        results.iter().filter_map(|r| Some((r.name.as_str(), r.found.as_deref().ok()?))).collect();
    let (new, left) = write_builds(text, &found, build);
    if new != text {
        super::pack::write_whole(table, new.as_bytes())?;
        out.line(format!("sites port: {}: builds has {build} for each site found", table.display()));
    }
    for name in left {
        out.line(format!("sites port: {name}: its builds is not an inline table: add {build} = \"...\" by hand"));
    }
    Ok(())
}

/// A line's `key = ` start: the rest after the `=`, `None` when the line is not that key's.
fn key_line<'l>(line: &'l str, key: &str) -> Option<&'l str> {
    line.strip_prefix(key)?.trim_start().strip_prefix('=')
}

/// The table's text with each found site's `builds` (an inline table on its own line) holding `build`, added after
/// its `signature` line when it has none: the text, and the sites whose `builds` is written another way (by hand).
fn write_builds(text: &str, found: &BTreeMap<&str, &str>, build: &str) -> (String, Vec<String>) {
    let mut blocks: Vec<String> = Vec::new();
    for line in text.split_inclusive('\n') {
        match blocks.last_mut() {
            Some(b) if !line.starts_with("[[site]]") => b.push_str(line),
            _ => blocks.push(line.to_owned()),
        }
    }
    let mut left = Vec::new();
    for b in &mut blocks {
        let name = b.lines().find_map(|l| {
            let v = key_line(l, "name")?.trim();
            v.strip_prefix('"')?.split('"').next().filter(|n| !n.is_empty())
        });
        let Some((name, f)) = name.and_then(|n| found.get_key_value(n)).map(|(n, f)| ((*n).to_owned(), *f)) else {
            continue;
        };
        let entry = format!("{build} = \"{f}\"");
        match edit_block(b, build, f, &entry) {
            Some(new) => *b = new,
            None => left.push(name),
        }
    }
    (blocks.concat(), left)
}

/// One site's block with `build` in its `builds`, `None` when its `builds` is not an inline table on one line.
fn edit_block(b: &str, build: &str, f: &str, entry: &str) -> Option<String> {
    let mut out = String::with_capacity(b.len() + entry.len() + 16);
    let mut done = false;
    let has_builds = b.lines().any(|l| l.starts_with("[site.builds]") || key_line(l, "builds").is_some());
    for line in b.split_inclusive('\n') {
        if done {
            out.push_str(line);
            continue;
        }
        if let Some(rest) = key_line(line, "builds") {
            let open = line.len() - rest.len() + rest.find('{')?;
            let close = open + line[open..].find('}')?;
            let inner = &line[open + 1..close];
            let inner = match set_build(inner, build, f) {
                Some(i) => i,
                None if inner.trim().is_empty() => format!(" {entry} "),
                None => format!(" {}, {entry} ", inner.trim()),
            };
            out.push_str(&line[..=open]);
            out.push_str(&inner);
            out.push_str(&line[close..]);
            done = true;
        } else if !has_builds && key_line(line, "signature").is_some() {
            let (body, nl) = line.strip_suffix('\n').map_or((line, ""), |b| (b, "\n"));
            out.push_str(body);
            out.push_str(&format!("\nbuilds = {{ {entry} }}{nl}"));
            done = true;
        } else {
            out.push_str(line);
        }
    }
    done.then_some(out)
}

/// An inline table's inside with `build`'s value set to `f`, `None` when it has no such key.
fn set_build(inner: &str, build: &str, f: &str) -> Option<String> {
    let mut from = 0;
    while let Some(k) = inner[from..].find(build).map(|k| from + k) {
        from = k + build.len();
        let before = inner[..k].strip_suffix('"').unwrap_or(&inner[..k]);
        if !before.is_empty() && !before.ends_with([' ', '\t', ',']) {
            continue;
        }
        let after = &inner[from..];
        let after = after.strip_prefix('"').unwrap_or(after);
        let Some(value) = after.trim_start().strip_prefix('=').map(str::trim_start) else { continue };
        let Some(quoted) = value.strip_prefix('"') else { continue };
        let end = quoted.find('"')?;
        let at = inner.len() - quoted.len();
        return Some(format!("{}{f}{}", &inner[..at], &quoted[end..]));
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::testing::{FakeBuilder, Scratch};

    const BUILD: &str = "0123456789abcdef0123456789abcdef01234567";
    const OTHER: &str = "1111111111111111111111111111111111111111";

    /// A made-up image of main's code: these words from 0x80000000.
    fn image(dir: &Path, build: &str, words: &[u32]) {
        std::fs::create_dir_all(dir).expect("a folder");
        let bin: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        let (base, n) = (0x8000_0000u64, bin.len() as u64);
        let meta = json!({"base": base, "end": base + n, "modules": [{"name": "main", "base": base, "size": n,
            "build_id": build, "segments": [{"name": ".text", "addr": base, "size": n}]}]});
        std::fs::write(dir.join("image.bin"), bin).expect("written");
        std::fs::write(dir.join("image.json"), meta.to_string()).expect("written");
    }

    const A: u32 = 0xaaaa_0001;
    const B: u32 = 0xbbbb_0002;
    const C: u32 = 0xcccc_0003;
    const E: u32 = 0xeeee_0005;

    fn row(name: &str, sig: &str, extra: &str) -> String {
        format!(
            "[[site]]\nname = \"{name}\"\ndoc = \"a site\"\nat = \"entry\"\nshape = \"event\"\nthread = \"worker\"\n\
             signature = \"{sig}\"\n{extra}args = [\"x0:ptr:it\"]\n\n"
        )
    }

    #[test]
    fn sites_found_again_and_written() {
        let s = Scratch::new("sites-port");
        image(&s.path().join("new"), BUILD, &[A, B, C, 0, A, B, E, 0]);
        image(&s.path().join("old/sa/image"), OTHER, &[9, 9, A, B, E, 0, 0, 0]);
        let table = format!(
            "format = 1\n\n{}{}",
            row("one", "aaaa0001 bbbb0002 cccc0003", &format!("builds = {{ {OTHER} = \"f_80000400\" }}\n")),
            row("two", "aaaa0001 bbbb0002", "")
        );
        s.write("mod/sites.toml", &table);
        let dir = s.path().join("mod").to_string_lossy().into_owned();
        let new = s.path().join("new").to_string_lossy().into_owned();
        let old = s.path().join("old").to_string_lossy().into_owned();
        let b = FakeBuilder::new("sites-port");
        let (r, text) = b.run(&["sites", "port", &dir, "--to", &new, "--from", &old, "--write"]);
        assert!(matches!(r, Err(Error::Failed(_))), "two needs a person: {text}");
        assert!(text.contains("  found  one: f_80000000"), "{text}");
        assert!(text.contains("  needs a person  two: its signature is in this build's code 2 times"), "{text}");
        assert!(
            text.contains("a longer signature finds it once (f_80000010): signature = \"aaaa0001 bbbb0002 eeee0005\""),
            "{text}"
        );
        let written = std::fs::read_to_string(s.path().join("mod/sites.toml")).expect("there");
        assert!(
            written.contains(&format!("builds = {{ {OTHER} = \"f_80000400\", {BUILD} = \"f_80000000\" }}\n")),
            "{written}"
        );
        assert_eq!(written.matches("builds").count(), 1, "two is not written: {written}");
        assert!(modsites::parse_mod_table(&written, "t").is_ok(), "the build still reads it");

        // (the second time, one's build is named and kept as it is)
        let (_, text) = b.run(&["sites", "port", &dir, "--to", &new, "--write"]);
        assert!(text.contains("  found  one: f_80000000"), "{text}");
        assert_eq!(std::fs::read_to_string(s.path().join("mod/sites.toml")).expect("there"), written);
    }

    #[test]
    fn a_new_builds_line_and_a_value_replaced() {
        let found = BTreeMap::from([("one", "f_80000010")]);
        let text = format!("format = 1\n{}", row("one", "aaaa0001", ""));
        let (out, left) = write_builds(&text, &found, BUILD);
        assert!(left.is_empty());
        assert!(
            out.contains(&format!("signature = \"aaaa0001\"\nbuilds = {{ {BUILD} = \"f_80000010\" }}\nargs")),
            "{out}"
        );
        let again = out.replace("f_80000010", "f_80000020");
        let (out2, _) = write_builds(&again, &found, BUILD);
        assert_eq!(out2, out, "the value is set again");
        let by_hand = format!("format = 1\n{}", row("one", "aaaa0001", "[site.builds]\n"));
        assert_eq!(write_builds(&by_hand, &found, BUILD).1, ["one"]);
    }

    #[test]
    fn usage_and_missing_inputs() {
        let b = FakeBuilder::new("sites-usage");
        assert!(matches!(b.run(&["sites"]).0, Err(Error::Usage(_))));
        assert!(matches!(b.run(&["sites", "move"]).0, Err(Error::Usage(_))));
        assert!(matches!(b.run(&["sites", "port"]).0, Err(Error::Usage(_))), "--to is needed");
        let s = Scratch::new("sites-none");
        let dir = s.path().to_string_lossy().into_owned();
        let (r, text) = b.run(&["sites", "port", &dir, "--to", &dir]);
        assert!(matches!(r, Err(Error::Failed(_))), "no sites.toml: {text}");
    }
}
