//! Custom fog profiles in the game's settings document. Each area keeps its own values while the
//! named presets and the master switch apply everywhere.

use std::{fmt::Write as _, path::Path};

use crate::options_store::OptionsDoc;

pub(crate) const GLOBAL: &str = "fog_use_global_settings";
pub(crate) const PRESET: &str = "fog_preset";
const IMPORTED: &str = "fog_profiles_imported";
pub(crate) const CUSTOM: &str = "5";

#[derive(Clone, Copy)]
pub(crate) struct Field {
    pub key: &'static str,
    pub stock: &'static str,
    min: i32,
    max: i32,
}

const fn field(key: &'static str, stock: &'static str, min: i32, max: i32) -> Field {
    Field { key, stock, min, max }
}

// The order is also the field order of the pre-mod-API fog settings file.
pub(crate) const GROUND: [Field; 8] = [
    field("fog_ground_enabled", "-1", -1, 1),
    field("fog_ground_near_density", "-1", 0, 2000),
    field("fog_ground_far_density", "-1", 0, 2000),
    field("fog_ground_noise", "-1", 0, 300),
    field("fog_ground_scattering", "-1", 0, 50),
    field("fog_ground_rayleigh", "-1", 0, 50),
    field("fog_ground_absorption", "-11", -10, 30),
    field("fog_ground_emission", "-1", 0, 50),
];
pub(crate) const SKY: [Field; 8] = [
    field("fog_sky_enabled", "-1", -1, 1),
    field("fog_sky_near_density", "-1", 0, 2000),
    field("fog_sky_far_density", "-1", 0, 2000),
    field("fog_sky_noise", "-1", 0, 300),
    field("fog_sky_scattering", "-1", 0, 50),
    field("fog_sky_rayleigh", "-1", 0, 50),
    field("fog_sky_absorption", "-11", -10, 30),
    field("fog_sky_emission", "-1", 0, 50),
];

pub(crate) fn fields() -> impl Iterator<Item = Field> {
    GROUND.into_iter().chain(SKY)
}

pub(crate) fn get(key: &str) -> Option<Field> {
    fields().find(|f| f.key == key)
}

pub(crate) fn area_prefix(area: &str) -> String {
    if area.is_empty() {
        return String::new();
    }
    let mut prefix = String::from("fog_area_");
    for byte in area.bytes() {
        let _ = write!(prefix, "{byte:02x}");
    }
    prefix.push('_');
    prefix
}

pub(crate) fn area_value(doc: &OptionsDoc, prefix: &str, field: Field) -> String {
    if prefix.is_empty() {
        return field.stock.to_owned();
    }
    doc.value_text(&format!("{prefix}{}", field.key)).unwrap_or(field.stock).to_owned()
}

fn normalized(field: Field, value: i32) -> String {
    if value == -1001 || field.stock.parse() == Ok(value) {
        field.stock.to_owned()
    } else {
        value.clamp(field.min, field.max).to_string()
    }
}

/// Rows in a legacy settings.ini before fog had its own file.
pub(crate) fn legacy_lines(doc: &mut OptionsDoc) -> bool {
    let mut changed = false;
    let mut custom = false;
    for field in fields() {
        let Some(old) = doc.value_text(field.key) else { continue };
        let v = normalized(field, old.trim().parse::<i32>().unwrap_or_else(|_| field.stock.parse().unwrap_or(-1)));
        custom |= v != field.stock;
        if old != v {
            doc.set(field.key, &v);
            changed = true;
        }
    }
    if custom && doc.value_text(PRESET).is_none_or(|v| v == "0") {
        doc.set(PRESET, CUSTOM);
        doc.set(GLOBAL, "1");
        changed = true;
    }
    changed
}

fn legacy_profile(doc: &mut OptionsDoc, prefix: &str, text: &str) {
    let Some(values) = text.split_whitespace().map(|value| value.parse::<i32>().ok()).collect::<Option<Vec<_>>>()
    else {
        return;
    };
    if values.len() != GROUND.len() + SKY.len() {
        return;
    }
    for (field, value) in fields().zip(values) {
        let value = normalized(field, value);
        if prefix.is_empty() || value != field.stock {
            doc.set(&format!("{prefix}{}", field.key), &value);
        }
    }
}

/// The previous branch's version 1 file. The old file is kept for older builds; the marker makes
/// the import one-time even after every fog setting was reset to its default.
pub(crate) fn import(doc: &mut OptionsDoc, dir: &Path) -> bool {
    if doc.value_text(IMPORTED).is_some() {
        return false;
    }
    let Ok(text) = std::fs::read_to_string(dir.join("fog_settings.ini")) else { return false };
    let mut lines = text.lines();
    if lines.next() != Some("version 1") {
        return false;
    }
    for line in lines {
        let Some((key, value)) = line.split_once(' ') else { continue };
        match key {
            "master" | "use_global" => {
                if let Ok(value) = value.trim().parse::<i32>() {
                    let key = if key == "master" { "fog_volumetric_off" } else { GLOBAL };
                    doc.set(key, if value == 0 { "0" } else { "1" });
                }
            }
            "preset" => {
                if let Ok(value) = value.trim().parse::<i32>() {
                    doc.set(PRESET, &value.clamp(0, 5).to_string());
                }
            }
            "global" => legacy_profile(doc, "", value),
            "area" => {
                // Map names in the previous file are std::quoted and have no embedded quote or escape.
                let Some((area, saved)) = value.strip_prefix('"').and_then(|v| v.split_once('"')) else { continue };
                if !area.is_empty() && area.len() < 100 {
                    legacy_profile(doc, &area_prefix(area), saved);
                }
            }
            _ => {}
        }
    }
    doc.set(IMPORTED, "1");
    true
}
