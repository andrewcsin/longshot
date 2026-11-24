use std::collections::BTreeMap;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};

use api::ModId;
use api::disk::MemDisk;
use api::manifest::{Reader, file, parse};
use api::perms::Grants;
use api::services::Services;
use api::services::host::{GameMemory, Hosts, MemPart};
use api::settings::{SettingValue, Store};
use game_sites::MainThread;

use super::*;

const ROOT: u64 = 0x1000_0000;
const EFFECTS: u64 = ROOT + 0x1000;
const MANAGER: u64 = ROOT + 0x2000;
const REPLACEMENT: u64 = ROOT + 0x3000;

#[derive(Default)]
struct Memory {
    bytes: Mutex<BTreeMap<u64, u8>>,
    fail_write: AtomicBool,
}

impl Memory {
    fn put(&self, address: u64, bytes: &[u8]) {
        self.bytes.lock().unwrap().extend((address..).zip(bytes.iter().copied()));
    }

    fn set_pointer(&self, address: u64, value: u64) {
        self.put(address, &value.to_le_bytes());
    }

    fn enabled(&self, manager: u64) -> u8 {
        self.bytes.lock().unwrap()[&(manager + layout::ENABLED)]
    }
}

impl GameMemory for Memory {
    fn part(&self, address: u64, len: u64) -> MemPart {
        let bytes = self.bytes.lock().unwrap();
        if (address..address + len).all(|a| bytes.contains_key(&a)) { MemPart::Heap } else { MemPart::Unmapped }
    }

    fn parts(&self) -> Vec<(u64, u64, MemPart)> {
        Vec::new()
    }

    fn copy_out(&self, address: u64, out: &mut [u8]) -> bool {
        let bytes = self.bytes.lock().unwrap();
        for (addr, value) in (address..).zip(out) {
            let Some(&v) = bytes.get(&addr) else { return false };
            *value = v;
        }
        true
    }

    fn copy_in(&self, address: u64, data: &[u8]) -> bool {
        assert!(address == MANAGER + layout::ENABLED || address == REPLACEMENT + layout::ENABLED);
        assert_eq!(data.len(), 1);
        if self.fail_write.swap(false, Ordering::Relaxed) {
            return false;
        }
        self.put(address, data);
        true
    }

    fn main_base(&self) -> u64 {
        0
    }

    fn main_code_end(&self) -> u64 {
        0
    }

    fn heap_base(&self) -> u64 {
        ROOT
    }
}

#[test]
fn the_two_settings_keep_their_saved_keys_and_default_off() {
    let manifest = manifest();
    let [simulation, mist] = manifest.settings.as_ref() else { panic!("two fluid effect settings") };
    assert_eq!((simulation.key.as_ref(), mist.key.as_ref()), (FLUID_SIMULATION_OFF, "ground_mist_off"));
    for setting in [simulation, mist] {
        assert_eq!(setting.store, Store::Options);
        assert!(setting.preset_exempt);
        assert_eq!(setting.default, SettingValue::Bool(false));
        assert_eq!(setting.section.tab, "graphics");
        assert_eq!(setting.section.heading, "detail");
    }
}

#[test]
fn the_live_setting_stops_and_resumes_a_valid_manager() {
    let memory = Arc::new(Memory::default());
    memory.set_pointer(layout::EFFECT_ROOT, ROOT);
    memory.set_pointer(ROOT + layout::EFFECTS, EFFECTS);
    memory.set_pointer(EFFECTS + layout::MANAGER, MANAGER);
    memory.set_pointer(MANAGER, layout::MANAGER_VTABLE);
    memory.put(MANAGER + layout::ENABLED, &[1]);

    let main = MainThread::for_tests();
    let mut services = Services::for_tests(Arc::new(MemDisk::new()));
    services.set_hosts(Hosts { memory: Some(memory.clone()), ..Hosts::default() });
    let json = file::to_value(include_bytes!("../mod.toml")).unwrap().to_string();
    let manifest = Arc::new(parse(json.as_bytes(), Reader::System).unwrap());
    let id = ModId::new(manifest.id.as_str());
    let grants = Grants::default();
    services.mod_starting(&main, &id, &manifest, &grants, true);
    let mut cx = services.cx(&main, &id, grants);
    let mut fluid = FluidEffects::default();
    fluid.start(&mut cx).unwrap();

    fluid.frame(&mut cx);
    assert_eq!(memory.enabled(MANAGER), 1);

    fluid.simulation_off = true;
    fluid.frame(&mut cx);
    assert_eq!(memory.enabled(MANAGER), 0);
    fluid.simulation_off = false;
    fluid.frame(&mut cx);
    assert_eq!(memory.enabled(MANAGER), 1);

    // Clearing the stop still resumes a manager that was already stopped when we saw it.
    memory.put(MANAGER + layout::ENABLED, &[0]);
    fluid.simulation_off = true;
    fluid.frame(&mut cx);
    memory.set_pointer(EFFECTS + layout::MANAGER, REPLACEMENT);
    memory.set_pointer(REPLACEMENT, 0);
    memory.put(REPLACEMENT + layout::ENABLED, &[0]);
    fluid.simulation_off = false;
    fluid.frame(&mut cx);
    assert_eq!(memory.enabled(REPLACEMENT), 0, "a different object is never written");

    memory.set_pointer(REPLACEMENT, layout::MANAGER_VTABLE);
    memory.fail_write.store(true, Ordering::Relaxed);
    fluid.frame(&mut cx);
    assert_eq!(memory.enabled(REPLACEMENT), 0);
    fluid.frame(&mut cx);
    assert_eq!(memory.enabled(REPLACEMENT), 1, "the failed resume is retried");
    memory.put(REPLACEMENT + layout::ENABLED, &[0]);
    fluid.frame(&mut cx);
    assert_eq!(memory.enabled(REPLACEMENT), 0, "a completed resume is applied once");
}
