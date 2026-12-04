// A button on the game's pause menu that opens the Longshot menu (the Insert menu).
import { pauseMenu } from "longshot/game";
import { t } from "longshot/i18n";
import { open } from "longshot/settings-host";

const button = pauseMenu.addButton({ label: t("Longshot Options") });
button.pressed.on(() => open());
