// The Insert menu, a system mod (system/menu): its tabs, pages and headings are its own (layout.ts), each row goes
// where its declaration's place says (view.ts laidOut); each row is drawn as the game declares it
// (longshot/settings-host), with longshot/ui, as one settings page that the Insert menu hosts as its body
// (docs/dev/reference/settings-declarations.md). The game pushes what changed (`changed`, `rowsChanged`) into the
// settings store (longshot/settings-host/store), and the menu draws from it with its hooks: a page's declarations read
// and laid out once a generation (useDecls), a row's line drawn again only when its row changes (useRow, rows.tsx). A row
// with a question (`confirm`) asks it first in the page's stead; an input of a binding another control uses asks first
// too (Rebind or Cancel). The game's own questions (Restart Needed, the Output resolution preview's Keep changes? and
// its countdown) and the Microphone level line are drawn from its status (questions.tsx, rows.tsx). The Mods tab's body
// is a slot the Mods tab system mod (system/mods-tab) fills. Back presses the page's "@back" (or "@no") control, else
// the menu goes back itself; "@close:" controls close the menu. About: about.tsx.
// TSX, compiled by the game as it loads it.

import { Box, Choice, Scroll, Slot, Tabs, mount, styles, useEffect, useMemo, useReducer, useRef } from "longshot/ui";
import { Link, Page, PageBody, SubPage } from "longshot/ui/kit";
import * as host from "longshot/settings-host";
import type { SettingsHostDecl, SettingsHostRow } from "longshot/settings-host";
import { showing, useDecls, useMenu, useRows, useStatus } from "longshot/settings-host/store";
import { t } from "longshot/i18n";
import log from "longshot/log";
import { MODS_SLOT, MODS_TAB, SHOWN_WITH_ROWS, START, laidOut, pageKeys } from "./view.ts";
import type { View } from "./view.ts";
import { TABS } from "./layout.ts";
import { st } from "./shared.ts";
import type { Act, Go } from "./shared.ts";
import { POWER_KEYS, PageRows, press } from "./rows.tsx";
import { Asked, gameQuestion } from "./questions.tsx";
import { ABOUT, AboutPage } from "./about.tsx";

function step(v: View, a: Act): View {
  switch (a.kind) {
    case "tab": return { tab: a.tab, page: null, asking: null, again: (v.again ?? 0) + (a.tab === v.tab ? 1 : 0) };
    case "open": return { ...v, page: { id: a.id, label: a.label, parent: v.page }, asking: null };
    case "back": return { ...v, page: v.page?.parent ?? null, came: v.page?.id ?? null };
    case "ask": return { ...v, asking: a.asking };
    case "answered": return { ...v, asking: null };
  }
}

/** The Keyboard and Controller pages: the Controls page's bindings, each page its inputs. */
const BIND_PAGES: Readonly<Record<string, "keys" | "pad">> = { controls_keys: "keys", controls_pad: "pad" };

/** The page whose declarations a page shows (the Keyboard and Controller pages: the Controls page's). */
const readOf = (page: string) => (BIND_PAGES[page] ? "controls_page" : page);

/** The page shown's id: the page a link opened, else the tab's. */
function shownPage(view: View): string {
  return view.page?.id ?? TABS[Math.min(view.tab, TABS.length - 1)]?.key ?? "";
}

/** A page's declarations laid out with the menu's tabs and pages (kept by the store with them, once a generation). */
const lay = (decls: SettingsHostDecl[], page: string) => laidOut(decls, (english) => t(english), page);

/** The menu's tabs and pages alone, while it is closed. */
const TABS_ONLY = laidOut([], (english) => english, null);

/** What of the rows the page's layout depends on, one character a key: whether it is read and shown, and for a row a
 *  link shows with, whether it is on. A row's value changing elsewhere leaves it the same, so the page is not laid out
 *  again; only that row's line is drawn. */
function layoutOf(keys: readonly string[]) {
  return (rows: readonly (SettingsHostRow | null)[]): string => {
    let out = "";
    rows.forEach((r, i) => {
      out += !r ? "-" : !r.shown ? "0" : SHOWN_WITH_ROWS.has(keys[i] ?? "") && r.value === 0 ? "1" : "2";
    });
    return out;
  };
}

interface Drawn {
  readonly page: string;
  readonly label: string;
  readonly decls: readonly SettingsHostDecl[];
}

const own = styles({ banner: { position: "absolute", size: { width: 0, height: 0 } } });

/** The banner's power menu: Restart and Quit (the Gameplay tab's rows were), each as its row presses it, its question
 *  asked first; its declaration read when picked. */
function PowerMenu({ go }: { go: Go }) {
  const pick = (i: number) => {
    const key = POWER_KEYS[i];
    if (!key)
      return;
    const d = host.decls([key], []).decls[0];
    if (d)
      press(d, go);
  };
  return (
    <Choice banner name="power" style={own.banner} focusKey="@power" label={`${t("Restart")} / ${t("Quit")}`}
      options={[t("Restart"), t("Quit")]} value={-1} onChange={pick} />
  );
}

function Menu() {
  const [view, go] = useReducer(step, START);
  const { menuOpen } = useMenu();
  const status = useStatus();
  const page = shownPage(view);
  const label = view.page?.label ?? "";
  // (read only while the menu is open: a page first shown in a generation has its declarations read in one frame and
  //  its rows the next; until then the page drawn before stays, whole)
  const got = useDecls(menuOpen ? readOf(page) : null, lay, pageKeys);
  const drawnRef = useRef<Drawn>({ page, label, decls: TABS_ONLY });
  if (!menuOpen)
    drawnRef.current = { page, label, decls: TABS_ONLY };
  else if (got && (got !== drawnRef.current.decls || page !== drawnRef.current.page))
    drawnRef.current = { page, label, decls: got };
  const drawn = drawnRef.current;
  const keys = useMemo(() => (drawn.page === MODS_TAB ? [] : pageKeys(drawn.decls, readOf(drawn.page))),
    [drawn.decls, drawn.page]);
  const select = useMemo(() => layoutOf(keys), [keys]);
  const layout = useRows(keys, select);
  // (the renderer told the page shown at each switch and open, its rows kept: one row's read when it was told another)
  useEffect(() => {
    if (menuOpen)
      showing(keys);
  }, [keys, menuOpen]);
  const decls = drawn.decls;

  const q = gameQuestion(status);
  if (q)
    return q;
  if (view.asking)
    return <Asked a={view.asking} go={go} />;
  const tabs = decls.filter((d) => d.kind === "tab");
  const at = tabs.findIndex((tab) => tab.key === drawn.page);
  // (a page a link opened is drawn in its tab's panel, the tab bar still shown: choosing that tab again (a click, or
  //  Confirm on its title) takes it back to the tab's top, as a browser's tab or a phone's tab bar does)
  const shown = at >= 0 ? at : Math.min(view.tab, Math.max(tabs.length - 1, 0));
  const sub = at < 0 ? { id: drawn.page, label: drawn.label } : null;
  const subPage = sub ? (
    <PageBody>
      <SubPage back={t("Back")} title={decls.find((d) => d.kind === "page" && d.key === sub.id)?.label ?? sub.label}
        onBack={() => go({ kind: "back" })}>
        {sub.id === ABOUT ? <AboutPage upscaler={status.upscaler} />
          : <PageRows decls={decls} layout={layout} status={status} page={readOf(sub.id)} go={go} came={view.came ?? null}
            bind={BIND_PAGES[sub.id]} />}
      </SubPage>
    </PageBody>
  ) : null;
  // (a panel each tab, only the shown one drawn; the Mods tab's the slot system/mods-tab fills)
  return (
    <Page hints={sub && BIND_PAGES[sub.id] ? [{ action: "key", keyName: "Del", label: t("Reset") }] : undefined}>
      <Tabs titles={tabs.map((tab) => tab.label)} selected={shown} style={st.fill}
        onChange={(i) => go({ kind: "tab", tab: i })}>
        {tabs.map((tab, i) => i !== shown ? <Box key={tab.key} /> : sub ? (
          <Box key={`${tab.key}:${sub.id}`} style={st.fill}>{subPage}</Box>
        ) : tab.key === MODS_TAB ? (
          <Scroll key={tab.key} style={st.fill}><Slot name={MODS_SLOT} epoch={view.again ?? 0} /></Scroll>
        ) : (
          <Box key={tab.key} style={st.fill}>
            <PageBody>
              <PageRows decls={decls} layout={layout} status={status} page={tab.key} go={go} came={view.came ?? null} />
              {tab.key === "debug" ? (
                <Link label={t("About")} focusKey={ABOUT} autoFocus={view.came === ABOUT}
                  help={t("The third-party parts Longshot is built with, and their licences.")}
                  onPress={() => go({ kind: "open", id: ABOUT, label: t("About") })} />
              ) : null}
            </PageBody>
          </Box>
        ))}
      </Tabs>
      <PowerMenu go={go} />
    </Page>
  );
}

const now = host.state();
if (!now.channel)
  log.info(`the menu waits for the renderer: ${now.why ?? ""}`);
// (the strings files read at the start, under its longer budget, not at the first open's first lookup)
t("Back");
mount(<Menu />, { surface: "settings" });
