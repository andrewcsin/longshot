// Built from src/main.tsx by longshot-mod build (typescript 6.0.3). Do not edit: change the source and build again.
import { jsx as _jsx, jsxs as _jsxs } from "longshot/ui/jsx-runtime";
// First Mod: the mod that docs/modding/getting-started.md builds step by step. It writes Link's hearts to the log when
// they change, and shows them on the HUD, in red at the number of hearts the player chooses in its settings.
// TypeScript with a TSX HUD, built to dist/main.js by `longshot-mod build`.
import { update } from "longshot/game";
import player from "longshot/player";
import log from "longshot/log";
import { Hud, Text, mount, useGame, useSetting } from "longshot/ui";
// The log. `update` fires once per game frame, where the game's state is read consistently.
let last = null;
update.on(() => {
    const p = player.state();
    if (!p) { // no Link: the title screen, loading
        last = null;
        return;
    }
    if (p.life !== last) {
        log.info(`hearts: ${p.life / 4} / ${p.maxLife / 4}`); // life is in quarter hearts
        last = p.life;
    }
});
// The HUD, and the setting "warn_at" of mod.json that turns it red.
function Hearts() {
    // read at each `update`; the component renders again only when the value changes
    const hearts = useGame(() => {
        const p = player.state();
        return p ? { life: p.life, maxLife: p.maxLife } : null;
    });
    const [warnAt] = useSetting("warn_at"); // in hearts: the player changes it in the mod's page of the Mods tab
    if (!hearts)
        return _jsx(Hud, { region: "top-left", margin: 24 });
    const low = hearts.life <= warnAt * 4;
    return (_jsx(Hud, { region: "top-left", margin: 24, children: _jsxs(Text, { color: low ? "danger" : "ink", weight: low ? "bold" : "regular", children: [hearts.life / 4, " / ", hearts.maxLife / 4, " hearts"] }) }));
}
mount(_jsx(Hearts, {}));
