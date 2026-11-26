//! `longshot/i18n`: a mod's translations. Its folder's `strings/<lang>.json` (a language code each: `en.json`,
//! `pt-BR.json`), each a JSON object of texts by key, nested objects joined with `.`. A key is looked up in the menu's
//! language (the renderer's Menu language row, Auto worked out to the game's: `renderer_settings::text("menu_language",
//! LANG_CODE)`), then that language's first part (`pt` for `pt-BR`), then English, then the key itself (said once in
//! the log when the mod has an `en.json` that lacks it). A text's `{name}` is replaced by `vars.name`. docs/modding/i18n.md.
//!
//! A mod's files are read at its first lookup and kept until it stops (a hot reload starts it again, so an edited file is
//! read again then).

use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet};
use std::sync::Arc;

use crate::bindings::I18nApi;
use crate::call::{CallCx, ModId};
use crate::error::{ApiError, ApiResult};
use crate::value::Value;

use super::Services;

/// The folder of a mod's translations.
pub const STRINGS_DIR: &str = "strings";
/// The largest strings file read, in bytes.
pub const FILE_MAX: usize = 4 << 20;
/// The longest key, in bytes.
pub const KEY_MAX: usize = 256;
/// The language every lookup falls back to.
pub const FALLBACK: &str = "en";

/// One mod's texts by language, then by key.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Strings {
    /// Each language's texts, by its code as the file names it.
    pub langs: BTreeMap<String, BTreeMap<String, String>>,
}

/// Whether `code` is a language code a strings file may be named by: letters, then `-` and letters or digits parts
/// (`en`, `pt-BR`, `zh-Hans`, `es-419`), at most 35 bytes.
#[must_use]
pub fn lang_code_ok(code: &str) -> bool {
    let mut parts = code.split('-');
    let first = parts.next().unwrap_or_default();
    code.len() <= 35
        && (2..=8).contains(&first.len())
        && first.bytes().all(|b| b.is_ascii_alphabetic())
        && parts.all(|p| (1..=8).contains(&p.len()) && p.bytes().all(|b| b.is_ascii_alphanumeric()))
}

/// A strings file's texts, nested objects flattened with `.`: every value a string, else why not.
pub fn parse(text: &[u8]) -> Result<BTreeMap<String, String>, String> {
    let v: serde_json::Value = serde_json::from_slice(text).map_err(|e| format!("not JSON: {e}"))?;
    let serde_json::Value::Object(o) = v else { return Err("not a JSON object of texts".into()) };
    let mut out = BTreeMap::new();
    flatten("", &o, &mut out)?;
    Ok(out)
}

fn flatten(
    prefix: &str,
    o: &serde_json::Map<String, serde_json::Value>,
    out: &mut BTreeMap<String, String>,
) -> Result<(), String> {
    for (k, v) in o {
        let key = if prefix.is_empty() { k.clone() } else { format!("{prefix}.{k}") };
        match v {
            serde_json::Value::String(s) => {
                out.insert(key, s.clone());
            }
            serde_json::Value::Object(inner) => flatten(&key, inner, out)?,
            _ => return Err(format!("\"{key}\" is not a text (a string) or an object of texts")),
        }
    }
    Ok(())
}

/// The languages tried for `lang`, in order: itself, its first part, English (each once).
#[must_use]
pub fn chain(lang: &str) -> Vec<String> {
    let mut out: Vec<String> = Vec::new();
    for l in [lang, lang.split('-').next().unwrap_or(lang), FALLBACK] {
        if !l.is_empty() && !out.iter().any(|o| o.eq_ignore_ascii_case(l)) {
            out.push(l.to_owned());
        }
    }
    out
}

impl Strings {
    /// The text of `key` for `lang`, down [`chain`]: `None` when no language has it.
    #[must_use]
    pub fn lookup(&self, lang: &str, key: &str) -> Option<&str> {
        chain(lang)
            .iter()
            .find_map(|l| {
                self.langs.iter().find(|(code, _)| code.eq_ignore_ascii_case(l)).and_then(|(_, texts)| texts.get(key))
            })
            .map(String::as_str)
    }
}

/// `text` with each `{name}` replaced by `vars`' value of that name (one `vars` lacks is left as it is).
#[must_use]
pub fn fill(text: &str, vars: &[(String, String)]) -> String {
    if vars.is_empty() || !text.contains('{') {
        return text.to_owned();
    }
    let mut out = String::with_capacity(text.len());
    let mut rest = text;
    while let Some(open) = rest.find('{') {
        out.push_str(&rest[..open]);
        let after = &rest[open + 1..];
        let value = after.find('}').and_then(|close| {
            let name = &after[..close];
            vars.iter().find(|(n, _)| n == name).map(|(_, v)| (v, close))
        });
        if let Some((v, close)) = value {
            out.push_str(v);
            rest = &after[close + 1..];
        } else {
            out.push('{');
            rest = after;
        }
    }
    out.push_str(rest);
    out
}

/// A `vars` argument as names and texts: an object's strings and numbers (anything else left out).
fn vars_of(v: Option<&Value>) -> Vec<(String, String)> {
    let num = |n: f64| if n.fract() == 0.0 && n.abs() < 1e15 { format!("{n:.0}") } else { n.to_string() };
    match v {
        Some(Value::Record(fields)) => fields
            .iter()
            .filter_map(|(k, v)| match v {
                Value::String(s) | Value::Text(s) => Some((k.clone(), s.clone())),
                Value::Int(i) => Some((k.clone(), i.to_string())),
                Value::Number(n) => Some((k.clone(), num(*n))),
                _ => None,
            })
            .collect(),
        // (a script's object: structured, or as the text a variadic `value` gives it, its JSON)
        Some(Value::Json(j)) => json_vars(j.as_str(), num),
        Some(Value::Text(t)) => json_vars(t, num),
        _ => Vec::new(),
    }
}

/// An object's strings and numbers, from its JSON text.
fn json_vars(text: &str, num: impl Fn(f64) -> String) -> Vec<(String, String)> {
    let Ok(serde_json::Value::Object(o)) = serde_json::from_str::<serde_json::Value>(text) else { return Vec::new() };
    o.iter()
        .filter_map(|(k, v)| match v {
            serde_json::Value::String(s) => Some((k.clone(), s.clone())),
            serde_json::Value::Number(n) => n.as_f64().map(|n| (k.clone(), num(n))),
            _ => None,
        })
        .collect()
}

/// The language lookups are made in now: the menu's, `en` when the renderer gives none.
#[must_use]
pub fn menu_lang() -> String {
    let code = host_sys::renderer_settings::text("menu_language", host_sys::renderer_settings::LANG_CODE);
    if lang_code_ok(&code) { code } else { FALLBACK.to_owned() }
}

/// The mods' strings read so far, and the keys said missing.
#[derive(Default)]
pub(crate) struct I18n {
    by_mod: BTreeMap<ModId, Arc<Strings>>,
    said: BTreeSet<(ModId, String)>,
    /// The menu's language as read in a frame (its number): asked of the renderer once a frame, not once a lookup.
    lang: Option<(u64, String)>,
}

impl I18n {
    pub(crate) fn gone(&mut self, id: &ModId) {
        self.by_mod.remove(id);
        self.said.retain(|(m, _)| m != id);
    }
}

impl Services {
    /// The menu's language this frame ([`menu_lang`], read once a frame: a read asks the renderer under its menu's lock,
    /// and a tab's drawing makes many lookups).
    fn lang_now(&self) -> String {
        let frame = self.frame_no.get();
        let mut i = self.i18n.borrow_mut();
        match &i.lang {
            Some((f, l)) if *f == frame => l.clone(),
            _ => {
                let l = menu_lang();
                i.lang = Some((frame, l.clone()));
                l
            }
        }
    }

    /// A mod's strings, read at its first lookup (a file that is not a strings file is logged once and left out).
    fn strings(&self, i18n: &RefCell<I18n>, id: &ModId) -> Arc<Strings> {
        if let Some(s) = i18n.borrow().by_mod.get(id) {
            return Arc::clone(s);
        }
        let mut s = Strings::default();
        if let Some(root) = self.mod_root(id) {
            for e in self.disk.list(&root.join(STRINGS_DIR)).unwrap_or_default() {
                let Some(code) = e.name.as_deref().and_then(|n| n.strip_suffix(".json")) else { continue };
                if !lang_code_ok(code) {
                    host_sys::log::warn(&format!("mods: {id}: strings/{code}.json: not a language code: left out"));
                    continue;
                }
                let read = self.mod_file(id, &format!("{STRINGS_DIR}/{code}.json"), FILE_MAX).and_then(|b| parse(&b));
                match read {
                    Ok(texts) => {
                        s.langs.insert(code.to_owned(), texts);
                    }
                    Err(why) => host_sys::log::warn(&format!("mods: {id}: strings/{code}.json: {why}: left out")),
                }
            }
        }
        let s = Arc::new(s);
        i18n.borrow_mut().by_mod.insert(id.clone(), Arc::clone(&s));
        s
    }
}

impl I18nApi for Services {
    fn t(&self, cx: &mut CallCx<'_>, key: &str, vars: &[Value]) -> ApiResult<String> {
        if key.is_empty() || key.len() > KEY_MAX {
            return Err(ApiError::limit(format!("a text's key is 1 to {KEY_MAX} bytes")));
        }
        let strings = self.strings(&self.i18n, cx.mod_id);
        let lang = self.lang_now();
        let Some(text) = strings.lookup(&lang, key) else {
            // (said when English, the mod's own words, lacks it too: a mod keyed by its English texts has no en.json)
            if strings.langs.contains_key(FALLBACK)
                && self.i18n.borrow_mut().said.insert((cx.mod_id.clone(), key.to_owned()))
            {
                host_sys::log::info(&format!(
                    "mods: {}: no text for \"{key}\" in {lang} or English: the key is shown",
                    cx.mod_id
                ));
            }
            // (the key is the English of a mod keyed by its English words: its parts filled in as a text's)
            return Ok(fill(key, &vars_of(vars.first())));
        };
        Ok(fill(text, &vars_of(vars.first())))
    }

    fn lang(&self, _cx: &mut CallCx<'_>) -> ApiResult<String> {
        Ok(self.lang_now())
    }

    fn langs(&self, cx: &mut CallCx<'_>) -> ApiResult<Vec<String>> {
        Ok(self.strings(&self.i18n, cx.mod_id).langs.keys().cloned().collect())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn strings() -> Strings {
        let mut s = Strings::default();
        s.langs.insert(
            "en".into(),
            parse(br#"{"hello": "Hello, {name}!", "menu": {"close": "Close"}, "only_en": "E"}"#).unwrap(),
        );
        s.langs.insert("pt".into(), parse(br#"{"hello": "Ola, {name}!", "menu": {"close": "Fechar"}}"#).unwrap());
        s.langs.insert("pt-BR".into(), parse(br#"{"hello": "Oi, {name}!"}"#).unwrap());
        s
    }

    #[test]
    fn a_key_falls_back_to_the_base_language_then_english() {
        let s = strings();
        assert_eq!(s.lookup("pt-BR", "hello"), Some("Oi, {name}!"), "the exact language first");
        assert_eq!(s.lookup("pt-BR", "menu.close"), Some("Fechar"), "then its first part: nested keys joined with .");
        assert_eq!(s.lookup("pt-BR", "only_en"), Some("E"), "then English");
        assert_eq!(s.lookup("ja", "menu.close"), Some("Close"));
        assert_eq!(s.lookup("PT-br", "hello"), Some("Oi, {name}!"), "codes in any case");
        assert_eq!(s.lookup("pt-BR", "nowhere"), None, "the caller shows the key");
        assert_eq!(chain("en"), ["en"]);
    }

    #[test]
    fn placeholders_are_filled_by_name() {
        let vars = vec![("name".to_owned(), "Link".to_owned()), ("n".to_owned(), "3".to_owned())];
        assert_eq!(fill("Hello, {name}! {n} hearts", &vars), "Hello, Link! 3 hearts");
        assert_eq!(fill("{missing} and {name}", &vars), "{missing} and Link", "an unknown one is left as it is");
        assert_eq!(fill("a { brace", &vars), "a { brace");
        let rec = Value::Record(vec![("name".into(), Value::String("Zelda".into())), ("n".into(), Value::Int(2))]);
        assert_eq!(fill("{name} {n}", &vars_of(Some(&rec))), "Zelda 2");
        let text = Value::Text(r#"{"name":"Impa","n":3,"x":[1]}"#.into());
        assert_eq!(fill("{name} {n}", &vars_of(Some(&text))), "Impa 3", "a script's object as its JSON text");
    }

    #[test]
    fn the_menus_language_is_asked_of_the_renderer_once_a_frame() {
        use host_sys::fake::settings;
        host_sys::fake::reset();
        let s = Services::for_tests(Arc::new(crate::disk::MemDisk::new()));
        settings::put_text_of("menu_language", host_sys::renderer_settings::LANG_CODE, "fr");
        let texts = || settings::reads()[2];
        let before = texts();
        assert_eq!(s.lang_now(), "fr");
        assert_eq!(s.lang_now(), "fr");
        assert_eq!(texts() - before, 1, "one read in a frame");
        settings::put_text_of("menu_language", host_sys::renderer_settings::LANG_CODE, "de");
        assert_eq!(s.lang_now(), "fr", "the frame's language until the next");
        s.frame_no.set(s.frame_no.get() + 1);
        assert_eq!(s.lang_now(), "de", "read again the next frame");
        assert_eq!(texts() - before, 2);
    }

    #[test]
    fn a_strings_file_is_an_object_of_texts_named_by_a_language() {
        assert!(parse(br#"{"a": 1}"#).is_err(), "a number is no text");
        assert!(parse(b"[]").is_err());
        assert_eq!(parse(br#"{"a": {"b": {"c": "x"}}}"#).unwrap().get("a.b.c").map(String::as_str), Some("x"));
        for good in ["en", "pt-BR", "zh-Hans", "es-419"] {
            assert!(lang_code_ok(good), "{good}");
        }
        for bad in ["", "e", "english!", "pt_BR", "en-", "../x"] {
            assert!(!lang_code_ok(bad), "{bad}");
        }
    }
}
