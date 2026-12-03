//! Stops the game's native fluid manager at acquire. The ground mist setting is read by the renderer's draw filter.

use api::mods::{Mod, ModCx, ModError};
use api::services::ModApi;

const FLUID_SIMULATION_OFF: &str = "fluid_simulation_off";

mod layout {
    // the game's Effects root and fluid manager, in the supported image.
    pub const EFFECT_ROOT: u64 = 0x84e5_e258;
    pub const EFFECTS: u64 = 0x1e8;
    pub const MANAGER: u64 = 0xb68;
    pub const MANAGER_VTABLE: u64 = 0x84ba_a238;
    pub const ENABLED: u64 = 0x30;
}

fn read_u64(api: &mut ModApi<'_>, address: u64) -> Option<u64> {
    let mut bytes = [0; 8];
    api.memory_read_now(address, &mut bytes).ok()?;
    Some(u64::from_le_bytes(bytes))
}

fn read_pointer(api: &mut ModApi<'_>, address: u64) -> Option<u64> {
    read_u64(api, address).filter(|&pointer| pointer != 0)
}

fn manager_flag(api: &mut ModApi<'_>) -> Option<(u64, u8)> {
    let root = read_pointer(api, layout::EFFECT_ROOT)?;
    let effects = read_pointer(api, root.checked_add(layout::EFFECTS)?)?;
    let manager = read_pointer(api, effects.checked_add(layout::MANAGER)?)?;
    if read_u64(api, manager)? != layout::MANAGER_VTABLE {
        return None;
    }
    let address = manager.checked_add(layout::ENABLED)?;
    let mut enabled = [0];
    api.memory_read_now(address, &mut enabled).ok()?;
    Some((address, enabled[0]))
}

/// The game-side state of the simulation switch.
#[derive(Debug, Default)]
pub struct FluidEffects {
    simulation_off: bool,
    resume_requested: bool,
}

impl FluidEffects {
    fn read_setting(&mut self, cx: &mut ModCx<'_>) {
        self.simulation_off = cx.settings().get_bool(FLUID_SIMULATION_OFF).unwrap_or_default();
    }

    fn update(&mut self, api: &mut ModApi<'_>) {
        if !self.simulation_off && !self.resume_requested {
            return;
        }
        let Some((address, enabled)) = manager_flag(api) else { return };
        if self.simulation_off {
            // The manager may already be stopped. Clearing the switch still needs to resume it.
            self.resume_requested = true;
            if enabled != 0 {
                let _ = api.memory_write_now(address, &[0]);
            }
        } else if enabled != 0 || api.memory_write_now(address, &[1]).is_ok() {
            self.resume_requested = false;
        }
    }
}

impl Mod for FluidEffects {
    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        self.read_setting(cx);
        Ok(())
    }

    fn frame(&mut self, cx: &mut ModCx<'_>) {
        self.update(&mut cx.api);
    }

    fn setting_changed(&mut self, cx: &mut ModCx<'_>, key: &str) {
        if key == FLUID_SIMULATION_OFF {
            self.read_setting(cx);
        }
    }
}

api::native_mod!(FluidEffects::default(), keys: [FLUID_SIMULATION_OFF, "ground_mist_off"]);

#[cfg(test)]
mod tests;
