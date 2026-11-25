// The reconciler's rules (docs/modding/ui.md), through the fake game's UI host (lib/fake-ui.js), which applies each
// batch with the game's host's rules. Each test picks a case of src/main.tsx with the setting "case" before the mod starts.

import type { FakeGame, Tests } from "longshot/testing";

const start = async (game: FakeGame, name: string) => {
  game.setSetting("case", name);
  await game.frames(1);

  "memo: a line is drawn again only when its props changed by their fields": async (game, assert) => {
    await start(game, "memo");
    const lines = () => game.logs.map((l) => l.text).filter((t) => t.startsWith("line "));
    assert.deepEqual(lines(), ["line a", "line b"]);
    game.ui.press("Again");
    await game.frames(1);
    assert.deepEqual(lines(), ["line a", "line b"], "rows made anew with the same fields: neither drawn again");
    game.ui.press("Bump b");
    await game.frames(1);
    assert.deepEqual(lines(), ["line a", "line b", "line b"], "b changed: b alone drawn again");
    assert.equal(game.ui.text(), "a 0 b 1 Again Bump b");
  },
};
const ops = (game: FakeGame) => game.ui.lastBatch?.map((op) => op[0]) ?? [];

export default {
  "the first frame's batch makes the tree and mounts it": async (game, assert) => {
    await start(game, "idle");
    assert.deepEqual(game.ui.lastBatch?.map((op) => op[0]), ["create", "create", "text", "insert", "mount"]);
    assert.equal(game.ui.window("idle")?.open, true);
    assert.equal(game.ui.text(), "still");
  },

  "an idle tree sends nothing": async (game, assert) => {
    await start(game, "idle");
    const commits = game.ui.commits;
    await game.frames(20);
    assert.equal(game.ui.commits, commits);
  },

  "keyed children keep their state when they move, and move without being made again": async (game, assert) => {
    await start(game, "keys");
    assert.equal(game.ui.text(), "a 0 +a b 0 +b c 0 +c Reverse Drop first");
    game.ui.press("+b");
    await game.frames(1);
    assert.deepEqual(game.ui.lastBatch, [["text", game.ui.find("b 1").id, "b 1"]]);
    game.ui.press("Reverse");
    await game.frames(1);
    assert.equal(game.ui.text(), "c 0 +c b 1 +b a 0 +a Reverse Drop first");
    assert.ok(ops(game).every((op) => op === "insert"), JSON.stringify(game.ui.lastBatch));
    game.ui.press("Drop first");
    await game.frames(1);
    assert.deepEqual(ops(game), ["remove"]);
    assert.equal(game.ui.text(), "b 1 +b a 0 +a Reverse Drop first");
  },

  "effects run after the commit, and their cleanups when the component goes": async (game, assert) => {
    await start(game, "effects");
    assert.deepEqual(game.logs.map((l) => l.text), ["child mounted"]);
    game.ui.press("Toggle child");
    await game.frames(1);
    assert.deepEqual(game.logs.map((l) => l.text), ["child mounted", "child gone"]);
    assert.equal(game.ui.text(), "Toggle child");
  },

  "a flush cut short (no finally ran) leaves no dead UI: the next one resets the host and renders anew": async (game, assert) => {
    await start(game, "hang");
    assert.equal(game.ui.text(), "waiting Hang");
    game.ui.press("Hang");
    await assert.rejects(game.frames(1), /interrupted: it ran past the 5 ms of CPU/);   // (cut in the middle of a render: nothing committed)
    assert.equal(game.ui.text(), "waiting Hang");
    game.ui.press("Hang");   // (the next request: the trees made again from their elements, the host reset)
    await game.frames(1);
    assert.equal(game.ui.lastBatch?.[0][0], "reset");
    assert.equal(game.ui.text(), "waiting Hang");
    game.ui.press("Hang");
    await game.frames(1);
    assert.equal(game.ui.text(), "came back Hang");
  },

  "a component that throws is a fault naming it, and its mount goes": async (game, assert) => {
    await start(game, "throws");
    game.ui.press("Arm");
    await assert.rejects(game.frames(1), /<Bomb> threw while it rendered: RangeError: boom/);
    assert.equal(game.ui.window("throws"), null);
  },

  "hooks out of order are a fault that says so": async (game, assert) => {
    await start(game, "order");
    game.ui.press("Flip");
    await assert.rejects(game.frames(1), /<Order> threw while it rendered: Error: useRef\(\) was useState\(\) the last render/);
  },

  "useFrame runs every frame while the component is there": async (game, assert) => {
    await start(game, "frame");
    assert.equal(game.ui.text(), "ticks 0");
    await game.frames(3);
    assert.equal(game.ui.text(), "ticks 3");
  },

  "useGame renders again only when the selection changes": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ rupees: 5 });
    await start(game, "game");
    assert.equal(game.ui.text(), "rupees 5 renders 1");
    await game.frames(5);
    assert.equal(game.ui.text(), "rupees 5 renders 1");
    game.setPlayer({ rupees: 7 });
    await game.frames(1);
    assert.equal(game.ui.text(), "rupees 7 renders 2");
  },

  "useGame compares a new object shallowly by default": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, rupees: 5 });
    await start(game, "purse");
    assert.equal(game.ui.text(), "life 12 tens 0 renders 1");
    await game.frames(5);   // (a new { life, rupees } each update, the same parts: no render)
    assert.equal(game.ui.text(), "life 12 tens 0 renders 1");
    game.setPlayer({ life: 8 });
    await game.frames(1);
    assert.equal(game.ui.text(), "life 8 tens 0 renders 2");
  },

  "useGame's isEqual decides when given": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ rupees: 5 });
    await start(game, "tens");
    assert.equal(game.ui.text(), "rupees 5 renders 1");
    game.setPlayer({ rupees: 9 });
    await game.frames(2);   // (5 and 9: the same ten, so the same to it)
    assert.equal(game.ui.text(), "rupees 5 renders 1");
    game.setPlayer({ rupees: 12 });
    await game.frames(1);
    assert.equal(game.ui.text(), "rupees 12 renders 2");
  },

  "useSetting reads and sets a declared setting, and hears the player change it": async (game, assert) => {
    await start(game, "settings");
    const toggle = game.ui.find({ type: "Toggle", label: "Loud" });
    assert.equal(toggle.props.value, false);
    game.ui.change(toggle, true);
    await game.frames(1);
    assert.equal(game.setting("loud"), true);
    assert.equal(game.ui.find({ type: "Toggle" }).props.value, true);
    game.setSetting("loud", false);
    await game.frames(1);
    assert.equal(game.ui.find({ type: "Toggle" }).props.value, false);
  },

  "SettingRow draws a declared setting as its standard row, bound to its value": async (game, assert) => {
    await start(game, "settingrows");
    const toggle = game.ui.find({ type: "Toggle", label: "Loud" });
    assert.equal(toggle.props.value, false);
    game.ui.change(toggle, true);
    await game.frames(1);
    assert.equal(game.setting("loud"), true);
    assert.equal(game.ui.find({ type: "Toggle", label: "Loud" }).props.value, true);
    game.setSetting("loud", false);
    await game.frames(1);
    assert.equal(game.ui.find({ type: "Toggle", label: "Loud" }).props.value, false);
    assert.equal(game.ui.find({ type: "TextInput", label: "Case" }).props.value, "settingrows");
  },

  "a slot is filled by a mount on it, after its own children": async (game, assert) => {
    await start(game, "slots");
    await game.frames(1);   // (the fill is mounted by an effect, after the first batch: it shows a frame later)
    assert.equal(game.ui.text(), "host own filled");
    assert.deepEqual(game.ui.fills().map((f) => [f.mod, f.name]), [["local/ui-cases", "extra"]]);
    assert.equal(game.ui.findAll({ type: "Row" })[0].slot, "extra");
  },

  "text typed and submitted, and a list's item chosen": async (game, assert) => {
    await start(game, "chat");
    game.ui.submit({ placeholder: "Message" }, "hello");
    await game.frames(1);
    assert.equal(game.ui.text(), "hello");
    assert.equal(game.ui.find({ placeholder: "Message" }).props.value, "");
    game.ui.press({ type: "List" }, 0);
    await game.frames(1);
    assert.deepEqual(game.logs.map((l) => l.text), ["picked 0 hello"]);
  },

  "a batch the host refuses is a fault, and nothing of it is kept": async (game, assert) => {
    await start(game, "refused");
    game.ui.press("Break");
    await assert.rejects(game.frames(1), /op 0 \(set\): Text's "size" is "small", "body", "large", "title"/);
    assert.equal(game.ui.find("x").props.size, undefined);
  },

  "a Canvas draws when it renders, and sends its list only when it changed": async (game, assert) => {
    await start(game, "canvas");
    assert.deepEqual(game.ui.canvas().map((c) => c.op), ["rect", "clip", "circle", "unclip", "text"]);
    assert.deepEqual(game.ui.canvas()[0], { op: "rect", x: 0, y: 0, w: 100, h: 60, fill: null, stroke: "muted",
      lineWidth: 2, radius: 0 });
    assert.deepEqual(game.ui.canvas()[4], { op: "text", x: 50, y: 4, text: "n 1", color: "ink", size: 21,
      align: "center", bold: false });
    game.ui.press("More");
    await game.frames(1);
    assert.equal(game.ui.canvas().filter((c) => c.op === "circle").length, 2);
    assert.ok(ops(game).includes("draw"));
    game.ui.press("Other");   // (the Canvas renders again with a new onDraw: the same list, so none is sent)
    await game.frames(1);
    assert.ok(!ops(game).includes("draw"));
    const commits = game.ui.commits;
    await game.frames(10);
    assert.equal(game.ui.commits, commits, "an idle canvas costs nothing");
  },

  "an onDraw that throws is a fault of the component that holds the Canvas": async (game, assert) => {
    await start(game, "canvas");
    game.ui.press("Boom");
    await assert.rejects(game.frames(1), /<Drawing> threw while it rendered: RangeError: drawn wrong/);
    assert.equal(game.ui.window("canvas"), null);
  },

  "past a canvas's 10,000 commands, the draw call throws": async (game, assert) => {
    game.setSetting("case", "many");
    await assert.rejects(game.frames(1), /a Canvas draws at most 10000 commands/);
  },

  "an image that is not there fails and keeps its place; a name that is no icon is refused": async (game, assert) => {
    await start(game, "pictures");
    const im = game.ui.image({ type: "Image" });
    assert.equal(im.state, "failed");
    assert.match(im.why ?? "", /no such file/);
    assert.deepEqual(game.ui.find({ type: "Image" }).props, { src: "images/missing.png", fit: "cover", tint: "accent" });
    game.ui.press("Bad icon");
    await assert.rejects(game.frames(1), /Icon's "name" is one of the built-in icons .*not "smiley"/);
    assert.equal(game.ui.find({ type: "Icon" }).props.name, "heart");
  },

  "HUD roots hide while the game hides its own HUD, but one mounted with hideWithGame false": async (game, assert) => {
    await start(game, "huds");
    await game.frames(1);   // (the effect's mounts: sent at the end of the next frame's update)
    assert.deepEqual(game.ui.hud().map((n) => game.ui.text(n)), ["hearts", "timer"]);
    game.setGameHudShown(false);   // (a cutscene)
    assert.deepEqual(game.ui.hud().map((n) => game.ui.text(n)), ["timer"]);
    game.setGameHudShown(true);
    assert.deepEqual(game.ui.hud().map((n) => game.ui.text(n)), ["hearts", "timer"]);
  },

  "project(): a point in front of the camera visible, one behind it behind; null with no camera": async (game, assert) => {
    game.enterMap("ExampleField");
    await start(game, "project");
    await game.frames(1);
    const shown = game.ui.window("project");
    if (!shown)
      throw new Error("no project window");
    assert.equal(game.ui.text(shown.root), "true false / false true");
  },
} satisfies Tests;
