//! Stops the game's native fluid manager at acquire and controls the low ground mist through graphics program hooks.

use api::mods::{Mod, ModCx, ModError};
use api::services::{LogLevel, ModApi};
use api::value::Handle;

const FLUID_SIMULATION_OFF: &str = "fluid_simulation_off";
const GROUND_MIST_OFF: &str = "ground_mist_off";

// The programs for the visual mist draws, isolated with RX_VK_SKIP_FILE.
const GROUND_MIST_PROGRAMS: [u64; 12] = [
    0x00f5_ab41_9627_1dab,
    0x18a8_4e42_8aff_f4c9,
    0x195e_c728_a735_d906,
    0x3c70_7b63_8472_7e98,
    0x3d23_3ab7_e11f_ef84,
    0x723f_07e7_1cf9_95b0,
    0x9485_5c59_8add_b0aa,
    0x974e_a2c9_13cc_8443,
    0x9d98_2359_c66d_2b1f,
    0xa63e_5cf9_01bd_c56d,
    0xda7a_7ab2_8b8e_73d9,
    0xee93_08df_9930_dabb,
];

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

/// The fluid manager's switch and the mist draws' live hooks.
#[derive(Debug, Default)]
pub struct FluidEffects {
    simulation_off: bool,
    resume_requested: bool,
    mist_hooks: Vec<Handle>,
}

impl FluidEffects {
    fn read_simulation_setting(&mut self, cx: &mut ModCx<'_>) {
        self.simulation_off = cx.settings().get_bool(FLUID_SIMULATION_OFF).unwrap_or_default();
    }

    fn follow_mist_setting(&mut self, cx: &mut ModCx<'_>) {
        let hidden = cx.settings().get_bool(GROUND_MIST_OFF).unwrap_or_default();
        let mut gfx = cx.api.gfx();
        if !hidden {
            for hook in self.mist_hooks.drain(..) {
                gfx.release_hook(hook);
            }
        } else if self.mist_hooks.is_empty() {
            for program in GROUND_MIST_PROGRAMS {
                match gfx.skip_draws(program) {
                    Ok(hook) => self.mist_hooks.push(hook),
                    Err(e) => {
                        // The renderer takes the hooks at frame end. Withdraw this batch before it can see a subset.
                        for hook in self.mist_hooks.drain(..) {
                            gfx.release_hook(hook);
                        }
                        cx.api.log(LogLevel::Warn, &format!("could not hide ground mist: {e}"));
                        return;
                    }
                }
            }
        }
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
        self.read_simulation_setting(cx);
        self.follow_mist_setting(cx);
        Ok(())
    }

    fn frame(&mut self, cx: &mut ModCx<'_>) {
        self.update(&mut cx.api);
    }

    fn setting_changed(&mut self, cx: &mut ModCx<'_>, key: &str) {
        match key {
            FLUID_SIMULATION_OFF => self.read_simulation_setting(cx),
            GROUND_MIST_OFF => self.follow_mist_setting(cx),
            _ => {}
        }
    }

    fn stop(&mut self, _cx: &mut ModCx<'_>) {
        // The mod journal releases the hooks on unload.
        self.mist_hooks.clear();
    }
}

api::native_mod!(FluidEffects::default(), keys: [FLUID_SIMULATION_OFF, GROUND_MIST_OFF]);

#[cfg(test)]
mod tests;
