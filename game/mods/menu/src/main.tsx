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

import {
  Box, ChoiceBase, Scroll, Slot, memo, mount, styles, useEffect, useMemo, useReducer, useRef, useState,
} from "longshot/ui";
import type { UiNode } from "longshot/ui";
import { Link, Page, PageBody, Pages, SearchField, SubPage, Tabs } from "longshot/ui/kit";
import * as host from "longshot/settings-host";
import type { SettingsHostDecl, SettingsHostRow } from "longshot/settings-host";
import { showing, useDecls, useMenu, useRows, useStatus, useStatusOf } from "longshot/settings-host/store";
import { t } from "longshot/i18n";
import log from "longshot/log";
import { BIND_PAGES, MODS_SLOT, MODS_TAB, SHOWN_WITH_ROWS, START, isChecklist, pageKeys, pickOf, sourceOf, tabShown } from "./view.ts";
import type { View } from "./view.ts";
import { TABS } from "./layout.ts";
import { lay, st } from "./shared.ts";
import type { Act, Go } from "./shared.ts";
import { ChecklistRows, POWER_KEYS, PageRows, PickRows, press } from "./rows.tsx";
import { Asked, gameQuestion } from "./questions.tsx";
import { ABOUT, AboutPage } from "./about.tsx";
import { SearchResults, keyboardLayouts } from "./search.tsx";

function step(v: View, a: Act): View {
  switch (a.kind) {
    case "tab": return { tab: a.tab, page: null, asking: null, again: (v.again ?? 0) + (a.tab === v.tab ? 1 : 0) };
    case "open": return { ...v, page: { id: a.id, label: a.label, parent: v.page }, asking: null, target: undefined };
    case "back": return { ...v, page: v.page?.parent ?? null, target: undefined };
    case "ask": return { ...v, asking: a.asking };
    case "answered": return { ...v, asking: null };
    case "search": return { ...v, query: a.query, submitted: a.submitted, target: undefined, asking: null };
    case "goto": return { tab: a.tab, page: a.page, asking: null, again: v.again, target: a.target };
  }
}

/** The page whose declarations a page shows (the Keyboard and Controller pages: the Controls page's). */
const readOf = (page: string) => (BIND_PAGES[page] ? "controls_page" : sourceOf(pickOf(page)?.page ?? page));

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

const own = styles({
  gone: { display: "none" },
  banner: { position: "absolute", size: { width: 0, height: 0 } },
  /** The search over the tabs' pages, from where the rows' wells start to where they end. */
  search: {
    flexShrink: 0, size: { width: "100%" }, padding: { left: "$space.4", right: "$space.4", top: "$space.3" },
  },
  searchField: { size: { width: "100%" } },
});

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
    <ChoiceBase banner name="power" style={own.banner} focusKey="@power" label={`${t("Restart")} / ${t("Quit")}`}
      options={[t("Restart"), t("Quit")]} value={-1} onChange={pick} />
  );
}

/** A tab's page, or one a link opened (`title`): its declarations read and laid out once a generation while the menu is
 *  open (the page drawn before stays, whole, until they are), then its rows; `end` once it has them. `shown`: it is the
 *  page on screen, which the renderer is told (its rows kept: one row's read when it was told another). */
function SettingsPageOf({ page, tab, label, shown, open, go, end, target }: { page: string; tab: boolean;
  label: string; shown: boolean; open: boolean; go: Go; end: UiNode; target?: string }): UiNode {
  const read = readOf(page);
  const got = useDecls(open ? read : null, lay, pageKeys, shown);
  const kept = useRef<readonly SettingsHostDecl[] | null>(null);
  if (got)
    kept.current = got;
  const decls = kept.current;
  const keys = useMemo(() => (decls ? pageKeys(decls, read) : []), [decls, read]);
  const select = useMemo(() => layoutOf(keys), [keys]);
  const layout = useRows(keys, select);
  useEffect(() => {
    if (open && shown && decls)
      showing(keys);
  }, [keys, open, shown]);
  if (!decls)
    return null;
  const pick = pickOf(page);
  const rows = page === ABOUT ? <About />
    : pick ? <PickRows decls={decls} button={pick.button} go={go} />
    : isChecklist(page) ? <ChecklistRows decls={decls} page={page} target={target} />
    : <PageRows decls={decls} layout={layout} page={BIND_PAGES[page] ? read : page} go={go} bind={BIND_PAGES[page]}
        target={target} />;
  return (
    <PageBody page={page}>
      {tab ? rows : (
        <SubPage back={t("Back")} title={decls.find((d) => d.kind === "page" && d.key === page)?.label ?? label}
          onBack={() => go({ kind: "back" })}>{rows}</SubPage>
      )}
      {page === "debug" ? (
        <Link label={t("About")} focusKey={ABOUT}
          help={t("The third-party parts Longshot is built with, and their licences.")}
          onPress={() => go({ kind: "open", id: ABOUT, label: t("About") })} />
      ) : null}
      {end}
    </PageBody>
  );
}
const SettingsPage = memo(SettingsPageOf);

function About() {
  return <AboutPage upscaler={useStatusOf((s) => s.upscaler)} />;
}

/** The Mods tab's body: the slot system/mods-tab fills, its pages each at their own place in this Scroll. */
function ModsPage({ shown, open, again, end }: { shown: boolean; open: boolean; again: number; end: UiNode }) {
  useEffect(() => {
    if (shown && open)
      showing([]);
  }, [shown, open]);
  return <Scroll style={st.fill}><Slot name={MODS_SLOT} epoch={again} />{end}</Scroll>;
}

/** A tab's panel: its page, or the one a link of it opened (`sub`). The tab's own page stays drawn under a sub-page, so
 *  Back shows it at once. */
function PanelOf({ tab, sub, shown, open, again, go, onWhole, target }: { tab: string; sub: View["page"];
  shown: boolean; open: boolean; again: number; go: Go; onWhole: (tab: string) => void; target?: string }) {
  // (the page before stays while the next is drawn: its label too)
  const labels = useRef(new Map<string, string>());
  if (sub)
    labels.current.set(sub.id, sub.label);
  const at = sub?.id ?? tab;
  return (
    <Pages at={at} keep={[tab]} onWhole={(key) => { if (key === tab) onWhole(tab); }}
      page={(key, visible, end) => key === MODS_TAB
        ? <ModsPage shown={shown} open={open} again={again} end={end} />
        // (a search's row takes the focus once its page is on screen)
        : <SettingsPage page={key} tab={key === tab} label={labels.current.get(key) ?? ""} shown={shown && key === at}
            open={open} go={go} end={end} target={visible && shown && key === at ? target : undefined} />} />
  );
}
const Panel = memo(PanelOf);

/** The search over the tabs' pages: drawn again only when what is typed changes (the menu's root is at each status). */
function SearchRowOf({ query, go }: { query: string; go: Go }) {
  const name = t("Search settings");
  return (
    <Box style={own.search}>
      <SearchField style={own.searchField} value={query} label={name} placeholder={name}
        help={t("Finds a setting on any tab by its name or its help. Press Enter to type, or the keyboard button beside it with a controller.")}
        keyboardLabel={t("On-screen keyboard")} spaceLabel={t("Space")} deleteLabel={t("Delete")}
        layouts={keyboardLayouts(name)} onChange={(text) => go({ kind: "search", query: text })}
        onSubmit={(text) => go({ kind: "search", query: text, submitted: true })} />
    </Box>
  );
}
const SearchRow = memo(SearchRowOf);

function Menu() {
  const [view, go] = useReducer(step, START);
  const { menuOpen } = useMenu();
  const status = useStatus();
  // (the tabs drawn whole so far, which stay drawn; the one chosen is shown once it is, the one before staying till
  //  then; the others are made ready one at a time after it, out of sight, so that they are there when they are chosen)
  const [whole, setWhole] = useState<readonly string[]>([]);
  const onWhole = useMemo(() => (tab: string) => setWhole((w) => (w.includes(tab) ? w : [...w, tab])), []);
  // (a mod's permission prompt waiting: the Mods tab, which draws it, whatever tab the player chose; theirs again after)
  const picked = TABS[Math.min(view.tab, TABS.length - 1)]!.key;
  const chosen = tabShown(picked, status.prompt);
  const last = useRef(chosen);
  if (whole.includes(chosen))
    last.current = chosen;
  const next = menuOpen && whole.includes(chosen) ? TABS.find((tab) => !whole.includes(tab.key))?.key : undefined;
  const q = gameQuestion(status) ?? (view.asking ? <Asked a={view.asking} go={go} /> : null);
  const query = view.query ?? "";
  const searching = !status.prompt && query.trim() !== "";
  // (the menu closed: the search and where it led are over)
  useEffect(() => {
    if (!menuOpen && (view.query || view.target))
      go({ kind: "search", query: "" });
  }, [menuOpen]);
  // (a page a link opened is drawn in its tab's panel, the tab bar still shown: choosing that tab again (a click, or
  //  Confirm on its title) takes it back to the tab's top, as a browser's tab or a phone's tab bar does)
  return (
    <Page hints={view.page && BIND_PAGES[view.page.id] ? [{ action: "key", keyName: "Del", label: t("Reset") }] : undefined}>
      <Box style={q ? own.gone : st.fill}>
        {status.prompt ? null : <SearchRow query={query} go={go} />}
        <Tabs titles={TABS.map((tab) => t(tab.label))} selected={TABS.findIndex((tab) => tab.key === last.current)}
          style={st.fill} onChange={(i) => go({ kind: "tab", tab: i })}>
          {TABS.map(({ key }) => (
            <Box key={key} style={st.fill}>
              {/* (the results in the tab's stead, its page kept drawn under them) */}
              {searching && key === chosen
                ? <SearchResults query={query} submitted={view.submitted === true} go={go} /> : null}
              <Box style={searching && key === chosen ? own.gone : st.fill}>
                {key === chosen || key === next || whole.includes(key) ? (
                  <Panel tab={key} sub={key === chosen && key === picked ? view.page : null}
                    shown={key === chosen && !q && !searching} open={menuOpen} again={view.again ?? 0} go={go}
                    onWhole={onWhole} target={key === chosen && whole.includes(key) ? view.target : undefined} />
                ) : null}
              </Box>
            </Box>
          ))}
        </Tabs>
        <PowerMenu go={go} />
      </Box>
      {q}
    </Page>
  );
}

const now = host.state();
if (!now.channel)
  log.info(`the menu waits for the renderer: ${now.why ?? ""}`);
// (the strings files read at the start, under its longer budget, not at the first open's first lookup)
t("Back");
mount(<Menu />, { surface: "settings" });
