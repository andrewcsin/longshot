// The menu's search: the settings whose name (or key, or help) the query finds, on any tab or page, in the menu's
// language, each a link to where it is. The tabs' and pages' declarations are the store's (those already read as they
// are), the matching the kit's searchItems, the index view.ts's searchPart and searchIndex. So that no frame costs the
// script much, one page at a time is asked of the store and made searchable, in the frames where nothing was typed; the
// results are listed from the pages made so far.

import { memo, useFrame, useMemo, useRef, useState } from "longshot/ui";
import { Link, Note, PageBody, SubPage, searchItems } from "longshot/ui/kit";
import { keptRow, useDecls } from "longshot/settings-host/store";
import type { SettingsHostDecl } from "longshot/settings-host";
import { t } from "longshot/i18n";
import { SEARCHED, pageKeys, searchIndex, searchPart } from "./view.ts";
import type { Found, Place, SearchPart } from "./view.ts";
import { lay } from "./shared.ts";
import { POWER_KEYS } from "./rows.tsx";
import type { Go } from "./shared.ts";

/** The most results listed: more, and the query is narrowed. */
const MOST = 20;

/** The frames the query must have stayed the same before the next page is made searchable. */
const STILL = 3;

/** A page with more rows to find than this is made searchable in steps, a frame each. */
const BIG = 12;

/** The keyboard's rows for a menu language whose letters are Cyrillic, then the Latin ones; undefined: the Latin
 *  ones alone (the kit's). */
export function keyboardLayouts(sample: string): readonly (readonly string[])[] | undefined {
  return /[Ѐ-ӿ]/.test(sample)
    ? [["1234567890", "йцукенгшщзхъ", "фывапролджэ", "ячсмитьбю"], ["1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"]]
    : undefined;
}

/** A result's link: drawn again only when it is another's or moved, so a letter typed draws only what it changed. */
const Result = memo(function Result({ r, path, first, placeOf, go }: { r: Found; path: string; first: boolean;
  placeOf: (f: Found) => Place; go: Go }) {
  return (
    <Link label={r.label} value={path} help={r.help || undefined} focusKey={`@result:${r.id}`}
      autoFocus={first || undefined}
      onPress={() => { const at = placeOf(r); go({ kind: "goto", tab: at.tab, page: at.page, target: r.focus }); }} />
  );
});

/** A page's part of the index, of those declarations; `folded` once its texts are as the search compares them. */
interface Made {
  readonly of: SettingsHostDecl[];
  readonly part: SearchPart;
  folded: boolean;
}

/** SEARCHED's pages made searchable so far: the next asked of the store once the one before is made, in frames after
 *  `query` stayed the same for STILL. */
function useParts(query: string): readonly SearchPart[] {
  const [asked, setAsked] = useState(1);
  // (SEARCHED never changes: a hook for each, in the same order every time; null: not asked for yet)
  const read: (SettingsHostDecl[] | undefined)[] =
    SEARCHED.map((page, i) => useDecls(i < asked ? page : null, lay, pageKeys, false));
  const made = useRef<Made[]>([]);
  const making = useRef<Made | null>(null);
  const typed = useRef({ query, still: 0 });
  const [parts, setParts] = useState<readonly SearchPart[]>([]);
  useFrame(() => {
    if (typed.current.query !== query)
      typed.current = { query, still: 0 };
    if (++typed.current.still < STILL)
      return;
    const list = made.current;
    // (a page read again, at a new generation: made again from there)
    const stale = list.findIndex((m, i) => read[i] !== undefined && read[i] !== m.of);
    if (stale >= 0)
      list.length = stale;
    const next = list.length;
    const decls = read[next];
    if (!decls) {
      if (next < SEARCHED.length && asked <= next)
        setAsked(next + 1);
      return;
    }
    // (the part read off the declarations, then its texts folded, then listed: a big page's each in a frame of its own)
    let m = making.current;
    if (m?.of !== decls) {
      m = making.current = { of: decls, part: searchPart(SEARCHED[next]!, decls, keptRow, POWER_KEYS), folded: false };
      if (m.part.entries.length > BIG)
        return;
    }
    if (!m.folded) {
      searchItems("a", m.part.entries);   // (kept with them: not all at once at the next letter)
      m.folded = true;
      if (m.part.entries.length > BIG)
        return;
    }
    making.current = null;
    list.push(m);
    setParts(list.map((x) => x.part));
  });
  return parts;
}

/** The results of `query`; `submitted` (Enter in the field): the first takes the focus. Back clears the search. */
export function SearchResults({ query, submitted, go }: { query: string; submitted: boolean; go: Go }) {
  const parts = useParts(query);
  const { items, placeOf } = useMemo(() => searchIndex(parts, (english) => t(english)), [parts]);
  const found = useMemo(() => searchItems(query, items), [query, items]);
  const loading = parts.length < SEARCHED.length;
  // (the same function for the results' life, so one unmoved is not drawn again)
  const where = useRef(placeOf);
  where.current = placeOf;
  const [place] = useState(() => (f: Found) => where.current(f));
  return (
    <PageBody>
      <SubPage back={t("Back")} title={t("Search results")} onBack={() => go({ kind: "search", query: "" })}>
        {found.slice(0, MOST).map((r, i) => (
          <Result key={r.id} r={r} path={placeOf(r).path} first={submitted && i === 0} placeOf={place} go={go} />
        ))}
        {found.length ? null : <Note tone="muted">{loading ? t("Searching…") : t("No setting matches.")}</Note>}
        {found.length > MOST
          ? <Note tone="muted">{t("%d more: type more to narrow them.", [found.length - MOST])}</Note> : null}
      </SubPage>
    </PageBody>
  );
}
