// The Mods tab's tests, on the fake game (Longshot.exe mod test game/mods/mods-tab; cargo test -p modtool runs them too):
// a tab the test gives (game.modsTab.put), the tree the mod mounts in the menu's slot, and the edits it asks of the loader.

type Game = any;
type Assert = any;

const MODS = [
  { id: "system/settings", name: "Settings", system: true, required: true },
  { id: "local/heart-log", name: "Heart Log", detail: "A script.", page: { author: "mooki", state: "Running." } },
  { id: "local/lib", name: "Lib", dependents: ["Heart Log"] },
  { id: "local/cheats", name: "Cheats folder", cheatsFolder: "cheats", page: null },
];

async function start(game: Game, tab: object) {
  game.modsTab.put(tab);
  game.menu.open(true);
  await game.frames(2);
}

/** The tab's tree: its mount in the menu's slot. */
function root(game: Game) {
  const f = game.ui.fills().find((x: any) => x.mod === "system/menu" && x.name === "mods");
  if (!f)
    throw new Error(`the tab is not mounted in system/menu's slot "mods":\n${game.ui.toString()}`);
  return f.root;
}
const all = (game: Game, q: object) => game.ui.findAll(q, { within: root(game) });
const key = (game: Game, k: string) => {
  const found = all(game, { props: { focusKey: k } });
  if (found.length !== 1)
    throw new Error(`${found.length} inputs have the focus key ${k}`);
  return found[0];
};
const keys = (game: Game) => {
  const out: string[] = [];
  const walk = (n: any) => {
    if (typeof n.props.focusKey === "string")
      out.push(n.props.focusKey);
    for (const c of n.children)
      walk(c);
  };
  walk(root(game));
  return out;
};

export default {
  "the list: each mod's line, its switch, and the lines across mods": async (game: Game, assert: Assert) => {
    await start(game, { mods: MODS });
    assert.deepEqual(keys(game), ["system/settings", "system/settings:on", "local/heart-log", "local/heart-log:on",
      "local/lib", "local/lib:on", "local/cheats", "local/cheats:on"]);
    assert.equal(key(game, "system/settings:on").props.disabled, true, "a required mod's switch");
    assert.equal(game.ui.text(key(game, "local/heart-log").id), "Heart Log >");
    assert.match(key(game, "local/heart-log").props.help, /^A script\. By mooki\.\n\n/);
    assert.equal(all(game, { type: "Button", props: { focusKey: "@safe" } }).length, 0, "no safe start: no line");
  },

  "a switch goes to the loader, and Off of a mod others need asks once": async (game: Game, assert: Assert) => {
    await start(game, { mods: MODS });
    game.ui.change(key(game, "local/heart-log:on"), false);
    await game.frames(2);
    assert.deepEqual(game.modsTab.edits(), ["switch local/heart-log off"]);
    game.ui.change(key(game, "local/lib:on"), false);
    await game.frames(2);
    assert.deepEqual(game.modsTab.edits(), [], "asked first: its help names who needs it");
    assert.match(key(game, "local/lib:on").props.help, /Turning it off stops Heart Log too/);
    game.ui.change(key(game, "local/lib:on"), false);
    await game.frames(2);
    assert.deepEqual(game.modsTab.edits(), ["switch local/lib off"]);
  },

  "Restart now and the reload of the map are the list's own lines": async (game: Game, assert: Assert) => {
    await start(game, { mods: MODS, changed: 1, rebuild: ["local/heart-log"], builder: true, reload: { paths: 2 } });
    assert.equal(game.ui.text(key(game, "@restart").id), "Build, then start");
    assert.equal(game.ui.text(key(game, "@reload").id), "Reload");
    game.ui.press(key(game, "@reload"));
    game.ui.press(key(game, "@restart"));
    await game.frames(2);
    assert.deepEqual(game.modsTab.edits(), ["reloadMap", "restartToApply"]);
  },

  "the tab speaks the menu's language: its words, and the parts filled in": async (game: Game, assert: Assert) => {
    game.menu.setLang("fr");
    await start(game, { mods: MODS, changed: 1, rebuild: ["local/heart-log"], builder: true, reload: { paths: 2 } });
    assert.equal(game.ui.text(key(game, "@restart").id), "Construire, puis lancer");
    assert.equal(game.ui.text(key(game, "@reload").id), "Recharger");
    assert.match(key(game, "@reload").props.help, /^2 fichiers modifiés ont été chargés/, "a part filled in");
    assert.match(key(game, "local/heart-log").props.help, /^A script\. Par mooki\.\n\n/, "the loader's own text as it is");
    game.menu.setLang("en");
  },

  "a safe start is read-only and says so": async (game: Game, assert: Assert) => {
    await start(game, { mods: MODS, safeStart: 2, changed: 1 });
    assert.ok(all(game, "Started without mods (safe start)").length === 1);
    assert.equal(key(game, "local/heart-log:on").props.disabled, true);
    game.ui.press(key(game, "@restart"));   // (the restart is posted all the same: to have the mods again)
    await game.frames(2);
    assert.deepEqual(game.modsTab.edits(), ["restartToApply"]);
  },

  "a mod's page, its cheats, Move in the list, and Back to the line that opened it": async (game: Game, assert: Assert) => {
    await start(game, { mods: MODS, cheats: [
      { name: "Infinite", folder: "cheats", kind: 0 },
      { name: "Moon Jump", folder: "cheats", kind: 1, on: false },
    ] });
    game.ui.press(key(game, "local/cheats"));
    await game.frames(2);
    assert.equal(key(game, "@back").props.autoFocus, true);
    game.ui.change(key(game, "@cheat:1"), true);
    await game.frames(2);
    assert.deepEqual(game.modsTab.edits(), ["cheat 1 on"]);
    game.ui.press(key(game, "@move"));
    await game.frames(2);
    game.ui.press(key(game, "local/cheats:up"));
    await game.frames(2);
    assert.deepEqual(game.modsTab.edits(), ["move local/cheats up"]);
    game.ui.press(key(game, "@back"));   // (Put down)
    await game.frames(2);
    assert.equal(key(game, "local/cheats").props.autoFocus, true, "the line it was put down on");
    game.ui.press(key(game, "local/heart-log"));
    await game.frames(2);
    game.ui.press(key(game, "@back"));
    await game.frames(2);
    assert.equal(key(game, "local/heart-log").props.autoFocus, true, "Back focuses the line that opened the page");
  },
};
