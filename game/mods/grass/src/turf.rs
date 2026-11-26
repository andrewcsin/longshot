//! Simulated turf: the broad field grass the game's fluid simulation animates, the dense carpet that bends around
//! Link. Each area's turf is one resource of the game's, found from the scene manager (the named location
//! `turf.sceneManager`) and known by its class (`turf.resourceVtable`); four of its words are the player's to tune:
//! the fade start, the density (a divisor), the fewest blades and the far falloff's power.
//!
//! Each area keeps a preset of its own (the words the player changed in it), saved in `sim_turf_settings.ini` beside
//! the options file in the format the renderer's page wrote (`version 1`, a `global` line, an `area "<name>" <changed>
//! <four values>` line each), so players' presets carry over. With global multipliers on, every area's installed
//! profile is scaled instead. Ported from the renderer's `gpu/vk/menu/sim_turf_settings.h`; the renderer keeps only
//! the turf's buffers (their sizes follow the demand these words make).
//!
//! The guest memory is behind [`Guest`], so the tests run it on a map of bytes.

use std::collections::{BTreeMap, HashMap};

/// One tuned word of the turf resource: its offset, the offset of the byte whose bit 0 says the resource sets it
/// itself (else it inherits its parent's), and its row's scale (the row's number is the value times it) and range.
#[derive(Debug, Clone, Copy)]
pub struct Field {
    /// The value's offset in the resource.
    pub offset: u64,
    /// The offset of its "set here" flag byte.
    pub flag: u64,
    /// The row's number for one of the value.
    pub scale: i64,
    /// The row's least number.
    pub minimum: i64,
    /// The row's greatest number.
    pub maximum: i64,
    /// A whole number (`i32`), not a float.
    pub integer: bool,
}

/// The four words: fade start, density, fewest blades, far power (the rows' order).
pub const FIELDS: [Field; COUNT] = [
    Field { offset: 0x7c, flag: 0xb0, scale: 10, minimum: 0, maximum: 649, integer: false },
    Field { offset: 0x68, flag: 0x9c, scale: 1, minimum: 1, maximum: 500, integer: false },
    Field { offset: 0x70, flag: 0x9d, scale: 1, minimum: 0, maximum: 128, integer: true },
    Field { offset: 0x6c, flag: 0xb1, scale: 100, minimum: 0, maximum: 400, integer: false },
];
/// How many words.
pub const COUNT: usize = 4;
/// A multiplier's 1.0x (multipliers are in tenths).
pub const ONE: i64 = 10;
/// A multiplier's greatest (10.0x).
pub const MAX_FACTOR: i64 = 100;

/// How long an area must stay the same before its turf is read and set (ns).
const SETTLE_NS: i64 = 750_000_000;
/// How often the area is looked at (ns).
const SAMPLE_NS: i64 = 250_000_000;
/// How long after a change the presets are saved (ns).
pub const SAVE_AFTER_NS: i64 = 250_000_000;

/// The game's memory, as the turf reads and writes it.
pub trait Guest {
    /// `out.len()` bytes at `addr`: `false` when any may not be read.
    fn read(&self, addr: u64, out: &mut [u8]) -> bool;
    /// `bytes` written at `addr` (the pages marked written): `false` when any may not be written.
    fn write(&mut self, addr: u64, bytes: &[u8]) -> bool;
}

fn read<const N: usize>(g: &dyn Guest, addr: u64) -> Option<[u8; N]> {
    let mut b = [0; N];
    g.read(addr, &mut b).then_some(b)
}
fn read_u64(g: &dyn Guest, addr: u64) -> Option<u64> {
    read::<8>(g, addr).map(u64::from_le_bytes)
}
fn read_u32(g: &dyn Guest, addr: u64) -> Option<u32> {
    read::<4>(g, addr).map(u32::from_le_bytes)
}
fn read_u8(g: &dyn Guest, addr: u64) -> Option<u8> {
    read::<1>(g, addr).map(|b| b[0])
}
/// A non-zero pointer at `base + off`.
fn ptr(g: &dyn Guest, base: u64, off: u64) -> Option<u64> {
    read_u64(g, base.checked_add(off)?).filter(|&p| p != 0)
}

/// The game's addresses the turf starts from: the named locations (0 where this build names none: the turf is
/// then left alone).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Addrs {
    /// `turf.sceneManager`: the slot of the scene manager.
    pub manager: u64,
    /// `turf.resourceVtable`: the turf resource's class.
    pub vtable: u64,
}

/// The area's turf resource: its address and the identity word beside its class.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Scene {
    /// The resource (0: none).
    pub address: u64,
    /// Its identity (its `+8`).
    pub identity: u64,
}

/// The scene's turf resource now, or none.
#[must_use]
pub fn scene(g: &dyn Guest, a: Addrs) -> Scene {
    let found = || {
        if a.manager == 0 || a.vtable == 0 {
            return None;
        }
        let manager = ptr(g, a.manager, 0)?;
        let native = ptr(g, manager, 0xf0)?;
        let holder = ptr(g, native, 0x2a90)?;
        let resource = ptr(g, holder, 0x150)?;
        (read_u64(g, resource)? == a.vtable).then_some(())?;
        Some(Scene { address: resource, identity: read_u64(g, resource.checked_add(8)?)? })
    };
    found().unwrap_or_default()
}

/// A word and its flag byte, as the resource holds them.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Word {
    /// The value's bits.
    pub value: u32,
    /// The flag byte.
    pub flag: u8,
}

fn read_word(g: &dyn Guest, address: u64, f: &Field) -> Option<Word> {
    Some(Word { value: read_u32(g, address.checked_add(f.offset)?)?, flag: read_u8(g, address.checked_add(f.flag)?)? })
}

/// The resource's parent, through its handle and generation (as the game's getters resolve it), or 0.
fn parent(g: &dyn Guest, address: u64, vtable: u64) -> u64 {
    let found = || {
        ptr(g, address, 0x10)?;
        let link = ptr(g, address, 0x18)?;
        let generation = read_u32(g, address.checked_add(0x20)?)?;
        (read_u32(g, link.checked_add(0xc)?)? == generation).then_some(())?;
        let found = ptr(g, link, 0)?;
        (read_u64(g, found)? == vtable).then_some(found)
    };
    found().unwrap_or(0)
}

/// The value a word stands for: its own, or the nearest parent's that sets it.
fn original_value(g: &dyn Guest, vtable: u64, mut address: u64, f: &Field, mut word: Word) -> f64 {
    for _ in 0..8 {
        if word.flag & 1 != 0 {
            break;
        }
        let from = parent(g, address, vtable);
        if from == 0 || from == address {
            break;
        }
        let Some(inherited) = read_word(g, from, f) else { break };
        address = from;
        word = inherited;
    }
    if f.integer { f64::from(word.value.cast_signed()) } else { f64::from(f32::from_bits(word.value)) }
}

/// An area's saved edits: which words it changed (bit `i` for word `i`) and their rows' numbers.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Preset {
    /// The words changed.
    pub changed: u32,
    /// Their rows' numbers.
    pub values: [i64; COUNT],
}

/// What `sim_turf_settings.ini` keeps.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Config {
    /// Global multipliers on.
    pub global: bool,
    /// The multipliers, in tenths.
    pub multipliers: [i64; COUNT],
    /// Each area's preset, by its name.
    pub presets: BTreeMap<String, Preset>,
}

impl Default for Config {
    fn default() -> Self {
        Self { global: false, multipliers: [ONE; COUNT], presets: BTreeMap::new() }
    }
}

/// The file's words: a quoted one (`"Kokiri Forest"`, `\"` and `\\` inside) as its text.
fn tokens(text: &str) -> Vec<String> {
    let mut out = Vec::new();
    let mut chars = text.chars().peekable();
    while let Some(&c) = chars.peek() {
        if c.is_whitespace() {
            chars.next();
        } else if c == '"' {
            chars.next();
            let mut t = String::new();
            while let Some(c) = chars.next() {
                match c {
                    '\\' => {
                        if let Some(n) = chars.next() {
                            t.push(n);
                        }
                    }
                    '"' => break,
                    c => t.push(c),
                }
            }
            out.push(t);
        } else {
            let mut t = String::new();
            while let Some(&c) = chars.peek().filter(|c| !c.is_whitespace()) {
                t.push(c);
                chars.next();
            }
            out.push(t);
        }
    }
    out
}

impl Config {
    /// The file's text read: a file of another version, or none, is the defaults; a line cut short ends the read.
    #[must_use]
    pub fn parse(text: &str) -> Self {
        let mut c = Self::default();
        let t = tokens(text);
        let mut it = t.iter().map(String::as_str);
        if it.next() != Some("version") || it.next() != Some("1") {
            return c;
        }
        let num = |it: &mut dyn Iterator<Item = &str>| it.next().and_then(|s| s.parse::<i64>().ok());
        while let Some(key) = it.next() {
            match key {
                "global" => {
                    let Some(on) = num(&mut it) else { break };
                    let mut m = [0; COUNT];
                    for v in &mut m {
                        match num(&mut it) {
                            Some(n) => *v = n.clamp(0, MAX_FACTOR),
                            None => return c,
                        }
                    }
                    c.global = on == 1;
                    c.multipliers = m;
                }
                "area" => {
                    let Some(area) = it.next().map(str::to_owned) else { break };
                    let Some(changed) = num(&mut it) else { break };
                    let mut p = Preset::default();
                    for (i, v) in p.values.iter_mut().enumerate() {
                        match num(&mut it) {
                            Some(n) => *v = n.clamp(FIELDS[i].minimum, FIELDS[i].maximum),
                            None => return c,
                        }
                    }
                    let Ok(changed) = u32::try_from(changed) else { continue };
                    if area.is_empty() || area.len() >= 100 || changed >= 1 << COUNT {
                        continue;
                    }
                    p.changed = changed;
                    c.presets.insert(area, p);
                }
                // (a line of a later writer: its words up to the next known one are passed over)
                _ => {}
            }
        }
        c
    }

    /// The file's text.
    #[must_use]
    pub fn text(&self) -> String {
        use std::fmt::Write as _;
        let mut out = format!("version 1\nglobal {}", u8::from(self.global));
        for m in self.multipliers {
            let _ = write!(out, " {m}");
        }
        out.push('\n');
        for (area, p) in &self.presets {
            let quoted = area.replace('\\', "\\\\").replace('"', "\\\"");
            let _ = write!(out, "area \"{quoted}\" {}", p.changed);
            for v in p.values {
                let _ = write!(out, " {v}");
            }
            out.push('\n');
        }
        out
    }
}

/// The area and its turf resource.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
struct Location {
    scene: Scene,
    area: String,
}

#[derive(Debug, Clone, Default)]
struct Resource {
    scene: Scene,
    original: [Word; COUNT],
    applied: [Word; COUNT],
    baseline: [f64; COUNT],
}

/// The words for a profile's values under the multipliers: the fade held to 0..64.9, the density divided (a zero
/// multiplier a large divisor, near no turf), the blades rounded to 0..128, the power held to 0..20.
#[must_use]
pub fn scaled(base: [f64; COUNT], multipliers: [i64; COUNT]) -> [f64; COUNT] {
    let factor = |i: usize| multipliers[i] as f64 / ONE as f64;
    let density = if multipliers[1] == 0 { base[1].max(1_000_000.0) } else { (base[1] / factor(1)).max(1.0) };
    [
        (base[0] * factor(0)).clamp(0.0, 64.9),
        density,
        (base[2] * factor(2)).round().clamp(0.0, 128.0),
        (base[3] * factor(3)).clamp(0.0, 20.0),
    ]
}

/// The turf's state: the presets, the area it was last set for, and the resources it changed.
#[derive(Debug, Default)]
pub struct Turf {
    /// The settings and the presets.
    pub cfg: Config,
    /// The rows' numbers now: the area's preset, or its installed profile (valid while [`Turf::ready`]).
    pub values: [i64; COUNT],
    ready: bool,
    location: Location,
    candidate: Location,
    stable_since: i64,
    next_sample: i64,
    resources: HashMap<u64, Resource>,
    dirty: bool,
    dirty_at: i64,
}

impl Turf {
    /// With the presets and settings of `cfg`.
    #[must_use]
    pub fn new(cfg: Config) -> Self {
        Self { cfg, ..Self::default() }
    }

    /// An area's turf has been read and set, and the rows show it.
    #[must_use]
    pub fn ready(&self) -> bool {
        self.ready
    }

    /// The area the turf was last set for (empty before any).
    #[must_use]
    pub fn area(&self) -> &str {
        &self.location.area
    }

    fn observe(g: &dyn Guest, a: Addrs, area: &str) -> Location {
        let scene = scene(g, a);
        if scene.address == 0 || area.is_empty() {
            return Location::default();
        }
        Location { scene, area: area.to_owned() }
    }

    fn matches(&self, g: &dyn Guest, a: Addrs, area: &str) -> bool {
        self.ready && Self::observe(g, a, area) == self.location
    }

    fn mark_dirty(&mut self, now: i64) {
        self.dirty = true;
        self.dirty_at = now;
    }

    /// The presets' text when a change waits to be saved and [`SAVE_AFTER_NS`] passed since it (`force`: at once);
    /// the caller writes it and tells [`Turf::saved`].
    #[must_use]
    pub fn to_save(&self, now: i64, force: bool) -> Option<String> {
        (self.dirty && (force || now.saturating_sub(self.dirty_at) >= SAVE_AFTER_NS)).then(|| self.cfg.text())
    }

    /// The text of [`Turf::to_save`] was written (`ok`), or not: tried again after the next change.
    pub fn saved(&mut self, ok: bool) {
        if ok {
            self.dirty = false;
        }
    }

    fn capture(&mut self, g: &dyn Guest, a: Addrs, current: Scene) -> bool {
        let mut observed = [Word::default(); COUNT];
        for (o, f) in observed.iter_mut().zip(&FIELDS) {
            let Some(w) = read_word(g, current.address, f) else { return false };
            *o = w;
        }
        if scene(g, a) != current {
            return false;
        }
        // (a map can reuse a cached resource: the baseline stays for the words that still hold our writes)
        let r = self.resources.entry(current.address).or_default();
        for (i, f) in FIELDS.iter().enumerate() {
            if r.scene != current || observed[i] != r.applied[i] {
                r.original[i] = observed[i];
                r.baseline[i] = original_value(g, a.vtable, current.address, f, observed[i]);
            }
        }
        r.scene = current;
        r.applied = observed;
        true
    }

    fn preset(&self) -> Preset {
        self.cfg.presets.get(&self.location.area).copied().unwrap_or_default()
    }

    /// Whether the area has edits of its own to clear (the Reset row's).
    #[must_use]
    pub fn can_reset(&self) -> bool {
        self.ready && !self.cfg.global && self.preset().changed != 0
    }

    /// The words set as the settings and the area's preset say, where they differ from what is there.
    pub fn apply(&mut self, g: &mut dyn Guest, a: Addrs, area: &str) {
        if !self.matches(g, a, area) {
            return;
        }
        let preset = self.preset();
        let (global, multipliers) = (self.cfg.global, self.cfg.multipliers);
        let at = self.location.scene;
        let Some(r) = self.resources.get_mut(&at.address) else { return };
        let adjusted = scaled(r.baseline, multipliers);
        for (i, f) in FIELDS.iter().enumerate() {
            let mut target = r.original[i];
            let edit = if global { multipliers[i] != ONE } else { preset.changed & (1 << i) != 0 };
            let value = if global { adjusted[i] } else { preset.values[i] as f64 / f.scale as f64 };
            let profile_ok = r.baseline[i].is_finite() && (i != 1 || r.baseline[i] > 0.0);
            if edit && value.is_finite() && (!global || profile_ok) {
                target.value = if f.integer { (value as i32).cast_unsigned() } else { (value as f32).to_bits() };
                target.flag |= 1;
            }
            if target == r.applied[i] || scene(g, a) != at {
                continue;
            }
            let (Some(va), Some(fa)) = (at.address.checked_add(f.offset), at.address.checked_add(f.flag)) else {
                continue;
            };
            if !g.write(va, &target.value.to_le_bytes()) {
                continue;
            }
            if g.write(fa, &[target.flag]) {
                r.applied[i] = target;
            } else if scene(g, a) == at {
                // (the flag refused: the value back as it was, so the pair stays whole)
                g.write(va, &r.applied[i].value.to_le_bytes());
            }
        }
    }

    /// The words as the game had them before any change, written back (the mod stopping).
    pub fn restore(&mut self, g: &mut dyn Guest, a: Addrs) {
        let at = self.location.scene;
        if at.address == 0 || scene(g, a) != at {
            return;
        }
        let Some(r) = self.resources.get_mut(&at.address) else { return };
        for (i, f) in FIELDS.iter().enumerate() {
            if r.applied[i] == r.original[i] {
                continue;
            }
            let (Some(va), Some(fa)) = (at.address.checked_add(f.offset), at.address.checked_add(f.flag)) else {
                continue;
            };
            if g.write(va, &r.original[i].value.to_le_bytes()) && g.write(fa, &[r.original[i].flag]) {
                r.applied[i] = r.original[i];
            }
        }
    }

    fn display_values(&mut self) {
        if !self.ready {
            return;
        }
        let Some(r) = self.resources.get(&self.location.scene.address) else { return };
        let preset = self.preset();
        for (i, f) in FIELDS.iter().enumerate() {
            let base = if r.baseline[i].is_finite() { r.baseline[i] * f.scale as f64 } else { f.minimum as f64 };
            self.values[i] = if preset.changed & (1 << i) != 0 {
                preset.values[i]
            } else {
                base.clamp(f.minimum as f64, f.maximum as f64).round() as i64
            };
        }
    }

    /// The area looked at, every [`SAMPLE_NS`]: once it has stayed the same for [`SETTLE_NS`], its turf is read and
    /// set. `area` is the map's name (empty: none). True when [`Turf::ready`] or [`Turf::values`] changed.
    pub fn tick(&mut self, now: i64, g: &mut dyn Guest, a: Addrs, area: &str) -> bool {
        if now < self.next_sample {
            return false;
        }
        self.next_sample = now.saturating_add(SAMPLE_NS);
        let observed = Self::observe(g, a, area);
        if observed != self.candidate {
            let was_ready = self.ready;
            self.ready = false;
            if observed.scene.address == 0 {
                self.location = Location::default();
            }
            self.candidate = observed;
            self.stable_since = now;
            return was_ready;
        }
        if observed.scene.address == 0 || now.saturating_sub(self.stable_since) < SETTLE_NS || self.ready {
            return false;
        }
        if !self.capture(g, a, observed.scene) {
            return false;
        }
        if self.location != observed {
            self.location = observed;
            let how = if self.cfg.global {
                "global multipliers"
            } else if self.preset().changed != 0 {
                "saved area preset"
            } else {
                "installed profile"
            };
            host_sys::log::info(&format!("simulated turf: {} ({how})", self.location.area));
        }
        self.ready = true;
        self.display_values();
        self.apply(g, a, area);
        true
    }

    /// Global multipliers turned on or off.
    pub fn set_global(&mut self, now: i64, on: bool, g: &mut dyn Guest, a: Addrs, area: &str) {
        self.cfg.global = on;
        if !on {
            self.display_values();
        }
        self.mark_dirty(now);
        self.apply(g, a, area);
    }

    /// A multiplier set (`index` 0 to 3, in tenths).
    pub fn set_multiplier(&mut self, now: i64, index: usize, v: i64, g: &mut dyn Guest, a: Addrs, area: &str) {
        let Some(m) = self.cfg.multipliers.get_mut(index) else { return };
        *m = v.clamp(0, MAX_FACTOR);
        self.mark_dirty(now);
        self.apply(g, a, area);
    }

    /// A word's row set to `v` in the area now: kept in its preset and set. False (nothing changed) while no area's
    /// turf is ready, or another area's is: the row then goes back to [`Turf::values`].
    pub fn set_value(&mut self, now: i64, index: usize, v: i64, g: &mut dyn Guest, a: Addrs, area: &str) -> bool {
        let Some(f) = FIELDS.get(index) else { return false };
        if !self.matches(g, a, area) {
            return false;
        }
        let v = v.clamp(f.minimum, f.maximum);
        self.values[index] = v;
        let p = self.cfg.presets.entry(self.location.area.clone()).or_default();
        p.changed |= 1 << index;
        p.values[index] = v;
        self.mark_dirty(now);
        self.apply(g, a, area);
        true
    }

    /// The area's edits cleared: its installed profile again. False when it has none, or no area is ready.
    pub fn reset_area(&mut self, now: i64, g: &mut dyn Guest, a: Addrs, area: &str) -> bool {
        if !self.can_reset() || !self.matches(g, a, area) {
            return false;
        }
        self.cfg.presets.remove(&self.location.area);
        self.mark_dirty(now);
        self.display_values();
        self.apply(g, a, area);
        true
    }
}

#[cfg(test)]
mod tests;
