//! Dev mode (dev.c): `longshot/dev`'s `enabled` (the game started with `--mod-dev`, or a test run) and `keep`, the
//! values a mod keeps across its reloads: the first instance's `init()`, as JSON, handed to the next instance's
//! `keep` of the same key.
//!
//! Not ported here: a kept value as the instance last changed it (the C read the script's object back as JSON when the
//! mod stopped for a reload); the engine would hand those values over at its stop ([`Services::dev_kept_at_stop`]).

use std::collections::BTreeMap;

use crate::bindings::DevApi;
use crate::call::{CallCx, ModId};
use crate::error::{ApiError, ApiResult};
use crate::value::{CallbackId, Json, Value};

use super::Services;

/// Keys a mod may keep.
pub const KEEP_KEYS: usize = 256;
/// The longest key, in bytes.
pub const KEEP_KEY_BYTES: usize = 256;

/// The values kept for the session, by mod and key.
#[derive(Default)]
pub(crate) struct Dev {
    pub(crate) mode: bool,
    kept: BTreeMap<ModId, BTreeMap<String, Json>>,
}

/// A value an init made, as JSON (a structured value is as it is; a plain one written as JSON).
fn json_of(v: &Value) -> ApiResult<Json> {
    let j = match v {
        Value::Json(j) => return Ok(j.clone()),
        Value::Null => serde_json::Value::Null,
        Value::Bool(b) => serde_json::Value::Bool(*b),
        Value::Int(i) => serde_json::Value::from(*i),
        Value::Number(n) => serde_json::Number::from_f64(*n).map_or(serde_json::Value::Null, serde_json::Value::Number),
        Value::String(s) | Value::Text(s) => serde_json::Value::String(s.clone()),
        other => return Err(ApiError::argument(format!("dev.keep's init must give a value, not {}", other.kind()))),
    };
    Json::from_value(&j)
}

impl Services {
    /// Dev mode on or off (`--mod-dev`, a test run).
    pub fn set_dev_mode(&self, on: bool) {
        self.dev.borrow_mut().mode = on;
    }

    /// A stopping instance's kept values as it last held them, for its next instance (the engine's, at a reload).
    pub fn dev_kept_at_stop(&self, id: &ModId, values: Vec<(String, Json)>) {
        let mut d = self.dev.borrow_mut();
        let m = d.kept.entry(id.clone()).or_default();
        for (k, v) in values {
            m.insert(k, v);
        }
    }
}

impl DevApi for Services {
    fn keep(&self, cx: &mut CallCx<'_>, key: &str, init: CallbackId) -> ApiResult<Json> {
        if key.is_empty() || key.len() > KEEP_KEY_BYTES || key.contains('\0') {
            return Err(ApiError::argument(format!("a key is 1 to {KEEP_KEY_BYTES} bytes of text (this one is {})", key.len())));
        }
        {
            let d = self.dev.borrow();
            if let Some(v) = d.kept.get(cx.mod_id).and_then(|m| m.get(key)) {
                return Ok(v.clone());
            }
            if d.kept.get(cx.mod_id).map_or(0, BTreeMap::len) >= KEEP_KEYS {
                return Err(ApiError::limit(format!("a mod may keep {KEEP_KEYS} values")));
            }
        }
        // (no borrow held: init is the mod's code, which may call the API)
        let made = json_of(&cx.host.call_now(init)?)?;
        self.dev.borrow_mut().kept.entry(cx.mod_id.clone()).or_default().insert(key.to_owned(), made.clone());
        Ok(made)
    }

    fn enabled(&self, _cx: &mut CallCx<'_>) -> ApiResult<bool> {
        Ok(self.dev.borrow().mode)
    }
}
