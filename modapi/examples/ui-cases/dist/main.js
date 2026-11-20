// Built from src/main.tsx by longshot-mod build (typescript 7.0.2). Do not edit: change the source and build again.
import { jsx as _jsx, jsxs as _jsxs } from "longshot/ui/jsx-runtime";
// UI cases: a test mod for longshot/ui's reconciler, never to be published. Each case is a small tree, chosen by the
// setting "case" (a test sets it before the mod starts), that its tests in test/ drive through the fake game: keys,
// effects, a component that throws, hooks out of order, useFrame, useGame and its equality, settings, slots, a refused batch.
// TSX, built to dist/ by `longshot-mod build`.
import { Badge, Button, Canvas, Column, Hud, Icon, Image, List, Row, SettingsPage, Slot, Text, TextInput, Toggle, Window, mount, project, useEffect, useFrame, useGame, useRef, useSetting, useState } from "longshot/ui";
import player from "longshot/player";
import log from "longshot/log";
// keys: each Counter keeps its count when the list is reversed (moved, not made again)
function Counter({ name }) {
    const [n, setN] = useState(0);
    return _jsxs(Row, { children: [_jsx(Text, { children: name + " " + n }), _jsx(Button, { onPress: () => setN(n + 1), children: "+" + name })] });
}
function Keys() {
    const [names, setNames] = useState(["a", "b", "c"]);
    return (_jsxs(Window, { id: "keys", title: "Keys", children: [_jsx(Column, { children: names.map((name) => _jsx(Counter, { name: name }, name)) }), _jsx(Button, { onPress: () => setNames(names.slice().reverse()), children: "Reverse" }), _jsx(Button, { onPress: () => setNames(names.slice(1)), children: "Drop first" })] }));
}
function Idle() {
    return _jsx(Window, { id: "idle", children: _jsx(Text, { children: "still" }) });
}
function Child() {
    useEffect(() => {
        log.info("child mounted");
        return () => log.info("child gone");
    }, []);
    return _jsx(Text, { children: "child" });
}
function Effects() {
    const [show, setShow] = useState(true);
    return (_jsxs(Window, { id: "effects", children: [show ? _jsx(Child, {}) : null, _jsx(Button, { onPress: () => setShow(!show), children: "Toggle child" })] }));
}
function Bomb() {
    throw new RangeError("boom");
}
function Throws() {
    const [armed, setArmed] = useState(false);
    return (_jsxs(Window, { id: "throws", children: [armed ? _jsx(Bomb, {}) : _jsx(Text, { children: "safe" }), _jsx(Button, { onPress: () => setArmed(true), children: "Arm" })] }));
}
// a render cut short (here a loop the game's time limit stops, once; an out-of-memory does the same): no catch and no
// finally run, and the UI must not be dead after it
let hangOnce = true;
function Hanger() {
    if (hangOnce) {
        hangOnce = false;
        for (;;) {
            // (until the time limit: on purpose)
        }
    }
    return _jsx(Text, { children: "came back" });
}
function Hang() {
    const [on, setOn] = useState(false);
    return (_jsxs(Window, { id: "hang", children: [on ? _jsx(Hanger, {}) : _jsx(Text, { children: "waiting" }), _jsx(Button, { onPress: () => setOn(true), children: "Hang" })] }));
}
function Order() {
    const [flip, setFlip] = useState(false);
    if (flip)
        useRef(0); // (wrong on purpose: a hook in an if; no type can say so)
    useState(1);
    return _jsx(Window, { id: "order", children: _jsx(Button, { onPress: () => setFlip(true), children: "Flip" }) });
}
function Ticker() {
    const [n, setN] = useState(0);
    useFrame(() => setN((x) => x + 1));
    return _jsx(Window, { id: "frame", children: _jsx(Text, { children: "ticks " + n }) });
}
function Rupees() {
    const renders = useRef(0);
    renders.current++;
    const rupees = useGame(() => player.state()?.rupees ?? null);
    return _jsxs(Window, { id: "game", children: [_jsx(Text, { children: "rupees " + rupees }), _jsx(Text, { children: "renders " + renders.current })] });
}
function Settings() {
    const [loud, setLoud] = useSetting("loud");
    return _jsx(SettingsPage, { children: _jsx(Toggle, { label: "Loud", value: loud, onChange: setLoud }) });
}
function Slots() {
    useEffect(() => {
        const fill = mount(_jsx(Badge, { children: "filled" }), { surface: "slot", mod: "local/ui-cases", name: "extra" });
        return () => fill.unmount();
    }, []);
    return _jsxs(Window, { id: "slots", children: [_jsx(Text, { children: "host" }), _jsx(Slot, { name: "extra", as: "Row", children: _jsx(Text, { children: "own" }) })] });
}
function Chat() {
    const [draft, setDraft] = useState("");
    const [sent, setSent] = useState([]);
    return (_jsxs(Window, { id: "chat", children: [_jsx(TextInput, { value: draft, placeholder: "Message", onChange: setDraft, onSubmit: (text) => { setSent([...sent, text]); setDraft(""); } }), _jsx(List, { items: sent, keyOf: (s, i) => i, render: (s) => _jsx(Text, { children: s }), onPress: (s, i) => log.info("picked " + i + " " + s) })] }));
}
function Refused() {
    const [bad, setBad] = useState(false);
    return (_jsxs(Window, { id: "refused", children: [_jsx(Text, { ...(bad ? { size: "huge" } : {}), children: "x" }), _jsx(Button, { onPress: () => setBad(true), children: "Break" })] }));
}
// useGame's equality: a new { life, rupees } each update is the same value when its parts are (shallow, the default);
// isEqual decides instead when given (here: rupees by the ten)
function Purse() {
    const renders = useRef(0);
    renders.current++;
    const link = useGame(() => ({ life: player.state()?.life ?? 0, rupees: player.state()?.rupees ?? 0 }));
    const tens = useGame(() => player.state()?.rupees ?? 0, (a, b) => Math.floor(a / 10) === Math.floor(b / 10));
    return (_jsxs(Window, { id: "purse", children: [_jsx(Text, { children: "life " + link.life + " tens " + Math.floor(tens / 10) }), _jsx(Text, { children: "renders " + renders.current })] }));
}
function Tens() {
    const renders = useRef(0);
    renders.current++;
    const rupees = useGame(() => player.state()?.rupees ?? 0, (a, b) => Math.floor(a / 10) === Math.floor(b / 10));
    return _jsxs(Window, { id: "tens", children: [_jsx(Text, { children: "rupees " + rupees }), _jsx(Text, { children: "renders " + renders.current })] });
}
// canvas: onDraw runs when the Canvas renders (its props changed), and its list is sent only when it changed; a clip is
// closed for the mod; an onDraw that throws is a fault of the component holding the Canvas
let draws = 0;
function Drawing() {
    const [n, setN] = useState(1);
    const [other, setOther] = useState(0);
    const [boom, setBoom] = useState(false);
    return (_jsxs(Window, { id: "canvas", children: [_jsx(Canvas, { width: 100, height: 60, onDraw: (d) => {
                    draws++;
                    if (boom)
                        throw new RangeError("drawn wrong");
                    d.rect({ x: 0, y: 0, w: d.width ?? 100, h: d.height ?? 60, stroke: "muted" }); // (its props: never null here)
                    d.clip({ x: 10, y: 10, w: 40, h: 40 }, () => {
                        for (let i = 0; i < n; i++)
                            d.circle({ x: 20 + i * 10, y: 30, r: 4, fill: "#ff000080" });
                    });
                    d.text("n " + n, { x: 50, y: 4, align: "center", size: 21 });
                } }), _jsx(Text, { children: "other " + other + " draws " + draws }), _jsx(Button, { onPress: () => setN(n + 1), children: "More" }), _jsx(Button, { onPress: () => setOther(other + 1), children: "Other" }), _jsx(Button, { onPress: () => setBoom(true), children: "Boom" })] }));
}
// pictures: an Image of the mod's own (missing: it fails, shown as its place), and the icons; a bad icon is refused
function Pictures() {
    const [bad, setBad] = useState(false);
    return (_jsxs(Window, { id: "pictures", children: [_jsx(Image, { src: "images/missing.png", fit: "cover", tint: "accent" }), _jsx(Icon, { name: bad ? "smiley" : "heart", color: "danger" }), _jsx(Button, { onPress: () => setBad(true), children: "Bad icon" })] }));
}
// many: past a canvas's 10,000 commands, the call throws at once (no batch is refused)
function Many() {
    return (_jsx(Window, { id: "many", children: _jsx(Canvas, { width: 10, height: 10, onDraw: (d) => {
                for (let i = 0; i < 10001; i++)
                    d.line({ x1: 0, y1: 0, x2: 1, y2: 1 });
            } }) }));
}
// huds: two HUD roots mounted from an effect: one hidden while the game hides its own HUD (the default), one kept
// (hideWithGame false: a timer)
function Huds() {
    useEffect(() => {
        const hearts = mount(_jsx(Hud, { children: _jsx(Text, { children: "hearts" }) }));
        const timer = mount(_jsx(Hud, { region: "top-right", children: _jsx(Text, { children: "timer" }) }), { hideWithGame: false });
        return () => {
            hearts.unmount();
            timer.unmount();
        };
    }, []);
    return _jsx(Window, { id: "huds", children: _jsx(Text, { children: "huds" }) });
}
// project: a point in front of the camera and one behind it, as project() places them each frame
const said = (p) => (p ? `${p.visible} ${p.behind}` : "null");
function Projected() {
    const [text, setText] = useState("");
    useFrame(() => {
        const now = `${said(project({ x: 0, y: 1, z: -5 }))} / ${said(project({ x: 0, y: 1, z: 9 }))}`;
        if (now !== text)
            setText(now);
    });
    return _jsx(Window, { id: "project", children: _jsx(Text, { children: text }) });
}
const CASES = { keys: Keys, idle: Idle, effects: Effects, throws: Throws,
    order: Order, frame: Ticker, game: Rupees, purse: Purse, tens: Tens, hang: Hang, settings: Settings, slots: Slots,
    chat: Chat, refused: Refused, canvas: Drawing, pictures: Pictures, many: Many, huds: Huds, project: Projected };
function Pick() {
    const [name] = useSetting("case");
    const Case = CASES[name];
    return Case ? _jsx(Case, {}) : null;
}
export const handle = mount(_jsx(Pick, {}), { open: true });
