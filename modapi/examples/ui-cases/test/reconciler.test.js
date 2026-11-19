// The reconciler's rules (docs/modding/ui.md), through the fake game's UI host (lib/fake-ui.js), which applies each
// batch with the game's host's rules. Each test picks a case of main.js with the setting "case" before the mod starts.

const start = async (game, name) => {
  game.setSetting("case", name);
  await game.frames(1);
};
const ops = (game) => game.ui.lastBatch.map((op) => op[0]);

export default {
  "the first frame's batch makes the tree and mounts it": async (game, assert) => {
    await start(game, "idle");
    assert.deepEqual(game.ui.lastBatch.map((op) => op[0]), ["create", "create", "text", "insert", "mount"]);
    assert.equal(game.ui.window("idle").open, true);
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
    await assert.rejects(game.frames(1), /Timeout/);   // (cut in the middle of a render: nothing committed)
    assert.equal(game.ui.text(), "waiting Hang");
    game.ui.press("Hang");   // (the next request: the trees made again from their elements, the host reset)
    await game.frames(1);
    assert.equal(game.ui.lastBatch[0][0], "reset");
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
    await assert.rejects(game.frames(1), /Refused: op 0 \(set\): Text's "size" is "small", "body", "large", "title"/);
    assert.equal(game.ui.find("x").props.size, undefined);
  },
};
