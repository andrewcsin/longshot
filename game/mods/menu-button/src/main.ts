// A button on the game's pause menu that opens the Longshot menu (the Insert menu).
import { pauseMenu } from "longshot/game";
import { t } from "longshot/i18n";
import { changed, open } from "longshot/settings-host";

let label = t("Longshot Options");
const button = pauseMenu.addButton({ label });
button.pressed.on(() => open());
// (the player's change of Menu language: a setting's, which `changed` says)
changed.on(() => {
  const now = t("Longshot Options");
  if (now !== label) button.setLabel((label = now));
});
