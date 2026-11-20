// The mod inspector: Longshot's built-in mod debugger and profiler (a system mod, docs/modding/system-mods.md). Its window
// (its key: F8 until the player binds another in its page of the Mods tab) lists every mod: its state, its script's time
// this frame and over a second, the budget it used, its last frames as a small graph, its faults and warnings with the
// last fault and where its time went, its heap and the collector, its subscriptions, its UI and its claims, its native
// code's time when it is a native mod; and the selected mod's last log lines, with Restart, Turn off or on, and Reload (dev mode). Its setting "overlay" shows a line in
// the screen's corner instead, always: "mods: 1.2 ms, 0 faults".
//
// Cheap when closed: nothing runs but its key's action. The numbers are the C counters the game keeps anyway, read through
// longshot/mods inspect() (one frozen snapshot a frame) four times a second while the window is open, twice a second for
// the corner line. Plain JavaScript, no build step: the game runs this file.
import { Badge, Button, Column, Divider, Hud, List, Progress, Row, Text, Window, h, mount, useEffect, useState } from "longshot/ui";
import { inspect, logs, reload, restart, self, setEnabled } from "longshot/mods";
import { action } from "longshot/input";
import { every } from "longshot/time";
import settings from "longshot/settings";

const WINDOW_EVERY = 0.25;   // seconds between the window's snapshots
const OVERLAY_EVERY = 0.5;   // and the corner line's
const BARS = 40;             // the graph's bars: each the most of its share of the last frames
const BAR_HEIGHT = 28;       // px, for the fault budget (8 ms): a bar at the warning (2 ms) is a quarter of it

const ms = (x) => (x < 10 ? x.toFixed(2) : x.toFixed(1)) + " ms";
const kb = (bytes) => (bytes >= 1 << 20 ? (bytes / (1 << 20)).toFixed(1) + " MB" : Math.round(bytes / 1024) + " KB");
const STATE_WORDS = {
  running: "running", starting: "starting", waiting: "waiting for permissions", stopped: "stopped by faults",
  failed: "did not start", off: "off", "not-loaded": "not loaded", cannot: "cannot start", files: "files only",
};
const stateColor = (m) => (m.state === "running" ? (m.faults ? "danger" : "accent") : m.state === "off" ? "muted" : "danger");

/** The corner line's words for a snapshot: "mods: 1.2 ms, 0 faults" ("mods: 1.2 ms, native 0.3 ms, 0 faults" with native code) */
export function summary(snap) {
  const native = snap.mods.some((m) => m.native) ? `, native ${ms(snap.nativeMs ?? 0)}` : "";
  return `mods: ${ms(snap.totalMs)}${native}, ${snap.faults} fault${snap.faults === 1 ? "" : "s"}`;
}

/** A native mod's line: "native code: this frame 0.40 ms, over a second 0.38 ms, at most 1.20 ms; sites 0.10 ms (312 calls)" */
export function nativeLine(n) {
  return `native code${n.on ? "" : " (off)"}: this frame ${ms(n.frameMs)}, over a second ${ms(n.averageMs)}, at most ${ms(n.maxMs)}`
    + `; sites ${ms(n.sitesMs)} (${n.siteCalls} call${n.siteCalls === 1 ? "" : "s"})`;
}

/** A mod's last frames as BARS heights in px (the most of each share), for the graph */
export function bars(history, budgetMs) {
  const out = [];
  if (!history.length)
    return out;
  const per = Math.max(1, Math.ceil(history.length / BARS));
  for (let i = 0; i < history.length; i += per) {
    let most = 0;
    for (let k = i; k < Math.min(history.length, i + per); k++)
      most = Math.max(most, history[k]);
    out.push(Math.max(1, Math.min(BAR_HEIGHT, Math.round((most / budgetMs) * BAR_HEIGHT))));
  }
  return out;
}

/** The snapshot, again every `seconds` while the component is mounted */
function useSnapshot(seconds) {
  const [snap, setSnap] = useState(() => inspect());
  useEffect(() => {
    const sub = every(seconds, () => setSnap(inspect()));
    return () => sub.off();
  }, []);
  return snap;
}

function Graph({ mod, budget }) {
  const heights = bars(mod.history, budget.frameFaultMs);
  const warn = Math.round((budget.frameWarnMs / budget.frameFaultMs) * BAR_HEIGHT);
  return h(Row, { gap: 1, align: "end", height: BAR_HEIGHT },
    heights.length ? heights.map((px, i) => h(Divider, { key: i, width: 3, height: px, color: px > warn ? "danger" : "accent" }))
      : h(Text, { size: "small", color: "muted" }, "No frames yet"));
}

function ModRow({ mod, budget }) {
  return h(Row, { gap: 8, align: "center" },
    h(Text, { grow: true, weight: mod.system ? "bold" : "regular" }, mod.name),
    h(Badge, { color: stateColor(mod) }, STATE_WORDS[mod.state] ?? mod.state),
    h(Text, { width: 80, color: mod.frameMs > budget.frameWarnMs ? "danger" : "ink" }, mod.state === "running" ? ms(mod.frameMs)
      : mod.native ? ms(mod.native.frameMs + mod.native.sitesMs) : ""),
    h(BudgetBar, { mod }),
    h(Text, { width: 70, color: mod.faults ? "danger" : "muted", size: "small" }, `${mod.faults} fault${mod.faults === 1 ? "" : "s"}`));
}

// (the budget used, as a bar: the last frame over the fault budget; danger from the warning, a quarter of it)
function BudgetBar({ mod }) {
  return h(Progress, { width: 90, value: Math.min(1, mod.budgetUsed), color: mod.budgetUsed >= 0.25 ? "danger" : "accent" });
}

function Details({ mod, budget, lines }) {
  const on = mod.state !== "off";
  const buttons = [];
  if (mod.canRestart)
    buttons.push(h(Button, { key: "restart", onPress: () => restart(mod.id) }, "Restart"));
  if (mod.id !== self && !(on && mod.required))
    buttons.push(h(Button, { key: "switch", onPress: () => setEnabled(mod.id, !on) }, on ? "Turn off" : "Turn on"));
  if (mod.canReload)
    buttons.push(h(Button, { key: "reload", onPress: () => reload(mod.id) }, "Reload"));
  return h(Column, { gap: 6 },
    h(Row, { gap: 8 }, h(Text, { weight: "bold", grow: true }, `${mod.name} ${mod.version}`),
      h(Text, { color: "muted", size: "small" }, mod.id)),
    mod.why ? h(Text, { color: mod.state === "running" ? "muted" : "danger", size: "small" }, mod.why) : null,
    h(Graph, { mod, budget }),
    h(Text, { size: "small" }, `this frame ${ms(mod.frameMs)}, over a second ${ms(mod.averageMs)}, at most ${ms(mod.maxMs)}`
      + ` (${Math.round(mod.budgetUsed * 100)}% of ${budget.frameFaultMs} ms)`),
    mod.native ? h(Text, { size: "small", color: mod.native.frameMs > budget.frameWarnMs ? "danger" : "ink" },
      nativeLine(mod.native)) : null,
    h(Text, { size: "small" }, `heap ${kb(mod.heapBytes)} of ${kb(mod.heapLimit)}, collector ${ms(mod.gcMs)} (${mod.gcRuns} runs),`
      + ` ${mod.subscriptions} subscriptions, UI ${mod.ui.nodes} nodes and ${mod.ui.ops} ops`),
    h(Text, { size: "small", color: mod.faults || mod.warnings ? "danger" : "muted" },
      `${mod.faults} faults, ${mod.warnings} frames over ${budget.frameWarnMs} ms`
      + (mod.claims.length ? `; holds ${mod.claims.join(", ")}` : "")),
    mod.lastFault ? h(Text, { size: "small", color: "danger" }, "Last fault: " + mod.lastFault) : null,
    mod.lastBreakdown ? h(Text, { size: "small", color: "muted" }, "Its time then: " + mod.lastBreakdown) : null,
    buttons.length ? h(Row, { gap: 8 }, buttons) : null,
    h(Divider, null),
    h(Text, { size: "small", color: "muted" }, lines.length ? "Its last log lines" : "No log lines yet"),
    h(Column, { gap: 2 }, lines.map((l, i) => h(Text, { key: i, size: "small", color: l.level === "error" || l.level === "warn"
      ? "danger" : l.level === "debug" ? "muted" : "ink" }, `${l.frame}  ${l.text}`))));
}

function Inspector({ onClose }) {
  const snap = useSnapshot(WINDOW_EVERY);
  const [selected, setSelected] = useState(0);
  const at = Math.min(selected, Math.max(0, snap.mods.length - 1));
  const mod = snap.mods[at];
  const lines = mod ? logs(mod.id) : [];
  return h(Window, { id: "inspector", title: "Mods", width: 760, height: 900, onClose },
    h(Column, { gap: 10 },
      h(Text, { color: "muted" }, `${summary(snap)}, ${snap.running} running; over a second ${ms(snap.averageMs)}`),
      h(List, { items: snap.mods, keyOf: (m) => m.id, selected: at, onChange: (i) => setSelected(i),
        onPress: (_m, i) => setSelected(i), render: (m) => h(ModRow, { mod: m, budget: snap.budget }) }),
      mod ? h(Details, { mod, budget: snap.budget, lines }) : h(Text, { color: "muted" }, "No mods.")));
}

function Corner() {
  const snap = useSnapshot(OVERLAY_EVERY);
  return h(Hud, { region: "top-right", margin: 12 },
    h(Text, { size: "small", outline: true, color: snap.faults ? "danger" : "muted" }, summary(snap)));
}

// The window: mounted when it opens (without the focus, as link-hud's: the player clicks it to use it), unmounted when it closes, so nothing of it runs while it is closed
let win = null;
export function toggleWindow() {
  if (win) {
    win.unmount();
    win = null;
    return;
  }
  win = mount(h(Inspector, { onClose: () => { if (win) win.unmount(); win = null; } }), { open: true });   // (no focus: the game keeps the input, so its key closes it too; a click gives it the input)
}
action("open").pressed.on(toggleWindow);

// The corner line: while its setting is on
let corner = null;
function showCorner(on) {
  if (on && !corner)
    corner = mount(h(Corner, null));
  else if (!on && corner) {
    corner.unmount();
    corner = null;
  }
}
showCorner(settings.get("overlay") === true);
settings.changed.on((e) => {
  if (e.id === "overlay")
    showCorner(settings.get("overlay") === true);
});
