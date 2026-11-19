// Written by `longshot-mod types` from mod.json's "requires": do not edit; run it again when "requires"
// changes. The features the mod cannot run without (API 0.1): the types drop their null.
export {};
declare module "longshot" {
  interface RequiredFeatures {
    "player.state.life": true;
    "player.state.maxLife": true;
    "player.state.rupees": true;
  }
}
