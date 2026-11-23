//! A JSON value whose objects keep their keys' order, written as Python's `json.dumps(v, indent=1,
//! ensure_ascii=False)` writes it, and read (a manifest, a package.json) in the file's own order.

use std::fmt;

use serde::de::{self, Deserialize, Deserializer, MapAccess, SeqAccess, Visitor};

/// A JSON value; an object is its members in order.
#[derive(Debug, Clone, PartialEq)]
pub(crate) enum J {
    Null,
    Bool(bool),
    Int(i64),
    Float(f64),
    Str(String),
    Arr(Vec<J>),
    Obj(Vec<(String, J)>),
}

impl From<&str> for J {
    fn from(s: &str) -> Self {
        J::Str(s.to_owned())
    }
}

impl From<String> for J {
    fn from(s: String) -> Self {
        J::Str(s)
    }
}

impl From<bool> for J {
    fn from(b: bool) -> Self {
        J::Bool(b)
    }
}

impl From<i64> for J {
    fn from(i: i64) -> Self {
        J::Int(i)
    }
}

impl From<usize> for J {
    fn from(i: usize) -> Self {
        J::Int(i as i64)
    }
}

impl<T: Into<J>> From<Option<T>> for J {
    fn from(v: Option<T>) -> Self {
        v.map_or(J::Null, Into::into)
    }
}

impl J {
    /// An object of these members.
    pub(crate) fn obj<const N: usize>(members: [(&str, J); N]) -> J {
        J::Obj(members.into_iter().map(|(k, v)| (k.to_owned(), v)).collect())
    }

    /// A list of strings.
    pub(crate) fn strs<'a>(items: impl IntoIterator<Item = &'a String>) -> J {
        J::Arr(items.into_iter().map(|s| J::Str(s.clone())).collect())
    }

    /// An object's member (the last of that name, as Python's `json.loads` keeps it).
    pub(crate) fn get(&self, key: &str) -> Option<&J> {
        match self {
            J::Obj(m) => m.iter().rev().find(|(k, _)| k == key).map(|(_, v)| v),
            _ => None,
        }
    }

    /// The text of a string.
    pub(crate) fn as_str(&self) -> Option<&str> {
        match self {
            J::Str(s) => Some(s.as_str()),
            _ => None,
        }
    }

    /// Written with one space of indent a level, as Python's `json.dumps(v, indent=1, ensure_ascii=False)`.
    pub(crate) fn pretty(&self) -> String {
        let mut out = String::new();
        self.write(&mut out, 0);
        out
    }

    fn write(&self, out: &mut String, level: usize) {
        match self {
            J::Null => out.push_str("null"),
            J::Bool(b) => out.push_str(if *b { "true" } else { "false" }),
            J::Int(i) => out.push_str(&i.to_string()),
            J::Float(f) => out.push_str(&float_text(*f)),
            J::Str(s) => out.push_str(&crate::text::json_str(s)),
            J::Arr(items) if items.is_empty() => out.push_str("[]"),
            J::Obj(members) if members.is_empty() => out.push_str("{}"),
            J::Arr(items) => {
                out.push('[');
                for (i, x) in items.iter().enumerate() {
                    out.push_str(if i == 0 { "\n" } else { ",\n" });
                    out.push_str(&" ".repeat(level + 1));
                    x.write(out, level + 1);
                }
                out.push('\n');
                out.push_str(&" ".repeat(level));
                out.push(']');
            }
            J::Obj(members) => {
                out.push('{');
                for (i, (k, v)) in members.iter().enumerate() {
                    out.push_str(if i == 0 { "\n" } else { ",\n" });
                    out.push_str(&" ".repeat(level + 1));
                    out.push_str(&crate::text::json_str(k));
                    out.push_str(": ");
                    v.write(out, level + 1);
                }
                out.push('\n');
                out.push_str(&" ".repeat(level));
                out.push('}');
            }
        }
    }
}

/// A float as Python's `repr` writes the common ones (the schema's outputs hold none; a manifest read may).
fn float_text(f: f64) -> String {
    if f.is_finite() && f.fract() == 0.0 && f.abs() < 1e16 { format!("{f:.1}") } else { format!("{f}") }
}

impl<'de> Deserialize<'de> for J {
    fn deserialize<D: Deserializer<'de>>(d: D) -> Result<Self, D::Error> {
        d.deserialize_any(JVisitor)
    }
}

struct JVisitor;

impl<'de> Visitor<'de> for JVisitor {
    type Value = J;

    fn expecting(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("a JSON value")
    }

    fn visit_bool<E: de::Error>(self, v: bool) -> Result<J, E> {
        Ok(J::Bool(v))
    }

    fn visit_i64<E: de::Error>(self, v: i64) -> Result<J, E> {
        Ok(J::Int(v))
    }

    fn visit_u64<E: de::Error>(self, v: u64) -> Result<J, E> {
        Ok(i64::try_from(v).map_or(J::Float(v as f64), J::Int))
    }

    fn visit_f64<E: de::Error>(self, v: f64) -> Result<J, E> {
        Ok(J::Float(v))
    }

    fn visit_str<E: de::Error>(self, v: &str) -> Result<J, E> {
        Ok(J::Str(v.to_owned()))
    }

    fn visit_string<E: de::Error>(self, v: String) -> Result<J, E> {
        Ok(J::Str(v))
    }

    fn visit_unit<E: de::Error>(self) -> Result<J, E> {
        Ok(J::Null)
    }

    fn visit_none<E: de::Error>(self) -> Result<J, E> {
        Ok(J::Null)
    }

    fn visit_some<D: Deserializer<'de>>(self, d: D) -> Result<J, D::Error> {
        J::deserialize(d)
    }

    fn visit_seq<A: SeqAccess<'de>>(self, mut seq: A) -> Result<J, A::Error> {
        let mut items = Vec::new();
        while let Some(x) = seq.next_element::<J>()? {
            items.push(x);
        }
        Ok(J::Arr(items))
    }

    fn visit_map<A: MapAccess<'de>>(self, mut map: A) -> Result<J, A::Error> {
        let mut members = Vec::new();
        while let Some((k, v)) = map.next_entry::<String, J>()? {
            members.push((k, v));
        }
        Ok(J::Obj(members))
    }
}

/// JSON text read, objects in the text's order.
pub(crate) fn parse(text: &str) -> Result<J, String> {
    serde_json::from_str(text).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn written_as_python_with_indent_1() {
        let v = J::obj([
            ("a", J::Arr(vec![J::Int(1), J::Null])),
            ("b", J::Arr(vec![])),
            ("c", J::Obj(vec![])),
            ("d", J::obj([("e", J::from("é\"x"))])),
        ]);
        assert_eq!(
            v.pretty(),
            "{\n \"a\": [\n  1,\n  null\n ],\n \"b\": [],\n \"c\": {},\n \"d\": {\n  \"e\": \"é\\\"x\"\n }\n}"
        );
    }

    #[test]
    fn read_in_the_texts_order() {
        let v = parse("{\"z\": 1, \"a\": {\"y\": true, \"b\": [\"x\"]}, \"z\": 2}").unwrap();
        let J::Obj(m) = &v else { panic!("an object") };
        assert_eq!(m.iter().map(|(k, _)| k.as_str()).collect::<Vec<_>>(), ["z", "a", "z"]);
        assert_eq!(v.get("z"), Some(&J::Int(2)));
        let J::Obj(inner) = v.get("a").unwrap() else { panic!("an object") };
        assert_eq!(inner[0].0, "y");
    }
}
