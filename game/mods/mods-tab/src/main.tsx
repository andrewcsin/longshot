// The Mods tab, a system mod (system/mods-tab): the loader's list of mods, each mod's page, the lines across mods, the
// cheats folders bring and the permission prompt (longshot/mods-host), drawn with the mods' UI in the menu's Mods tab (the
// slot "mods" of system/menu, which the menu hosts as its body).
// Its texts are the old drawing's (gpu/vk/vk_menu.cpp draw_mods) and the loader's (src/view.ts).
//
// Pages: the list (Reload the map, Restart now, each mod a line: its name opens its page, a Toggle its switch; a mod
// picked up to move shows Move up, Move down and Put down; the cheats of no mod's; Across mods: Keybinds, Commands, HUD
// layout; in a safe start, "Started without mods (safe start)" last, nothing to press); a mod's page (its switch, its code's warning and Accept, Permissions, its
// settings as inputs, its cheats, About, Start again, Move in the list); Permissions; Keybinds (a mod's keybind setting
// rebound in place); Commands (a command with arguments opens its page of them, then Run); HUD layout; and the permission
// prompt over all of them while one waits. Each page but the list has a Back button (focusKey "@back", focused first);
// Back up a page focuses the line that opened it. Read-only (a Safe start): the tab says why and changes nothing.
// TSX, compiled by the game as it loads it.

import { Button, Choice, Column, Keybind, ModPage, Row, Section, Slider, Text, TextInput, Toggle, mount, useEvent,
  useState } from "longshot/ui";
import type { UiNode } from "longshot/ui";
import * as host from "longshot/mods-host";
import type { ModsHostArg, ModsHostMod, ModsHostSetting, ModsHostTab } from "longshot/mods-host";
import log from "longshot/log";
import { t } from "longshot/i18n";
import { LIST, about, danger, join, modHelp, modName, nameOf, placeLabel, reloadLine, restartLine, riskWords, rowIdOf,
  safeLine, statusText, up } from "./view.js";
import type { Page } from "./view.js";

/** The slot of the menu's tree the tab is drawn in (its Mods tab's body), and its owner. */
const SLOT = { mod: "system/menu", name: "mods" } as const;
/** An Off asked once (the mod is needed by running mods) turns it off when asked again within this. */
const OFF_ASKED_MS = 5000;
/** The most options a Choice takes (the UI channel's cap). */
const CHOICES = 64;
/** Where a screen effect runs, as its line says it. */
const EFFECT_POINT = { beforeUpscale: "before upscaling", afterUpscale: "after upscaling", beforeHud: "before the HUD" } as const;

const told = new Set<string>();
function settle(what: string, p: Promise<boolean>) {
  p.catch((e: unknown) => {
    const why = e instanceof Error ? e.message : String(e);
    if (!told.has(what)) {
      told.add(what);
      log.warn(`${what}: ${why}`);
    }
  });
}

const edit = (op: string, args: Record<string, unknown>) =>
  settle(`edit ${op}`, host.edit(op, args as Parameters<typeof host.edit>[1]));

/** What the tab keeps between frames. */
interface State {
  readonly page: Page;
  /** A mod picked up to move in the list. */
  readonly grab: string | null;
  /** A mod whose Off was asked once, and when. */
  readonly offAsked: { readonly id: string; readonly at: number } | null;
  /** The line focused first on the page shown: the one a Back came up to. */
  readonly focus: string | null;
}

const START: State = { page: LIST, grab: null, offAsked: null, focus: null };

interface Cx {
  readonly tab: ModsHostTab;
  readonly st: State;
  readonly set: (next: State) => void;
  readonly writable: boolean;
}

/** An input's props shared by all: its focus key (focused first when it is the line Back came up to), its help. */
const focusOf = (cx: Cx, key: string, help?: string) =>
  ({ focusKey: key, autoFocus: cx.st.focus === key || undefined, help: help || undefined });

function open(cx: Cx, page: Page) {
  cx.set({ ...cx.st, page, focus: null });
}

/** A line of the list's own: its name, a value button (or its value, nothing to press), its help. */
function ActionLine({ cx, focus, name, value, help, onPress }: { cx: Cx; focus: string; name: string; value: string;
  help: string; onPress: (() => void) | null }) {
  return (
    <Row align="center">
      <Text grow>{name}</Text>
      {onPress ? <Button {...focusOf(cx, focus, help)} onPress={onPress}><Text>{value}</Text></Button>
        : <Text color="muted">{value}</Text>}
    </Row>
  );
}

function OpenLine({ cx, focus, name, value, page }: { cx: Cx; focus: string; name: string; value: string; page: Page }) {
  return (
    <Row align="center">
      <Button {...focusOf(cx, focus)} onPress={() => open(cx, page)}><Text>{`${name} >`}</Text></Button>
      {value ? <Text color="muted">{value}</Text> : null}
    </Row>
  );
}

function switchMod(cx: Cx, r: ModsHostMod, on: boolean) {
  if (on && !r.enabled) {
    settle(`switch ${r.id}`, host.setMods([{ id: r.id, on: true }]));
  } else if (!on && r.enabled && !r.required) {
    // (Off for a mod that running mods need: asked once, its help names them; Off again within 5 s turns it off)
    const asked = cx.st.offAsked?.id === r.id && Date.now() - cx.st.offAsked.at < OFF_ASKED_MS;
    if (r.dependents.length > 0 && r.live && !asked) {
      cx.set({ ...cx.st, offAsked: { id: r.id, at: Date.now() } });
    } else {
      cx.set({ ...cx.st, offAsked: null });
      settle(`switch ${r.id}`, host.setMods([{ id: r.id, on: false }]));
    }
  }
}

/** The cheats a folder brings (`folder` "": the ones no mod's), as lines: a heading's text, a data cheat's Toggle. */
function CheatLines({ cx, folder }: { cx: Cx; folder: string }) {
  const lines = cx.tab.cheats.filter((c) => c.folder === folder);
  return (
    <>
      {lines.map((c) => c.kind === "data"
        ? <Toggle key={`cheat${c.index}`} label={c.name} {...focusOf(cx, `@cheat:${c.index}`, c.note)} value={c.on}
            disabled={!cx.writable} onChange={(on) => edit("cheat", { index: c.index, on })} />
        : <Text key={`cheat${c.index}`} color={c.kind === "heading" ? undefined : "muted"}>
            {c.kind === "heading" ? c.name : `${c.name}${c.note ? `: ${c.note}` : ""}`}
          </Text>)}
    </>
  );
}

function List({ cx }: { cx: Cx }) {
  const { tab, st } = cx;
  const reload = reloadLine(tab);
  const restart = tab.changed !== 0 ? restartLine(tab) : null;
  const offAsked = st.offAsked && Date.now() - st.offAsked.at < OFF_ASKED_MS ? st.offAsked.id : null;
  const folders = new Set(tab.mods.map((m) => m.cheatsFolder).filter((f) => f !== ""));
  const loose = [...new Set(tab.cheats.map((c) => c.folder))].filter((f) => !folders.has(f));
  const safe = safeLine(tab.safeStart);
  const across = tab.keybinds.length > 0 || tab.commands.length > 0 || tab.hud.length > 0;
  const clashes = tab.keybinds.filter((k) => k.clashes.length > 0).length;
  return (
    <Column>
      {reload ? <ActionLine cx={cx} focus="@reload" name={t("Reload the map to see the change")} value={reload.value}
        help={reload.help} onPress={reload.offered && cx.writable ? () => edit("reloadMap", {}) : null} /> : null}
      {restart ? <ActionLine cx={cx} focus="@restart" name={t("Restart now")} value={restart.value} help={restart.help}
        onPress={() => settle("restart", host.restartToApply())} /> : null}
      <Section title={t("Mods")}>
        {tab.mods.map((r, i) => {
          const help = modHelp(tab, r, offAsked, false);
          if (st.grab === r.id) {
            // (picked up: Up and Down buttons move it, Put down ends (Back too); never above a system mod)
            const aboveSystem = i === 0 || tab.mods[i - 1]?.system === true;
            return (
              <Row key={r.id} align="center">
                <Text grow>{modName(r)}</Text>
                <Button {...focusOf(cx, `${r.id}:up`)} disabled={aboveSystem}
                  onPress={() => edit("move", { id: r.id, up: true })}><Text>{t("Move up")}</Text></Button>
                <Button {...focusOf(cx, `${r.id}:down`)} disabled={i + 1 === tab.mods.length}
                  onPress={() => edit("move", { id: r.id, up: false })}><Text>{t("Move down")}</Text></Button>
                <Button focusKey="@back" autoFocus help={t("Its place applies at the next start.")}
                  onPress={() => cx.set({ ...st, grab: null, focus: r.id })}><Text>{t("Put down")}</Text></Button>
              </Row>
            );
          }
          return (
            <Row key={r.id} align="center">
              <Button {...focusOf(cx, r.id, help)} onPress={() => open(cx, { kind: "mod", id: r.id })}>
                <Text>{`${modName(r)} >`}</Text>
                {danger(r) ? <Text color="danger">!</Text> : null}
              </Button>
              <Toggle label={modName(r)} {...focusOf(cx, `${r.id}:on`, help)} value={r.enabled}
                disabled={(r.required && r.enabled) || !cx.writable} onChange={(on) => switchMod(cx, r, on)} />
            </Row>
          );
        })}
      </Section>
      {loose.map((f) => <Section key={`cheats:${f}`} title={t("Cheats: {folder}", { folder: f })}><CheatLines cx={cx} folder={f} /></Section>)}
      {across ? (
        <Section title={t("Across mods")}>
          {tab.keybinds.length ? <OpenLine cx={cx} focus="@keybinds" name={t("Keybinds")} page={{ kind: "keybinds" }}
            value={clashes > 0 ? t("{n} share a key", { n: clashes }) : t("{n} keys", { n: tab.keybinds.length })} /> : null}
          {tab.commands.length ? <OpenLine cx={cx} focus="@commands" name={t("Commands")} page={{ kind: "commands" }}
            value={tab.commands.length === 1 ? t("1 command") : t("{n} commands", { n: tab.commands.length })} /> : null}
          {tab.hud.length ? <OpenLine cx={cx} focus="@hud" name={t("HUD layout")} page={{ kind: "hud" }}
            value={tab.hud.length === 1 ? t("1 root") : t("{n} roots", { n: tab.hud.length })} /> : null}
        </Section>
      ) : null}
      {tab.safeStart !== 0 ? (
        // (a safe start is the builder's (LONGSHOT_SAFE_START) or the game's: nothing to press, a line for its help)
        <Row align="center">
          <Text grow>{safe.label}</Text>
          <Button focusKey="@safe" help={safe.help} disabled><Text color="muted">{safe.value}</Text></Button>
        </Row>
      ) : null}
    </Column>
  );
}

/** A page's Back button (focused first) and its title's section. */
function Head({ cx, title, children }: { cx: Cx; title: string; children?: UiNode }) {
  const back = () => {
    const u = up(cx.st.page);
    if (u)
      cx.set({ ...cx.st, page: u.page, focus: u.focus });
  };
  return (
    <>
      <Button focusKey="@back" autoFocus onPress={back}><Text>{`< ${t("Back")}`}</Text></Button>
      <Section title={title}>{children}</Section>
    </>
  );
}

/** A mod's setting as its input: a toggle, a choice, a slider, a number or a text (a color's too), a keybind. */
function SettingInput({ cx, modId, s }: { cx: Cx; modId: string; s: ModsHostSetting }) {
  const set = (value: unknown) => edit("setting", { id: modId, key: s.id, value });
  // (Delete on it: its default)
  const props = { label: s.label, ...focusOf(cx, `@setting:${s.id}`, s.help ?? ""), disabled: !s.editable || !cx.writable,
    onReset: () => set(null) };
  switch (s.type) {
    case "toggle":
      return <Toggle {...props} value={s.value === true} onChange={set} />;
    case "choice":
      return <Choice {...props} options={s.options.slice(0, CHOICES)} value={typeof s.value === "number" ? s.value : 0}
        onChange={set} />;
    case "slider":
      return <Slider {...props} value={typeof s.value === "number" ? s.value : s.min ?? 0} min={s.min ?? 0}
        max={s.max ?? 1} step={s.step ?? 1} unit={s.unit ?? undefined} onChange={set} />;
    case "number":
      return <TextInput {...props} value={s.value === null ? "" : String(s.value)}
        onSubmit={(t) => { const n = Number(t.trim()); if (t.trim() !== "" && Number.isFinite(n)) set(n); }} />;
    case "color":
    case "text":
      return <TextInput {...props} value={s.secret ? "" : typeof s.value === "string" ? s.value : ""}
        maxLength={s.maxLength === null ? undefined : Math.min(Math.max(s.maxLength, 1), 4096)} onSubmit={set} />;
    case "keybind": {
      const v = s.value as { key?: string | null; pad?: string | null } | null;
      // (its key, and its gamepad button: a pad Keybind takes the next button pressed)
      return (
        <Row>
          <Keybind {...props} value={v?.key ?? ""} onChange={(key) => set({ key: key === "" ? null : key, pad: v?.pad ?? null })} />
          <Keybind label={s.label} focusKey={`@setting:${s.id}:pad`} pad disabled={props.disabled} value={v?.pad ?? ""}
            onChange={(pad) => set({ key: v?.key ?? null, pad: pad === "" ? null : pad })} />
        </Row>
      );
    }
    default:
      return null;
  }
}

function ModPage({ cx, r }: { cx: Cx; r: ModsHostMod }) {
  const p = r.page;
  const offAsked = cx.st.offAsked && Date.now() - cx.st.offAsked.at < OFF_ASKED_MS ? cx.st.offAsked.id : null;
  const help = modHelp(cx.tab, r, offAsked, true);
  const granted = p ? p.permissions.filter((q) => q.granted).length : 0;
  const optional = p ? p.permissions.filter((q) => q.optional).length : 0;
  const settings = p ? [...p.settings, ...(p.debugKey ? [p.debugKey] : [])] : [];
  return (
    <Column>
      <Head cx={cx} title={modName(r)}>
        {modName(r) !== r.id ? <Text color="muted" size="small">{r.id}</Text> : null}
        <Toggle label={statusText(r)} {...focusOf(cx, "@switch", help)} value={r.enabled}
          disabled={(r.required && r.enabled) || !cx.writable} onChange={(on) => switchMod(cx, r, on)} />
        {r.asks && r.warning ? <Text color="danger">{r.warning}</Text> : null}
        {r.asks && r.warning && !r.acceptElsewhere ? (
          <Button {...focusOf(cx, "@accept", r.warning)} disabled={!cx.writable}
            onPress={() => edit("accept", { id: r.id })}><Text>{t("Accept")}</Text></Button>
        ) : null}
        {p && p.permissions.length ? (
          <Row align="center">
            <Button {...focusOf(cx, "@permissions", join(t("What {name} may do: what it needs, granted when it was turned "
              + "on, and what it may ask for while it runs ({n} optional).", { name: modName(r), n: optional }),
              t("Enter shows them, with their risks; the optional ones are switched there.")))} onPress={() => open(cx, { kind: "permissions", id: r.id })}>
              <Text>{`${t("Permissions")} >`}</Text>
            </Button>
            <Text color="muted">{t("{n} of {all} granted", { n: granted, all: p.permissions.length })}</Text>
          </Row>
        ) : null}
      </Head>
      {settings.length ? (
        <Section title={t("Settings")}>
          {settings.map((s) => <SettingInput key={s.id} cx={cx} modId={r.id} s={s} />)}
        </Section>
      ) : null}
      {p && p.permissions.some((q) => q.name === "ui.settings" && q.granted) ? (
        // (the page the mod draws itself, if it mounted one: its own nodes and events)
        <Section title={t("Its page")}><ModPage of={p.id} /></Section>
      ) : null}
      {p && p.effects.length ? (
        <Section title={t("Screen effects")}>
          {p.effects.map((f) => (
            <Toggle key={`fx${f.index}`} label={t("Effect {n} ({where})", { n: f.index + 1, where: t(EFFECT_POINT[f.point]) })}
              {...focusOf(cx, `@effect:${f.index}`, join(f.why, f.gpuMs > 0 ? t("{ms} ms of the GPU a frame.", { ms: f.gpuMs.toFixed(2) }) : "",
                f.on ? "" : t("The mod has it off.")))}
              value={f.playerOn} disabled={!cx.writable}
              onChange={(on) => edit("effect", { id: p.id, index: f.index, on })} />
          ))}
        </Section>
      ) : null}
      {r.cheatsFolder && cx.tab.cheats.some((c) => c.folder === r.cheatsFolder)
        ? <Section title={t("Cheats")}><CheatLines cx={cx} folder={r.cheatsFolder} /></Section> : null}
      <Section title={t("About")}>
        {about(r).map(([label, text]) => (
          <Row key={label}><Text width={260} color="muted">{label}</Text><Text grow>{text}</Text></Row>
        ))}
      </Section>
      {p && p.canRestart ? (
        <Button {...focusOf(cx, "@restart-mod", join(p.state,
          t("Enter starts it again at the next frame, its script afresh. Its storage and settings are kept.")))}
          disabled={!cx.writable} onPress={() => edit("restart", { id: r.id })}>
          <Text>{t("Start {name} again", { name: modName(r) })}</Text>
        </Button>
      ) : null}
      {!r.system ? (
        <Button {...focusOf(cx, "@move", join(t("Its place in the load order: a mod lower in the list wins a file two mods have."),
          t("Enter takes you to the list with it picked up: Move up or Move down moves it, Put down ends. Its place "
          + "applies at the next start.")))} disabled={!cx.writable}
          onPress={() => cx.set({ ...cx.st, page: LIST, grab: r.id, focus: `${r.id}:up` })}>
          <Text>{t("Move in the list")}</Text>
        </Button>
      ) : null}
    </Column>
  );
}

function PermissionsPage({ cx, r }: { cx: Cx; r: ModsHostMod }) {
  return (
    <Column>
      <Head cx={cx} title={t("{name}: Permissions", { name: modName(r) })}>
        {(r.page?.permissions ?? []).map((p, k) => {
          const told = p.told || p.name;
          const risk = riskWords(p.risk);
          if (p.switchable)
            return <Toggle key={p.name} label={told} {...focusOf(cx, `@perm:${k}`, `${p.name}${risk}`)} value={p.granted}
              disabled={!cx.writable} onChange={(on) => edit("permission", { id: r.id, name: p.name, on })} />;
          const v = p.optional ? (p.granted ? t("Granted") : t("Not granted"))
            : p.granted ? t("Required, granted") : t("Required, not granted");
          return <Row key={p.name}><Text grow>{told}</Text><Text color={risk ? "danger" : "muted"}>{v}</Text></Row>;
        })}
      </Head>
    </Column>
  );
}

function KeybindsPage({ cx }: { cx: Cx }) {
  const { tab } = cx;
  return (
    <Column>
      <Head cx={cx} title={t("Keybinds")}>
        {tab.keybinds.map((k, i) => {
          const label = `${nameOf(tab, k.modId)}: ${k.label}`;
          const color = k.clashes.length ? "danger" : "muted";
          if (k.setting) {
            // (a mod's keybind setting: rebound here, its key and its gamepad button)
            return (
              <Row key={`${k.modId}:${k.action}`}>
                <Keybind label={label} {...focusOf(cx, `@keybind:${i}`, k.clashes.length ? t("It shares a key.") : "")}
                  value={k.key ?? ""} disabled={!cx.writable}
                  onChange={(key) => edit("setting", { id: rowIdOf(tab, k.modId), key: k.action,
                    value: { key: key === "" ? null : key, pad: k.pad } })} />
                <Keybind label={label} focusKey={`@keybind:${i}:pad`} pad value={k.pad ?? ""} disabled={!cx.writable}
                  onChange={(pad) => edit("setting", { id: rowIdOf(tab, k.modId), key: k.action,
                    value: { key: k.key, pad: pad === "" ? null : pad } })} />
              </Row>
            );
          }
          const keys = [k.key, k.pad].filter((x): x is string => !!x).join(", ");
          return <Row key={`${k.modId}:${k.action}`}><Text grow>{label}</Text><Text color={color}>{keys || t("None")}</Text></Row>;
        })}
      </Head>
    </Column>
  );
}

function CommandsPage({ cx }: { cx: Cx }) {
  return (
    <Column>
      <Head cx={cx} title={t("Commands")}>
        {cx.tab.commands.map((c, k) => (
          <Button key={`${c.modId}:${c.id}`} {...focusOf(cx, `@command:${k}`, c.help)} disabled={!cx.writable}
            onPress={() => (c.args.length ? open(cx, { kind: "command", index: k })
              : edit("command", { id: c.modId, command: c.id, args: null }))}>
            <Text>{c.args.length ? `${c.label} >` : c.label}</Text>
          </Button>
        ))}
      </Head>
    </Column>
  );
}

/** An argument's input, its value the page's own until Run. */
function ArgInput({ a, value, set }: { a: ModsHostArg; value: unknown; set: (v: unknown) => void }) {
  const props = { label: a.label, focusKey: `@arg:${a.name}` };
  switch (a.kind) {
    case "toggle":
      return <Toggle {...props} value={value === true} onChange={set} />;
    case "choice": {
      const i = Math.max(a.options.indexOf(String(value)), 0);
      return <Choice {...props} options={a.options.slice(0, CHOICES)} value={i} onChange={(k) => set(a.options[k])} />;
    }
    case "number":
      return a.min !== null && a.max !== null
        ? <Slider {...props} value={typeof value === "number" ? value : a.min} min={a.min} max={a.max}
            step={a.step || 1} onChange={set} />
        : <TextInput {...props} value={String(value ?? "")}
            onSubmit={(t) => { const n = Number(t); if (Number.isFinite(n)) set(n); }} />;
    default:
      return <TextInput {...props} value={String(value ?? "")} onSubmit={set} />;
  }
}

function CommandPage({ cx, index }: { cx: Cx; index: number }) {
  const c = cx.tab.commands[index];
  const [args, setArgs] = useState<Record<string, unknown>>(() =>
    Object.fromEntries((c?.args ?? []).map((a) => [a.name, a.default])));
  if (!c)
    return <List cx={cx} />;
  return (
    <Column>
      <Head cx={cx} title={c.label}>
        {c.help ? <Text color="muted">{c.help}</Text> : null}
        {c.args.map((a) => <ArgInput key={a.name} a={a} value={args[a.name]}
          set={(v) => setArgs({ ...args, [a.name]: v })} />)}
        <Button focusKey="@run" disabled={!cx.writable}
          onPress={() => edit("command", { id: c.modId, command: c.id, args })}><Text>{t("Run")}</Text></Button>
      </Head>
    </Column>
  );
}

function HudPage({ cx }: { cx: Cx }) {
  const options = cx.tab.hudPlaces.map(placeLabel);
  return (
    <Column>
      <Head cx={cx} title={t("HUD layout")}>
        {cx.tab.hud.map((h, k) => (
          <Choice key={`${h.modId}:${h.key}`} label={`${h.modId}: ${h.label}`} {...focusOf(cx, `@hud:${k}`)} options={options}
            value={Math.max(cx.tab.hudPlaces.indexOf(h.place), 0)} disabled={!cx.writable}
            onChange={(i) => edit("hud", { id: h.modId, key: h.key, place: cx.tab.hudPlaces[i] ?? "own" })} />
        ))}
      </Head>
    </Column>
  );
}

/** The permission prompt waiting, over every page: what the mod asks for, Allow or Deny (Back denies). */
function Prompt({ tab }: { tab: ModsHostTab }) {
  const p = tab.prompt;
  if (!p)
    return null;
  const says = p.kind === "request" ? "{name} asks for:" : p.kind === "update" ? "{name} now needs:" : "{name} needs:";
  return (
    <Column>
      <Section title={`${p.modName} ${p.version}`}>
        <Text>{t(says, { name: p.modName })}</Text>
        {p.asked.map((a) => (
          <Row key={a.name}><Text grow>{a.told || a.name}</Text><Text color={a.risk === "low" ? "muted" : "danger"}>
            {a.risk}</Text></Row>
        ))}
        <Row>
          <Button focusKey="@yes" onPress={() => edit("answer", { serial: p.serial, allow: true })}><Text>{t("Allow")}</Text></Button>
          <Button focusKey="@no" autoFocus onPress={() => edit("answer", { serial: p.serial, allow: false })}>
            <Text>{t("Deny")}</Text>
          </Button>
        </Row>
      </Section>
    </Column>
  );
}

function ModsTab() {
  const [tab, setTab] = useState<ModsHostTab>(() => host.tab());
  const [state, setState] = useState(() => host.state());
  const [st, set] = useState<State>(START);
  useEvent(host.stateChanged, () => {
    setTab(host.tab());
    setState(host.state());
  });
  useEvent(host.profileChanged, () => setTab(host.tab()));
  const cx: Cx = { tab, st, set, writable: state.channel };
  if (tab.prompt)
    return <Prompt tab={tab} />;
  const p = st.page;
  const row = (id: string) => tab.mods.find((m) => m.id === id);
  let body: UiNode;
  switch (p.kind) {
    case "mod": { const r = row(p.id); body = r ? <ModPage cx={cx} r={r} /> : <List cx={cx} />; break; }
    case "permissions": { const r = row(p.id); body = r ? <PermissionsPage cx={cx} r={r} /> : <List cx={cx} />; break; }
    case "keybinds": body = <KeybindsPage cx={cx} />; break;
    case "commands": body = <CommandsPage cx={cx} />; break;
    case "command": body = <CommandPage key={`command:${p.index}`} cx={cx} index={p.index} />; break;
    case "hud": body = <HudPage cx={cx} />; break;
    default: body = <List cx={cx} />;
  }
  return (
    <Column>
      {!state.channel && state.why && tab.safeStart === 0 ? <Text color="muted">{state.why}</Text> : null}
      {body}
    </Column>
  );
}

mount(<ModsTab />, { surface: "slot", mod: SLOT.mod, name: SLOT.name });
