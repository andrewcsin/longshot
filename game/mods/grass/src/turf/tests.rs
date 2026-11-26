//! The turf on a map of bytes: the resource found from the named locations, its words set from a preset and from the
//! multipliers, inherited words read from the parent, the presets' file read and written as the renderer's page did.
//! (Ported from tests/sim_turf_settings_test.cpp, which ran the renderer's page over a stand-in host.)

use super::*;

#[derive(Default)]
struct Mem {
    bytes: HashMap<u64, u8>,
    refuse_writes: bool,
}

impl Mem {
    fn put(&mut self, addr: u64, b: &[u8]) {
        for (i, v) in b.iter().enumerate() {
            self.bytes.insert(addr + i as u64, *v);
        }
    }
    fn put_u64(&mut self, addr: u64, v: u64) {
        self.put(addr, &v.to_le_bytes());
    }
    fn put_u32(&mut self, addr: u64, v: u32) {
        self.put(addr, &v.to_le_bytes());
    }
    fn get_u32(&self, addr: u64) -> u32 {
        let mut b = [0; 4];
        assert!(self.read(addr, &mut b));
        u32::from_le_bytes(b)
    }
    fn get_f32(&self, addr: u64) -> f32 {
        f32::from_bits(self.get_u32(addr))
    }
    fn flag(&self, addr: u64) -> u8 {
        self.bytes[&addr]
    }
}

impl Guest for Mem {
    fn read(&self, addr: u64, out: &mut [u8]) -> bool {
        for (i, o) in out.iter_mut().enumerate() {
            let Some(b) = self.bytes.get(&(addr + i as u64)) else { return false };
            *o = *b;
        }
        true
    }
    fn write(&mut self, addr: u64, bytes: &[u8]) -> bool {
        if self.refuse_writes {
            return false;
        }
        self.put(addr, bytes);
        true
    }
}

const ADDRS: Addrs = Addrs { manager: 0x1000, vtable: 0x84b4_3228 };
const RES: u64 = 0x5000;
const PARENT: u64 = 0x6000;
const LINK: u64 = 0x7000;

/// A scene whose turf resource is at `RES`: fade 12.0, density 4.0, blades 8, power 1.5, each set in it.
fn world() -> Mem {
    let mut m = Mem::default();
    m.put_u64(0x1000, 0x2000);
    m.put_u64(0x2000 + 0xf0, 0x3000);
    m.put_u64(0x3000 + 0x2a90, 0x4000);
    m.put_u64(0x4000 + 0x150, RES);
    resource(&mut m, RES, 0xabc, [12.0, 4.0, 8.0, 1.5], 1);
    m
}

fn resource(m: &mut Mem, at: u64, identity: u64, v: [f32; 4], flag: u8) {
    m.put_u64(at, ADDRS.vtable);
    m.put_u64(at + 8, identity);
    m.put_u64(at + 0x10, 0);
    m.put_u64(at + 0x18, 0);
    m.put_u32(at + 0x20, 0);
    for (i, f) in FIELDS.iter().enumerate() {
        let bits = if f.integer { (v[i] as i32).cast_unsigned() } else { v[i].to_bits() };
        m.put_u32(at + f.offset, bits);
        m.put(at + f.flag, &[flag]);
    }
}

/// Ticks until the area's turf is ready (the area settles), from `t`; the time after.
fn settle(t: &mut Turf, m: &mut Mem, area: &str, mut now: i64) -> i64 {
    for _ in 0..8 {
        t.tick(now, m, ADDRS, area);
        now += SAMPLE_NS;
        if t.ready() {
            return now;
        }
    }
    panic!("the turf never settled");
}

#[test]
fn the_resource_is_found_from_the_named_locations_alone() {
    let m = world();
    assert_eq!(scene(&m, ADDRS), Scene { address: RES, identity: 0xabc });
    assert_eq!(scene(&m, Addrs { manager: 0, ..ADDRS }), Scene::default(), "a build that names none: no turf");
    assert_eq!(scene(&m, Addrs { vtable: 0x1234, ..ADDRS }), Scene::default(), "another class: not the turf");
}

#[test]
fn an_area_shows_its_installed_profile_and_changes_nothing_by_itself() {
    let mut m = world();
    let mut t = Turf::default();
    assert!(!t.tick(0, &mut m, ADDRS, "Hyrule Field"), "not settled at the first look");
    settle(&mut t, &mut m, "Hyrule Field", SAMPLE_NS);
    assert_eq!(t.values, [120, 4, 8, 150]);
    assert_eq!(m.get_f32(RES + 0x7c), 12.0, "untouched");
    assert!(!t.can_reset());
}

#[test]
fn a_rows_value_is_kept_in_the_area_and_written() {
    let mut m = world();
    let mut t = Turf::default();
    let now = settle(&mut t, &mut m, "Hyrule Field", 0);
    assert!(t.set_value(now, 0, 300, &mut m, ADDRS, "Hyrule Field"));
    assert_eq!(m.get_f32(RES + 0x7c), 30.0);
    assert_eq!(t.cfg.presets["Hyrule Field"], Preset { changed: 1, values: [300, 0, 0, 0] });
    assert!(t.can_reset());
    assert!(t.to_save(now, false).is_none(), "saved a little later");
    let text = t.to_save(now + SAVE_AFTER_NS, false).expect("then saved");
    assert_eq!(text, "version 1\nglobal 0 10 10 10 10\narea \"Hyrule Field\" 1 300 0 0 0\n");
    t.saved(true);
    assert!(t.to_save(now + SAVE_AFTER_NS, true).is_none());

    assert!(t.reset_area(now, &mut m, ADDRS, "Hyrule Field"));
    assert_eq!(m.get_f32(RES + 0x7c), 12.0, "the profile's again");
    assert_eq!(t.values[0], 120);
    assert!(t.cfg.presets.is_empty());
}

#[test]
fn a_value_is_refused_while_no_area_is_ready() {
    let mut m = world();
    let mut t = Turf::default();
    assert!(!t.set_value(0, 0, 300, &mut m, ADDRS, "Hyrule Field"));
    let now = settle(&mut t, &mut m, "Hyrule Field", 0);
    assert!(!t.set_value(now, 0, 300, &mut m, ADDRS, "Kokiri Forest"), "another area now");
    assert_eq!(m.get_f32(RES + 0x7c), 12.0);
}

#[test]
fn global_multipliers_scale_every_profile() {
    let mut m = world();
    let mut t = Turf::default();
    let now = settle(&mut t, &mut m, "Hyrule Field", 0);
    t.set_global(now, true, &mut m, ADDRS, "Hyrule Field");
    assert_eq!(m.get_f32(RES + 0x7c), 12.0, "1.0x everywhere: nothing changed");
    t.set_multiplier(now, 0, 20, &mut m, ADDRS, "Hyrule Field");
    t.set_multiplier(now, 1, 20, &mut m, ADDRS, "Hyrule Field");
    t.set_multiplier(now, 2, 25, &mut m, ADDRS, "Hyrule Field");
    t.set_multiplier(now, 3, 0, &mut m, ADDRS, "Hyrule Field");
    assert_eq!(m.get_f32(RES + 0x7c), 24.0);
    assert_eq!(m.get_f32(RES + 0x68), 2.0, "twice the density: half the divisor");
    assert_eq!(m.get_u32(RES + 0x70), 20);
    assert_eq!(m.get_f32(RES + 0x6c), 0.0);
    t.set_multiplier(now, 1, 0, &mut m, ADDRS, "Hyrule Field");
    assert_eq!(m.get_f32(RES + 0x68), 1_000_000.0, "no density: a large divisor");
    t.set_global(now, false, &mut m, ADDRS, "Hyrule Field");
    assert_eq!(m.get_f32(RES + 0x7c), 12.0, "the area's own again");
}

#[test]
fn an_inherited_word_reads_its_parents_value() {
    let mut m = world();
    resource(&mut m, RES, 0xabc, [0.0, 4.0, 8.0, 1.5], 0);
    resource(&mut m, PARENT, 0xdef, [33.0, 4.0, 8.0, 1.5], 1);
    m.put_u64(RES + 0x10, 1);
    m.put_u64(RES + 0x18, LINK);
    m.put_u32(RES + 0x20, 7);
    m.put_u32(LINK + 0xc, 7);
    m.put_u64(LINK, PARENT);
    let mut t = Turf::default();
    let now = settle(&mut t, &mut m, "Hyrule Field", 0);
    assert_eq!(t.values[0], 330, "the parent's fade");
    t.set_value(now, 0, 100, &mut m, ADDRS, "Hyrule Field");
    assert_eq!(m.get_f32(RES + 0x7c), 10.0);
    assert_eq!(m.flag(RES + 0xb0) & 1, 1, "set here now");
    m.put_u32(LINK + 0xc, 8);
    assert_eq!(parent(&m, RES, ADDRS.vtable), 0, "a stale generation: no parent");
}

#[test]
fn a_new_area_is_read_again_and_stopping_puts_the_game_values_back() {
    let mut m = world();
    let mut t = Turf::new(Config::parse("version 1\narea \"Kokiri Forest\" 2 0 50 0 0\n"));
    let now = settle(&mut t, &mut m, "Hyrule Field", 0);
    assert_eq!(m.get_f32(RES + 0x68), 4.0);
    let now = settle(&mut t, &mut m, "Kokiri Forest", now);
    assert_eq!(m.get_f32(RES + 0x68), 50.0, "its preset");
    assert_eq!(t.values, [120, 50, 8, 150]);
    t.restore(&mut m, ADDRS);
    assert_eq!(m.get_f32(RES + 0x68), 4.0);
    assert_eq!(m.flag(RES + 0x9c), 1);
    let _ = now;
}

#[test]
fn a_refused_write_changes_nothing_it_says_it_did() {
    let mut m = world();
    let mut t = Turf::default();
    let now = settle(&mut t, &mut m, "Hyrule Field", 0);
    m.refuse_writes = true;
    t.set_value(now, 0, 300, &mut m, ADDRS, "Hyrule Field");
    m.refuse_writes = false;
    t.apply(&mut m, ADDRS, "Hyrule Field");
    assert_eq!(m.get_f32(RES + 0x7c), 30.0, "written once it can be");
}

#[test]
fn the_presets_file_reads_back_as_written() {
    let text = "version 1\nglobal 1 20 10 0 100\narea \"Kokiri \\\"Forest\\\"\" 5 100 2 0 300\narea \"Hyrule Field\" 1 649 1 0 0\n";
    let c = Config::parse(text);
    assert!(c.global);
    assert_eq!(c.multipliers, [20, 10, 0, 100]);
    assert_eq!(c.presets["Kokiri \"Forest\""], Preset { changed: 5, values: [100, 2, 0, 300] });
    assert_eq!(Config::parse(&c.text()), c);
    assert_eq!(Config::parse("version 2\nglobal 1 20 10 0 100\n"), Config::default(), "another version: defaults");
    let odd = Config::parse("version 1\nglobal 1 999 -5 10 10\narea \"X\" 99 1 1 1 1\narea \"Y\" 1 9999 0 0 0\n");
    assert_eq!(odd.multipliers, [100, 0, 10, 10], "held to 0 to 10.0x");
    assert!(!odd.presets.contains_key("X"), "a changed mask past the four words");
    assert_eq!(odd.presets["Y"].values, [649, 1, 0, 0], "held to the rows' ranges");
}
