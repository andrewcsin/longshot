// Built from src/main.tsx by longshot-mod build (typescript 6.0.3). Do not edit: change the source and build again.
import { jsx as _jsx, jsxs as _jsxs } from "longshot/ui/jsx-runtime";
// Enemy HUD: the enemies around Link with their health, on the HUD, and a count of those defeated. Built on longshot/actors:
// a frozen list of the live actors each frame, filtered events, and handles. (Labels over each enemy in the world are
// modapi/examples/enemy-names: this is the HUD's version.) TSX, built to dist/ by `longshot-mod build`.
import { died, list, spawned } from "longshot/actors";
import { Badge, Column, Hud, Row, Text, mount, useGame } from "longshot/ui";
import log from "longshot/log";
const ENEMY = /^Enemy_/; // (the game names its enemies' actors Enemy_<name>)
const SHOWN = 8;
let defeated = 0;
died.on((e) => {
    if (!ENEMY.test(e.type))
        return;
    defeated++;
    log.info(`defeated ${e.type} (${defeated} so far)`);
});
// one event with a filter: the game tells the mod only of this type
spawned.on((e) => log.info(`a Big Octo appeared (${e.key})`), { type: "Enemy_BigOcto" });
/** The enemies with health, as this frame's snapshots: what the HUD shows, compared by value between frames. */
function enemies() {
    // (the host keeps the enemies only, before any object is made; health is the script's to look at)
    const shown = [];
    for (const a of list({ typePrefix: "Enemy_" }))
        if (a.life !== null && a.life > 0 && shown.length < SHOWN)
            shown.push({ key: a.key, type: a.type.slice(6), life: a.life, maxLife: a.maxLife });
    return shown;
}
const sameList = (a, b) => a.length === b.length && a.every((x, i) => x.key === b[i].key && x.life === b[i].life);
function EnemyRow({ enemy }) {
    const low = enemy.maxLife && enemy.life * 4 <= enemy.maxLife;
    return (_jsxs(Row, { gap: 8, children: [_jsx(Text, { grow: true, children: enemy.type }), _jsx(Badge, { color: low ? "danger" : "accent", children: enemy.maxLife ? `${enemy.life} / ${enemy.maxLife}` : `${enemy.life}` })] }));
}
function EnemyHud() {
    const shown = useGame(enemies, sameList);
    const count = useGame(() => defeated);
    return (_jsx(Hud, { region: "top-right", margin: 24, children: _jsxs(Column, { gap: 4, children: [shown.map((enemy) => _jsx(EnemyRow, { enemy: enemy }, enemy.key)), _jsx(Text, { color: "muted", children: `${count} defeated` })] }) }));
}
mount(_jsx(EnemyHud, {}));
