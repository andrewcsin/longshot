// Built from src/main.tsx by longshot-mod build (typescript 6.0.3). Do not edit: change the source and build again.
import { jsxs as _jsxs, jsx as _jsx } from "longshot/ui/jsx-runtime";
// Link HUD: Link's hearts and rupees on the HUD, and a window that lists each change of rupees, with a button that
// clears it, shown and hidden by a key the player binds (F7 at first). The example of docs/modding/ui.md, in TSX:
// `longshot-mod build` compiles src/main.tsx to dist/main.js (the file the game runs).
import { Badge, Button, Column, Hud, List, Row, Text, Window, mount, useEffect, useGame, useRef, useState } from "longshot/ui";
import { action } from "longshot/input";
import player from "longshot/player";
import log from "longshot/log";
/** Link's hearts and rupees, or null when there is no Link (the title screen, loading). */
function useLink() {
    // read at each `update`; the components that use it render again only when one of the three changes
    return useGame(() => {
        const p = player.state();
        return p ? { life: p.life, maxLife: p.maxLife, rupees: p.rupees } : null;
    });
}
function Hearts({ life, maxLife }) {
    const low = life <= 4; // (quarter hearts: one heart or less)
    return (_jsxs(Text, { color: low ? "danger" : "ink", weight: low ? "bold" : "regular", children: [life / 4, " / ", maxLife / 4, " hearts"] }));
}
function LinkHud() {
    const link = useLink();
    return (_jsx(Hud, { region: "top-left", margin: 24, children: link && (_jsxs(Row, { gap: 12, children: [_jsx(Hearts, { life: link.life, maxLife: link.maxLife }), _jsxs(Badge, { color: "accent", children: [link.rupees, " rupees"] })] })) }));
}
function RupeeLog() {
    const link = useLink();
    const rupees = link ? link.rupees : null;
    const [changes, setChanges] = useState([]);
    const last = useRef(null);
    const nextId = useRef(1);
    // after each frame's batch: a change of rupees becomes an entry (the first value seen is not a change)
    useEffect(() => {
        if (rupees !== null && last.current !== null && rupees !== last.current) {
            const entry = { id: nextId.current++, delta: rupees - last.current, total: rupees };
            setChanges((list) => [entry, ...list].slice(0, 50));
        }
        last.current = rupees;
    }, [rupees]);
    const summary = changes.length === 0 ? "No change yet" : changes.length === 1 ? "1 change"
        : `${changes.length} changes`;
    return (_jsx(Window, { id: "rupee-log", title: "Rupees", width: 420, onClose: () => log.info("rupee log closed"), children: _jsxs(Column, { gap: 8, children: [_jsx(Text, { color: "muted", children: summary }), _jsx(List, { items: changes, keyOf: (c) => c.id, render: (c) => (_jsxs(Row, { gap: 8, children: [_jsxs(Text, { grow: true, children: [c.delta > 0 ? "+" : "", c.delta] }), _jsx(Badge, { color: c.delta > 0 ? "accent" : "danger", children: c.total })] })), onPress: (c) => log.info(`change ${c.id}: ${c.delta}`) }), _jsx(Button, { disabled: changes.length === 0, onPress: () => setChanges([]), children: "Clear" })] }) }));
}
mount(_jsx(LinkHud, {}));
// The rupee log starts closed. Its key (the keybind setting "rupee_log": F7 until the player picks another in the mod's
// settings) shows it and hides it. Opened, it leaves the game its input (no focus: true): the player clicks it to use it,
// and clicks outside it to play on with it open. When the player closes it (its close box, Esc), it is closed already:
// onClose only hears it, and isOpen is false, so the key opens it again.
export const rupeeLog = mount(_jsx(RupeeLog, {}));
action("rupee_log").pressed.on(() => {
    if (rupeeLog.isOpen)
        rupeeLog.close();
    else
        rupeeLog.open();
});
