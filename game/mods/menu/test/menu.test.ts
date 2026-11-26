// The menu's tests, on the fake game (Longshot.exe mod test game/mods/menu; cargo test -p modtool runs them too), its
// settings page hosted as the Insert menu hosts it (game.ui.host) and read from UI's trees (game.ui). The parity
// tests draw the C++ menu's every row (menu_rows.json: tests/test_settings_decls.py writes it from the menu as built)
// and check each tab and page against it: every row and heading, in order, with its label, its input's kind and its
// focus keys in the menu's order. The others check the values, the texts the renderer gives in its language, the
// questions asked first, the bindings and what goes back to the renderer.

import rows from "./menu_rows.json" with { type: "json" };
import { BIND, DIALOG, bindValue } from "../src/view.ts";
import log from "longshot/log";

type Decl = { page: string; kind: string; key: string; label: string; opens: string; [k: string]: unknown };
type Game = any;
type Assert = any;
type Node = any;

const ASK = 1 << 25;
const MENU = "system/menu";

// (each row's input kind as the menu draws it, when every row has the fake renderer's state: a slider is a Slider, with
//  its own value texts when they are not its numbers; a toggle, a button and a link are the kit's Pressables)
const INPUT: Record<string, string> = { toggle: "Pressable", choice: "Choice", slider: "Slider", button: "Pressable",
  link: "Pressable", text: "TextInput" };

/** The menu's every declaration, each row given a range its kind has. */
function menuDecls(): Decl[] {
  return (rows as Decl[]).map((d) => ({ ...d, lo: 0, hi: d.kind === "toggle" ? 1 : d.kind === "slider" ? 2 : 3, step: 1 }));
}

/** The page's nodes, depth first (the hosted settings root's). */
const page = (game: Game): Node[] => game.ui.nodes("settings");

/** The focus keys of the menu's inputs as drawn, in the tree's order. */
function drawnKeys(game: Game): string[] {
  return page(game).map((n) => n.props?.focusKey).filter((k): k is string => typeof k === "string");
}

/** The page's texts, in order. */
const texts = (game: Game): string[] => page(game).filter((n) => n.kind === "Text").map((n) => n.text as string);

/** Whether `want` are among `all` in that order. */
function inOrder(all: readonly string[], want: readonly string[]): boolean {
  let at = 0;
  for (const t of all)
    if (at < want.length && t === want[at])
      at++;
  return at === want.length;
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

/** The renderer's declarations given (a text a literal, or `{ key, vars }`: made from a format), the menu open on them. */
async function started(game: Game, decls: readonly Record<string, unknown>[]) {
  game.menu.declare(decls).open(true);
  game.ui.host(MENU);
  // (the declarations are read in a frame of their own, the page's rows the frame after: drawn by the third at most)
  await game.frames(2);
  for (let f = 0; f < 2 && shows(game, /^(Loading…|Chargement…)$/); f++)
    await game.frames(1);
}

/** The game seconds after which the menu reads the shown rows again by itself (main.tsx's REREAD_S). */
const REREAD_S = 0.25;

/** Frames enough for the menu to read its rows again by itself (a change it did not make: the renderer's own). */
const reread = (game: Game) => game.frames(2, { dt: REREAD_S });

async function showTab(game: Game, index: number) {
  game.ui.change(game.ui.find({ kind: "Tabs" }), index);
  await game.frames(2);
}

/** A row's drawn input, by its focus key. */
const input = (game: Game, key: string): Node => game.ui.find({ focusKey: key });

/** Pressed (its confirm), and a frame for the mod to hear it and draw again. */
async function press(game: Game, key: string) {
  game.ui.activate(input(game, key));
  await game.frames(2);
}

/** A text shown on the page. */
const shows = (game: Game, text: string | RegExp): boolean => page(game).some((n) => n.kind === "Text"
  && (typeof text === "string" ? n.text === text : text.test(n.text)));

/** The script's CPU ceilings (ms, the runtime's own count): a frame of the open menu with a row that changed, and the
 *  frame a tab or page is switched to (its rows read whole and drawn whole). The game's budget is 5 ms a callback. */
const STEADY_MS = 1;
const SWITCH_MS = 3;

/** The most script CPU (ms) in the frames since `from` (an index of game.scriptTime's frames). */
function mostSince(game: Game, from: number): number {
  return Math.max(0, ...(game.scriptTime.frames as number[]).slice(from));
}

export default {
  "parity: every tab draws its rows and headings in the menu's order, each with its label": async (game: Game, assert: Assert) => {
    const decls = menuDecls();
    await started(game, decls);
    const tabs = decls.filter((d) => d.kind === "tab");
    assert.deepEqual(game.ui.find({ kind: "Tabs" }).props.options, tabs.map((t) => t.label));
    for (const [i, tab] of tabs.entries()) {
      await showTab(game, i);
      if (tab.key === "mods") {
        assert.equal(game.ui.findAll({ kind: "Slot", name: "mods" }).length, 1,
          "the Mods tab's body is the slot system/mods-tab fills");
        continue;
      }
      const own = tab.key === "debug" ? ["@about"] : [];   // (the menu mod's own About page, the Debug tab's last line)
      assert.deepEqual(drawnKeys(game), [...wantKeys(tab.key), ...own], `the ${tab.key} tab's inputs and their order`);
      assert.ok(inOrder(texts(game), wantSections(tab.key)), `the ${tab.key} tab's sections`);
      for (const d of decls.filter((x) => x.page === tab.key && INPUT[x.kind])) {
        const n = input(game, d.key);
        assert.equal(n.kind, INPUT[d.kind], `${d.key}'s input`);
        if (d.kind === "button" || d.kind === "link")
          assert.equal(game.ui.text(n), d.kind === "link" ? `${d.label} >` : d.label, `${d.key}'s label`);
        else
          assert.equal(n.props.label, d.label, `${d.key}'s label`);
      }
    }
  },

  "cost: the Graphics tab's full rows, read again and redrawn, and each tab and page switched to, stay under the ceilings":
  async (game: Game, assert: Assert) => {
    const decls = menuDecls();
    await started(game, decls);
    await showTab(game, 0);
    await game.frames(5);
    // (steady: the shown tab's rows read again each frame (REREAD_S each), one row changed each time, drawn again)
    const toggle = decls.find((d) => d.page === "graphics" && d.kind === "toggle");
    assert.ok(toggle, "the Graphics tab has a toggle");
    const steadyFrom = game.scriptTime.frames.length;
    for (let i = 0; i < 20; i++) {
      game.menu.setRow(toggle!.key, { value: i % 2 });
      await game.frames(1, { dt: REREAD_S });
    }
    const steady = mostSince(game, steadyFrom);
    // (each tab switched to, then each page a link opens: its rows read whole and drawn whole in a frame)
    const tabs = decls.filter((d) => d.kind === "tab");
    const switches: string[] = [];
    let switchMost = 0;
    for (const [i, tab] of tabs.entries()) {
      const from = game.scriptTime.frames.length;
      await showTab(game, i);
      await game.frames(2);
      const ms = mostSince(game, from);
      switches.push(`${tab.key} ${ms.toFixed(2)}`);
      switchMost = Math.max(switchMost, ms);
    }
    for (const link of decls.filter((d) => d.kind === "link")) {
      const tab = tabs.findIndex((t) => t.key === link.page);
      if (tab < 0)
        continue;
      await showTab(game, tab);
      const from = game.scriptTime.frames.length;
      await press(game, link.key);
      await game.frames(2);
      const ms = mostSince(game, from);
      switches.push(`${link.opens} ${ms.toFixed(2)}`);
      switchMost = Math.max(switchMost, ms);
      game.ui.activate(game.ui.find({ focusKey: "@back" }));
      await game.frames(2);
    }
    // (in the test's log, for the job's: the numbers whatever the outcome)
    log.info(`menu cost: steady ${steady.toFixed(2)} ms at most (ceiling ${STEADY_MS}); switched to: ${switches.join(", ")} `
      + `ms (ceiling ${SWITCH_MS})`);
    assert.ok(steady < STEADY_MS, `a steady frame's script CPU ${steady.toFixed(2)} ms, under ${STEADY_MS} ms`);
    assert.ok(switchMost < SWITCH_MS, `a switch's script CPU ${switchMost.toFixed(2)} ms, under ${SWITCH_MS} ms`);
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
      await press(game, link.key);
      assert.ok(shows(game, p.label), `the page ${p.key}'s title`);
      assert.deepEqual(drawnKeys(game), ["@back", ...wantKeys(p.key)], `the page ${p.key}`);
      await press(game, "@back");
      assert.equal(game.ui.findAll({ kind: "Tabs" }).length, 1, `Back from ${p.key}: the tabs again`);
    }
  },

  "Back on a page is its @back control's; on the tabs it is the menu's own": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "link", key: "@adv", label: "Advanced", opens: "adv" },
      { page: "", kind: "page", key: "adv", label: "Advanced", opens: "" },
      { page: "adv", kind: "toggle", key: "vsync", label: "VSync", opens: "" },
    ]);
    await press(game, "@adv");
    game.ui.nav("back");
    await game.frames(2);
    assert.equal(game.ui.findAll({ kind: "Tabs" }).length, 1, "Back pressed the page's @back");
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
      game.ui.change(game.ui.find({ kind: "Tabs" }), i);
      await watch(`${tabs[at]!.key} to ${tab.key}`, keysOf(tabs[at]!), keysOf(tab));
      at = i;
    }
    const link = decls.find((d) => d.kind === "link" && tabs.some((t) => t.key === d.page))!;
    const home = keysOf(tabs.find((t) => t.key === link.page)!);
    await showTab(game, tabs.findIndex((t) => t.key === link.page));
    game.ui.activate(input(game, link.key));
    await watch(`the page ${link.opens}`, home, ["@back", ...wantKeys(link.opens)]);
    game.ui.activate(input(game, "@back"));
    await watch(`Back from ${link.opens}`, ["@back", ...wantKeys(link.opens)], home);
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
      { page: "graphics", kind: "slider", key: "fov", label: "Sichtfeld", opens: "", lo: 60, hi: 120, step: 10, unit: "°" },
      { page: "graphics", kind: "slider", key: "scale", label: "Skalierung", opens: "", lo: 0, hi: 2 },
    ]);
    game.menu.setRow("output_res", { value: 1, hint: "Neustart nötig.", locked: "" });
    game.menu.setRow("vsync", { value: 1, locked: "Nicht auf diesem PC." });
    game.menu.setRow("fov", { value: 90 });
    await reread(game);
    assert.ok(shows(game, "Auflösung"), "the heading's section");
    const res = input(game, "output_res");
    assert.deepEqual(res.props.options, ["Nativ", "1080p", "4K"]);
    assert.equal(res.value, 1);
    assert.equal(res.props.help, "Die Größe.\n\nNeustart nötig.");
    const vsync = input(game, "vsync");
    assert.equal(vsync.props.selected, true);
    assert.equal(vsync.props.disabled, true, "locked: why in its help");
    assert.equal(vsync.props.help, "Nicht auf diesem PC.");
    const fov = input(game, "fov");
    assert.equal(fov.kind, "Slider", "its texts are its numbers and the unit its declaration gives");
    assert.equal(fov.props.unit, "°");
    assert.equal(fov.value, 90);
    assert.equal(input(game, "scale").kind, "Slider", "texts of its own: a Slider showing them");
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
    game.ui.activate(input(game, "vsync"));
    game.ui.change(input(game, "aa"), 2);
    game.ui.activate(input(game, "@Apply"));
    game.ui.submit(input(game, "custom_res"), "1600x900");
    await game.frames(2);
    assert.deepEqual(game.menu.asked, ["set vsync 1", "set aa 2", "press @Apply", "text custom_res 1600x900"]);
  },

  "the renderer's keys are shown in the menu's language, a made text as its key filled with its values": async (game: Game,
    assert: Assert) => {
    game.menu.setLang("fr").setText("page_of", 0, { key: "Key %d", vars: [3] }).setText("page_of", 1, "Unknown text")
      .setText("page_of", 2, { key: "%s is used by %s.", vars: ["F7", { key: "Move forward", vars: [] }] });
    await started(game, [
      { page: "", kind: "tab", key: "gameplay", label: "Gameplay", opens: "" },
      { page: "gameplay", kind: "button", key: "quit", label: "Quit", opens: "", confirm: "Quit the game?" },
      { page: "gameplay", kind: "choice", key: "page_of", label: "Restart Needed", opens: "", lo: 0, hi: 2 },
      { page: "gameplay", kind: "line", key: "@restoring", label: { key: "Restoring in %d seconds.", vars: [5] }, opens: "" },
    ]);
    assert.ok(shows(game, "Quitter"), "a label by its key, its English text (strings/fr.json)");
    const choice = input(game, "page_of");
    assert.deepEqual(choice.props.options, ["Touche 3", "Unknown text", "F7 est utilisé par Avancer."],
      "a made text: its key's translation, its values filled in (a text of its own translated too); a key no table has as it is");
    assert.ok(shows(game, "Rétablissement dans 5 secondes."), "a label made from a format");
    game.menu.setLang("en");
    await reread(game);
  },

  "a line with a range is a meter: its text and a bar at its level (the Microphone level)": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "audio", label: "Audio", opens: "" },
      { page: "audio", kind: "line", key: "microphone_level", label: "Microphone level", opens: "", lo: 0, hi: 1000 },
    ]);
    game.menu.setRow("microphone_level", { value: 240, text: "Testing: 12% -> 24%" });
    await reread(game);
    assert.ok(shows(game, "Testing: 12% -> 24%"), "its text");
    // (the kit's Progress: a track and its fill, the fill 24% of it)
    const label = game.ui.find("Testing: 12% -> 24%");
    const column = page(game).find((n) => n.id === label.parent);
    const track = column.children[1];
    const fill = track.children[0];
    const t = game.ui.layout({ mod: label.mod, id: track.id });
    const f = game.ui.layout({ mod: label.mod, id: fill.id });
    assert.ok(t.width > 100, "the bar is drawn: " + JSON.stringify(t));
    assert.ok(Math.abs(f.width / t.width - 0.24) < 0.02, `the level: ${f.width} of ${t.width}`);
  },

  "About lists the credits, and a vendor's mark only while its upscaler is in use": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "debug", label: "Debug", opens: "" },
      { page: "debug", kind: "toggle", key: "frame_pacing", label: "Frame pacing", opens: "" },
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "choice", key: "dlss", label: "Upscaler", opens: "", lo: 0, hi: 8 },
    ]);
    // (the renderer's upscaler by its id: the Upscaler row's text, in any language or wording, says nothing)
    game.menu.setRow("dlss", { value: 3, text: "NVIDIA DLSS? no: a row's text the mark must not be read from" });
    game.menu.upscaler("fsr");
    await game.frames(2);
    await press(game, "@about");
    assert.ok(shows(game, "Credits"), "the credits");
    assert.ok(shows(game, "QuickJS-ng: MIT. https://github.com/quickjs-ng/quickjs"), "a part with its licence");
    assert.ok(shows(game, /^AMD FidelityFX Super Resolution/), "FSR's mark");
    assert.ok(!shows(game, /^NVIDIA DLSS\./), "no other vendor's");
    for (const [id, mark] of [["dlss", /^NVIDIA DLSS\./], ["xess", /^Intel XeSS\./]] as const) {
      game.menu.upscaler(id);
      await press(game, "@back");
      await press(game, "@about");
      assert.ok(shows(game, mark), id + "'s mark");
      assert.ok(!shows(game, /^AMD FidelityFX Super Resolution/), "not FSR's while " + id + " runs");   // (not the SDK's credit)
    }
    game.menu.upscaler(null);
    await press(game, "@back");
    await press(game, "@about");
    assert.ok(!shows(game, "Upscaler"), "no upscaler: no mark");
  },

  "a row with a question asks it first, and only a yes acts": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "gameplay", label: "Gameplay", opens: "" },
      { page: "gameplay", kind: "button", key: "quit", label: "Quit", opens: "", confirm: "Quit the game?" },
      { page: "gameplay", kind: "toggle", key: "debug_tools", label: "Debug tools", opens: "", confirm: "Turn them on?" },
    ]);
    await press(game, "quit");
    assert.ok(shows(game, "Quit"), "its title");
    assert.ok(shows(game, "Quit the game?"));
    assert.equal(input(game, "@no").props.autoFocus, true, "Cancel is chosen first");
    await press(game, "@no");
    assert.deepEqual(game.menu.asked, []);
    await press(game, "debug_tools");
    await press(game, "@yes");
    await press(game, "quit");
    await press(game, "@yes");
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
    await reread(game);
    assert.deepEqual(drawnKeys(game), ["bind_jump:pad0", "bind_jump:pad1", "bind_jump:key2", "bind_jump:key3",
      "bind_jump:toggle", "bind_jump:reset"]);
    assert.deepEqual(input(game, "bind_jump:pad1").props.options, ["A", "B", "X"]);
    assert.equal(input(game, "bind_jump:pad1").value, 1);
    assert.equal(input(game, "bind_jump:key2").value, "Space");
    assert.equal(input(game, "bind_jump:toggle").props.selected, undefined, "its toggle off");
    game.ui.change(input(game, "bind_jump:pad0"), 2);
    await game.frames(2);
    game.ui.change(input(game, "bind_jump:key3"), "F7");
    await game.frames(2);
    assert.ok(shows(game, "F7 is used by Crouch."));
    assert.equal(input(game, "@yes").props.autoFocus, true, "Swap is chosen first");
    await press(game, "@yes");
    game.menu.setRow("bind_jump", { value: 0, text: "C\tB\tSpace\tF7\tOff" });   // (no longer its defaults)
    await reread(game);
    await press(game, "bind_jump:reset");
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
    await reread(game);
    await press(game, "debug_tools");
    assert.ok(shows(game, "Enable Debug Tools?"), "the question's title");
    assert.ok(shows(game, "Enable Debug Tools"));
    await press(game, "@no");
    game.menu.setText("@ask", DIALOG.title, "Keep changes?").setText("@ask", 0, "No").setText("@ask", 1, "Yes");
    game.menu.setRow("@ask", { shown: true, value: 9, text: "Restoring in 9 seconds." });
    await reread(game);
    assert.ok(shows(game, "Keep changes?"));
    assert.ok(shows(game, "Restoring in 9 seconds."));
    assert.equal(input(game, "@no").props.autoFocus, true, "Back's answer is chosen first");
    await press(game, "@yes");
    assert.deepEqual(game.menu.asked, ["set @ask 1"]);
  },

  "Tune puts a slider's row alone in a strip over the live game": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "slider", key: "sharpness", label: "Sharpness", opens: "", lo: 0, hi: 10 },
    ]);
    await press(game, "@close:sharpness");
    const w = game.ui.tree().find((r: any) => r.surface === "window" && !r.closed);
    assert.ok(w, "the tune window");
    assert.equal(w.node.props.dock, "bottom");
    assert.equal(w.node.props.passInput, true);
    game.ui.change(game.ui.find({ kind: "Slider" }, { within: { ...w.node, mod: w.mod } }), 7);
    await game.frames(2);
    assert.deepEqual(game.menu.asked, ["set sharpness 7"]);
  },

  "nothing is read while the menu is closed": async (game: Game, assert: Assert) => {
    game.menu.declare([{ page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" }]).open(false);
    await game.frames(2);
    const closed = game.menu.reads;
    game.menu.setRow("vsync", { value: 1 });
    await game.frames(3);
    assert.deepEqual(game.menu.reads, closed, "closed: nothing read");
    game.menu.open(true);
    game.ui.host(MENU);
    await game.frames(3);
    assert.equal(input(game, "vsync").props.selected, true, "open: read again");
  },

  "closed, the menu reads nothing a frame; open, a frame with no change draws no line again": async (game: Game,
    assert: Assert) => {
    game.menu.declare([
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "slider", key: "scale", label: "Scale", opens: "", lo: 0, hi: 4, step: 1 },
      { page: "graphics", kind: "slider", key: "sharp", label: "Sharpness", opens: "", lo: 0, hi: 4, step: 1 },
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
    assert.equal(steady.rows, open.rows, "an idle frame reads no row (REREAD_S not passed)");
    // (a row changed is drawn again with its value; its value texts are not a measure of that: a slider's are asked
    // once a generation, all its values together, so a value changed asks none again)
    game.menu.setRow("sharp", { value: 1, shown: true });
    await reread(game);
    assert.equal(input(game, "sharp").value, 1, "the changed row drawn again");
    game.menu.setRow("scale", { value: 1, shown: true }).setRow("sharp", { value: 3, shown: true });
    await reread(game);
    assert.deepEqual([input(game, "scale").value, input(game, "sharp").value], [1, 3], "two rows changed: both drawn again");
  },

  "an open menu nothing changes makes no read and no UI op a frame; a re-read that finds the rows as they were neither": async (
    game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "", kind: "question", key: "@ask", label: "Restart Needed", opens: "", lo: 0, hi: 1 },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" },
      { page: "graphics", kind: "slider", key: "scale", label: "Scale", opens: "", lo: 0, hi: 2, step: 1 },
    ]);
    await game.frames(2, { dt: 0 });
    const reads = game.menu.reads;
    const commits = game.ui.commits;
    await game.frames(30, { dt: 0 });
    assert.deepEqual(game.menu.reads, reads, "idle: no read of the renderer");
    assert.equal(game.ui.commits, commits, "idle: no UI batch");
    await reread(game);
    assert.ok(game.menu.reads.rows > reads.rows, "REREAD_S passed: the rows read again");
    assert.equal(game.menu.reads.decls, reads.decls, "the declarations once a generation");
    assert.equal(game.ui.commits, commits, "the rows as they were: nothing drawn again");
    const calls = game.menu.reads.rows - reads.rows;
    await reread(game);
    assert.equal(game.menu.reads.rows - reads.rows, 2 * calls, "each re-read reads the page's rows and the question once");
  },

  "a value the renderer changed draws its row's line again, and only it": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" },
      { page: "graphics", kind: "toggle", key: "hdr", label: "HDR", opens: "" },
      { page: "graphics", kind: "slider", key: "scale", label: "Scale", opens: "", lo: 0, hi: 2, step: 1 },
    ]);
    await game.frames(2, { dt: 0 });
    const commits = game.ui.commits;
    game.menu.setRow("hdr", { value: 1 });
    await reread(game);
    assert.equal(game.ui.commits, commits + 1, "one UI batch");
    assert.equal(input(game, "hdr").props.selected, true, "the row drawn with its value");
    // (every op of the batch is on the changed row's input or under it)
    const row = input(game, "hdr");
    const under = new Set<number>();
    const walk = (n: Node) => { under.add(n.id); for (const c of n.children ?? []) walk(c); };
    walk(row);
    const ops = game.ui.lastBatch ?? [];
    assert.ok(ops.length > 0, "the batch changes something");
    for (const op of ops)
      assert.ok(op[0] === "style" || op[0] === "unstyle" || typeof op[1] !== "number" || under.has(op[1]), `${JSON.stringify(op)}: on the changed row alone`);
  },

  "a live row (the mic meter) is read and drawn every frame, alone: the other rows wait their re-read": async (game: Game,
    assert: Assert) => {
    const LIVE = 256;   // (MKWVK_SETTING_LIVE)
    await started(game, [
      { page: "", kind: "tab", key: "audio", label: "Audio", opens: "" },
      { page: "audio", kind: "toggle", key: "mic_test", label: "Microphone test", opens: "" },
      { page: "audio", kind: "line", key: "microphone_level", label: "Microphone level", opens: "", lo: 0, hi: 1000,
        flags: LIVE },
      { page: "audio", kind: "toggle", key: "mute_bg", label: "Mute in background", opens: "" },
    ]);
    await game.frames(2, { dt: 0 });
    for (const [f, level] of [10, 20, 30].entries()) {
      const reads = game.menu.reads.rows;
      const commits = game.ui.commits;
      game.menu.setRow("microphone_level", { value: level * 10, text: `Testing: ${level}%` });
      game.menu.setRow("mute_bg", { value: f % 2 });   // (not live: not read in these frames)
      await game.frames(1, { dt: 0 });
      assert.equal(game.menu.reads.rows - reads, 1, `frame ${f + 1}: the live row alone read`);
      assert.ok(shows(game, `Testing: ${level}%`), `frame ${f + 1}: the meter's new level drawn`);
      assert.equal(game.ui.commits, commits + 1, `frame ${f + 1}: one UI batch`);
      const label = game.ui.find(`Testing: ${level}%`);
      const line = page(game).find((n) => n.id === label.parent);
      const under = new Set<number>();
      const walk = (n: Node) => { under.add(n.id); for (const c of n.children ?? []) walk(c); };
      walk(line);
      for (const op of game.ui.lastBatch ?? [])
        assert.ok(op[0] === "style" || op[0] === "unstyle" || typeof op[1] !== "number" || under.has(op[1]), `${JSON.stringify(op)}: on the meter's line alone`);
    }
    assert.equal(input(game, "mute_bg").props.selected, undefined, "the other row as it was read before");
    await reread(game);
    assert.equal(input(game, "mute_bg").props.selected, undefined, "(its last value 0)");
  },

  "a tab switched to keeps the page before whole for a frame, then is drawn whole": async (game: Game, assert: Assert) => {
    await started(game, [
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" },
      { page: "graphics", kind: "toggle", key: "hdr", label: "HDR", opens: "" },
      { page: "", kind: "tab", key: "audio", label: "Audio", opens: "" },
      { page: "audio", kind: "slider", key: "volume", label: "Volume", opens: "", lo: 0, hi: 2, step: 1 },
      { page: "audio", kind: "toggle", key: "mute_bg", label: "Mute in background", opens: "" },
    ]);
    const before = drawnKeys(game);
    assert.deepEqual(before, ["vsync", "hdr"]);
    const after = ["volume", "@close:volume", "mute_bg"];
    game.ui.change(game.ui.find({ kind: "Tabs" }), 1);
    const seen: string[][] = [];
    for (let f = 0; f < 3; f++) {
      await game.frames(1, { dt: 0 });
      seen.push(drawnKeys(game));
    }
    for (const [f, keys] of seen.entries())
      assert.ok(JSON.stringify(keys) === JSON.stringify(before) || JSON.stringify(keys) === JSON.stringify(after),
        `frame ${f + 1}: one page whole, the one before or the new one: ${JSON.stringify(keys)}`);
    const first = seen.findIndex((k) => JSON.stringify(k) === JSON.stringify(after));
    assert.ok(first >= 0 && first <= 1, `the new page whole by the second frame (frames: ${JSON.stringify(seen)})`);
    assert.ok(seen.slice(first).every((k) => JSON.stringify(k) === JSON.stringify(after)), "and the page before never again");
  },

  "the declarations never make the menu wait: Loading until the renderer has them, then the page": async (game: Game,
    assert: Assert) => {
    game.menu.hold(true).declare([
      { page: "", kind: "tab", key: "graphics", label: "Graphics", opens: "" },
      { page: "graphics", kind: "toggle", key: "vsync", label: "VSync", opens: "" },
    ]).open(true);
    await game.frames(5);
    assert.deepEqual(game.faults, []);
    game.ui.host(MENU);
    await game.frames(1);
    assert.ok(shows(game, "Loading…"), "the page says Loading while the renderer reads them");
    assert.equal(game.menu.reads.decls, 0, "nothing read while held");
    game.menu.hold(false);
    await game.frames(3);
    assert.deepEqual(game.faults, []);
    assert.equal(input(game, "vsync").props.selected, undefined, "the page drawn once they are read, its toggle off");
  },
};
