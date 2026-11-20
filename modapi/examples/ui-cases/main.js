// UI cases: a test mod for longshot/ui's reconciler, never to be published. Each case is a small tree, chosen by the
// setting "case" (a test sets it before the mod starts), that its tests in test/ drive through the fake game: keys,
// effects, a component that throws, hooks out of order, useFrame, useGame and its equality, settings, slots, a refused batch.
// Plain JavaScript with h(): no build step.

import { Badge, Button, Canvas, Column, Hud, Icon, Image, List, Row, SettingsPage, Slot, Text, TextInput, Toggle, Window, h,
  mount, project, useEffect, useFrame, useGame, useRef, useSetting, useState } from "longshot/ui";
import player from "longshot/player";
import log from "longshot/log";

// keys: each Counter keeps its count when the list is reversed (moved, not made again)
function Counter({ name }) {
  const [n, setN] = useState(0);
  return h(Row, null, h(Text, null, name + " " + n), h(Button, { onPress: () => setN(n + 1) }, "+" + name));
}

function Keys() {
  const [names, setNames] = useState(["a", "b", "c"]);
  return h(Window, { id: "keys", title: "Keys" },
    h(Column, null, names.map((name) => h(Counter, { key: name, name }))),
    h(Button, { onPress: () => setNames(names.slice().reverse()) }, "Reverse"),
    h(Button, { onPress: () => setNames(names.slice(1)) }, "Drop first"));
}

function Idle() {
  return h(Window, { id: "idle" }, h(Text, null, "still"));
}

function Child() {
  useEffect(() => {
    log.info("child mounted");
    return () => log.info("child gone");
  }, []);
  return h(Text, null, "child");
}

function Effects() {
  const [show, setShow] = useState(true);
  return h(Window, { id: "effects" }, show ? h(Child, null) : null,
    h(Button, { onPress: () => setShow(!show) }, "Toggle child"));
}

function Bomb() {
  throw new RangeError("boom");
}

function Throws() {
  const [armed, setArmed] = useState(false);
  return h(Window, { id: "throws" }, armed ? h(Bomb, null) : h(Text, null, "safe"),
    h(Button, { onPress: () => setArmed(true) }, "Arm"));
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
  return h(Text, null, "came back");
}

function Hang() {
  const [on, setOn] = useState(false);
  return h(Window, { id: "hang" }, on ? h(Hanger, null) : h(Text, null, "waiting"),
    h(Button, { onPress: () => setOn(true) }, "Hang"));
}

function Order() {
  const [flip, setFlip] = useState(false);
  if (flip)
    useRef(0);   // (wrong on purpose: a hook in an if)
  useState(1);
  return h(Window, { id: "order" }, h(Button, { onPress: () => setFlip(true) }, "Flip"));
}

function Ticker() {
  const [n, setN] = useState(0);
  useFrame(() => setN((x) => x + 1));
  return h(Window, { id: "frame" }, h(Text, null, "ticks " + n));
}

function Rupees() {
  const renders = useRef(0);
  renders.current++;
  const rupees = useGame(() => player.state()?.rupees ?? null);
  return h(Window, { id: "game" }, h(Text, null, "rupees " + rupees), h(Text, null, "renders " + renders.current));
}

function Settings() {
  const [loud, setLoud] = useSetting("loud");
  return h(SettingsPage, null, h(Toggle, { label: "Loud", value: loud, onChange: setLoud }));
}

function Slots() {
  useEffect(() => {
    const fill = mount(h(Badge, null, "filled"), { surface: "slot", mod: "local/ui-cases", name: "extra" });
    return () => fill.unmount();
  }, []);
  return h(Window, { id: "slots" }, h(Text, null, "host"), h(Slot, { name: "extra", as: "Row" }, h(Text, null, "own")));
}

function Chat() {
  const [draft, setDraft] = useState("");
  const [sent, setSent] = useState([]);
  return h(Window, { id: "chat" },
    h(TextInput, { value: draft, placeholder: "Message", onChange: setDraft,
      onSubmit: (text) => { setSent([...sent, text]); setDraft(""); } }),
    h(List, { items: sent, keyOf: (s, i) => i, render: (s) => h(Text, null, s),
      onPress: (s, i) => log.info("picked " + i + " " + s) }));
}

function Refused() {
  const [bad, setBad] = useState(false);
  return h(Window, { id: "refused" }, h(Text, bad ? { size: "huge" } : null, "x"),
    h(Button, { onPress: () => setBad(true) }, "Break"));
}

// useGame's equality: a new { life, rupees } each update is the same value when its parts are (shallow, the default);
// isEqual decides instead when given (here: rupees by the ten)
function Purse() {
  const renders = useRef(0);
  renders.current++;
  const link = useGame(() => ({ life: player.state()?.life ?? 0, rupees: player.state()?.rupees ?? 0 }));
  const tens = useGame(() => player.state()?.rupees ?? 0, (a, b) => Math.floor(a / 10) === Math.floor(b / 10));
  return h(Window, { id: "purse" }, h(Text, null, "life " + link.life + " tens " + Math.floor(tens / 10)),
    h(Text, null, "renders " + renders.current));
}

function Tens() {
  const renders = useRef(0);
  renders.current++;
  const rupees = useGame(() => player.state()?.rupees ?? 0, (a, b) => Math.floor(a / 10) === Math.floor(b / 10));
  return h(Window, { id: "tens" }, h(Text, null, "rupees " + rupees), h(Text, null, "renders " + renders.current));
}

// canvas: onDraw runs when the Canvas renders (its props changed), and its list is sent only when it changed; a clip is
// closed for the mod; an onDraw that throws is a fault of the component holding the Canvas
let draws = 0;
function Drawing() {
  const [n, setN] = useState(1);
  const [other, setOther] = useState(0);
  const [boom, setBoom] = useState(false);
  return h(Window, { id: "canvas" },
    h(Canvas, { width: 100, height: 60, onDraw: (d) => {
      draws++;
      if (boom)
        throw new RangeError("drawn wrong");
      d.rect({ x: 0, y: 0, w: d.width, h: d.height, stroke: "muted" });
      d.clip({ x: 10, y: 10, w: 40, h: 40 }, () => {
        for (let i = 0; i < n; i++)
          d.circle({ x: 20 + i * 10, y: 30, r: 4, fill: "#ff000080" });
      });
      d.text("n " + n, { x: 50, y: 4, align: "center", size: 21 });
    } }),
    h(Text, null, "other " + other + " draws " + draws),
    h(Button, { onPress: () => setN(n + 1) }, "More"),
    h(Button, { onPress: () => setOther(other + 1) }, "Other"),
    h(Button, { onPress: () => setBoom(true) }, "Boom"));
}

// pictures: an Image of the mod's own (missing: it fails, shown as its place), and the icons; a bad icon is refused
function Pictures() {
  const [bad, setBad] = useState(false);
  return h(Window, { id: "pictures" },
    h(Image, { src: "images/missing.png", fit: "cover", tint: "accent" }),
    h(Icon, { name: bad ? "smiley" : "heart", color: "danger" }),
    h(Button, { onPress: () => setBad(true) }, "Bad icon"));
}

// many: past a canvas's 10,000 commands, the call throws at once (no batch is refused)
function Many() {
  return h(Window, { id: "many" }, h(Canvas, { width: 10, height: 10, onDraw: (d) => {
    for (let i = 0; i < 10001; i++)
      d.line({ x1: 0, y1: 0, x2: 1, y2: 1 });
  } }));
}

// huds: two HUD roots mounted from an effect: one hidden while the game hides its own HUD (the default), one kept
// (hideWithGame false: a timer)
function Huds() {
  useEffect(() => {
    const hearts = mount(h(Hud, null, h(Text, null, "hearts")));
    const timer = mount(h(Hud, { region: "top-right" }, h(Text, null, "timer")), { hideWithGame: false });
    return () => {
      hearts.unmount();
      timer.unmount();
    };
  }, []);
  return h(Window, { id: "huds" }, h(Text, null, "huds"));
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
  return h(Window, { id: "project" }, h(Text, null, text));
}

const CASES = { keys: Keys, idle: Idle, effects: Effects, throws: Throws, order: Order, frame: Ticker, game: Rupees, purse: Purse, tens: Tens, hang: Hang,
  settings: Settings, slots: Slots, chat: Chat, refused: Refused, canvas: Drawing, pictures: Pictures, many: Many,
  huds: Huds, project: Projected };

function Pick() {
  const [name] = useSetting("case");
  const Case = CASES[name];
  return Case ? h(Case, null) : null;
}

export const handle = mount(h(Pick, null), { open: true });
