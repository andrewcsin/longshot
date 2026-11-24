//! JSON as mods write it: the strict reader every file a mod brings is read with (patches, the content stage's plan and
//! declarations, behaviour-tree changes), and a small writer for the files this crate makes.
//!
//! The rules are the C reader's (`host/mod_json.c`), kept exactly:
//!
//! - RFC 8259: one value, objects, arrays, strings, numbers, `true`, `false`, `null`, nothing after it but white space;
//! - UTF-8 throughout, a byte order mark before the value allowed; escapes decoded, surrogate pairs joined, a lone
//!   surrogate and `\u0000` refused (the texts end up in places a NUL would cut);
//! - a key twice in one object refused (parsers disagree on which one counts);
//! - at most [`DEPTH`] arrays and objects inside each other, [`MEMBERS`] values in one (or the caller's cap:
//!   [`parse_with_members`]), and [`MAX`] bytes in all.
//!
//! **Where this differs from the C.** The grammar is serde_json's, which is RFC 8259's as the C's was, so the same texts
//! are taken and refused; a few refusals word their reason differently (serde_json's message, then "at line L, column C",
//! the place counted in bytes as the C counted it). The C also refused a number written with 64 characters or more
//! ("a number too long"); serde_json reads any length, so such a number is taken here with its nearest double. And
//! `-0` reads as 0, where the C's `strtod` kept its sign.

use std::cell::Cell;
use std::fmt::{self, Write as _};

use serde::de::{self, DeserializeSeed, MapAccess, SeqAccess, Visitor};

/// Arrays and objects inside each other, at most: the outermost is the first.
pub const DEPTH: usize = 64;
/// Values in one array or object, at most, unless the caller gives another cap.
pub const MEMBERS: usize = 4096;
/// Bytes of one JSON text, at most.
pub const MAX: usize = 1 << 20;

/// A JSON value. An object keeps its members in the text's order, each key once.
#[derive(Debug, Clone, PartialEq)]
pub enum Json {
    /// `null`.
    Null,
    /// `true` or `false`.
    Bool(bool),
    /// A number, always finite.
    Number(f64),
    /// A string, never holding a NUL.
    String(String),
    /// An array.
    Array(Vec<Json>),
    /// An object: its keys and values in their order.
    Object(Vec<(String, Json)>),
}

/// Why a text is not JSON a mod may give.
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
pub enum JsonError {
    /// The text is longer than [`MAX`] bytes.
    #[error("a file larger than {max} bytes")]
    TooLarge {
        /// The most it may be.
        max: usize,
    },
    /// Arrays and objects nest deeper than [`DEPTH`].
    #[error("nested deeper than {depth} at line {line}, column {column}")]
    TooDeep {
        /// The most they may.
        depth: usize,
        /// Where (1-based).
        line: usize,
        /// Where, in bytes (1-based).
        column: usize,
    },
    /// An array or object holds more values than its cap.
    #[error("more than {members} values in one {} at line {line}, column {column}", object_or_array(.object))]
    TooManyMembers {
        /// The cap.
        members: usize,
        /// An object (else an array).
        object: bool,
        /// Where (1-based).
        line: usize,
        /// Where, in bytes (1-based).
        column: usize,
    },
    /// An object has a key twice.
    #[error("the key \"{key}\" twice in one object at line {line}, column {column}")]
    DuplicateKey {
        /// The key (its first 60 bytes, as the C showed it).
        key: String,
        /// Where (1-based).
        line: usize,
        /// Where, in bytes (1-based).
        column: usize,
    },
    /// A string or key holds `\u0000`.
    #[error("\\u0000 in a string at line {line}, column {column}")]
    Nul {
        /// Where (1-based).
        line: usize,
        /// Where, in bytes (1-based).
        column: usize,
    },
    /// Anything else that is not JSON: serde_json's reason.
    #[error("{message} at line {line}, column {column}")]
    Syntax {
        /// What is wrong, in serde_json's words.
        message: String,
        /// Where (1-based).
        line: usize,
        /// Where, in bytes (1-based).
        column: usize,
    },
}

impl JsonError {
    /// A stable code for the kind of error, which never changes meaning.
    #[must_use]
    pub fn code(&self) -> &'static str {
        match self {
            JsonError::TooLarge { .. } => "json.too_large",
            JsonError::TooDeep { .. } => "json.too_deep",
            JsonError::TooManyMembers { .. } => "json.too_many_members",
            JsonError::DuplicateKey { .. } => "json.duplicate_key",
            JsonError::Nul { .. } => "json.nul",
            JsonError::Syntax { .. } => "json.syntax",
        }
    }
}

/// The text's value, by the rules above.
pub fn parse(text: &[u8]) -> Result<Json, JsonError> {
    parse_with_members(text, MEMBERS)
}

/// [`parse`] with another cap of values in one array or object than [`MEMBERS`] (0: [`MEMBERS`]).
pub fn parse_with_members(text: &[u8], members: usize) -> Result<Json, JsonError> {
    if text.len() > MAX {
        return Err(JsonError::TooLarge { max: MAX });
    }
    let (body, bom) = match text.strip_prefix(b"\xEF\xBB\xBF") {
        Some(rest) => (rest, true),
        None => (text, false),
    };
    let refusal = Cell::new(None);
    let seed = Seed { depth: 0, members: if members == 0 { MEMBERS } else { members }, refusal: &refusal };
    let mut de = serde_json::Deserializer::from_slice(body);
    let value = seed.deserialize(&mut de).and_then(|v| de.end().map(|()| v));
    value.map_err(|e| {
        // (the C counted the column from the text's first byte, the byte order mark included)
        let (line, column) = (e.line(), if bom && e.line() == 1 { e.column() + 3 } else { e.column() });
        match refusal.take() {
            Some(Refusal::Deep) => JsonError::TooDeep { depth: DEPTH, line, column },
            Some(Refusal::Members { object }) => {
                JsonError::TooManyMembers { members: seed.members, object, line, column }
            }
            Some(Refusal::Twice(key)) => JsonError::DuplicateKey { key, line, column },
            Some(Refusal::Nul) => JsonError::Nul { line, column },
            None => {
                let text = e.to_string();
                let message = text.rsplit_once(" at line ").map_or(text.as_str(), |(m, _)| m).to_owned();
                JsonError::Syntax { message, line, column }
            }
        }
    })
}

/// "object" or "array", for [`JsonError::TooManyMembers`]'s message.
fn object_or_array(object: &bool) -> &'static str {
    if *object { "object" } else { "array" }
}

/// What the visitor refused, kept beside the error serde_json makes so the caller gets a typed one.
enum Refusal {
    Deep,
    Members { object: bool },
    Twice(String),
    Nul,
}

#[derive(Clone, Copy)]
struct Seed<'r> {
    depth: usize,
    members: usize,
    refusal: &'r Cell<Option<Refusal>>,
}

impl Seed<'_> {
    fn refuse<E: de::Error>(self, why: Refusal) -> E {
        self.refusal.set(Some(why));
        E::custom("refused")
    }
    fn child(self) -> Self {
        Seed { depth: self.depth + 1, ..self }
    }
    fn string<E: de::Error>(self, s: String) -> Result<String, E> {
        if s.contains('\0') { Err(self.refuse(Refusal::Nul)) } else { Ok(s) }
    }
}

impl<'de> DeserializeSeed<'de> for Seed<'_> {
    type Value = Json;
    fn deserialize<D: de::Deserializer<'de>>(self, d: D) -> Result<Json, D::Error> {
        d.deserialize_any(self)
    }
}

/// An object's key, checked for NUL as a string is.
struct KeySeed<'r>(Seed<'r>);

impl<'de> DeserializeSeed<'de> for KeySeed<'_> {
    type Value = String;
    fn deserialize<D: de::Deserializer<'de>>(self, d: D) -> Result<String, D::Error> {
        let s = <String as serde::Deserialize>::deserialize(d)?;
        self.0.string(s)
    }
}

impl<'de> Visitor<'de> for Seed<'_> {
    type Value = Json;

    fn expecting(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("a JSON value")
    }
    fn visit_bool<E: de::Error>(self, v: bool) -> Result<Json, E> {
        Ok(Json::Bool(v))
    }
    fn visit_i64<E: de::Error>(self, v: i64) -> Result<Json, E> {
        Ok(Json::Number(v as f64))
    }
    fn visit_u64<E: de::Error>(self, v: u64) -> Result<Json, E> {
        Ok(Json::Number(v as f64))
    }
    fn visit_f64<E: de::Error>(self, v: f64) -> Result<Json, E> {
        Ok(Json::Number(v))
    }
    fn visit_str<E: de::Error>(self, v: &str) -> Result<Json, E> {
        self.string(v.to_owned()).map(Json::String)
    }
    fn visit_string<E: de::Error>(self, v: String) -> Result<Json, E> {
        self.string(v).map(Json::String)
    }
    fn visit_unit<E: de::Error>(self) -> Result<Json, E> {
        Ok(Json::Null)
    }
    fn visit_seq<A: SeqAccess<'de>>(self, mut seq: A) -> Result<Json, A::Error> {
        if self.depth >= DEPTH {
            return Err(self.refuse(Refusal::Deep));
        }
        let mut items = Vec::new();
        while let Some(v) = seq.next_element_seed(self.child())? {
            if items.len() == self.members {
                return Err(self.refuse(Refusal::Members { object: false }));
            }
            items.push(v);
        }
        Ok(Json::Array(items))
    }
    fn visit_map<A: MapAccess<'de>>(self, mut map: A) -> Result<Json, A::Error> {
        if self.depth >= DEPTH {
            return Err(self.refuse(Refusal::Deep));
        }
        let mut members: Vec<(String, Json)> = Vec::new();
        while let Some(key) = map.next_key_seed(KeySeed(self))? {
            let value = map.next_value_seed(self.child())?;
            if members.len() == self.members {
                return Err(self.refuse(Refusal::Members { object: true }));
            }
            members.push((key, value));
        }
        // (a key twice, found by sorting the keys: comparing each with every earlier one took seconds for a file of a
        // hundred thousand keys)
        let mut keys: Vec<&str> = members.iter().map(|(k, _)| k.as_str()).collect();
        keys.sort_unstable();
        if let Some(w) = keys.windows(2).find(|w| w[0] == w[1]) {
            let key = cut(w[0], 60).to_owned();
            return Err(self.refuse(Refusal::Twice(key)));
        }
        Ok(Json::Object(members))
    }
}

/// The first `max` bytes of `s`, cut back to a character's start.
fn cut(s: &str, max: usize) -> &str {
    let mut end = s.len().min(max);
    while !s.is_char_boundary(end) {
        end -= 1;
    }
    &s[..end]
}

impl Json {
    /// An object's value of `key`, `None` for another key or a value that is no object.
    #[must_use]
    pub fn get(&self, key: &str) -> Option<&Json> {
        self.as_object()?.iter().find(|(k, _)| k == key).map(|(_, v)| v)
    }
    /// A string's text.
    #[must_use]
    pub fn as_str(&self) -> Option<&str> {
        if let Json::String(s) = self { Some(s) } else { None }
    }
    /// A number's value.
    #[must_use]
    pub fn as_f64(&self) -> Option<f64> {
        if let Json::Number(n) = self { Some(*n) } else { None }
    }
    /// A bool's value.
    #[must_use]
    pub fn as_bool(&self) -> Option<bool> {
        if let Json::Bool(b) = self { Some(*b) } else { None }
    }
    /// An array's values.
    #[must_use]
    pub fn as_array(&self) -> Option<&[Json]> {
        if let Json::Array(v) = self { Some(v) } else { None }
    }
    /// An object's members, in their order.
    #[must_use]
    pub fn as_object(&self) -> Option<&[(String, Json)]> {
        if let Json::Object(v) = self { Some(v) } else { None }
    }
    /// Whether it is `null`.
    #[must_use]
    pub fn is_null(&self) -> bool {
        matches!(self, Json::Null)
    }
    /// The number when it is a whole number that fits an `i64` exactly (within 2^53 of 0).
    #[must_use]
    pub fn as_whole(&self) -> Option<i64> {
        let n = self.as_f64()?;
        (n.fract() == 0.0 && n.abs() <= 9_007_199_254_740_992.0).then_some(n as i64)
    }
    /// The value as compact JSON text.
    #[must_use]
    pub fn to_text(&self) -> String {
        self.to_string()
    }
}

impl fmt::Display for Json {
    /// Compact JSON: no white space, members in their order; a whole number within 2^53 as an integer, another
    /// number as serde_json writes a double (the shortest text that reads back as the same double).
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Json::Null => f.write_str("null"),
            Json::Bool(b) => f.write_str(if *b { "true" } else { "false" }),
            Json::Number(n) => write_number(f, *n),
            Json::String(s) => write_string(f, s),
            Json::Array(v) => {
                f.write_char('[')?;
                for (i, x) in v.iter().enumerate() {
                    if i > 0 {
                        f.write_char(',')?;
                    }
                    write!(f, "{x}")?;
                }
                f.write_char(']')
            }
            Json::Object(v) => {
                f.write_char('{')?;
                for (i, (k, x)) in v.iter().enumerate() {
                    if i > 0 {
                        f.write_char(',')?;
                    }
                    write_string(f, k)?;
                    write!(f, ":{x}")?;
                }
                f.write_char('}')
            }
        }
    }
}

/// A number as JSON text: see [`Json`]'s `Display`. A number that is not finite is written `null`, as JSON has none.
pub fn write_number(out: &mut impl fmt::Write, n: f64) -> fmt::Result {
    if !n.is_finite() {
        return out.write_str("null");
    }
    if n.fract() == 0.0 && n.abs() <= 9_007_199_254_740_992.0 {
        return write!(out, "{}", n as i64);
    }
    match serde_json::Number::from_f64(n) {
        Some(x) => write!(out, "{x}"),
        None => out.write_str("null"),
    }
}

/// A string as a JSON string: `"` and `\` escaped, the control characters as `\n`, `\t` ... or `\u00XX`, everything
/// else as it is (UTF-8).
pub fn write_string(out: &mut impl fmt::Write, s: &str) -> fmt::Result {
    out.write_char('"')?;
    for c in s.chars() {
        match c {
            '"' => out.write_str("\\\"")?,
            '\\' => out.write_str("\\\\")?,
            '\n' => out.write_str("\\n")?,
            '\r' => out.write_str("\\r")?,
            '\t' => out.write_str("\\t")?,
            '\u{8}' => out.write_str("\\b")?,
            '\u{c}' => out.write_str("\\f")?,
            c if (c as u32) < 0x20 => write!(out, "\\u{:04x}", c as u32)?,
            c => out.write_char(c)?,
        }
    }
    out.write_char('"')
}

#[cfg(test)]
mod tests {
    use super::*;

    fn nested(depth: usize) -> String {
        "[".repeat(depth) + &"]".repeat(depth)
    }

    #[test]
    fn reads_values_in_order() {
        let v = parse(r#"{"b": [1, 2.5, -3e2], "a": "xé😀", "c": null, "d": true}"#.as_bytes()).unwrap();
        let o = v.as_object().unwrap();
        assert_eq!(o.iter().map(|(k, _)| k.as_str()).collect::<Vec<_>>(), ["b", "a", "c", "d"]);
        assert_eq!(v.get("b").unwrap().as_array().unwrap()[2], Json::Number(-300.0));
        assert_eq!(v.get("a").unwrap().as_str(), Some("x\u{e9}\u{1F600}"));
        assert!(v.get("c").unwrap().is_null());
        assert_eq!(v.get("d").unwrap().as_bool(), Some(true));
    }

    #[test]
    fn takes_a_byte_order_mark() {
        assert_eq!(parse(b"\xEF\xBB\xBF 1 ").unwrap(), Json::Number(1.0));
    }

    #[test]
    fn refuses_a_key_twice() {
        let e = parse(br#"{"a": 1, "b": 2, "a": 3}"#).unwrap_err();
        assert!(matches!(&e, JsonError::DuplicateKey { key, .. } if key == "a"), "{e}");
        assert_eq!(e.code(), "json.duplicate_key");
    }

    #[test]
    fn refuses_nul_and_lone_surrogates() {
        assert!(matches!(parse(br#""a\u0000b""#), Err(JsonError::Nul { .. })));
        assert!(matches!(parse(br#"{"a\u0000": 1}"#), Err(JsonError::Nul { .. })));
        assert!(matches!(parse(br#""\ud800""#), Err(JsonError::Syntax { .. })));
        assert!(matches!(parse(br#""\udc00""#), Err(JsonError::Syntax { .. })));
        assert!(matches!(parse(b"\"\xff\""), Err(JsonError::Syntax { .. })), "not UTF-8");
        assert!(matches!(parse(b"\"a\nb\""), Err(JsonError::Syntax { .. })), "a control character");
    }

    #[test]
    fn keeps_the_depth_limit() {
        assert!(parse(nested(DEPTH).as_bytes()).is_ok());
        assert!(matches!(parse(nested(DEPTH + 1).as_bytes()), Err(JsonError::TooDeep { .. })));
    }

    #[test]
    fn keeps_the_members_limit() {
        let three = b"[1,2,3]";
        assert!(parse_with_members(three, 3).is_ok());
        let e = parse_with_members(three, 2).unwrap_err();
        assert!(matches!(e, JsonError::TooManyMembers { members: 2, object: false, .. }), "{e}");
        assert!(matches!(
            parse_with_members(br#"{"a":1,"b":2}"#, 1),
            Err(JsonError::TooManyMembers { object: true, .. })
        ));
    }

    #[test]
    fn keeps_the_size_limit() {
        let mut big = vec![b' '; MAX];
        big[0] = b'1';
        assert!(parse(&big).is_ok());
        big.push(b' ');
        assert_eq!(parse(&big), Err(JsonError::TooLarge { max: MAX }));
    }

    #[test]
    fn refuses_text_after_the_value_and_says_where() {
        let e = parse(b"{}\n  x").unwrap_err();
        assert!(matches!(e, JsonError::Syntax { line: 2, .. }), "{e}");
        assert!(parse(b"").is_err());
        assert!(parse(b"01").is_err());
        assert!(parse(b"1.").is_err());
        assert!(parse(b"1e999").is_err(), "a number too large");
    }

    #[test]
    fn writes_back_what_it_read() {
        // (1e300 is past 2^53, so it is written as serde_json writes a double: "1e+300", as JavaScript's JSON.stringify)
        let text = r#"{"a":[1,2.5,-0.125,1e+300],"b":"q\"\\\n\u0001é","c":{},"d":[],"e":null,"f":false}"#;
        let v = parse(text.as_bytes()).unwrap();
        assert_eq!(v.to_text(), text);
        assert_eq!(parse(v.to_text().as_bytes()).unwrap(), v);
    }
}
