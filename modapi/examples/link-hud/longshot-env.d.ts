// Written by longshot-mod (build, check or types) from mod.json's "requires" and "settings": do not edit; it
// is written again each build. The features the mod cannot run without (API 0.1): the types drop
// their null. Its settings: each id with its value's type.
export {};
declare module "longshot" {
  interface RequiredFeatures {
    "input.action": true;
    "player.state.life": true;
    "player.state.maxLife": true;
    "player.state.rupees": true;
  }
  interface ModSettings {
    "rupee_log": import("longshot").KeybindValue;
  }
}
