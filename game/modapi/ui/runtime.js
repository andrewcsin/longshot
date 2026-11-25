// longshot/ui and longshot/ui/jsx-runtime: Longshot's own reconciler for mods' UI (Modding API spec 11), in JavaScript,
// run inside each mod's own runtime. It is the source of truth for both places it runs:
//
//   - the game: modapi/generate.py turns this file into host/modapi/ui_js.h (a C string), and host/modapi/ui_module.c
//     evaluates it in the mod's QuickJS context the first time the mod imports "longshot/ui" or its jsx-runtime;
//   - the fake game (`Longshot.exe mod test`): the same file, run on the game's own engine over a fake game
//     (game/crates/modtool/src/testing_game/).
//
// It is one function expression (no `;` after it), called once a mod with:
//
//   native  the host's part (host/modapi/ui.h modui_js_define): commit(ops) -> bool, onEvents(fn), and when the host has
//           them requestFlush(fn) (fn called once at the end of this frame's update round) and settings
//           ({get(id), set(id, value), onChange(fn), spec(id)}: longshot/settings' get and set, fn subscribed to its
//           changed event, called with its payload { id, by } or, from an older host, the id, and a declared setting's
//           description as JSON text for <SettingRow>, "null" for an id mod.json does not declare); without requestFlush a batch is
//           committed from a promise job; project(x, y, z) -> { x, y, visible, depth } or null (ui.project's: the host's
//           projection of this frame's view) and actorRef(v) -> [id, generation] or null (an Actor handle's, for a World's at)
//   api     { game, longshot, permissions }: the mod's own (frozen) objects of the modules "longshot/game", "longshot"
//           and "longshot/permissions" (its has(): a surface's permission is asked before a root is mounted)
//
// and returns { "longshot/ui": ..., "longshot/ui/jsx-runtime": ... }: the modules' objects by specifier, frozen, whose
// own members are their exports (and the object itself their default).
//
// Handlers never cross to the host: a node's "onPress" is sent as true, the function stays here. The host checks every
// batch whole (docs/modding/ui-channel.md); the elements and props it takes are host/modapi/ui.c's props_table.
// Nothing here comes from the game.
(function longshotUi(native, api) {
  "use strict";
  // (the built-ins it uses, taken once: the mod's own code runs later and may put its own names on its global)
  const ObjectC = Object, ArrayC = Array, ErrorC = Error, TypeErrorC = TypeError, JSONC = JSON, MapC = Map, SetC = Set,
    WeakSetC = WeakSet, PromiseC = Promise, StringC = String, SymbolC = Symbol, RangeErrorC = RangeError, MathC = Math;
  const freezeOne = ObjectC.freeze, isArray = ArrayC.isArray, is = ObjectC.is, keysOf = ObjectC.keys,
    hasOwn = ObjectC.prototype.hasOwnProperty, define = ObjectC.defineProperty, protoOf = ObjectC.getPrototypeOf,
    OBJECT_PROTO = ObjectC.prototype;
  const DISPOSE = typeof SymbolC.dispose === "symbol" ? SymbolC.dispose : null;
  const game = api.game, L = api.longshot, P = api.permissions;
  // (each surface's permission, spec 11.6: the host refuses a mount without it, so it is asked here first and the mod gets
  //  a PermissionError naming it; a slot is drawn in another mod's surface, and takes any of the three)
  // (World is drawn in the scene by the world layer, tested against its depth: gfx.world's, docs/modding/ui.md "World";
  //  a debug page is a page of the mod's the player opens from the Mods tab, as its settings page: ui.settings's)
  const PERMISSION_OF = { hud: "ui.hud", window: "ui.window", settings: "ui.settings", debug: "ui.settings", world: "gfx.world" };
  const UI_PERMISSIONS = ["ui.hud", "ui.window", "ui.settings"];
  const MAX_ID = 2147483647;
  const RENDER_PASSES = 50;   // re-renders of one flush before it is called an update loop

  // ---- elements ----

  const ELEMENT = SymbolC("longshot/ui element");
  const SLOT = SymbolC("longshot/ui slot");
  const DRAW = SymbolC("longshot/ui draw");   // (a Canvas's draw list, made when it renders: sent as the "draw" op)
  const HOST = new MapC();    // the element components -> the host's element name

  function element(type, props, key) {
    if (typeof type !== "function")
      throw new TypeErrorC("longshot/ui: an element's type is a component (a function), such as Text or your own; "
        + "it was " + (type === null ? "null" : typeof type) + (typeof type === "string" ? " \"" + type + "\" (there "
        + "are no tag names: import the element, such as Row, from \"longshot/ui\")" : ""));
    const el = { type, props: props === null || props === undefined ? {} : props, key: key === undefined ? null : key };
    el[ELEMENT] = true;
    return el;
  }
  const isElement = (v) => v !== null && typeof v === "object" && v[ELEMENT] === true;

  /** h(type, props, ...children): what JSX compiles to without the automatic runtime, and for plain JavaScript. */
  function h(type, props, ...children) {
    let p = props === null || props === undefined ? {} : props, key = null;
    if (hasOwn.call(p, "key") || children.length) {
      const copy = {};
      for (const k of keysOf(p))
        if (k === "key")
          key = p.key;
        else
          copy[k] = p[k];
      if (children.length)
        copy.children = children.length === 1 ? children[0] : children;
      p = copy;
    }
    return element(type, p, key === undefined ? null : key);
  }

  /** The automatic runtime's jsx and jsxs (TypeScript's "jsx": "react-jsx"): the props hold the children. */
  function jsx(type, props, key) {
    return element(type, props, key === undefined ? null : key);
  }

  function Fragment(props) {
    return props.children;
  }

  const componentName = (fn) => (fn && (fn.displayName || fn.name)) || "Anonymous";

  // ---- the fibers: one per element in a mounted tree ----
  //
  // kind: HOST (a node of the host's: an element such as Row, or a string's Text), COMPONENT (a function), ROOT (a mount)

  const HOST_F = 1, COMPONENT_F = 2, ROOT_F = 3;
  let fiberSerial = 0;

  function newFiber(kind, type, key, props, parent) {
    return {
      kind, type, key, props, parent, kids: [],
      root: parent ? parent.root : null,
      depth: parent ? parent.depth + 1 : 0,
      serial: ++fiberSerial,
      alive: true, dirty: false,
      // host: the node's id, its element's name, the props sent, its handlers, its text, its slot, its children's ids
      id: 0, host: null, sent: null, handlers: null, text: null, slot: null, hostKids: [], drawn: null,
      // component: its hooks
      hooks: null,
    };
  }

  // ---- the state of the mod's UI ----

  const nodes = new MapC();       // node id -> host fiber
  const dirty = new SetC();       // fibers to render again
  const roots = new SetC();       // live mounts
  const mountDirty = new SetC();  // mounts whose surface state changes (open, close)
  const gameWatchers = new SetC(); // useGame hooks: {fiber, hook}
  const frameWatchers = new SetC(); // useFrame hooks
  const settingWatchers = new SetC(); // useSetting hooks
  let nextId = 1;
  let ops = [];
  let effects = [];               // fibers with effects to run after the commit, children first
  let cleanups = [];              // cleanups of unmounted fibers' effects, to run after the commit
  let errors = [];                // errors of this flush, thrown (the first) once it is over
  let flushRequested = false, flushing = false, wired = false, resync = false;
  let updateSub = null, frameSub = null, settingsWired = false;

  const wrapped = new WeakSetC();

  function describe(e) {
    if (e !== null && typeof e === "object" && "message" in e)
      return (e.name ? StringC(e.name) + ": " : "") + StringC(e.message);
    try {
      return StringC(e);
    } catch (x) {
      return "a thrown value";
    }
  }

  function owners(f) {
    const names = [];
    for (let p = f; p; p = p.parent)
      if (p.kind === COMPONENT_F && p.type !== Fragment && !p.type.internal)
        names.push(componentName(p.type));
    return names.reverse().join(" > ");
  }

  /** An error of the mod's UI, saying which component (and which of its handlers or hooks) it was in. */
  function uiError(e, f, what) {
    if (wrapped.has(e))
      return e;
    let name = "";
    for (let p = f; p && !name; p = p.parent)
      if (p.kind === COMPONENT_F && !p.type.internal)
        name = componentName(p.type);
    const where = owners(f);
    const err = new ErrorC("longshot/ui: <" + (name || "root") + "> " + what + ": " + describe(e)
      + (where && where !== name ? " (in " + where + ")" : ""), { cause: e });
    wrapped.add(err);
    return err;
  }

  function newId() {
    if (nextId > MAX_ID)
      throw new ErrorC("longshot/ui: the mod has made " + MAX_ID + " nodes; ids are not used twice");
    return nextId++;
  }

  // ---- children: what a component or an element gives, flattened, each with its key ----

  /** [{key, el}] of children: arrays and Fragments flattened; null, undefined and booleans are holes; strings and numbers
   *  side by side in one list are one string, so one Text (`<Badge>{n} rupees</Badge>` shows "5 rupees") */
  function flatten(children, out, prefix, seen, f) {
    if (isArray(children)) {
      for (let i = 0; i < children.length; i++)
        one(children[i], i, out, prefix, seen, f);
    } else {
      one(children, 0, out, prefix, seen, f);
    }
    return out;
  }

  function one(c, i, out, prefix, seen, f) {
    if (c === null || c === undefined || typeof c === "boolean")
      return;
    if (typeof c === "string" || typeof c === "number") {
      const last = out.length ? out[out.length - 1] : null;
      if (last && typeof last.el === "string" && last.run === prefix && last.at === i - 1) {
        last.el += StringC(c);
        last.at = i;
      } else {
        out.push({ key: prefix + "#" + i, el: StringC(c), run: prefix, at: i });
      }
      return;
    }
    if (isArray(c)) {
      flatten(c, out, prefix + i + ":", seen, f);
      return;
    }
    if (!isElement(c))
      throw new TypeErrorC("a child is " + (typeof c === "function" ? "a function (call it, or use it as <" +
        componentName(c) + " />)" : "an object, not an element, a string or a number") );
    const key = c.key !== null ? prefix + "$" + StringC(c.key) : prefix + "#" + i;
    if (c.type === Fragment) {
      flatten(c.props.children, out, key + ":", seen, f);
      return;
    }
    if (c.key !== null) {
      if (seen.has(key))
        throw new TypeErrorC("two children have the key " + JSONC.stringify(StringC(c.key)) + ": keys are unique among "
          + "their siblings");
      seen.add(key);
    }
    out.push({ key, el: c });
  }

  // ---- props: what is sent ----

  const isHandler = (k) => k.length > 2 && k.charCodeAt(0) === 111 && k.charCodeAt(1) === 110
    && k.charCodeAt(2) >= 65 && k.charCodeAt(2) <= 90;   // on[A-Z]

  /** The props the host gets for an element (handlers as true), and the handlers kept here */
  function hostProps(f, props) {
    const out = {};
    let handlers = null;
    for (const k of keysOf(props)) {
      if (k === "children")
        continue;   // ("key" is never in props: h() and jsx() take it out; ButtonPrompt's own key is its keyName)
      const v = props[k];
      if (v === undefined || (v === null && isHandler(k)))
        continue;
      if (isHandler(k)) {
        if (typeof v !== "function")
          throw new TypeErrorC("<" + f.host + ">'s " + k + " is a function (it was " + typeof v + ")");
        (handlers || (handlers = {}))[k] = v;
        out[k] = true;
      } else if (typeof v === "function" || typeof v === "symbol") {
        throw new TypeErrorC("<" + f.host + ">'s " + k + " is a " + typeof v + ": props are plain values (numbers, "
          + "text, true or false, arrays of them); only on... props take functions");
      } else {
        out[k] = v;
      }
    }
    // (the reconciler always hears a window's close, and a debug page's open and close: it is how a mount knows the player
    // closed it, or opened it)
    if (f.host === "Window" || f.host === "DebugPage")
      out.onClose = true;
    if (f.host === "DebugPage")
      out.onOpen = true;
    f.handlers = handlers;
    return out;
  }

  // (props are plain values; arrays, and World's at and offset objects, compared by their parts, a few levels deep)
  function sameValue(a, b, depth) {
    if (is(a, b))
      return true;
    if (a === null || b === null || typeof a !== "object" || typeof b !== "object" || (depth || 0) > 3)
      return false;
    if (isArray(a) !== isArray(b))
      return false;
    if (isArray(a)) {
      if (a.length !== b.length)
        return false;
      for (let i = 0; i < a.length; i++)
        if (!sameValue(a[i], b[i], (depth || 0) + 1))
          return false;
      return true;
    }
    if (!plain(a) || !plain(b))
      return false;
    const ka = keysOf(a), kb = keysOf(b);
    if (ka.length !== kb.length)
      return false;
    for (const k of ka)
      if (!hasOwn.call(b, k) || !sameValue(a[k], b[k], (depth || 0) + 1))
        return false;
    return true;
  }

  /** memo's default: the same props keys, each the same value by its parts (sameValue: plain objects and arrays a few
   *  levels deep; a function the same function) */
  function sameProps(a, b) {
    const ka = keysOf(a), kb = keysOf(b);
    if (ka.length !== kb.length)
      return false;
    for (const k of ka)
      if (!hasOwn.call(b, k) || !sameValue(a[k], b[k], 0))
        return false;
    return true;
  }

  const MEMO = Symbol("memo");

  /** memo(component, isEqual?): the component drawn again only when isEqual(before, now) says its props changed (by
   *  default each prop by its parts: a row read anew each frame with the same fields is the same); its own state
   *  setting it still draws it */
  function memo(type, isEqual) {
    if (typeof type !== "function")
      throw new TypeErrorC("memo(component): a function component");
    if (isEqual !== undefined && typeof isEqual !== "function")
      throw new TypeErrorC("memo(component, isEqual): isEqual is a function (before, now) => boolean");
    const eq = isEqual || sameProps;
    const m = function (props) {
      return type(props);
    };
    ObjectC.defineProperty(m, "name", { value: type.name || "Memo" });
    m[MEMO] = (a, b) => !!eq(a, b);
    return freezeOne(m);
  }

  function propsDiff(before, after) {
    let d = null;
    for (const k of keysOf(after))
      if (!hasOwn.call(before, k) || !sameValue(before[k], after[k]))
        (d || (d = {}))[k] = after[k];
    for (const k of keysOf(before))
      if (!hasOwn.call(after, k))
        (d || (d = {}))[k] = null;
    return d;
  }

  // (a plain object, as an object literal or a frozen record of the API makes one, or an array: what a selector returns)
  function plain(v) {
    if (isArray(v))
      return true;
    const p = protoOf(v);
    return p === OBJECT_PROTO || p === null;
  }

  /** useGame's default: Object.is, or for two plain objects or two arrays their own keys' values by Object.is, one
   *  level deep (so { life, rupees } or [a, b] made anew each update is the same value when its parts are) */
  function shallowEqual(a, b) {
    if (is(a, b))
      return true;
    if (a === null || b === null || typeof a !== "object" || typeof b !== "object" || !plain(a) || !plain(b))
      return false;
    const ka = keysOf(a), kb = keysOf(b);
    if (ka.length !== kb.length || isArray(a) !== isArray(b))
      return false;
    for (const k of ka)
      if (!hasOwn.call(b, k) || !is(a[k], b[k]))
        return false;
    return true;
  }

  /** A Text's text: its children, which are strings and numbers only */
  function textOf(children) {
    let s = "";
    const add = (c) => {
      if (c === null || c === undefined || typeof c === "boolean")
        return;
      if (typeof c === "string" || typeof c === "number")
        s += c;
      else if (isArray(c))
        c.forEach(add);
      else
        throw new TypeErrorC("<Text> holds text only (strings and numbers): put other elements beside it, in a Row");
    };
    add(children);
    return wellFormed(s);
  }

  /** s with every lone surrogate and NUL made U+FFFD: they have no place in the host's text (UTF-8, C strings), and a
   *  Text that shows a replacement character is better than a batch refused and a fault for a typo in a string */
  function wellFormed(s) {
    let out = null;
    for (let i = 0; i < s.length; i++) {
      const c = s.charCodeAt(i);
      let bad = c === 0 || (c >= 0xDC00 && c <= 0xDFFF);
      if (c >= 0xD800 && c <= 0xDBFF) {
        const d = i + 1 < s.length ? s.charCodeAt(i + 1) : 0;
        if (d >= 0xDC00 && d <= 0xDFFF) {   // (a pair: kept whole)
          if (out !== null)
            out += s[i] + s[i + 1];
          i++;
          continue;
        }
        bad = true;
      }
      if (bad && out === null)
        out = s.slice(0, i);
      if (out !== null)
        out += bad ? "\uFFFD" : s[i];
    }
    return out === null ? s : out;
  }

  // ---- rendering ----

  let current = null;     // the component rendering now
  let hookIndex = 0;

  function sameType(f, el) {
    return typeof el === "string" ? f.kind === HOST_F && f.type === null : f.type === el.type;
  }

  function create(el, key, parent) {
    if (typeof el === "string") {   // a string's own Text
      const f = newFiber(HOST_F, null, key, null, parent);
      f.host = "Text";
      f.id = newId();
      nodes.set(f.id, f);
      f.sent = {};
      f.text = el;
      ops.push(["create", f.id, "Text", null], ["text", f.id, el]);
      return f;
    }
    const host = HOST.get(el.type);
    if (host) {
      const f = newFiber(HOST_F, el.type, key, el.props, parent);
      f.host = host;
      f.id = newId();
      nodes.set(f.id, f);
      f.sent = hostProps(f, el.props);
      ops.push(["create", f.id, host, f.sent]);
      hostBody(f, el.props, true);
      return f;
    }
    const f = newFiber(COMPONENT_F, el.type, key, el.props, parent);
    f.hooks = [];
    renderComponent(f);
    return f;
  }

  function update(f, el) {
    if (typeof el === "string") {
      if (f.text !== el) {
        f.text = el;
        ops.push(["text", f.id, el]);
      }
      return;
    }
    if (f.kind === HOST_F) {
      const before = f.sent;
      f.props = el.props;
      f.sent = hostProps(f, el.props);
      const d = propsDiff(before, f.sent);
      if (d)
        ops.push(["set", f.id, d]);
      hostBody(f, el.props, false);
      return;
    }
    // a component: again only when it is dirty or its props changed (shallowly; a List's item by its own fields too)
    // (memo's: its own test of the props, by default each prop's value by its parts)
    const same = f.type === ListItem ? sameItem : f.type[MEMO] || shallowEqual;
    if (!f.dirty && same(f.props, el.props))
      return;
    f.props = el.props;
    renderComponent(f);
  }

  /** A host node's text or children, and its slot */
  function hostBody(f, props, created) {
    if (f.host === "Text") {
      const t = textOf(props.children);
      if (created || t !== f.text) {
        f.text = t;
        ops.push(["text", f.id, t]);
      }
    } else {
      reconcile(f, props.children);
      place(f);
    }
    const slot = props[SLOT] === undefined ? null : props[SLOT];
    if (slot !== f.slot) {
      f.slot = slot;
      ops.push(["slot", f.id, slot]);
    }
    if (f.host === "Canvas") {   // (its draw list: sent when it differs from the one the host has)
      const list = props[DRAW] === undefined ? null : props[DRAW];
      if (!sameDraw(f.drawn, list)) {
        f.drawn = list;
        ops.push(["draw", f.id, list || []]);
      }
    }
  }

  /** Two draw lists the same, command for command (the canvas's last one is not sent again) */
  function sameDraw(a, b) {
    if (a === b)
      return true;
    const na = a ? a.length : 0, nb = b ? b.length : 0;
    if (na !== nb)
      return false;
    for (let i = 0; i < na; i++) {
      const x = a[i], y = b[i];
      if (x.length !== y.length)
        return false;
      for (let k = 0; k < x.length; k++)
        if (!is(x[k], y[k]) && !(isArray(x[k]) && sameValue(x[k], y[k])))
          return false;
    }
    return true;
  }

  function renderComponent(f) {
    dirty.delete(f);
    let out;
    for (let pass = 0; ; pass++) {
      f.dirty = false;
      const was = current, wasIndex = hookIndex;
      current = f;
      hookIndex = 0;
      try {
        out = f.type(f.props);
        if (f.hooks.length !== hookIndex && f.rendered)
          throw new ErrorC("it called " + hookIndex + " hooks, and " + f.hooks.length + " the time before: hooks are "
            + "called in the same order every render (never in an if, a loop or after a return)");
      } catch (e) {
        throw uiError(e, f, "threw while it rendered");
      } finally {
        current = was;
        hookIndex = wasIndex;
      }
      f.rendered = true;
      if (!f.dirty)   // (its own state set while it rendered: once more, with that state)
        break;
      if (pass > 25)
        throw uiError(new ErrorC("it sets its state every time it renders"), f, "rendered for ever");
    }
    try {
      reconcile(f, out);
    } catch (e) {
      throw uiError(e, f, "gave children that cannot be shown");
    }
    if (f.effects)
      effects.push(f);
  }

  /** Children against the fiber's: by key (an element's own, or its place), the same type kept, the rest made again */
  function reconcile(parent, children) {
    const list = flatten(children, [], "", new SetC(), parent);
    const old = parent.kids;
    const byKey = new MapC();
    for (const o of old)
      byKey.set(o.key, o);
    const keep = new ArrayC(list.length);
    for (let i = 0; i < list.length; i++) {
      const o = byKey.get(list[i].key);
      if (o && sameType(o, list[i].el)) {
        keep[i] = o;
        byKey.delete(list[i].key);
      }
    }
    for (const o of byKey.values())   // (gone first: the host's node count never holds both)
      unmount(o, true);
    const next = new ArrayC(list.length);
    for (let i = 0; i < list.length; i++) {
      if (keep[i]) {
        update(keep[i], list[i].el);
        next[i] = keep[i];
      } else {
        next[i] = create(list[i].el, list[i].key, parent);
      }
    }
    parent.kids = next;
  }

  /** The ids of a fiber's host children, through components */
  function collect(kids, out) {
    for (const k of kids)
      if (k.kind === HOST_F)
        out.push(k.id);
      else
        collect(k.kids, out);
    return out;
  }

  /** Puts a host node's children in order with the fewest inserts: right to left, a node already before the one after
   *  it stays; any other is inserted before it (0: last). Removed ones were removed already. */
  function place(f) {
    const want = collect(f.kids, []);
    const had = [];
    for (const id of f.hostKids) {
      const n = nodes.get(id);
      if (n && n.alive && hostParent(n) === f)
        had.push(id);
    }
    let j = had.length - 1;
    const moved = new SetC();
    for (let i = want.length - 1; i >= 0; i--) {
      while (j >= 0 && moved.has(had[j]))
        j--;
      if (j >= 0 && had[j] === want[i]) {
        j--;
        continue;
      }
      ops.push(["insert", f.id, want[i], i + 1 < want.length ? want[i + 1] : 0]);
      moved.add(want[i]);
    }
    f.hostKids = want;
  }

  function hostParent(f) {
    let p = f.parent;
    while (p && p.kind === COMPONENT_F)
      p = p.parent;
    return p;
  }

  /** A fiber and everything under it gone: its effects' cleanups queued, its watchers dropped, its top host nodes
   *  removed (removeHost) */
  function unmount(f, removeHost) {
    if (!f.alive)
      return;
    f.alive = false;
    dirty.delete(f);
    if (f.kind === HOST_F) {
      nodes.delete(f.id);
      if (removeHost && f.id)
        ops.push(["remove", f.id]);
      removeHost = false;
    }
    if (f.hooks)
      for (const hk of f.hooks) {
        if (hk.cleanup)
          cleanups.push({ f, fn: hk.cleanup });
        hk.cleanup = null;
        if (hk.watch)
          hk.watch.delete(hk);
      }
    for (const k of f.kids)
      unmount(k, removeHost);
    unwatch();
  }

  // ---- hooks ----

  function hook(kind, name) {
    const f = current;
    if (!f)
      throw new ErrorC("longshot/ui " + name + "(): hooks are called only while a component renders (in its function "
        + "body, not in a handler, an effect or at the top of a module)");
    const i = hookIndex++;
    let hk = f.hooks[i];
    if (hk === undefined) {
      if (f.rendered)
        throw new ErrorC(name + "() is a hook the last render did not call: hooks are called in the same order every "
          + "render");
      hk = { kind, f };
      f.hooks.push(hk);
      return [hk, true];
    }
    if (hk.kind !== kind)
      throw new ErrorC(name + "() was " + hk.kind + "() the last render: hooks are called in the same order every "
        + "render (never in an if, a loop or after a return)");
    return [hk, false];
  }

  function depsChanged(a, b) {
    if (a === undefined || b === undefined)
      return true;
    if (!isArray(b))
      throw new TypeErrorC("deps are an array");
    if (a.length !== b.length)
      return true;
    for (let i = 0; i < a.length; i++)
      if (!is(a[i], b[i]))
        return true;
    return false;
  }

  function markDirty(f) {
    if (!f.alive || (f.root && f.root.dead))
      return;
    f.dirty = true;
    if (f !== current)
      dirty.add(f);
    request();
  }

  function useReducer(reducer, initial, init) {
    const [hk, first] = hook("useReducer", "useReducer");
    if (first) {
      hk.value = init !== undefined ? init(initial) : initial;
      hk.dispatch = freezeOne(function dispatch(action) {
        const next = hk.reducer(hk.value, action);
        if (!is(next, hk.value)) {
          hk.value = next;
          markDirty(hk.f);
        }
      });
    }
    hk.reducer = reducer;
    return [hk.value, hk.dispatch];
  }

  function useState(initial) {
    const [hk, first] = hook("useState", "useState");
    if (first) {
      hk.value = typeof initial === "function" ? initial() : initial;
      hk.set = freezeOne(function setState(v) {
        const next = typeof v === "function" ? v(hk.value) : v;
        if (!is(next, hk.value)) {
          hk.value = next;
          markDirty(hk.f);
        }
      });
    }
    return [hk.value, hk.set];
  }

  function useRef(initial) {
    const [hk, first] = hook("useRef", "useRef");
    if (first)
      hk.value = { current: initial };
    return hk.value;
  }

  function useMemo(fn, deps) {
    const [hk, first] = hook("useMemo", "useMemo");
    if (first || depsChanged(hk.deps, deps)) {
      hk.value = fn();
      hk.deps = deps;
    }
    return hk.value;
  }

  function useEffect(fn, deps) {
    const [hk, first] = hook("useEffect", "useEffect");
    if (typeof fn !== "function")
      throw new TypeErrorC("useEffect takes a function");
    if (first || depsChanged(hk.deps, deps)) {
      hk.pending = fn;
      hk.deps = deps;
      current.effects = true;
    }
  }


  /** The value of selector(), read again at each `update`; the component renders again only when it changes: by
   *  isEqual(previous, next) when given, else shallowly (shallowEqual) */
  function useGame(selector, isEqual) {
    const [hk, first] = hook("useGame", "useGame");
    if (typeof selector !== "function")
      throw new TypeErrorC("useGame takes a selector function, such as () => player.state()?.life");
    if (isEqual !== undefined && typeof isEqual !== "function")
      throw new TypeErrorC("useGame's second argument is an equality function (previous, next) => boolean, or left out");
    hk.selector = selector;
    hk.isEqual = isEqual || shallowEqual;
    hk.value = selector();
    if (first) {
      hk.watch = gameWatchers;
      gameWatchers.add(hk);
      watch();
    }
    return hk.value;
  }

  // A host callback (the update, the frame, the events) never comes while a component renders: a `current` left set is
  // a render an interrupt or an out-of-memory cut short, where no finally ran (QuickJS-ng skips catch and finally then)
  function outsideRender() {
    current = null;
    hookIndex = 0;
  }

  // A host callback: outside any render, and a flush cut short (`flushing` left set) asks for the next one, which makes
  // the trees again (cutShort): else a UI whose state no longer changes (a press that sets what is already set) would
  // stay as the cut flush left it for good
  function fromHost() {
    outsideRender();
    if (flushing)
      request();
  }

  function onUpdate() {
    fromHost();
    for (const hk of [...gameWatchers]) {
      if (!hk.f.alive || (hk.f.root && hk.f.root.dead)) {
        gameWatchers.delete(hk);
        continue;
      }
      let v;
      try {
        v = hk.selector();
      } catch (e) {   // (its render reads it again, and says where)
        markDirty(hk.f);
        continue;
      }
      let equal;
      try {
        equal = hk.isEqual(hk.value, v);
      } catch (e) {   // (an equality function that throws: the value counts as changed, and the component renders again)
        equal = false;
      }
      if (!equal)
        markDirty(hk.f);
    }
  }

  /** fn(frame) every game frame for the component's life: the one hook that costs every frame */
  function useFrame(fn) {
    const [hk, first] = hook("useFrame", "useFrame");
    if (typeof fn !== "function")
      throw new TypeErrorC("useFrame takes a function");
    hk.fn = fn;
    if (first) {
      hk.watch = frameWatchers;
      frameWatchers.add(hk);
      watch();
    }
  }

  function onFrame(payload) {
    fromHost();
    const failed = [];
    for (const hk of [...frameWatchers]) {
      if (!hk.f.alive || (hk.f.root && hk.f.root.dead)) {
        frameWatchers.delete(hk);
        continue;
      }
      try {
        hk.fn(payload);
      } catch (e) {
        failed.push(uiError(e, hk.f, "useFrame's function threw"));
      }
    }
    if (failed.length)
      throw failed[0];
  }

  /** event.on(fn) for the component's life (an Event of the API, such as update from "longshot/game"); the newest fn
   *  is called, without subscribing again */
  function useEvent(event, fn) {
    const [hk] = hook("useEvent", "useEvent");
    if (event === null || typeof event !== "object" || typeof event.on !== "function")
      throw new TypeErrorC("useEvent takes an event of the API (such as update from \"longshot/game\") and a function");
    if (typeof fn !== "function")
      throw new TypeErrorC("useEvent takes a function after the event");
    hk.fn = fn;
    if (hk.event !== event) {
      hk.event = event;
      hk.pending = () => {
        const sub = event.on((payload) => hk.fn(payload));
        return () => sub.off();
      };
      current.effects = true;
    }
  }

  /** [value, set] of one of the mod's declared settings (mod.json "settings", spec 11.5) */
  function useSetting(id) {
    const [hk, first] = hook("useSetting", "useSetting");
    const s = hasOwn.call(native, "settings") ? native.settings : undefined;   // (its own, never one inherited)
    if (!s)
      throw new L.NotAvailableError("useSetting: this build has no settings for mods yet (spec 11.5)", {});
    if (first) {
      hk.watch = settingWatchers;
      settingWatchers.add(hk);
      if (!settingsWired) {
        settingsWired = true;
        s.onChange((changed) => {
          const id = typeof changed === "string" ? changed : changed !== null && typeof changed === "object"
            ? changed.id : undefined;
          for (const w of settingWatchers)
            if (w.id === id && w.f.alive)
              markDirty(w.f);
        });
      }
      hk.set = freezeOne(function setSetting(v) {
        s.set(hk.id, v);
      });
    }
    hk.id = id;
    return [s.get(id), hk.set];
  }

  // (the game's events, subscribed only while a hook needs them: an idle tree costs nothing a frame)
  function watch() {
    if (gameWatchers.size && !updateSub)
      updateSub = game.update.on(onUpdate);
    if (frameWatchers.size && !frameSub)
      frameSub = game.frame.on(onFrame);
  }

  function unwatch() {
    if (!gameWatchers.size && updateSub) {
      updateSub.off();
      updateSub = null;
    }
    if (!frameWatchers.size && frameSub) {
      frameSub.off();
      frameSub = null;
    }
  }

  // ---- mounts ----

  const SURFACE_OF = { Hud: "hud", Window: "window", SettingsPage: "settings", DebugPage: "debug", World: "world" };

  function mountOpts(r, f) {
    const o = {};
    if (r.surface === "hud") {
      for (const k of ["region", "anchor", "margin"])
        if (f.sent[k] !== undefined)
          o[k] = f.sent[k];
      if (r.opts.hideWithGame === false)   // (the default, true, is the host's: not sent)
        o.hideWithGame = false;
    }
    if (r.surface === "window" && r.opts.focus !== undefined)
      o.focus = !!r.opts.focus;
    if (r.surface === "slot") {
      o.mod = r.opts.mod;
      o.name = r.opts.name;
    }
    return o;
  }

  /** PermissionError unless the mod holds the surface's permission (a slot: any of the three); host names the root */
  function needSurface(surface, host) {
    if (!P || typeof P.has !== "function")
      return;
    const need = PERMISSION_OF[surface];
    if (need ? !P.has(need) : !UI_PERMISSIONS.some((p) => P.has(p)))
      throw new L.PermissionError("longshot/ui: " + (need ? "a " + host + " needs the permission \"" + need + "\""
        : "filling a slot needs ui.hud, ui.window or ui.settings") + ": mod.json's \"permissions\" must ask for it, "
        + "and the player must grant it", { permission: need || "ui.hud" });
  }

  /** The root's one host node, its surface, and the mount and unmount ops its state needs */
  function placeRoot(r) {
    const ids = collect(r.fiber.kids, []);
    if (ids.length > 1)
      throw uiError(new ErrorC("it gives " + ids.length + " elements at its root; a surface takes one (put them in a "
        + "Column)"), r.fiber.kids[0], "cannot be mounted");
    const id = ids.length ? ids[0] : 0;
    if (id !== r.id) {   // (the old one was removed with its fiber)
      r.id = id;
      r.shown = false;
      r.debugOpen = false;   // (a debug page mounted anew starts closed: the host's)
    }
    if (!id)
      return;
    const f = nodes.get(id);
    const own = SURFACE_OF[f.host];
    const surface = r.opts.surface === "slot" ? "slot" : own;
    if (!surface)
      throw uiError(new ErrorC("its root is a " + f.host + ": mount a Hud, a Window, a SettingsPage, a DebugPage or a "
        + "World, or fill "
        + "another mod's slot with mount(element, { surface: \"slot\", mod, name })"), f, "cannot be mounted");
    if (r.opts.surface === "slot" && own)
      throw uiError(new ErrorC("a slot holds elements, not a " + f.host), f, "cannot be mounted");
    if (r.opts.surface && r.opts.surface !== surface)
      throw uiError(new ErrorC("mount() was asked for the surface \"" + r.opts.surface + "\" and its root is a "
        + f.host), f, "cannot be mounted");
    needSurface(surface, f.host);
    r.surface = surface;
    syncMount(r);
  }

  function syncMount(r) {
    if (!r.id || !r.surface)
      return;
    const want = r.surface === "window" ? r.open : true;
    if (want && !r.shown) {
      ops.push(["mount", r.id, r.surface, mountOpts(r, nodes.get(r.id))]);
      r.shown = true;
    } else if (!want && r.shown) {
      ops.push(["unmount", r.id]);
      r.shown = false;
    }
  }

  function renderRoot(r) {
    dirty.delete(r.fiber);
    r.fiber.dirty = false;
    reconcile(r.fiber, r.element);
  }

  /** Re-renders a dirty fiber where it is, and puts its host nodes in their place */
  function renderAgain(f) {
    if (f.kind === ROOT_F)
      renderRoot(f.root);
    else
      renderComponent(f);
    const hp = hostParent(f);
    if (f.kind !== ROOT_F && hp && hp.kind === HOST_F)
      place(hp);
    else
      placeRoot(f.root);
  }

  /** A root whose rendering threw: what it emitted this time dropped, the tree as the host has it removed, and the
   *  mount gone (the handle says so) */
  function tearDown(r, mark, idMark, id) {
    ops.length = mark;
    for (const [nid, f] of [...nodes])   // (made by what was dropped: the host never had them)
      if (nid >= idMark) {
        f.alive = false;
        nodes.delete(nid);
      }
    r.dead = true;
    roots.delete(r);
    mountDirty.delete(r);
    unmount(r.fiber, false);
    if (id)
      ops.push(["remove", id]);
    r.id = 0;
  }

  /**
   * mount(element, opts?): shows element on a surface, which its root says (Hud, Window, SettingsPage, DebugPage, World);
   * a slot of another mod (or of this one) is { surface: "slot", mod, name }. A window starts closed unless opts.open;
   * open() and close() show and hide it; it takes the game's input only when opts.focus or the player clicks it. The
   * player closing it hides it at once (the game's), isOpen turns false and its onClose hears it after, as a notice;
   * open() shows it again. A debug page is opened and closed by the player alone (the Mods tab, its key): isOpen
   * follows, its onOpen and onClose hear it. Returns a handle: update(element), open(), close(), isOpen, unmount() (also its
   * [Symbol.dispose], so `using win = mount(...)` unmounts at the end of the block).
   */
  function mount(el, opts) {
    if (current)
      throw new ErrorC("longshot/ui mount(): not while a component renders (mount in an effect, a handler or at the top "
        + "of the module)");
    if (!isElement(el))
      throw new TypeErrorC("mount() takes an element, such as <Hud>...</Hud> or h(MyWindow, null)");
    const o = opts === undefined || opts === null ? {} : opts;
    if (typeof o !== "object")
      throw new TypeErrorC("mount()'s options are an object: { surface, mod, name, open, focus, hideWithGame }");
    for (const k of keysOf(o))
      if (!["surface", "mod", "name", "open", "focus", "hideWithGame"].includes(k))
        throw new TypeErrorC("mount()'s options have no \"" + k + "\" (surface, mod, name, open, focus, hideWithGame)");
    if (o.hideWithGame !== undefined && typeof o.hideWithGame !== "boolean")
      throw new TypeErrorC("mount()'s hideWithGame is true (the default: a HUD root hidden while the game hides its own HUD) "
        + "or false");
    if (o.surface !== undefined && !["hud", "window", "settings", "debug", "world", "slot"].includes(o.surface))
      throw new TypeErrorC("mount()'s surface is \"hud\", \"window\", \"settings\", \"debug\", \"world\" or \"slot\"");
    if (o.surface === "slot" && (typeof o.mod !== "string" || typeof o.name !== "string"))
      throw new TypeErrorC("a slot's mount() names its owner and the slot: { surface: \"slot\", mod: \"owner/mod\", "
        + "name: \"its-slot\" }");
    {   // (a surface mount() can see, by its options or its element: refused here, as every call is; one a component of
        // the mod's renders is refused at the flush, when its root is known)
      const host = HOST.get(el.type) || (el.type === World ? "World" : undefined);
      const surface = o.surface === "slot" ? "slot" : o.surface || SURFACE_OF[host];
      if (surface)
        needSurface(surface, host || { hud: "Hud", window: "Window", settings: "SettingsPage", debug: "DebugPage",
          world: "World" }[surface]);
    }
    wire();
    const r = { element: el, opts: { surface: o.surface, mod: o.mod, name: o.name, focus: o.focus, hideWithGame: o.hideWithGame },
      open: !!o.open, id: 0, shown: false, surface: null, dead: false, debugOpen: false };
    r.fiber = newFiber(ROOT_F, null, "", null, null);
    r.fiber.root = r;
    roots.add(r);
    markDirty(r.fiber);
    const handle = {
      update(next) {
        if (r.dead)
          return;
        if (!isElement(next))
          throw new TypeErrorC("update() takes an element");
        r.element = next;
        markDirty(r.fiber);
      },
      open() {
        if (r.dead || r.open)
          return;
        r.open = true;
        mountDirty.add(r);
        request();
      },
      close() {
        if (r.dead || !r.open)
          return;
        r.open = false;
        mountDirty.add(r);
        request();
      },
      get isOpen() {
        if (r.dead)
          return false;
        if (r.surface === "debug" || r.opts.surface === "debug")
          return r.debugOpen;   // (the player's: the Mods tab's Debug line or its key opened it, Back closed it)
        return r.surface === "window" || r.opts.surface === "window" ? r.open : true;
      },
      get isMounted() {
        return !r.dead;
      },
      unmount() {
        if (r.dead)
          return;
        r.dead = true;
        roots.delete(r);
        mountDirty.delete(r);
        unmount(r.fiber, true);
        r.id = 0;
        request();
      },
    };
    if (DISPOSE)
      define(handle, DISPOSE, { value: handle.unmount, enumerable: false });
    return freezeOne(handle);
  }

  // ---- the frame: events in, one batch out ----

  const HANDLER_OF = { press: "onPress", change: "onChange", submit: "onSubmit", focus: "onFocus", blur: "onBlur",
    close: "onClose", layout: "onLayout", move: "onMove", resize: "onResize", pointer: "onPointer", open: "onOpen",
    reset: "onReset" };

  /** The host's events of the last frame: [[nodeId, eventName, payload], ...], each to the handler it holds */
  function onEvents(list) {
    fromHost();
    const failed = [];
    for (const ev of list) {
      const f = nodes.get(ev[0]);
      if (!f || !f.alive)
        continue;   // (gone since: an event for a node removed in a batch the host had not drawn yet)
      const name = ev[1], prop = HANDLER_OF[name];
      if (name === "open" || name === "close")   // (a debug page's: before its handlers, the handle says so then)
        for (const r of roots)
          if (r.id === f.id && r.surface === "debug")
            r.debugOpen = name === "open";
      if (name === "close")   // (before its onClose, which may open it again: the handle says closed then)
        for (const r of roots)
          if (r.id === f.id && r.surface === "window") {
            r.open = false;
            r.shown = false;   // (the host hid it, and keeps it mounted: mounting it again opens it again)
            mountDirty.delete(r);   // (an open() or close() this frame asked before the player's close: the close wins)
          }
      const fn = f.handlers && prop ? f.handlers[prop] : null;
      if (!fn)
        continue;
      try {
        if (ev[2] === null || ev[2] === undefined)
          fn();
        else
          fn(ev[2]);
      } catch (e) {
        failed.push(uiError(e, f, "<" + f.host + " " + prop + "> threw"));
      }
    }
    if (failed.length)
      throw failed[0];
  }

  function wire() {
    if (wired)
      return;
    wired = true;
    native.onEvents(onEvents);
  }

  // (not guarded by `flushing`: a request made while a flush runs, by an effect, is the next frame's at the host; and a
  // flush an interrupt cut short leaves `flushing` set, which must not stop the UI for good)
  function request() {
    if (flushRequested)
      return;
    flushRequested = true;
    if (hasOwn.call(native, "requestFlush") && typeof native.requestFlush === "function")
      native.requestFlush(flush);
    else
      PromiseC.resolve().then(flush);
  }

  /**
   * After a flush cut short (its finally never ran): what it was doing is dropped, and nothing of the fibers is trusted
   * (a render may have stopped half way through its children). Each root's tree is made again from its element, its
   * components' state anew, and resync resets what the host holds, whatever the cut flush's commit did (it may have
   * been applied with the answer never seen). Its effects' cleanups run, as for an unmount.
   */
  function cutShort() {
    outsideRender();
    ops = [];
    effects = [];
    errors = [];
    for (const r of roots) {
      unmount(r.fiber, false);   // (its effects' cleanups queued: they run after this flush's commit)
      r.fiber = newFiber(ROOT_F, null, "", null, null);
      r.fiber.root = r;
      r.id = 0;
      r.shown = false;
      r.surface = null;
      r.debugOpen = false;
      r.fiber.dirty = true;
      dirty.add(r.fiber);
      mountDirty.delete(r);
    }
    nodes.clear();
    resync = true;
  }

  /** Every host node of a fiber again, with new ids (after a batch the host refused: it kept the tree as it was) */
  function reemit(f) {
    if (f.kind === HOST_F) {
      if (f.id)
        nodes.delete(f.id);
      f.id = newId();
      nodes.set(f.id, f);
      ops.push(["create", f.id, f.host, f.sent]);
      if (f.host === "Text")
        ops.push(["text", f.id, f.text]);
      if (f.slot !== null)
        ops.push(["slot", f.id, f.slot]);
      if (f.drawn && f.drawn.length)
        ops.push(["draw", f.id, f.drawn]);
    }
    for (const k of f.kids)
      reemit(k);
    if (f.kind === HOST_F && f.host !== "Text") {
      f.hostKids = [];
      place(f);
    }
  }

  /**
   * Renders what changed and commits it as one batch: at the end of the mod's update round (requestFlush), at most once
   * a frame. Then the effects run. A component that threw takes its mount down (the rest is committed) and the error
   * is thrown when the frame's work is done: a fault of the mod, naming the component.
   */
  function flush() {
    flushRequested = false;
    if (flushing)   // (the last flush was cut short: an interrupt or an out-of-memory skips catch and finally)
      cutShort();
    flushing = true;
    try {
      if (resync) {   // (everything the host holds removed, whatever it kept; every live tree sent again)
        resync = false;
        ops.push(["reset"]);
        for (const r of roots) {
          r.shown = false;
          r.id = 0;
          reemit(r.fiber);
          try {
            placeRoot(r);
          } catch (e) {
            errors.push(e);
          }
        }
      }
      for (let pass = 0; dirty.size; pass++) {
        if (pass >= RENDER_PASSES) {
          errors.push(new ErrorC("longshot/ui: the UI rendered " + RENDER_PASSES + " times in one frame (a component "
            + "sets state every time it renders?): the rest waits for the next frame"));
          break;
        }
        const list = [...dirty].sort((a, b) => a.depth - b.depth);
        for (const f of list) {
          if (!f.alive || !dirty.has(f) || (f.root && f.root.dead))
            continue;
          const r = f.root, mark = ops.length, idMark = nextId, id = r.id;
          try {
            renderAgain(f);
          } catch (e) {
            errors.push(e);
            tearDown(r, mark, idMark, id);   // (id: the root as the host has it once the ops kept are applied)
          }
        }
      }
      for (const r of mountDirty)
        if (!r.dead)
          syncMount(r);
      mountDirty.clear();
      if (ops.length) {
        const batch = ops;
        ops = [];
        const ok = native.commit(batch);
        if (!ok)   // (refused whole, a fault already, which the log explains: the host kept what it had, so that is
                   //  reset and every tree sent again, next frame)
          resync = true;
      }
      const done = cleanups;
      cleanups = [];
      for (const c of done)
        try {
          c.fn();
        } catch (e) {
          errors.push(uiError(e, c.f, "an effect's cleanup threw"));
        }
      const run = effects;
      effects = [];
      for (const f of run) {
        f.effects = false;
        if (!f.alive || (f.root && f.root.dead))
          continue;
        for (const hk of f.hooks) {
          if (!hk.pending)
            continue;
          const fn = hk.pending;
          hk.pending = null;
          try {
            if (hk.cleanup) {
              const c = hk.cleanup;
              hk.cleanup = null;
              c();
            }
            const c = fn();
            if (c !== undefined && typeof c !== "function")
              throw new TypeErrorC("an effect returns nothing or its cleanup function (it returned " + typeof c + ")");
            hk.cleanup = c || null;
          } catch (e) {
            errors.push(uiError(e, f, "an effect threw"));
          }
        }
      }
      unwatch();
    } finally {
      flushing = false;
    }
    if (dirty.size || mountDirty.size || resync)
      request();
    if (errors.length) {
      const e = errors[0];
      errors = [];
      throw e;
    }
  }

  // ---- the elements ----

  function hostElement(name) {
    const fn = { [name](props) {
      throw new TypeErrorC(name + " is an element: use it in JSX (<" + name + " />) or h(" + name + ", props), not as "
        + "a function");
    } }[name];
    HOST.set(fn, name);
    return fn;
  }

  const E = {};
  for (const name of ["Row", "Column", "Stack", "Grid", "Scroll", "Spacer", "Divider", "Tab", "Section", "Text", "Image",
    "Icon", "Badge", "Progress", "Button", "Toggle", "Choice", "Slider", "TextInput", "Keybind", "Hud",
    "Window", "SettingsPage", "DebugPage", "Compare", "ModPage"])
    E[name] = hostElement(name);
  const HostTabs = hostElement("Tabs"), HostList = hostElement("List"), HostCanvas = hostElement("Canvas"),
    HostButtonPrompt = hostElement("ButtonPrompt"), HostWorld = hostElement("World");

  const internal = (fn, label) => {
    fn.internal = true;
    if (label)
      fn.displayName = label;
    return fn;
  };

  /** ButtonPrompt: the glyph of an action on the player's controller or keyboard; for action "key", keyName is the key
   *  (the host's prop "key", which JSX keeps for itself) */
  function ButtonPrompt(props) {
    const p = {};
    for (const k of keysOf(props))
      if (k !== "keyName")
        p[k] = props[k];
    if (props.keyName !== undefined)
      p.key = props.keyName;
    return element(HostButtonPrompt, p, null);
  }
  internal(ButtonPrompt, "ButtonPrompt");

  /** SettingRow: one of the mod's declared settings (mod.json "settings", by its id) as the standard row (spec 11.5): its
   *  label and the input its type takes, bound to its value as useSetting binds it, so a custom page keeps the rows the
   *  generated page and the launcher show. A toggle is a Toggle, a choice a Choice, a slider a Slider, a keybind a
   *  Keybind; a number, a text and a color a TextInput whose Enter sets it (a value that is not one of the setting's
   *  leaves it as it was). Its other props are the input's layout. The setting's description comes from the game
   *  (native.settings.spec(id): JSON, null for an id mod.json does not declare) */
  function SettingRow(props) {
    const id = props.id;
    if (typeof id !== "string")
      throw new TypeErrorC("<SettingRow> needs the id of one of the mod's declared settings (mod.json \"settings\")");
    const s = hasOwn.call(native, "settings") ? native.settings : undefined;
    if (!s || typeof s.spec !== "function")
      throw new L.NotAvailableError("<SettingRow>: this build has no declared settings' rows for mods (spec 11.5)", {});
    const [value, set] = useSetting(id);   // (an id mod.json does not declare: its UnknownNameError, as get's)
    const spec = useMemo(() => JSONC.parse(s.spec(id)), [id]);
    const [draft, setDraft] = useState(null);   // (a text field's typing, until its Enter)
    if (spec === null || typeof spec !== "object")
      throw new TypeErrorC("<SettingRow id=\"" + id + "\">: mod.json declares no setting \"" + id + "\"");
    const p = {};
    for (const k of keysOf(props))
      if (k !== "id")
        p[k] = props[k];
    p.label = spec.label;
    const typed = (parse, hidden) => {
      p.value = draft !== null ? draft : hidden || value === null || value === undefined ? "" : StringC(value);
      p.onChange = (t) => setDraft(t);
      p.onSubmit = (t) => {
        setDraft(null);
        const v = parse(t);
        if (v === undefined)
          return;
        try {
          set(v);
        } catch (e) {
          // (not one of its values: the row shows the value it keeps)
        }
      };
      return element(E.TextInput, p, null);
    };
    switch (spec.type) {
      case "toggle":
        p.value = value === true;
        p.onChange = (v) => set(!!v);
        return element(E.Toggle, p, null);
      case "choice":
        p.options = spec.options;
        p.value = typeof value === "number" ? value : 0;
        p.onChange = (i) => set(i);
        return element(E.Choice, p, null);
      case "slider":
        p.value = typeof value === "number" ? value : spec.min;
        p.min = spec.min, p.max = spec.max, p.step = spec.step;
        if (spec.unit !== null && spec.unit !== undefined)
          p.unit = spec.unit;
        p.onChange = (v) => set(v);
        return element(E.Slider, p, null);
      case "keybind":
        p.value = value !== null && typeof value === "object" && typeof value.key === "string" ? value.key : "";
        p.onChange = (k) => set({ key: k === "" ? null : k, pad: value !== null && typeof value === "object" ? value.pad : null });
        return element(E.Keybind, p, null);
      case "number":
        return typed((t) => {
          const n = +t;
          return t.trim() !== "" && n === n && n !== Infinity && n !== -Infinity ? n : undefined;
        });
      case "color":
        p.maxLength = 7;
        return typed((t) => t);
      default:   // (a text: a secret's value is never shown, its field starts empty)
        if (typeof spec.maxLength === "number")
          p.maxLength = spec.maxLength;
        if (spec.secret && value)
          p.placeholder = "(set)";
        return typed((t) => t, !!spec.secret);
    }
  }
  internal(SettingRow, "SettingRow");

  /** Tabs: `selected` and onChange(index) as the other inputs; without `selected` it keeps the tab itself */
  function Tabs(props) {
    const [own, setOwn] = useState(0);
    const controlled = props.selected !== undefined && props.selected !== null;
    const p = {};
    for (const k of keysOf(props))
      if (k !== "onChange")
        p[k] = props[k];
    p.selected = controlled ? props.selected : own;
    p.onChange = (i) => {
      if (!controlled)
        setOwn(i);
      if (props.onChange)
        props.onChange(i);
    };
    return element(HostTabs, p, null);
  }
  internal(Tabs, "Tabs");

  const ListItem = internal(function ListItem(p) {
    return p.render(p.item, p.index);
  }, "List item");

  /** Whether a List's item renders as it did: the same render, the same item or one whose own fields are the same
   *  (shallowEqual: a selector that makes its items anew each update keeps the rows that did not change), and the same
   *  index, unless render takes the item alone (render.length 1: a row that moved up keeps its render). Without this,
   *  every row of a List rendered again each frame its list was made anew: some 30 us a row in QuickJS, a 200-row
   *  List past the 5 ms a callback may */
  function sameItem(a, b) {
    return a.render === b.render && (a.index === b.index || b.render.length === 1) && shallowEqual(a.item, b.item);
  }

  /** List: items, keyOf(item, index) and render(item, index) (each item is a component of its own: it may use hooks);
   *  onPress(item, index), onChange(index, item) as the selection moves; the host scrolls it and draws only what shows */
  function List(props) {
    const items = props.items, keyOf = props.keyOf, render = props.render;
    if (!isArray(items))
      throw new TypeErrorC("<List>'s items is an array");
    if (typeof render !== "function")
      throw new TypeErrorC("<List>'s render is a function (item, index) => element");
    const p = {};
    for (const k of keysOf(props))
      if (k !== "items" && k !== "keyOf" && k !== "render" && k !== "onPress" && k !== "onChange")
        p[k] = props[k];
    if (props.onPress)
      p.onPress = (i) => props.onPress(items[i], i);
    if (props.onChange)
      p.onChange = (i) => props.onChange(i, items[i]);
    const kids = new ArrayC(items.length);
    for (let i = 0; i < items.length; i++)
      kids[i] = element(ListItem, { item: items[i], index: i, render }, typeof keyOf === "function" ?
        keyOf(items[i], i) : i);
    p.children = kids;
    return element(HostList, p, null);
  }
  internal(List, "List");

  const SLOT_AS = { Row: E.Row, Column: E.Column, Stack: E.Stack, Grid: E.Grid, Scroll: E.Scroll, Section: E.Section,
    Button: E.Button, Badge: E.Badge };

  /** Slot: a container (`as`, default Column) that other mods (and this one) fill by its name, with
   *  mount(element, { surface: "slot", mod: "<this mod's id>", name }). Its own children come first. */
  function Slot(props) {
    const as = props.as === undefined ? "Column" : props.as;
    if (!SLOT_AS[as])
      throw new TypeErrorC("<Slot>'s as is " + keysOf(SLOT_AS).join(", ") + " (it was " + StringC(as) + ")");
    if (typeof props.name !== "string")
      throw new TypeErrorC("<Slot> needs its name");
    const p = {};
    for (const k of keysOf(props))
      if (k !== "as" && k !== "name")
        p[k] = props[k];
    p[SLOT] = props.name;
    return element(SLOT_AS[as], p, null);
  }
  internal(Slot, "Slot");

  // ---- Canvas: a draw list made in JavaScript when the canvas renders (spec 11.2) ----

  // The caps the host keeps (host/modapi/ui.h): over one, the call throws here, with what to do, before a batch is refused
  const CANVAS_CMDS = 10000, PATH_POINTS = 1024, DRAW_TEXT = 1024, CLIP_DEPTH = 16, COORD = 16384;
  const COLOR_TOKENS = ["accent", "muted", "danger", "ink"];
  const HEX = /^#(?:[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$/;
  const ALIGNS = ["start", "center", "end"], FITS = ["contain", "cover", "fill", "none"];

  /**
   * The draw list of onDraw(d): d's calls, in order, as the "draw" op's commands (docs/modding/ui-channel.md, Canvas).
   * Coordinates are the canvas's own virtual px from its top-left; what passes its box is cut.
   */
  function record(onDraw, width, height) {
    const cmds = [];
    let clips = 0;
    const where = (fn) => "d." + fn;
    const num = (fn, name, v, lo, hi, dflt) => {
      if (v === undefined && dflt !== undefined)
        return dflt;
      if (typeof v !== "number" || !(v >= lo && v <= hi))
        throw new TypeErrorC(where(fn) + ": " + name + " is a number from " + lo + " to " + hi + " (it was "
          + (typeof v === "number" ? v : typeof v) + ")");
      return v;
    };
    const color = (fn, name, v) => {
      if (v === undefined || v === null)
        return null;
      if (typeof v !== "string" || !(COLOR_TOKENS.includes(v) || HEX.test(v)))
        throw new TypeErrorC(where(fn) + ": " + name + " is \"accent\", \"muted\", \"danger\", \"ink\", \"#rrggbb\" or "
          + "\"#rrggbbaa\" (it was " + StringC(v) + ")");
      return v;
    };
    const opts = (fn, o) => {
      if (o === null || typeof o !== "object")
        throw new TypeErrorC(where(fn) + " takes an object of its options ({ x, y, ... })");
      return o;
    };
    const push = (c) => {
      if (cmds.length >= CANVAS_CMDS)
        throw new RangeErrorC("a Canvas draws at most " + CANVAS_CMDS + " commands: draw fewer, or split it into Canvases");
      cmds.push(c);
    };
    // (a shape with neither fill nor stroke is filled with the ink)
    const paint = (fn, o) => {
      const fill = color(fn, "fill", o.fill), stroke = color(fn, "stroke", o.stroke);
      return fill === null && stroke === null && o.fill === undefined && o.stroke === undefined ? ["ink", null]
        : [fill, stroke];
    };
    const C = COORD;
    const d = {
      width: typeof width === "number" ? width : null,
      height: typeof height === "number" ? height : null,
      rect(o) {
        opts("rect", o);
        const [fill, stroke] = paint("rect", o);
        push(["rect", num("rect", "x", o.x, -C, C), num("rect", "y", o.y, -C, C), num("rect", "w", o.w, 0, C),
          num("rect", "h", o.h, 0, C), fill, stroke, num("rect", "lineWidth", o.lineWidth, 0, 64, 2),
          num("rect", "radius", o.radius, 0, C / 2, 0)]);
      },
      line(o) {
        opts("line", o);
        push(["line", num("line", "x1", o.x1, -C, C), num("line", "y1", o.y1, -C, C), num("line", "x2", o.x2, -C, C),
          num("line", "y2", o.y2, -C, C), o.color === undefined ? "ink" : color("line", "color", o.color),
          num("line", "lineWidth", o.lineWidth, 0, 64, 2)]);
      },
      circle(o) {
        opts("circle", o);
        const [fill, stroke] = paint("circle", o);
        push(["circle", num("circle", "x", o.x, -C, C), num("circle", "y", o.y, -C, C), num("circle", "r", o.r, 0, C / 2),
          fill, stroke, num("circle", "lineWidth", o.lineWidth, 0, 64, 2)]);
      },
      path(o) {
        opts("path", o);
        const pts = o.points;
        if (!isArray(pts))
          throw new TypeErrorC("d.path: points is an array of [x, y] pairs, or of numbers x0, y0, x1, y1...");
        const flat = [];
        for (const p of pts) {
          if (isArray(p))
            flat.push(num("path", "a point's x", p[0], -C, C), num("path", "a point's y", p[1], -C, C));
          else
            flat.push(num("path", "a coordinate", p, -C, C));
        }
        if (flat.length % 2 || flat.length < 4 || flat.length > 2 * PATH_POINTS)
          throw new RangeErrorC("d.path: a path has 2 to " + PATH_POINTS + " points (it has " + flat.length / 2 + ")");
        const [fill, stroke] = o.fill === undefined && o.stroke === undefined ? [null, "ink"]
          : [color("path", "fill", o.fill), color("path", "stroke", o.stroke)];
        push(["path", flat, fill, stroke, num("path", "lineWidth", o.lineWidth, 0, 64, 2), o.closed === true]);
      },
      text(text, o) {
        opts("text", o);
        if (typeof text === "number")
          text = StringC(text);
        if (typeof text !== "string")
          throw new TypeErrorC("d.text: its first argument is the text (a string)");
        text = wellFormed(text);
        if (text.length > DRAW_TEXT)   // (a cheap first check; the host counts its UTF-8 bytes)
          throw new RangeErrorC("d.text: a text is at most " + DRAW_TEXT + " bytes");
        const align = o.align === undefined ? "start" : o.align;
        if (!ALIGNS.includes(align))
          throw new TypeErrorC("d.text: align is \"start\", \"center\" or \"end\"");
        push(["text", num("text", "x", o.x, -C, C), num("text", "y", o.y, -C, C), text,
          o.color === undefined ? "ink" : color("text", "color", o.color), textSize("text", o.size), align,
          o.weight === "bold"]);
      },
      image(src, o) {
        opts("image", o);
        if (typeof src !== "string")
          throw new TypeErrorC("d.image: its first argument is the src, a PNG of the mod's folder (\"images/pin.png\")");
        const size = o.size === undefined ? undefined : num("image", "size", o.size, 0, C);
        const fit = o.fit === undefined ? "contain" : o.fit;
        if (!FITS.includes(fit))
          throw new TypeErrorC("d.image: fit is \"contain\", \"cover\", \"fill\" or \"none\"");
        const w = num("image", "w", o.w === undefined ? size : o.w, 0, C),
          h = num("image", "h", o.h === undefined ? size : o.h, 0, C);
        // (x, y: its top-left; with size alone, its middle, as a marker's)
        const mid = o.w === undefined && o.h === undefined;
        const x = num("image", "x", o.x, -C, C) - (mid ? w / 2 : 0), y = num("image", "y", o.y, -C, C) - (mid ? h / 2 : 0);
        push(["image", src, MathC.max(-C, x), MathC.max(-C, y), w, h, color("image", "tint", o.tint), fit]);
      },
      clip(o, fn) {
        opts("clip", o);
        if (typeof fn !== "function")
          throw new TypeErrorC("d.clip(rect, fn): fn draws what is cut to rect");
        if (clips >= CLIP_DEPTH)
          throw new RangeErrorC("d.clip: clips go " + CLIP_DEPTH + " deep at most");
        push(["clip", num("clip", "x", o.x, -C, C), num("clip", "y", o.y, -C, C), num("clip", "w", o.w, 0, C),
          num("clip", "h", o.h, 0, C)]);
        clips++;
        try {
          fn(d);
        } finally {
          clips--;
          if (cmds.length < CANVAS_CMDS)
            cmds.push(["unclip"]);
          else
            cmds[cmds.length - 1] = ["unclip"];   // (at the cap: its last command makes room for the clip's end)
        }
      },
      measure(text, o) {
        const size = textSize("measure", o && o.size);
        const t = typeof text === "string" ? text : StringC(text);
        // (an estimate: the renderer's font is not the mod's to read. Its letters average about 0.52 em; bold 0.56)
        const em = o && o.weight === "bold" ? 0.56 : 0.52;
        let n = 0;
        for (const ch of t)
          n += ch === " " ? 0.55 : 1;
        return freezeOne({ width: n * em * size, height: size });
      },
    };
    freezeOne(d);
    onDraw(d);
    return cmds;
  }

  const TEXT_SIZES = { small: 21, body: 27, large: 32, title: 36 };
  function textSize(fn, v) {
    if (v === undefined || v === null)
      return TEXT_SIZES.body;
    if (typeof v === "string" && hasOwn.call(TEXT_SIZES, v))
      return TEXT_SIZES[v];
    if (typeof v === "number" && v >= 8 && v <= 96)
      return v;
    throw new TypeErrorC("d." + fn + ": size is \"small\", \"body\", \"large\", \"title\" or a number from 8 to 96");
  }

  /** Canvas: its place in the layout (width, height, grow) and what it draws: onDraw(d) is called when the Canvas renders
   *  (its props changed, or the component around it rendered it again), and the draw list it makes is sent when it
   *  changed. To animate, render it each frame (useFrame). Its drawing throwing is a fault of its component */
  function Canvas(props) {
    const p = {};
    for (const k of keysOf(props))
      if (k !== "onDraw" && k !== "children")
        p[k] = props[k];
    const onDraw = props.onDraw;
    if (onDraw !== undefined && onDraw !== null && typeof onDraw !== "function")
      throw new TypeErrorC("<Canvas>'s onDraw is a function (d) => { d.rect(...) ... }");
    p[DRAW] = onDraw ? record(onDraw, props.width, props.height) : null;
    return element(HostCanvas, p, null);
  }
  internal(Canvas, "Canvas");

  /** Hides the game's own HUD (hearts, buttons, map) while the handle lives: a photo mode's (camera.write). The host gives
   *  `native.hideGameHud()` (a function that shows it again, host/modapi/ui_module.c: the game's 2D layer, counted with
   *  every mod's hides) where the game's HUD can be hidden; without it, this build cannot, and the call says so */
  function hideGameHud() {
    const hide = hasOwn.call(native, "hideGameHud") ? native.hideGameHud : undefined;   // (its own, never one inherited)
    if (typeof hide !== "function")
      throw new L.NotAvailableError("hideGameHud: this game build cannot hide its HUD for a mod yet",
        { feature: "ui.hideGameHud" });
    let show = hide();   // (throws PermissionError without camera.write: the host's check)
    const handle = {
      release() {
        if (show) {
          const s = show;
          show = null;
          s();
        }
      },
    };
    if (DISPOSE)
      define(handle, DISPOSE, { value: handle.release, enumerable: false });
    return freezeOne(handle);
  }

  const finite = (v) => typeof v === "number" && v === v && v !== Infinity && v !== -Infinity;

  /** A position: { x, y, z } (a Vec3, an actor's position) or [x, y, z]; what names it in messages */
  function vec3(v, what) {
    if (isArray(v) && v.length === 3 && finite(v[0]) && finite(v[1]) && finite(v[2]))
      return { x: v[0], y: v[1], z: v[2] };
    if (v !== null && typeof v === "object" && finite(v.x) && finite(v.y) && finite(v.z))
      return { x: v.x, y: v.y, z: v.z };
    throw new TypeErrorC(what + " is a position: { x, y, z } or [x, y, z], metres");
  }

  /** A World's at as the host takes it: { x, y, z }, or { actor: { id, generation } } for an Actor handle, an actor's
   *  snapshot or event (its actor, or its key) or a key ("12.3") */
  function worldAt(v) {
    if (typeof v === "string") {
      const dot = v.indexOf(".");
      const id = +v.slice(0, dot), generation = +v.slice(dot + 1);
      if (dot > 0 && id >= 1 && generation >= 0 && id % 1 === 0 && generation % 1 === 0)
        return { actor: { id, generation } };
      throw new TypeErrorC("<World>'s at is a position, an actor, or an actor's key (\"12.3\"); it was "
        + JSONC.stringify(v));
    }
    if (v !== null && typeof v === "object" && !isArray(v)) {
      const ref = typeof native.actorRef === "function" ? native.actorRef(v) : null;
      if (isArray(ref))
        return { actor: { id: ref[0], generation: ref[1] } };
      if (hasOwn.call(v, "actor") && v.actor !== null && typeof v.actor === "object") {
        const r = typeof native.actorRef === "function" ? native.actorRef(v.actor) : null;
        if (isArray(r))
          return { actor: { id: r[0], generation: r[1] } };
      }
      if (typeof v.key === "string")
        return worldAt(v.key);
    }
    return vec3(v, "<World>'s at");
  }

  /** World: its children placed over the game's picture above a point of the world (at: a position, or an actor the
   *  host follows each frame with no script running), offset metres from it, shown within maxDistance metres of the
   *  camera (30 by default) and faded out over the last `fade` metres, hidden where the scene is in front of it as
   *  `occlude` says; display only (gfx.world, docs/modding/ui.md) */
  function World(props) {
    const p = {};
    for (const k of keysOf(props))
      if (k !== "at" && k !== "offset")
        p[k] = props[k];
    if (props.at === undefined || props.at === null)
      throw new TypeErrorC("<World> needs its at: a position or an actor");
    p.at = worldAt(props.at);
    if (props.offset !== undefined && props.offset !== null)
      p.offset = vec3(props.offset, "<World>'s offset");
    return element(HostWorld, p, null);
  }
  internal(World, "World");

  /** project(position): where a point of the world is on the screen this frame, in the 1920x1080 virtual space (a picture
   *  wider than 16:9 is 1080 high and wider than 1920), with visible false behind the camera or off the picture and behind
   *  true behind the camera (x and y then far off the picture, on the side of the camera the point is on); null
   *  when there is no gameplay view (the title screen, a load). Needs state.read */
  function project(position) {
    if (P && typeof P.has === "function" && !P.has("state.read"))
      throw new L.PermissionError("longshot/ui project(): needs the permission \"state.read\": mod.json's "
        + "\"permissions\" must ask for it, and the player must grant it", { permission: "state.read" });
    const v = vec3(position, "project()'s position");
    if (typeof native.project !== "function")
      throw new L.NotAvailableError("project: this game build cannot place a point on the screen", { feature: "ui.project" });
    const r = native.project(v.x, v.y, v.z);
    if (r === null || r === undefined)
      return null;
    return freezeOne({ x: r.x, y: r.y, visible: !!r.visible, behind: !!r.behind });
  }

  // ---- the modules ----

  const ui = {
    h, Fragment, mount, memo,
    useState, useReducer, useRef, useMemo, useEffect, useGame, useSetting, useEvent, useFrame,
    Row: E.Row, Column: E.Column, Stack: E.Stack, Grid: E.Grid, Scroll: E.Scroll, Spacer: E.Spacer,
    Divider: E.Divider, Tabs, Tab: E.Tab, Section: E.Section,
    Text: E.Text, Image: E.Image, Icon: E.Icon, Badge: E.Badge, Progress: E.Progress, ButtonPrompt,
    Canvas,
    Button: E.Button, Toggle: E.Toggle, Choice: E.Choice, Slider: E.Slider, TextInput: E.TextInput,
    Keybind: E.Keybind, List, SettingRow,
    Hud: E.Hud, Window: E.Window, SettingsPage: E.SettingsPage, DebugPage: E.DebugPage, World, Slot,
    Compare: E.Compare, ModPage: E.ModPage,
    hideGameHud, project,
  };
  const jsxRuntime = { jsx, jsxs: jsx, jsxDEV: jsx, Fragment };

  const seen = new SetC();
  function freeze(o) {
    if (o === null || (typeof o !== "object" && typeof o !== "function") || seen.has(o))
      return o;
    seen.add(o);
    freezeOne(o);
    for (const k of keysOf(o))
      freeze(o[k]);
    return o;
  }
  for (const k of keysOf(ui))
    freeze(ui[k]);
  return { "longshot/ui": freeze(ui), "longshot/ui/jsx-runtime": freeze(jsxRuntime) };
})
