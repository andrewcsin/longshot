// Built from src/main.tsx by longshot-mod build (typescript 7.0.2). Do not edit: change the source and build again.
import { jsx as _jsx, jsxs as _jsxs } from "longshot/ui/jsx-runtime";
// Memory Viewer: a window that shows the running game's memory as hex, 16 bytes a line, read again each frame. The
// unsafe tier's example (docs/modding/unsafe.md): it holds memory.read, which no mod with the network may hold, and the
// Mods tab marks it Unsafe. TSX, built to dist/ by `longshot-mod build`.
import { Button, Column, List, Row, Text, TextInput, Window, mount, useGame, useState } from "longshot/ui";
import { read, regions } from "longshot/memory";
import { MemoryError } from "longshot";
const LINES = 8;
const WIDTH = 16;
const hex = (n, digits) => n.toString(16).padStart(digits, "0");
function dump(address) {
    try {
        const bytes = new Uint8Array(read(address, LINES * WIDTH));
        return { lines: Array.from({ length: LINES }, (_, i) => ({ at: address + i * WIDTH,
                bytes: Array.from(bytes.subarray(i * WIDTH, (i + 1) * WIDTH)) })) };
    }
    catch (e) {
        if (e instanceof MemoryError)
            return { refused: `${e.reason} at ${e.address}` };
        throw e;
    }
}
function Line({ line }) {
    return (_jsxs(Row, { gap: 8, children: [_jsx(Text, { color: "muted", children: hex(line.at, 10) }), _jsx(Text, { children: line.bytes.map((b) => hex(b, 2)).join(" ") })] }));
}
function Viewer() {
    const parts = regions();
    const [address, setAddress] = useState(parts.length ? parts[0].start : 0);
    const [draft, setDraft] = useState("");
    // (read at each update: the game's memory changes every frame)
    const shown = useGame(() => dump(address), (a, b) => JSON.stringify(a) === JSON.stringify(b));
    const go = (to) => setAddress(Math.max(0, to));
    return (_jsx(Window, { id: "memory", title: "Memory", width: 560, children: _jsxs(Column, { gap: 6, children: [_jsx(Text, { color: "muted", children: `${parts.length} part${parts.length === 1 ? "" : "s"} of the game's memory` }), _jsxs(Row, { gap: 8, children: [_jsx(TextInput, { value: draft, placeholder: "Address (hex)", onChange: setDraft, onSubmit: (text) => { const n = parseInt(text, 16); if (Number.isSafeInteger(n))
                                go(n); setDraft(""); } }), _jsx(Button, { onPress: () => go(address - LINES * WIDTH), children: "Back" }), _jsx(Button, { onPress: () => go(address + LINES * WIDTH), children: "On" })] }), shown.refused !== undefined
                    ? _jsx(Text, { color: "danger", children: `Refused: ${shown.refused}` })
                    : _jsx(List, { items: shown.lines, keyOf: (l) => l.at, render: (l) => _jsx(Line, { line: l }) })] }) }));
}
export const viewer = mount(_jsx(Viewer, {}), { open: true });
