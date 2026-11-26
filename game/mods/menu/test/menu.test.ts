// The menu's tests, on the fake game (Longshot.exe mod test game/mods/menu; cargo test -p modtool runs them too). The
// parity tests draw the C++ menu's every row (menu_rows.json: tests/test_settings_decls.py writes it from the menu as
// built) and check each tab and page against it: every row and heading, in order, with its label, its input's kind and
// its focus keys in the menu's order. The others check the values, the texts the renderer gives in its language, the
// questions asked first, the bindings and what goes back to the renderer.

import rows from "./menu_rows.json" with { type: "json" };
import { BIND, DIALOG, bindValue } from "../src/view.js";

type Decl = { page: string; kind: string; key: string; label: string; opens: string; [k: string]: unknown };
type Game = any;
type Assert = any;

const ASK = 1 << 25;

// (each row's input kind as the menu draws it, when every row has the fake renderer's state: a slider is a Slider, with
//  its own value texts when they are not its numbers)
const INPUT: Record<string, string> = { toggle: "Toggle", choice: "Choice", slider: "Slider", button: "Button",
  link: "Button", text: "TextInput" };

/** The menu's every declaration, each row given a range its kind has. */
function menuDecls(): Decl[] {
  return (rows as Decl[]).map((d) => ({ ...d, lo: 0, hi: d.kind === "toggle" ? 1 : d.kind === "slider" ? 2 : 3, step: 1 }));
}

/** The focus keys of the menu's inputs as drawn, in the tree's order. */
function drawnKeys(game: Game): string[] {
  const out: string[] = [];
  const walk = (n: any) => {
    if (typeof n.props.focusKey === "string")
      out.push(n.props.focusKey);
    for (const c of n.children)
      walk(c);
  };
  const root = game.ui.settingsPage();
  if (root)
    walk(root);
  return out;
}

/** The focus keys a page's rows should have, in order (no binding has gamepad inputs or a toggle in the fake). */
function wantKeys(page: string): string[] {
  const out: string[] = [];
  for (const d of menuDecls().filter((x) => x.page === page)) {
    if (["tab", "page", "heading", "line"].includes(d.kind))
      continue;
    if (d.kind === "binding")
      out.push(`${d.key}:key${BIND.keys[0]}`, `${d.key}:key${BIND.keys[1]}`, `${d.key}:reset`);
    else if (d.kind === "slider")
      out.push(d.key, `@close:${d.key}`);   // (its Tune button)
    else
      out.push(d.key);
  }
  return out;
}

/** The section titles a page shows, in order: a heading with a row after it. */
function wantSections(page: string): string[] {
  const decls = menuDecls().filter((x) => x.page === page);
  return decls.filter((d, i) => d.kind === "heading" && decls.slice(i + 1).find((x) => x.kind !== "heading")
    && decls[i + 1]?.kind !== "heading").map((d) => d.label);
}

async function started(game: Game, decls: Decl[]) {
  game.menu.declare(decls).open(true);
  await game.frames(2);
}

async function showTab(game: Game, index: number) {
  game.ui.change({ type: "Tabs" }, index);
  await game.frames(2);
}

/** A row's drawn input, by its focus key. */
const input = (game: Game, key: string) => game.ui.find({ props: { focusKey: key } });

export default {
  "parity: every tab draws its rows and headings in the menu's order, each with its label": async (game: Game, assert: Assert) => {
    const decls = menuDecls();
    await started(game, decls);
    const tabs = decls.filter((d) => d.kind === "tab");
    assert.deepEqual(game.ui.findAll({ type: "Tab" }).map((t: any) => t.props.title), tabs.map((t) => t.label));
    for (const [i, tab] of tabs.entries()) {
      await showTab(game, i);
      if (tab.key === "mods") {
        assert.equal(game.ui.findAll({ type: "Column" }).filter((c: any) => c.slot === "mods").length, 1,
          "the Mods tab's body is the slot system/mods-tab fills");
        continue;
      }
      const own = tab.key === "debug" ? ["@about"] : [];   // (the menu mod's own About page, the Debug tab's last line)
      assert.deepEqual(drawnKeys(game), [...wantKeys(tab.key), ...own], `the ${tab.key} tab's inputs and their order`);
      assert.deepEqual(game.ui.findAll({ type: "Section" }).map((s: any) => s.props.title), wantSections(tab.key),
        `the ${tab.key} tab's sections`);
      for (const d of decls.filter((x) => x.page === tab.key && INPUT[x.kind])) {
        const n = input(game, d.key);
        assert.equal(n.type, INPUT[d.kind], `${d.key}'s input`);
        if (n.type === "Button")
          assert.equal(game.ui.text(n.id), d.kind === "link" ? `${d.label} >` : d.label, `${d.key}'s label`);
        else
          assert.equal(n.props.label, d.label, `${d.key}'s label`);
      }
    }
  },

  "parity: every page a link opens draws its rows under Back, and Back comes up again": async (game: Game, assert: Assert) => {
    const decls = menuDecls();
    await started(game, decls);
    const tabs = decls.filter((d) => d.kind === "tab").map((d) => d.key);
    const pages = decls.filter((d) => d.kind === "page");
    assert.ok(pages.length >= 6, "the menu's pages");
    for (const p of pages) {
      const link = decls.find((d) => d.kind === "link" && d.opens === p.key);
      if (!link)
        continue;   // (a page only another page links: reached from there, below)
      const at = tabs.indexOf(link.page);
      if (at < 0)
        continue;
      await showTab(game, at);
      game.ui.press(input(game, link.key));
      await game.frames(2);
      assert.ok(game.ui.findAll({ type: "Section", title: p.label }).length >= 1, `the page ${p.key}'s title`);
      assert.deepEqual(drawnKeys(game), ["@back", ...wantKeys(p.key)], `the page ${p.key}`);
      game.ui.press(input(game, "@back"));
      await game.frames(2);
      assert.equal(game.ui.findAll({ type: "Tabs" }).length, 1, `Back from ${p.key}: the tabs again`);
    }
  },

  "a tab or page switched to is drawn whole from its first frame: never the old page's rows, nor only its buttons": async (game: Game, assert: Assert) => {
    // (each frame after the switch shows the page before, until the menu draws again, or the new page with every row: a
    //  frame of the new page drawn with the old page's rows showed only its buttons and lines, a flash on every switch)
    const decls = menuDecls();
    await started(game, decls);
    const tabs = decls.filter((d) => d.kind === "tab");
    const keysOf = (tab: Decl) => tab.key === "mods" ? [] : [...wantKeys(tab.key), ...(tab.key === "debug" ? ["@about"] : [])];
    const watch = async (what: string, before: string[], after: string[]) => {
      for (let f = 1; f <= 3; f++) {
        await game.frames(1);
        const drawn = drawnKeys(game);
        if (JSON.stringify(drawn) !== JSON.stringify(before))
          assert.deepEqual(drawn, after, `${what}, frame ${f}: the new page whole`);
      }
      assert.deepEqual(drawnKeys(game), after, `${what}: drawn`);
    };
    let at = 0;
    for (const [i, tab] of [...tabs.entries()].slice(1)) {
      game.ui.change({ type: "Tabs" }, i);
      await watch(`${tabs[at]!.key} to ${tab.key}`, keysOf(tabs[at]!), keysOf(tab));
      at = i;
    }
    const link = decls.find((d) => d.kind === "link" && tabs.some((t) => t.key === d.page))!;
    game.ui.change({ type: "Tabs" }, tabs.findIndex((t) => t.key === link.page));
    await game.frames(2);
    game.ui.press(input(game, link.key));
    await watch(`the page ${link.opens}`, keysOf(tabs.find((t) => t.key === link.page)!), ["@back", ...wantKeys(link.opens)]);
    game.ui.press(input(game, "@back"));
    await watch(`Back from ${link.opens}`, ["@back", ...wantKeys(link.opens)], keysOf(tabs.find((t) => t.key === link.page)!));
  },

  "a row's texts are the renderer's, in its language: labels, choices, values, help, hints and why it is locked": async (game: Game, assert: Assert) => {
    // (the texts first: a value's text is read when its row is drawn, again when the row or the language changes)
    game.menu.setText("output_res", 0, "Nativ").setText("output_res", 1, "1080p").setText("output_res", 2, "4K");
    for (const v of [60, 70, 80, 90, 100, 110, 120])
      game.menu.setText("fov", v, `${v}°`);
    game.menu.setText("scale", 0, "Auto").setText("scale", 1, "50%").setText("scale", 2, "100%");
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Grafik", opens: "" },
      { page: "graphics", kind: "heading", key: "res", label: "Auflösung", opens: "" },
      { page: "graphics", kind: "choice", key: "output_res", label: "Ausgabe", opens: "", lo: 0, hi: 2,
        help: "Die Größe." },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "", choices: ["Aus", "An"] },
      { page: "graphics", kind: "slider", key: "fov", label: "Sichtfeld", opens: "", lo: 60, hi: 120, step: 10 },
      { page: "graphics", kind: "slider", key: "scale", label: "Skalierung", opens: "", lo: 0, hi: 2 },
    ]);
    game.menu.setRow("output_res", { value: 1, hint: "Neustart nötig.", locked: "" });
    game.menu.setRow("vsync", { value: 1, locked: "Nicht auf diesem PC." });
    game.menu.setRow("fov", { value: 90 });
    await game.frames(2);
    assert.equal(game.ui.find({ type: "Section" }).props.title, "Auflösung");
    const res = input(game, "output_res");
    assert.deepEqual(res.props.options, ["Nativ", "1080p", "4K"]);
    assert.equal(res.props.value, 1);
    assert.equal(res.props.help, "Die Größe.\n\nNeustart nötig.");
    const vsync = input(game, "vsync");
    assert.equal(vsync.props.value, true);
    assert.equal(vsync.props.disabled, true, "locked: why in its help");
    assert.equal(vsync.props.help, "Nicht auf diesem PC.");
    const fov = input(game, "fov");
    assert.equal(fov.type, "Slider", "its texts are its numbers and a unit");
    assert.equal(fov.props.unit, "°");
    assert.equal(fov.props.value, 90);
    assert.equal(input(game, "scale").type, "Slider", "texts of its own: a Slider showing them");
    assert.deepEqual(input(game, "scale").props.options, ["Auto", "50%", "100%"]);
  },

  "the player's changes go back to the renderer by key": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" },
      { page: "graphics", kind: "choice", key: "aa", label: "AA", opens: "", lo: 0, hi: 2, choices: ["Off", "FXAA", "TAA"] },
      { page: "graphics", kind: "button", key: "@Apply", label: "Apply", opens: "" },
      { page: "graphics", kind: "text", key: "custom_res", label: "Custom size", opens: "" },
    ]);
    game.ui.change(input(game, "vsync"), true);
    game.ui.change(input(game, "aa"), 2);
    game.ui.press(input(game, "@Apply"));
    game.ui.submit(input(game, "custom_res"), "1600x900");
    await game.frames(2);
    assert.deepEqual(game.menu.asked, ["set vsync 1", "set aa 2", "press @Apply", "text custom_res 1600x900"]);
  },

  "the renderer's English is shown in the menu's language, made texts through their formats": async (game: Game, assert: Assert) => {
    game.menu.setLang("fr").setText("page_of", 0, "3 of 9").setText("page_of", 1, "Unknown text");
    await started(game, [
      { page: "", kind: "tab", key: "gameplay", label: "Gameplay", opens: "" },
      { page: "gameplay", kind: "button", key: "quit", label: "Quit", opens: "", confirm: "Quit the game?" },
      { page: "gameplay", kind: "choice", key: "page_of", label: "Restart Needed", opens: "", lo: 0, hi: 1 },
    ]);
    assert.ok(game.ui.find("Quitter"), "a label by its English text (strings/fr.json)");
    const choice = input(game, "page_of");
    assert.deepEqual(choice.props.options, ["3 sur 9", "Unknown text"], "a made text through its format; one no table has as it is");
    game.menu.setLang("en");
  },

  "a line with a range is a meter: its text and a bar at its level (the Microphone level)": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "audio", label: "Audio", opens: "" },
      { page: "audio", kind: "line", key: "microphone_level", label: "Microphone level", opens: "", lo: 0, hi: 1000 },
    ]);
    game.menu.setRow("microphone_level", { value: 240, text: "Testing: 12% -> 24%" });
    await game.frames(2);
    const bar = game.ui.find({ type: "Progress" });
    assert.equal(bar.props.value, 240, "the level");
    assert.equal(bar.props.max, 1000, "lo to hi");
    assert.ok(game.ui.find("Testing: 12% -> 24%"), "its text");
  },

  "About lists the credits, and a vendor's mark only while its upscaler is in use": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "debug", label: "Debug", opens: "" },
      { page: "debug", kind: "toggle", key: "frame_pacing", label: "Frame pacing", opens: "" },
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "choice", key: "dlss", label: "Upscaler", opens: "", lo: 0, hi: 8 },
    ]);
    game.menu.setRow("dlss", { value: 3, text: "AMD FSR 3.1" });
    await game.frames(2);
    game.ui.press(input(game, "@about"));
    await game.frames(2);
    assert.ok(game.ui.find({ type: "Section", title: "Credits" }), "the credits");
    assert.ok(game.ui.find("QuickJS-ng: MIT. https://github.com/quickjs-ng/quickjs"), "a part with its licence");
    assert.ok(game.ui.find(/^AMD FidelityFX Super Resolution/), "FSR's mark");
    assert.ok(game.ui.findAll(/^NVIDIA DLSS\./).length === 0, "no other vendor's");
    game.menu.setRow("dlss", { value: 6, text: "Off (no upscaling)" });
    game.ui.press(input(game, "@back"));
    await game.frames(2);
    game.ui.press(input(game, "@about"));
    await game.frames(2);
    assert.ok(game.ui.findAll({ type: "Section", title: "Upscaler" }).length === 0, "no upscaler: no mark");
  },

  "a row with a question asks it first, and only a yes acts": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "gameplay", label: "Gameplay", opens: "" },
      { page: "gameplay", kind: "button", key: "quit", label: "Quit", opens: "", confirm: "Quit the game?" },
      { page: "gameplay", kind: "toggle", key: "debug_tools", label: "Debug tools", opens: "", confirm: "Turn them on?" },
    ]);
    game.ui.press(input(game, "quit"));
    await game.frames(2);
    assert.equal(game.ui.find({ type: "Section" }).props.title, "Quit");
    assert.ok(game.ui.find("Quit the game?"));
    assert.equal(input(game, "@no").props.autoFocus, true, "Cancel is chosen first");
    game.ui.press(input(game, "@no"));
    await game.frames(2);
    assert.deepEqual(game.menu.asked, []);
    game.ui.change(input(game, "debug_tools"), true);
    await game.frames(2);
    game.ui.press(input(game, "@yes"));
    await game.frames(2);
    game.ui.press(input(game, "quit"));
    await game.frames(2);
    game.ui.press(input(game, "@yes"));
    await game.frames(2);
    assert.deepEqual(game.menu.asked, ["set debug_tools 1", "press quit"]);
  },

  "a binding is a line of its inputs, and an input another control uses is asked first": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "controls", label: "Controls", opens: "" },
      { page: "controls", kind: "binding", key: "bind_jump", label: "Jump", opens: "", lo: 0, hi: 2, verb: "Reset" },
    ]);
    game.menu.setRow("bind_jump", { value: 0, text: "A\tB\tSpace\t\tOff" });
    for (const [code, name] of ["A", "B", "X"].entries())
      game.menu.setText("bind_jump", bindValue(BIND.pad[0], code), name);
    game.menu.setText("bind_jump", bindValue(BIND.toggle, 1), "On");
    game.menu.setText("bind_jump", bindValue(BIND.keys[1], 0x76) | ASK, "F7 is used by Crouch.");
    await game.frames(2);
    assert.deepEqual(drawnKeys(game), ["bind_jump:pad0", "bind_jump:pad1", "bind_jump:key2", "bind_jump:key3",
      "bind_jump:toggle", "bind_jump:reset"]);
    assert.deepEqual(input(game, "bind_jump:pad1").props.options, ["A", "B", "X"]);
    assert.equal(input(game, "bind_jump:pad1").props.value, 1);
    assert.equal(input(game, "bind_jump:key2").props.value, "Space");
    assert.equal(input(game, "bind_jump:toggle").props.value, false);
    game.ui.change(input(game, "bind_jump:pad0"), 2);
    await game.frames(2);
    game.ui.change(input(game, "bind_jump:key3"), "F7");
    await game.frames(2);
    assert.ok(game.ui.find("F7 is used by Crouch."));
    assert.equal(input(game, "@yes").props.autoFocus, true, "Swap is chosen first");
    game.ui.press(input(game, "@yes"));
    await game.frames(2);
    game.menu.setRow("bind_jump", { value: 0, text: "C\tB\tSpace\tF7\tOff" });   // (no longer its defaults)
    await game.frames(2);
    game.ui.press(input(game, "bind_jump:reset"));
    await game.frames(2);
    assert.deepEqual(game.menu.asked, [`set bind_jump ${bindValue(BIND.pad[0], 2)}`,
      `set bind_jump ${bindValue(BIND.keys[1], 0x76) | (1 << 24)}`, "press bind_jump"]);
  },

  "the menu's own question is drawn over everything and answered by index; a confirm has the old dialog's words": async (game: Game, assert: Assert) => {
    // (the dialog's words come with the declarations: given before them)
    game.menu.setText("debug_tools", DIALOG.title, "Enable Debug Tools?").setText("debug_tools", DIALOG.yes, "Enable Debug Tools");
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "", kind: "question", key: "@ask", label: "Restart Needed", opens: "", lo: 0, hi: 1 },
      { page: "graphics", kind: "toggle", key: "debug_tools", label: "Debug tools", opens: "", confirm: "Debug tools can change your progress." },
    ]);
    game.menu.setRow("@ask", { shown: false });
    await game.frames(2);
    game.ui.change(input(game, "debug_tools"), true);
    await game.frames(2);
    assert.equal(game.ui.find({ type: "Section" }).props.title, "Enable Debug Tools?");
    assert.ok(game.ui.find("Enable Debug Tools"));
    game.ui.press(input(game, "@no"));
    await game.frames(2);
    game.menu.setText("@ask", DIALOG.title, "Keep changes?").setText("@ask", 0, "No").setText("@ask", 1, "Yes");
    game.menu.setRow("@ask", { shown: true, value: 9, text: "Restoring in 9 seconds." });
    await game.frames(2);
    assert.equal(game.ui.find({ type: "Section" }).props.title, "Keep changes?");
    assert.ok(game.ui.find("Restoring in 9 seconds."));
    assert.equal(input(game, "@no").props.autoFocus, true, "Back's answer is chosen first");
    game.ui.press(input(game, "@yes"));
    await game.frames(2);
    assert.deepEqual(game.menu.asked, ["set @ask 1"]);
  },

  "Tune puts a slider's row alone in a strip over the live game": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "slider", key: "sharpness", label: "Sharpness", opens: "", lo: 0, hi: 10 },
    ]);
    game.ui.press(input(game, "@close:sharpness"));
    await game.frames(2);
    const w = game.ui.window("tune");
    assert.ok(w && w.open, "the tune window");
    assert.equal(w.root.props.dock, "bottom");
    assert.equal(w.root.props.passInput, true);
    game.ui.change(game.ui.find({ type: "Slider" }, { within: w.root }), 7);
    await game.frames(2);
    assert.deepEqual(game.menu.asked, ["set sharpness 7"]);
  },

  "nothing is read while the menu is closed": async (game: Game, assert: Assert) => {
    game.menu.declare([{ page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" }]).open(false);
    await game.frames(2);
    const commits = game.ui.commits;
    game.menu.setRow("vsync", { value: 1 });
    await game.frames(3);
    assert.equal(game.ui.commits, commits, "closed: drawn once, then nothing");
    game.menu.open(true);
    await game.frames(3);
    assert.equal(input(game, "vsync").props.value, true, "open: read again");
  },

  "closed, the menu reads nothing a frame; open, a frame with no change draws no line again": async (game: Game,
    assert: Assert) => {
    game.menu.declare([
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "slider", key: "scale", label: "Scale", opens: "", lo: 0, hi: 2, step: 1 },
      { page: "graphics", kind: "slider", key: "sharp", label: "Sharpness", opens: "", lo: 0, hi: 2, step: 1 },
    ]).open(false);
    await game.frames(10);
    const closed = game.menu.reads;
    await game.frames(10);
    assert.deepEqual(game.menu.reads, closed, "closed: no read at all");
    assert.equal(closed.decls, 0, "the declarations are read when the menu opens, not at the start");
    game.menu.open(true);
    await game.frames(3);
    const open = game.menu.reads;
    await game.frames(10);
    const steady = game.menu.reads;
    assert.equal(steady.decls, open.decls, "the declarations once a generation");
    assert.equal(steady.texts, open.texts, "no row drawn again while nothing changed");
    assert.ok(steady.rows - open.rows <= 10 * 2, "a frame reads the shown rows once");
    game.menu.setRow("sharp", { value: 1, shown: true });
    await game.frames(2);
    const after = game.menu.reads;
    assert.ok(after.texts > steady.texts, "the changed row drawn again");
    const one = after.texts - steady.texts;
    game.menu.setRow("scale", { value: 1, shown: true }).setRow("sharp", { value: 2, shown: true });
    await game.frames(2);
    assert.equal(game.menu.reads.texts - after.texts, 2 * one, "two rows changed: those two drawn again, no more");
  },

  "the declarations never make the menu wait: Loading until the renderer has them, then the page": async (game: Game,
    assert: Assert) => {
    game.menu.hold(true).declare([
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" },
    ]).open(true);
    await game.frames(5);
    assert.deepEqual(game.faults, []);
    assert.ok(game.ui.find("Loading…"), "the page says Loading while the renderer reads them");
    assert.equal(game.menu.reads.decls, 0, "nothing read while held");
    game.menu.hold(false);
    await game.frames(3);
    assert.deepEqual(game.faults, []);
    assert.equal(input(game, "vsync").props.value, false, "the page drawn once they are read");
  },
};
