// The fake game's members of a test's `game` (`Longshot.exe mod test`): what runner.js's fake mode adds to the game it
// gives each test, over the fake game's calls (`native.fake(op, args)`, game/crates/modtool/src/testing_game/hooks.rs).
// The mod runs in the game's own engine over the API's own services; the game under them is faked in Rust. What a test
// sets up (a map, Link, flags, settings, permissions) and inspects (the mod's UI as it wrote it) goes through here; what
// it reads of the game (state(), player(), actors(), logs) is the runner's, through the API, as in the real game.
//
// It is one function expression, called once with the runner's `native`, returning { extend(game, runner),
// stepped(kind, info) }: extend gives a test's game these members, stepped is told of the fake game's steps.
(function longshotFakeGame(native) {
  "use strict";

  // A call of the fake game's: its arguments and result as JSON; a failure's text comes back after a "!"
  const call = (op, args) => {
    const r = native.fake(op, args === undefined ? "null" : JSON.stringify(args));
    if (r.charCodeAt(0) === 33)
      throw new Error(r.slice(1));
    return JSON.parse(r);
  };

  // (the realm's Error.prototype is frozen, its name too: an instance's own name is defined, never assigned)
  const named = (e, name) => Object.defineProperty(e, "name", { value: name, writable: true, configurable: true });

  // The error of a start that failed: the engine's text, "PermissionError: ..." as the class and its message
  function startError(why) {
    const m = /^([A-Za-z]*Error): ([^]*)$/.exec(String(why));
    return m ? named(new Error(m[2]), m[1]) : new Error(String(why));
  }

  // ---- the network's servers a test scripts (game.net.server): told after each frame what the mods opened, sent and
  // closed (net.rs takes it from the engine); what they answer is the engine's at the next frame's poll ----

  const servers = new Map();   // (origin -> server)
  const sockets = new Map();   // (connection -> its server's socket)

  function makeServer(origin, local) {
    const connectFns = [];
    const server = {
      origin, local, sockets: [], requests: [],
      on(event, fn) {
        if (event === "connect")
          connectFns.push(fn);
        return server;
      },
      route() { return server; },
    };
    Object.defineProperty(server, "_connect", { value: connectFns });
    return server;
  }

  function makeSocket(ev) {
    const fns = { message: [], close: [] };
    const s = {
      url: ev.url, protocols: ev.protocols, protocol: "", open: false, messages: [],
      on(event, fn) {
        (fns[event] ?? []).push(fn);
        return s;
      },
      send(data) {
        if (s.open)
          call("netPush", typeof data === "string" ? { conn: ev.conn, type: "message", text: data }
            : { conn: ev.conn, type: "message", bytes: Array.from(data) });
        return s;
      },
      close(code = 1000, reason = "") {
        if (s.open) {
          s.open = false;
          call("netPush", { conn: ev.conn, type: "close", code, reason });
        }
        return s;
      },
    };
    Object.defineProperty(s, "_fns", { value: fns });
    return s;
  }

  // ---- longshot/ipc's fake programs (game.ipc): an endpoint is the text the mod connects to, its variable left in.
  // net.rs hands over each IPC open no fake Discord took; here it is reached, or closes as the engine closes it ----

  const listeners = new Map();   // (endpoint -> its onConnect functions)
  const ipcConns = new Map();    // (connection -> the program's end)
  const ipcAttempts = [];
  const unsetVars = new Set();
  let ipcPlatform = "linux";
  let gameStarted = 1700000000;   // (world.rs's, as longshot/time gives it)

  // Why the engine could not reach `endpoint` on this system ("unavailable": the variable not set, unix: on Windows,
  // pipe: elsewhere), or null
  function ipcUnavailable(endpoint) {
    if (endpoint.startsWith("pipe:"))
      return ipcPlatform === "windows" ? null : "pipe: is Windows' only";
    if (ipcPlatform === "windows")
      return "unix: is not on Windows";
    const v = /^unix:(\$[A-Z_]+)/.exec(endpoint);
    return v && unsetVars.has(v[1]) ? `${v[1]} is not set` : null;
  }

  function makeIpcConn(conn, endpoint) {
    const fns = { data: [], close: [] };
    const received = [];
    let closed = false;
    const c = {
      endpoint, received,
      get closed() { return closed; },
      bytes() {
        const out = new Uint8Array(received.reduce((n, b) => n + b.length, 0));
        let at = 0;
        for (const b of received) {
          out.set(b, at);
          at += b.length;
        }
        return out;
      },
      on(event, fn) {
        if (!fns[event])
          throw new TypeError(`ipc connection on("${event}"): "data" or "close"`);
        fns[event].push(fn);
        return c;
      },
      send(bytes) {
        if (closed)
          return false;
        call("netPush", { conn, type: "message", bytes: Array.from(bytes, (b) => b & 255) });
        return true;
      },
      close() {
        if (closed)
          return;
        closed = true;
        ipcConns.delete(conn);
        call("netPush", { conn, type: "close", code: 1000, reason: "" });
      },
    };
    Object.defineProperty(c, "_fns", { value: fns });
    Object.defineProperty(c, "_ended", { value: () => { closed = true; ipcConns.delete(conn); } });
    return c;
  }

  function ipcOpen(ev) {
    ipcAttempts.push(Object.freeze({ frame: call("frame"), mod: ev.mod, endpoint: ev.endpoint }));
    if (ev.taken)
      return;   // (a fake Discord of game.discord() took it, in Rust)
    const why = ipcUnavailable(ev.endpoint);
    const fnsAt = listeners.get(ev.endpoint);
    if (why !== null || !fnsAt) {
      call("netPush", { conn: ev.conn, type: "refuse", result: why !== null ? "unavailable" : "failed",
        reason: why ?? `${ev.endpoint}: nothing listens there` });
      return;
    }
    const c = makeIpcConn(ev.conn, ev.endpoint);
    ipcConns.set(ev.conn, c);
    call("netPush", { conn: ev.conn, type: "opened", protocol: null });
    for (const f of fnsAt)
      f(c);
  }

  let ipcPid = 4242;
  const ipc = {
    listen(endpoint, onConnect) {
      const key = String(endpoint);
      if (!listeners.has(key))
        listeners.set(key, []);
      const fns = listeners.get(key);
      const fn = typeof onConnect === "function" ? onConnect : () => {};
      fns.push(fn);
      return {
        close() {
          const i = fns.indexOf(fn);
          if (i >= 0)
            fns.splice(i, 1);
          if (!fns.length)
            listeners.delete(key);
        },
      };
    },
    unset(variable) {
      if (!["$XDG_RUNTIME_DIR", "$TMPDIR", "$HOME"].includes(variable))
        throw new TypeError(`ipc.unset("${variable}"): "$XDG_RUNTIME_DIR", "$TMPDIR" or "$HOME"`);
      unsetVars.add(variable);
      return ipc;
    },
    /** The game's pid, as longshot/ipc's pid gives it (4242 in the fake game): set it before the mod starts */
    get pid() { return ipcPid; },
    set pid(p) {
      if (!Number.isSafeInteger(p) || p < 1 || p > 0xffffffff)
        throw new TypeError(`ipc.pid = ${p}: a whole number, 1 to 4294967295`);
      call("ipcPid", p);
      ipcPid = p;
    },
    get platform() { return ipcPlatform; },
    set platform(p) {
      if (p !== "linux" && p !== "windows")
        throw new TypeError(`ipc.platform = "${p}": "linux" or "windows"`);
      ipcPlatform = p;
    },
    get attempts() { return ipcAttempts.slice(); },
    connections(endpoint) { return [...ipcConns.values()].filter((c) => c.endpoint === endpoint); },
  };
  Object.freeze(ipc);

  function netStep() {
    for (const ev of call("netTake")) {
      if (ev.type === "ipc") {
        ipcOpen(ev);
        continue;
      }
      const program = ipcConns.get(ev.conn);
      if (program && ev.type === "message") {
        const bytes = ev.bytes === null ? Uint8Array.from(utf8(ev.text ?? "")) : new Uint8Array(ev.bytes);
        program.received.push(bytes);
        for (const f of program._fns.data)
          f(bytes);
        continue;
      }
      if (program && ev.type === "close") {
        program._ended();
        for (const f of program._fns.close)
          f();
        continue;
      }
      if (ev.type === "open") {
        const server = servers.get(ev.origin);
        if (!server || ev.fetch) {
          call("netPush", { conn: ev.conn, type: "close", code: 1006, reason: "" });
          continue;
        }
        const s = makeSocket(ev);
        server.sockets.push(s);
        let ok = true;
        for (const f of server._connect)
          if (f(s) === false)
            ok = false;
        if (!ok) {
          call("netPush", { conn: ev.conn, type: "close", code: 1006, reason: "the server refused the handshake" });
          continue;
        }
        s.open = true;
        sockets.set(ev.conn, s);
        call("netPush", { conn: ev.conn, type: "opened", protocol: s.protocol });
      } else if (ev.type === "message") {
        const s = sockets.get(ev.conn);
        if (!s)
          continue;
        const m = { text: ev.text ?? null, bytes: ev.bytes === null ? null : new Uint8Array(ev.bytes) };
        s.messages.push(m);
        for (const f of s._fns.message)
          f(m);
      } else if (ev.type === "close") {
        const s = sockets.get(ev.conn);
        if (!s)
          continue;
        sockets.delete(ev.conn);
        s.open = false;
        for (const f of s._fns.close)
          f(ev.code, ev.reason);
      }
    }
  }

  const sites = {
    notBuilt(name, why) { call("sitesNotBuilt", { name, why: why ?? null }); return sites; },
    reach(name, args, options) {
      const plain = {};
      for (const [k, v] of Object.entries(args ?? {}))
        plain[k] = typeof v === "bigint" ? v.toString() : v;
      return call("sitesReach", { name, args: plain, answer: options?.answer ?? null });
    },
    value(name) { return call("sitesValue", { name }); },
    get dropped() { return 0; },
  };
  const utf8 = (text) => {
    const out = [];
    for (const ch of text) {
      const c = ch.codePointAt(0);
      if (c < 0x80) out.push(c);
      else if (c < 0x800) out.push(0xc0 | (c >> 6), 0x80 | (c & 63));
      else if (c < 0x10000) out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
      else out.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 63), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
    }
    return out;
  };
  const romfs = {
    get actors() { return call("romfsActors"); },
    set actors(list) { call("romfsActors", { set: list ?? null }); },
    // (a file the game is served: text as UTF-8, or bytes; a .zs file's are its decoded bytes, as the fake reads them)
    add(path, data) {
      const bytes = typeof data === "string" ? utf8(data) : Array.from(data);
      call("romfsAdd", { path: String(path), bytes });
      return romfs;
    },
    remove(path) { call("romfsRemove", { path: String(path) }); return romfs; },
  };
  const net = Object.freeze({
    server(origin, { local = false } = {}) {
      const key = String(origin).replace(/\/+$/, "");
      if (!servers.has(key)) {
        servers.set(key, makeServer(key, !!local));
        call("netServer", { origin: key, local: !!local });
      }
      return servers.get(key);
    },
  });

  // A test's numbers checked before they become JSON (which has no NaN or Infinity): each finite
  function finite(v, path) {
    if (typeof v === "number" && !Number.isFinite(v))
      throw new Error(`${path} must be a finite number`);
    if (v !== null && typeof v === "object")
      for (const [k, x] of Object.entries(v))
        finite(x, `${path}.${k}`);
  }

  let startWaiters = [];
  // (the keys a test pressed since the last frame: the debug page's key opens or closes it at each press, as the
  // Mods tab's key does)
  let pressedKeys = new Set();
  let uiNow = null;
  function debugKeyStep() {
    const key = uiNow?._debugKey;
    if (key && pressedKeys.has(key)) {
      const m = uiNow._mounts.find((x) => x.surface === "debug");
      if (m)
        m.closed ? uiNow.openDebugPage("key") : uiNow.closeDebugPage();
    }
    pressedKeys = new Set();
  }
  // ---- the stand-ins (game.fakeMod): their exports called and their events heard in the test's runtime ----

  let standInsNow = null;   // (the game's stand-ins, by id: { s, exports, listeners })
  let standInThrew = null;  // (what a stand-in's listener threw: the next frames() throws it)
  const described = (x) => (x instanceof Error ? `${x.name}: ${x.message}` : String(x));
  function standInExport(info) {
    const e = standInsNow?.get(info.callee);
    const answer = (ok, v) => call("standInAnswer", { key: info.key, callee: info.callee, name: info.name, ok,
      value: ok && v !== undefined ? v : null, error: ok ? null : described(v) });
    if (!e)
      return answer(false, new Error(`${info.callee} is no stand-in`));
    e.s.calls.push({ caller: info.caller, name: info.name, args: info.args });
    // (the arguments copied, as each call of another mod's export copies them)
    const args = JSON.parse(JSON.stringify(info.args));
    try {
      const r = e.exports[info.name].apply({ caller: info.caller }, args);
      if (r && typeof r.then === "function")
        r.then((v) => answer(true, v), (x) => answer(false, x));
      else
        answer(true, r);
    } catch (x) {
      answer(false, x);
    }
  }
  function standInDeliver(info) {
    const e = standInsNow?.get(info.id);
    if (!e || info.kind !== "event")
      return;
    const [name, data, from] = info.args;
    e.s.heard.push({ name, data, from });
    for (const [full, fn] of e.listeners)
      if (full === name)
        try {
          fn(JSON.parse(JSON.stringify(data)), from);
        } catch (x) {
          standInThrew ??= new Error(`the stand-in ${info.id}'s listener of ${name} threw: ${described(x)}`);
        }
  }

  function stepped(kind, info) {
    if (kind === "export")
      return standInExport(info);
    if (kind === "deliver")
      return standInDeliver(info);
    if (kind === "frame")
      debugKeyStep();
    if (kind === "frame" || kind === "stop")
      netStep();
    if (kind === "start") {
      const w = startWaiters;
      startWaiters = [];
      for (const f of w)
        f(info);
    }
  }

  // ---- the mod's UI as it wrote it: its batches applied to a tree a test reads, and the player's side ----

  const HANDLER = { press: "onPress", change: "onChange", submit: "onSubmit", focus: "onFocus", blur: "onBlur",
    close: "onClose", layout: "onLayout", move: "onMove", resize: "onResize", pointer: "onPointer", open: "onOpen" };
  // (api::services::ui::snapshot::event's numbers)
  const KIND = { press: 1, change: 2, submit: 3, focus: 4, blur: 5, close: 6, layout: 7, move: 9, resize: 10,
    pointer: 11, open: 12 };
  const FULLSCREEN_BODY = Object.freeze({ width: 1920, height: 1080 - 54 - 86 });

  function drawObject(c) {
    switch (c[0]) {
      case "rect": return { op: "rect", x: c[1], y: c[2], w: c[3], h: c[4], fill: c[5], stroke: c[6], lineWidth: c[7],
        radius: c[8] };
      case "line": return { op: "line", x1: c[1], y1: c[2], x2: c[3], y2: c[4], color: c[5], lineWidth: c[6] };
      case "circle": return { op: "circle", x: c[1], y: c[2], r: c[3], fill: c[4], stroke: c[5], lineWidth: c[6] };
      case "path": {
        const points = [];
        for (let i = 0; i < c[1].length; i += 2)
          points.push([c[1][i], c[1][i + 1]]);
        return { op: "path", points, fill: c[2], stroke: c[3], lineWidth: c[4], closed: c[5] };
      }
      case "text": return { op: "text", x: c[1], y: c[2], text: c[3], color: c[4], size: c[5], align: c[6], bold: c[7] };
      case "image": return { op: "image", src: c[1], x: c[2], y: c[3], w: c[4], h: c[5], tint: c[6], fit: c[7] };
      case "clip": return { op: "clip", x: c[1], y: c[2], w: c[3], h: c[4] };
      default: return { op: "unclip" };
    }
  }

  // An event's payload as the renderer posts it: its value's kind and numbers (api::services::ui::snapshot::value)
  function eventValue(p) {
    if (p === null || p === undefined)
      return { valueKind: 0 };
    if (typeof p === "number")
      return { valueKind: 1, a: p };
    if (typeof p === "boolean")
      return { valueKind: 2, a: p ? 1 : 0 };
    if (typeof p === "string")
      return { valueKind: 3, text: p };
    if ("width" in p)
      return { valueKind: 4, a: p.width, b: p.height };
    if ("kind" in p)
      return { valueKind: 6, a: p.x, b: p.y, text: p.kind };
    return { valueKind: 5, a: p.x, b: p.y };
  }

  class Ui {
    constructor(modId) {
      this.modId = modId;
      this._nodes = new Map();
      this._mounts = [];
      this._order = 0;
      this._focused = 0;
      this._debugKey = null;
      this._debugFrom = null;
      this.debugBackTo = null;
      this._commits = 0;
      this._lastBatch = null;
    }

    // the batches the game applied since the last look, applied here
    _sync() {
      for (const text of call("uiBatches")) {
        const batch = JSON.parse(text);
        for (const op of batch) {
          const fn = this["_op_" + op[0]];
          if (typeof fn === "function")
            fn.call(this, op);
        }
        // (the host's own: the mod stopped, its trees gone; no commit of the mod's)
        if (batch.length === 1 && batch[0][0] === "gone")
          continue;
        this._commits++;
        this._lastBatch = batch;
      }
    }

    get commits() { this._sync(); return this._commits; }
    get lastBatch() { this._sync(); return this._lastBatch; }

    _op_create(a) {
      this._nodes.set(a[1], { id: a[1], type: a[2], props: { ...(a[3] ?? {}) }, text: "", children: [], parent: null,
        slot: null, draw: null });
    }
    _op_set(a) {
      const n = this._nodes.get(a[1]);
      for (const [k, v] of Object.entries(a[2] ?? {}))
        if (v === null)
          delete n.props[k];
        else
          n.props[k] = v;
    }
    _op_text(a) {
      this._nodes.get(a[1]).text = a[2];
    }
    _op_insert(a) {
      const parent = this._nodes.get(a[1]), n = this._nodes.get(a[2]);
      this._unlink(n);
      const at = a[3] === 0 ? parent.children.length : parent.children.indexOf(a[3]);
      parent.children.splice(at < 0 ? parent.children.length : at, 0, n.id);
      n.parent = parent.id;
    }
    _unlink(n) {
      if (n.parent) {
        const p = this._nodes.get(n.parent);
        p.children.splice(p.children.indexOf(n.id), 1);
        n.parent = null;
      }
    }
    _op_remove(a) {
      const n = this._nodes.get(a[1]);
      if (!n)
        return;
      this._unlink(n);
      const drop = (x) => {
        this._mounts = this._mounts.filter((m) => m.node !== x.id);
        this._nodes.delete(x.id);
        for (const c of x.children)
          drop(this._nodes.get(c));
      };
      drop(n);
    }
    _op_reset() {
      for (const n of [...this._nodes.values()])
        if (n.parent === null && this._nodes.has(n.id))
          this._op_remove(["remove", n.id]);
    }
    _op_gone() {
      this._op_reset();
      this._mounts = [];
    }
    _op_unmount(a) {
      this._mounts = this._mounts.filter((m) => m.node !== a[1]);
    }
    _op_mount(a) {
      const n = this._nodes.get(a[1]);
      const surface = a[2];
      const opts = { ...(a[3] ?? {}) };
      if (surface === "window" && !opts.id)
        opts.id = n.props.id;
      const others = this._mounts.filter((m) => m.node !== n.id);
      const m = { node: n.id, surface, opts, order: ++this._order, closed: surface === "debug" };
      this._mounts = [...others, m];
      if (surface === "window" && opts.focus === true)
        this._focused = n.id;
    }
    _op_slot(a) {
      this._nodes.get(a[1]).slot = a[2];
    }
    _op_draw(a) {
      this._nodes.get(a[1]).draw = a[2].length ? a[2] : null;
    }

    // ---- what a test reads ----

    node(id) {
      this._sync();
      const n = this._nodes.get(id);
      if (!n)
        return null;
      const ui = this;
      return {
        id: n.id, type: n.type, props: { ...n.props }, text: n.text, slot: n.slot, parent: n.parent,
        get children() { return n.children.map((c) => ui.node(c)); },
      };
    }
    focused() {
      this._sync();
      const m = this._mounts.find((x) => x.node === this._focused && x.surface === "window" && !x.closed);
      return m ? m.opts.id : null;
    }
    hasFocusedWindow() {
      return this.focused() !== null || this._mounts.some((m) => m.surface === "debug" && !m.closed
        && this._focused === m.node);
    }
    /** Each World root as the game's host places it this frame: its mount's point, offset and range (as the mod
     *  mounted it), and where the host put it on the picture (the service's snapshot, through the game's camera). */
    worlds() {
      this._sync();
      const placed = call("uiPlaced");
      return this._mounts.filter((m) => m.surface === "world").sort((a, b) => a.order - b.order).map((m) => {
        const n = this._nodes.get(m.node);
        const el = n?.type === "World" ? n.props : {};
        const far = m.opts.maxDistance ?? el.maxDistance ?? 60;
        const p = placed[String(m.node)] ?? {};
        return {
          root: this.node(m.node),
          at: m.opts.at ?? el.at ?? null,
          offset: m.opts.offset ?? el.offset ?? { x: 0, y: 0, z: 0 },
          maxDistance: far,
          fade: m.opts.fade ?? el.fade ?? far / 5,
          occlude: m.opts.occlude ?? el.occlude ?? "fade",
          occluded: false,
          billboard: el.billboard === true,
          metres: el.metres ?? 0,
          visible: p.visible ?? false,
          point: p.point ?? null,
          x: p.x ?? 0, y: p.y ?? 0, fx: p.fx ?? 0, fy: p.fy ?? 0, depth: p.depth ?? 0, alpha: p.alpha ?? 0,
          metresPx: p.metresPx ?? 0,
        };
      });
    }
    mounts() {
      this._sync();
      const focused = this.focused();
      return this._mounts.slice().sort((a, b) => a.order - b.order)
        .map((m) => ({ surface: m.surface, root: this.node(m.node), id: m.opts.id ?? null, opts: { ...m.opts },
          open: !m.closed, focused: m.surface === "window" && focused !== null && m.opts.id === focused }));
    }
    /** An image as the game shows it: `{ src, state: "ready" | "failed" | "loading", width, height, bytes, why }`, the
     *  renderer's (the last snapshot's) and, failed, why in the game's words (its log's line). target: an Image node,
     *  a query (find's, an Image by default), or a src */
    image(target) {
      this._sync();
      let n;
      if (typeof target === "string")
        n = [...this._nodes.values()].find((x) => x.type === "Image" && x.props.src === target);
      else
        n = this._raw(typeof target === "object" && target !== null && "id" in target ? target
          : this.find(target ?? { type: "Image" }));
      if (!n || n.type !== "Image")
        throw new Error(n ? `node ${n.id} is a ${n.type}, not an Image` : `the mod's UI shows no image "${target}"`);
      return this._image(n, call("uiImages"));
    }
    /** Every image the mod's tree shows, as image() gives each */
    images() {
      this._sync();
      const shown = call("uiImages");
      return [...this._nodes.values()].filter((n) => n.type === "Image" && shown[String(n.id)])
        .map((n) => this._image(n, shown));
    }
    _image(n, shown) {
      const src = n.props.src;
      const im = shown[String(n.id)];
      if (!im)
        throw new Error(`the game shows no picture for Image ${n.id} ("${src}") yet`);
      const out = { src, state: im.state };
      if (im.state === "ready")
        Object.assign(out, { width: im.width, height: im.height, bytes: im.bytes });
      if (im.state === "failed") {
        const tail = `its image ${src} is not shown: `;
        const line = call("hostLogs").map((l) => l.text).reverse().find((t) => t.includes(tail));
        out.why = line ? line.slice(line.indexOf(tail) + tail.length) : "";
      }
      return out;
    }
    /** The HUD roots shown: while the game hides its own HUD, only those mounted with hideWithGame false (the UI
     *  service's rule, read from the game at once as the host's layer reads it) */
    hud() {
      const hidden = call("hudHidden");
      return this.mounts().filter((m) => m.surface === "hud" && !(hidden && m.opts.hideWithGame !== false))
        .map((m) => m.root);
    }
    window(id) {
      return this.mounts().find((m) => m.surface === "window" && m.id === id) ?? null;
    }
    windows() {
      return this.mounts().filter((m) => m.surface === "window" && m.open);
    }
    settingsPage() {
      return this.mounts().find((m) => m.surface === "settings")?.root ?? null;
    }
    debugPage() {
      this._sync();
      const m = this._mounts.find((x) => x.surface === "debug");
      if (!m)
        return null;
      const n = this._nodes.get(m.node);
      return { root: this.node(m.node), title: n.props.title ?? "", open: !m.closed, from: m.closed ? null
        : this._debugFrom };
    }
    fills() {
      return this.mounts().filter((m) => m.surface === "slot").map((m) => ({ mod: m.opts.mod, name: m.opts.name,
        root: m.root }));
    }
    _shown() {
      this._sync();
      return this._mounts.filter((m) => m.surface !== "slot" && !m.closed).sort((a, b) => a.order - b.order)
        .map((m) => this._nodes.get(m.node));
    }
    _kids(n) {
      const kids = n.children.map((c) => this._nodes.get(c));
      if (n.slot)
        for (const m of this._mounts.slice().sort((a, b) => a.order - b.order))
          if (m.surface === "slot" && m.opts.mod === this.modId && m.opts.name === n.slot)
            kids.push(this._nodes.get(m.node));
      return kids;
    }
    text(of) {
      this._sync();
      const parts = [];
      const walk = (n) => {
        if (n.type === "Text" && n.text)
          parts.push(n.text);
        for (const c of this._kids(n))
          walk(c);
      };
      for (const n of of ? [this._raw(of)] : this._shown())
        walk(n);
      return parts.join(" ");
    }
    _raw(x) {
      this._sync();
      const id = typeof x === "number" ? x : x?.id;
      const n = this._nodes.get(id);
      if (!n)
        throw new Error(`no node ${id} in the mod's UI`);
      return n;
    }
    _matcher(q) {
      const inside = (n) => n.type === "Text" ? n.text : this.text(n.id);
      const plain = (n) => (n.type === "Text" || n.type === "Button" || n.type === "Badge")
        && !(n.type === "Text" && ["Button", "Badge"].includes(this._nodes.get(n.parent ?? 0)?.type));
      if (typeof q === "string")
        return (n) => plain(n) && inside(n) === q;
      if (q instanceof RegExp)
        return (n) => plain(n) && q.test(inside(n));
      if (q && typeof q === "object")
        return (n) => {
          if (q.type !== undefined && n.type !== q.type)
            return false;
          if (q.text !== undefined) {
            const t = inside(n);
            if (q.text instanceof RegExp ? !q.text.test(t) : t !== q.text)
              return false;
          }
          for (const k of ["label", "title", "id", "placeholder"])
            if (q[k] !== undefined && n.props[k] !== q[k])
              return false;
          for (const [k, v] of Object.entries(q.props ?? {}))
            if (JSON.stringify(n.props[k]) !== JSON.stringify(v))
              return false;
          return true;
        };
      throw new Error("a query is a text, a RegExp or {type, text, label, title, id, props}");
    }
    findAll(query, { within } = {}) {
      this._sync();
      const match = this._matcher(query);
      const out = [];
      const walk = (n) => {
        if (match(n))
          out.push(this.node(n.id));
        for (const c of this._kids(n))
          walk(c);
      };
      for (const n of within ? [this._raw(within)] : this._shown())
        walk(n);
      return out;
    }
    find(query, options) {
      const all = this.findAll(query, options);
      if (all.length !== 1)
        throw new Error(`${all.length ? all.length + " nodes match" : "no node matches"} `
          + `${query instanceof RegExp ? String(query) : JSON.stringify(query)} in the mod's UI:\n`
          + `${this.toString() || "(nothing shown)"}`);
      return all[0];
    }
    query(query, options) {
      const all = this.findAll(query, options);
      return all.length ? all[0] : null;
    }
    canvas(target) {
      const n = this._raw(typeof target === "object" && target !== null && "id" in target ? target
        : this.find(target ?? { type: "Canvas" }));
      if (n.type !== "Canvas")
        throw new Error(`node ${n.id} is a ${n.type}, not a Canvas`);
      return (n.draw ?? []).map(drawObject);
    }
    toString() {
      this._sync();
      const lines = [];
      const walk = (n, indent) => {
        const props = Object.entries(n.props).map(([k, v]) => v === true ? k : `${k}=${JSON.stringify(v)}`).join(" ");
        lines.push(`${indent}${n.type}${props ? " {" + props + "}" : ""}${n.type === "Text" ? " " + JSON.stringify(n.text)
          : ""}${n.slot ? " [slot " + n.slot + "]" : ""}${n.type === "Canvas" ? ` [${(n.draw ?? []).length} commands]` : ""}`);
        for (const c of this._kids(n))
          walk(c, indent + "  ");
      };
      for (const m of this._mounts.slice().sort((a, b) => a.order - b.order)) {
        if (m.closed || (m.surface === "slot" && m.opts.mod === this.modId))
          continue;
        lines.push(`[${m.surface}${m.opts.id ? " " + m.opts.id : ""}${m.surface === "slot" ? " " + m.opts.mod + "#"
          + m.opts.name : ""}]`);
        walk(this._nodes.get(m.node), "  ");
      }
      return lines.join("\n");
    }

    // ---- the player's side: events the game takes at the mod's next frame ----

    _send(id, name, payload) {
      call("uiPost", { node: id, kind: KIND[name], ...eventValue(payload) });
    }
    _target(target) {
      return typeof target === "object" && target !== null && !(target instanceof RegExp) && "id" in target
        && this._nodes.get(target.id)?.type === target.type ? this._raw(target) : this._raw(this.find(target));
    }
    _post(target, name, payload) {
      const n = this._target(target);
      if (!n.props[HANDLER[name]])
        throw new Error(`the ${n.type} (node ${n.id}) takes no ${name} events: it has no ${HANDLER[name]}, so the game `
          + "would send it none");
      if (n.props.disabled && name !== "layout")
        throw new Error(`the ${n.type} (node ${n.id}) is disabled: the player cannot reach it`);
      let root = n;
      while (root.parent)
        root = this._nodes.get(root.parent);
      const m = this._mounts.find((x) => x.node === root.id);
      if (name !== "layout" && (!m || m.surface === "hud" || m.surface === "world" || m.closed))
        throw new Error(`the ${n.type} (node ${n.id}) is ${!m ? "not on the screen" : m.closed ? "in a closed window"
          : m.surface === "world" ? "on a World root, which never takes input" : "on the HUD, which never takes input"}: `
          + "the player cannot reach it");
      this._send(n.id, name, payload);
      return n;
    }
    press(target, index) {
      const n = this._target(target);
      if (n.type === "List" && !(Number.isInteger(index) && index >= 0 && index < n.children.length))
        throw new Error(`press(list, index): an item's index, 0 to ${n.children.length - 1}`);
      this._post(n, "press", n.type === "List" ? index : null);
      return this;
    }
    change(target, value) {
      this._post(target, "change", value);
      return this;
    }
    submit(target, text) {
      const n = this._target(target);
      if (text !== undefined && n.props.onChange)
        this._send(n.id, "change", text);
      this._post(n, "submit", text ?? n.props.value ?? "");
      return this;
    }
    focus(target) {
      this._post(target, "focus", null);
      return this;
    }
    blur(target) {
      this._post(target, "blur", null);
      return this;
    }
    layout(target, size) {
      if (!size) {
        const n = this._target(target);
        if (n.type !== "DebugPage" && (n.type !== "Window" || !n.props.fullscreen))
          throw new Error(`layout(): the ${n.type} (node ${n.id}) needs a size: only a fullscreen Window's (or a `
            + "DebugPage's) is the screen's");
        size = { ...FULLSCREEN_BODY };
      }
      this._post(target, "layout", { width: size.width, height: size.height });
      return this;
    }
    close(windowId) {
      this._sync();
      const m = this._mounts.find((x) => x.surface === "window" && x.opts.id === windowId);
      if (!m)
        throw new Error(`no window "${windowId}" is mounted`);
      if (m.closed)
        throw new Error(`the window "${windowId}" is closed already`);
      m.closed = true;
      if (this._focused === m.node)
        this._focus(0);
      this._send(m.node, "close", null);
      return this;
    }
    click(windowId) {
      this._sync();
      const m = this._mounts.find((x) => x.surface === "window" && x.opts.id === windowId);
      if (!m || m.closed)
        throw new Error(`no window "${windowId}" is open`);
      this._focus(m.node);
      return this;
    }
    /** The focus moved: the renderer takes the player's input from the game while a mod's window has it
     *  (modui_captures_input), and gives it back when none does */
    _focus(node) {
      this._focused = node;
      call("uiCaptures", this.hasFocusedWindow());
    }
    clickOutside() {
      this._focus(0);
      return this;
    }
    openDebugPage(from = "mods") {
      this._sync();
      if (from !== "mods" && from !== "key")
        throw new Error(`openDebugPage(from): "mods" (its Debug line in the Mods tab) or "key", not ${JSON.stringify(from)}`);
      const m = this._mounts.find((x) => x.surface === "debug");
      if (!m)
        throw new Error("the mod has no debug page mounted: its page in the Mods tab has no Debug line");
      if (from === "key" && !this._debugKey)
        throw new Error("no key opens the debug page: its Open debug page key is unset until the player sets one "
          + "(game.ui.setDebugKey)");
      if (!m.closed)
        throw new Error("the debug page is open already");
      m.closed = false;
      this._debugFrom = from;
      this._focus(m.node);
      this._send(m.node, "open", null);
      return this;
    }
    closeDebugPage() {
      this._sync();
      const m = this._mounts.find((x) => x.surface === "debug");
      if (!m || m.closed)
        throw new Error("the debug page is not open");
      m.closed = true;
      if (this._focused === m.node)
        this._focus(0);
      this.debugBackTo = this._debugFrom === "mods" ? "mods" : "game";
      this._debugFrom = null;
      this._send(m.node, "close", null);
      return this.debugBackTo;
    }
    setDebugKey(key) {
      if (key !== null && (typeof key !== "string" || !key))
        throw new Error("setDebugKey(key): a key's name, such as \"F9\", or null");
      this._debugKey = key;
      return this;
    }
    back() {
      const id = this.focused();
      if (id !== null) {
        this.close(id);
        return id;
      }
      const d = this._mounts.find((m) => m.surface === "debug" && !m.closed && this._focused === m.node);
      if (d) {
        this.closeDebugPage();
        return "debug";
      }
      return null;
    }
  }

  // ---- a test's game ----

  // A fault as the runner reads it from the mod's log ("fault in longshot/game update listener: TypeError: ..."), as
  // the fake game's tests name it: where ("game.update"), the error's class and its message
  function faultOf(f) {
    const w = /^longshot\/([a-z]+) ([A-Za-z.]+) (listener|filter)$/.exec(f.where);
    const where = w ? `${w[1]}.${w[2]}` : f.where;
    const m = /^([A-Za-z]*Error|Timeout|InternalError|Fault): ([^]*)$/.exec(f.message);
    return { ...f, where, name: m ? m[1] : "Error", message: m ? m[2] : f.message };
  }

  function extend(g, runner) {
    const self = runner.self;
    const info = call("info");
    const ui = new Ui(info.id);
    // (UI2's helpers: a target is a node (as tree() and find() give it), a node id or a text shown; each acts as the
    //  player at a present of its own)
    const ui2Nodes = (surface) => {
      const out = [];
      const walk = (n, r, parent) => {
        if (!n)
          return;
        const node = { ...n, mod: r.mod, root: r.root, surface: r.surface, parent };
        out.push(node);
        for (const c of n.children ?? [])
          walk(c, r, n.id);
      };
      for (const r of call("ui2.tree"))
        if (!r.closed && (surface === undefined || r.surface === surface))
          walk(r.node, r, 0);
      return out;
    };
    const ui2Text = (n) => {
      const parts = [];
      const walk = (x) => {
        if (x.kind === "Text" && x.text)
          parts.push(x.text);
        for (const c of x.children ?? [])
          walk(c);
      };
      walk(n);
      return parts.join(" ");
    };
    const ui2Match = (q) => {
      if (typeof q === "string")
        return (n) => n.kind === "Text" && n.text === q;
      if (q instanceof RegExp)
        return (n) => n.kind === "Text" && q.test(n.text ?? "");
      if (q && typeof q === "object")
        return (n) => {
          if (q.kind !== undefined && n.kind !== q.kind)
            return false;
          if (q.text !== undefined) {
            const t = n.kind === "Text" ? n.text ?? "" : ui2Text(n);
            if (q.text instanceof RegExp ? !q.text.test(t) : t !== q.text)
              return false;
          }
          const props = n.props ?? {};
          for (const k of ["focusKey", "label", "title", "name", "of"])
            if (q[k] !== undefined && props[k] !== q[k])
              return false;
          for (const [k, v] of Object.entries(q.props ?? {}))
            if (JSON.stringify(props[k]) !== JSON.stringify(v))
              return false;
          return true;
        };
      throw new Error("a UI2 query is a text, a RegExp or { kind, text, focusKey, label, title, name, of, props }");
    };
    let all0 = new Map();   // (the nodes by "mod:id", for within's walk up)
    const ui2FindAll = (q, within) => {
      const all = within ? ui2Nodes().filter((n) => {
        for (let at = n; at; at = all0.get(`${at.mod}:${at.parent}`))
          if (at.mod === within.mod && at.id === within.id)
            return true;
        return false;
      }) : ui2Nodes();
      return all.filter(ui2Match(q));
    };
    const ui2Index = () => {
      all0 = new Map(ui2Nodes().map((n) => [`${n.mod}:${n.id}`, n]));
    };
    const ui2Target = (t) => (t && typeof t === "object" && "id" in t ? { mod: t.mod, id: t.id } : t);
    const ui2Win = (w) => (w && typeof w === "object" ? { mod: w.mod, root: w.root ?? w.id } : w);
    const ui2Only = (kind, t) => {   // (a node of that kind: the one given, or the only one shown)
      if (t !== undefined)
        return ui2Target(t);
      ui2Index();
      const all = ui2FindAll({ kind });
      if (all.length !== 1)
        throw new Error(`${all.length ? all.length + " " + kind + "s are" : "no " + kind + " is"} shown: name one`);
      return { mod: all[0].mod, id: all[0].id };
    };
    const ui2Image = (t) => {
      let src = typeof t === "string" ? t : call("ui2.imageOf", ui2Only("Image", t)).src;
      const st = call("ui2.imageState", src);
      if (!st)
        throw new Error(`the mod's UI shows no image "${src}"`);
      const out = { src, state: st.state };
      if (st.state === "ready")
        Object.assign(out, { width: st.width, height: st.height, bytes: st.bytes });
      if (st.state === "failed") {
        const tail = `its image ${src} is not shown: `;
        const line = call("hostLogs").map((l) => l.text).reverse().find((x) => x.includes(tail));
        out.why = line ? line.slice(line.indexOf(tail) + tail.length) : "";
      }
      return out;
    };
    const ui2Debug = (mod) => {
      const r = call("ui2.tree").find((x) => x.surface === "debug" && (mod === undefined ? true : x.mod === mod));
      if (!r)
        return null;
      const h = call("ui2.hosted");
      return { mod: r.mod, root: r.node, title: r.node?.props?.title ?? "",
        open: h !== null && h.mod === r.mod && h.root === r.root };
    };
    const ui2 = Object.freeze({
      tree: () => call("ui2.tree"),
      /** Every node of the roots shown (a surface's alone, when given), depth first, each with its mod, root, surface and
       *  parent's id. */
      nodes: (surface) => ui2Nodes(surface),
      findAll: (query, options) => {
        ui2Index();
        return ui2FindAll(query, options?.within);
      },
      find: (query, options) => {
        ui2Index();
        const all = ui2FindAll(query, options?.within);
        if (all.length !== 1)
          throw new Error(`${all.length ? all.length + " nodes match" : "no node matches"} `
            + `${query instanceof RegExp ? String(query) : JSON.stringify(query)} in UI2's trees`);
        return all[0];
      },
      query: (query, options) => {
        ui2Index();
        return ui2FindAll(query, options?.within)[0] ?? null;
      },
      /** The text under a node, or of every root shown, joined by spaces. */
      text: (of) => (of ? ui2Text(of) : ui2Nodes().filter((n) => n.parent === 0).map(ui2Text).join(" ")),
      layout: (target) => call("ui2.layout", ui2Target(target)),
      press: (target) => { call("ui2.press", ui2Target(target)); },
      click: (target) => { call("ui2.click", ui2Target(target)); },
      /** The player gives a control a value at once: a Slider's or a Choice's number, a Tabs' tab, a List's row, a
       *  TextInput's text, a Keybind's key. */
      change: (target, value) => { call("ui2.change", { target: ui2Target(target), value }); },
      /** The player confirms a control at once (a Pressable pressed, wherever it is scrolled). */
      activate: (target) => { call("ui2.activate", { target: ui2Target(target) }); },
      /** A TextInput's text given and submitted (its Enter). */
      submit: (target, text) => { call("ui2.submit", { target: ui2Target(target), text: text ?? "" }); },
      /** Delete on a control: its default asked for. */
      reset: (target) => { call("ui2.reset", { target: ui2Target(target) }); },
      /** The page the Insert menu hosts: a mod's settings page (or its debug page), its input the menu's; null: none. */
      host: (mod, surface) => { call("ui2.host", mod === null ? null : { mod, surface: surface ?? "settings" }); },
      /** How a node is drawn: { color, background, fontSize, fontWeight, opacity }, its colours as color() gives one. */
      look: (target) => call("ui2.look", ui2Target(target)),
      /** A colour ("#rrggbb", "#rrggbbaa", "$token") as the theme draws it: linear light, premultiplied. */
      color: (text) => call("ui2.color", text),
      nav: (dir) => { call("ui2.nav", dir); },
      type: (text) => { call("ui2.type", text); },
      key: (vk) => { call("ui2.key", vk); },
      focused: () => call("ui2.focused"),
      /** The picture as the reference renderer draws it: a PNG's bytes. */
      snapshot: () => new Uint8Array(call("ui2.snapshot")),
      /** The windows open, back to front: { mod, root, title, open, focused, x, y, width, height } (target px). */
      windows: () => call("ui2.windows").filter((w) => w.open),
      /** Each World root and where the game's host placed it this frame: { root, visible, x, y, fx, fy, depth, alpha,
       *  point } (x and y target px; point its world point, offset included; not visible: behind the camera, too far,
       *  off the picture). */
      worlds: () => call("ui2.worlds"),
      /** A window by its title (open or closed by the player), or null. */
      window: (title) => call("ui2.windows").find((w) => w.title === title) ?? null,
      /** The player presses a window's close box (a window as windows() gives it, or its title). */
      close: (w) => { call("ui2.close", { target: ui2Win(w) }); },
      /** The player drags a window's title bar by dx, dy target px. */
      move: (w, dx, dy) => { call("ui2.move", { target: ui2Win(w), dx, dy }); },
      /** The player drags a resizable window's grip by dx, dy target px. */
      resize: (w, dx, dy) => { call("ui2.resize", { target: ui2Win(w), dx, dy }); },
      /** The player clicks where no window is: the input back to the game, the windows left open. */
      clickOutside: () => { call("ui2.clickOutside"); },
      /** A Canvas's draw list as the game draws it (the only Canvas shown, or the one given): its commands as objects,
       *  their colours as color() gives one. */
      canvas: (target) => call("ui2.canvas", ui2Only("Canvas", target)),
      /** An image as the game has it: { src, state: "ready" | "failed" | "loading", width, height, bytes, why }; target
       *  an Image node, its src, or none: the only Image shown. */
      image: (target) => ui2Image(target),
      /** The debug page mounted (the first, by mod): { mod, root, title, open }, its root a node; null none. */
      debugPage: () => ui2Debug(),
      /** The player opens a mod's debug page (this one's by default), as its key does; closeDebug() closes it. */
      openDebug: (mod) => { call("ui2.host", { mod: mod ?? info.id, surface: "debug" }); },
      closeDebug: () => { call("ui2.host", null); },
      /** The batches the mod's UI committed so far. */
      get commits() { return call("ui2.batches", info.id).count; },
      /** The last one's changes: [op, id] each (["text", id, text] a Text's). */
      get lastBatch() { return call("ui2.batches", info.id).last; },
    });
    uiNow = ui;
    let stoppedByTest = false;
    const status = () => call("status");
    // (the mod's log from its start, as the runner reads it in the game; its faults apart)
    const log = () => call("logs");
    const faultsIn = (lines) => lines.filter((l) => /^fault in /.test(l.text)).map((l) => {
      const t = l.text.replace(/^fault in /, "");
      const at = t.indexOf(": ");
      return faultOf({ frame: l.frame, time: 0, where: at < 0 ? t : t.slice(0, at), name: "Fault",
        message: at < 0 ? t : t.slice(at + 2), stack: "" });
    });
    const faults = () => faultsIn(log());
    const shown = (lines) => lines.filter((l) => !/^fault in |^stopped after /.test(l.text));
    // (the mods beside this one: the stand-ins by id, { s, exports, listeners }, and the added mods' games)
    const standIns = new Map();
    standInsNow = standIns;
    standInThrew = null;
    const added = new Map();
    function fakeMod(id, spec = {}) {
      const exports = spec.exports ?? {};
      for (const [k, f] of Object.entries(exports))
        if (typeof f !== "function")
          throw new TypeError(`fakeMod("${id}"): its export ${k} is a function`);
      const manifest = Object.freeze(call("fakeMod", { id, spec: { name: spec.name, version: spec.version,
        permissions: spec.permissions, claims: spec.claims, net: spec.net, exports: Object.keys(exports) } }));
      const ask = (a) => call("standIn", { id, ...a });
      const listeners = [];
      const s = {
        get manifest() { return manifest; },
        get running() { return ask({ ask: "running" }); },
        calls: [],
        heard: [],
        emit(name, data) { ask({ ask: "emit", name, data: data ?? null }); return s; },
        on(fullName, fn) {
          if (typeof fn !== "function")
            throw new TypeError(`on("${fullName}", fn): fn is a function`);
          listeners.push([fullName, fn]);
          ask({ ask: "listen", full: fullName });
          return s;
        },
        addEntry(registry, entry) {
          const handle = ask({ ask: "add", registry, entry: entry ?? null });
          let removed = false;
          return () => {
            if (!removed) {
              removed = true;
              ask({ ask: "remove", handle });
            }
          };
        },
        stop() { ask({ ask: "stop" }); return s; },
      };
      standIns.set(id, { s, exports, listeners });
      return s;
    }
    function addMod(dir, options = {}) {
      for (const k of Object.keys(options))
        if (k !== "grant" && k !== "off")
          throw new Error(`addMod("${dir}", { ${k} }): not in the fake game yet (grant and off are)`);
      const r = call("addMod", { dir, options: { grant: options.grant, off: options.off } });
      const ask = (a) => call("added", { id: r.id, ask: a });
      const lines = () => call("logs", { mod: r.id });
      const m = {
        get id() { return r.id; },
        get modDir() { return r.modDir; },
        get manifest() { return r.manifest; },
        get logs() { return shown(lines()); },
        get faults() { return faultsIn(lines()); },
        get granted() { return new Set(ask("granted")); },
        get started() { return !["starting", "off"].includes(ask("state")); },
        get stopped() { return ["stopped", "failed"].includes(ask("state")); },
        /** Why the game did not load it ("dependency-disabled: <id>"), or null */
        get notLoaded() { return ask("notLoaded"); },
        stop() { ask("stop"); return m; },
      };
      added.set(r.id, m);
      return m;
    }
    // (mods.json's switches and longshot_options.ini's lines the test gives before the start; whether the mod is off)
    let switches = {};
    let optionsFile = {};
    let turnedOff = false;
    /** The start's switch, as the loader takes it: mods.json's entry; else, once, a system mod's legacySwitch line (an
     *  entry written when it is not its default, on); the options file's lines written first, for its settings */
    function switchAtStart() {
      for (const [key, text] of Object.entries(optionsFile))
        call("setOptionsLine", { key, text: String(text) });
      const legacy = info.manifest?.system?.legacySwitch;
      const required = info.manifest?.system?.required === true;
      if (required) {
        delete switches[info.id];
      } else if (!(info.id in switches) && typeof legacy === "string" && legacy in optionsFile) {
        const was = String(optionsFile[legacy]).trim();
        if (was === "0")
          switches[info.id] = false;
      }
      if (switches[info.id] === false) {
        turnedOff = true;
        call("switch", false);
      }
    }
    let faultsTold = 0;   // (the faults a frames() call threw already: a strict game throws each new one once)
    let strict = true;    // (a lenient game, game.fresh({ strict: false }), throws none: the game's own rules act)
    const input = Object.freeze({
      setPad(pad) { call("setPad", pad ?? {}); return self(); },
      holdKey(name) { call("holdKey", name); pressedKeys.add(name); return self(); },
      releaseKey(name) { call("releaseKey", name); return self(); },
      movePointer(dx, dy) { call("movePointer", { dx, dy }); return self(); },
      // (whether a mod's window has the input: the game then reads nothing of the pad)
      get gameReads() { return call("gameReads", uiNow?.hasFocusedWindow() ?? false); },
      get presses() { return call("presses"); },
      get rumbles() { return call("rumbles"); },
    });
    // (each returns itself, for chaining: game.menu.declare(...).open())
    const menu = Object.freeze({
      declare(decls) { call("menuDeclare", decls ?? []); return menu; },
      setRow(key, state) { call("menuSetRow", { key, state: state ?? {} }); return menu; },
      setText(key, value, text) { call("menuSetText", { key, value, text }); return menu; },
      /** The menu's language as a code ("pt-BR"): what longshot/i18n looks texts up in (en until set) */
      setLang(code) { call("menuSetText", { key: "menu_language", value: 0x7FFF0010, text: String(code) }); return menu; },
      open(on = true) { call("menuOpen", !!on); return menu; },
      get asked() { return call("menuAsked"); },
      /** How often the mod read the renderer's settings: { decls, rows, texts } */
      get reads() { return call("menuReads"); },
      /** The declarations' read held back (true), as a renderer still busy at its start, or let go */
      hold(on = true) { call("menuHold", !!on); return menu; },
    });
    const modsTab = Object.freeze({
      put(tab) { call("modsTabPut", tab ?? {}); return modsTab; },
      edits() { return call("modsTabEdits"); },
    });
    const camera = Object.freeze({
      set(view) { call("cameraSet", view ?? null); return self(); },
      get view() { return call("cameraView"); },
    });
    const members = {
      get input() { return input; },
      get camera() { return camera; },
      get faults() { return faults(); },
      get logs() { return shown(log()); },
      /** One of Longshot's system mods (game/mods/<name>): it holds what it lists, mods.inspect and mods.control too */
      get system() { return call("system"); },
      /** What a system mod's mods.control calls asked, in order (the fake game switches nothing itself) */
      get controls() { return call("controls"); },
      /** The numbers inspect() gives for a mod from now on, each over the last given (the fake game times nothing) */
      modStats(id, stats) {
        call("modStats", { id, stats: stats ?? {} });
        return self();
      },
      /** A mod stood in by plain functions (its exports, permissions, claims), before the first frame */
      fakeMod(id, spec) { return fakeMod(id, spec); },
      /** Another mod run in this game from its folder (relative to this mod's), before the first frame: its game */
      addMod(dir, options) { return addMod(dir, options); },
      /** A mod of this game by id (this one, an added one, a stand-in), or null */
      mod(id) {
        if (id === info.id)
          return self();
        return standIns.get(id)?.s ?? added.get(id) ?? null;
      },
      get modDir() { return info.modDir; },
      get manifest() { return info.manifest; },
      get frame() { return call("frame"); },
      get started() { return status().started; },
      get stopped() { return stoppedByTest || status().stopped !== null; },
      get ui() { return ui; },
      /** UI2 (longshot/ui), laid out and drawn headless as the game does (game/crates/modtool/src/testing_game/ui2.rs). */
      get ui2() { return ui2; },
      /** The Insert menu as the renderer declares it (longshot/settings-host): declarations, rows, texts, whether it is
       *  open, and what the mod asked ("set <key> <value>", "press <key>", "text <key> <text>") */
      get menu() { return menu; },
      /** The Mods tab (longshot/mods-host): put(tab) gives it, edits() what the mod asked since the last look */
      get modsTab() { return modsTab; },
      /** The game started again for this mod (a new session: a new world, every permission granted, the mod
       *  started again at the next frames(); the disk and its stores kept). { strict: false }: a fault fails no
       *  frames(), the game's own rules act on it. The same game, for chaining. */
      fresh({ strict: s = true } = {}) {
        call("fresh");
        strict = !!s;
        faultsTold = 0;
        stoppedByTest = false;
        return self();
      },
      /** A hot reload of the mod (its files changed, or asked for): it starts again from its files, its dev.keep
       *  values kept; resolves once it has */
      async hotReload({ reason = "files" } = {}) {
        call("hotReload", { reason });
        const s = await new Promise((resolve) => startWaiters.push(resolve));
        if (!s.ok)
          throw startError(s.error);
        return self();
      },
      get reloads() { return call("reloads"); },
      async start() {
        let s = status();
        if (!s.started) {
          switchAtStart();
          call("start");
          s = await new Promise((resolve) => startWaiters.push(resolve));
          if (!s.ok)
            throw startError(s.error);
        } else if (s.error !== null) {
          throw startError(s.error);
        }
        return self();
      },
      // (as the fake game's strict game: the first fault of the mod's in a frame fails the frames() that met it)
      async frames(count = 1, { dt } = {}) {
        await members.start();
        if (dt !== undefined)
          call("dt", dt);
        for (let i = 0; i < count; i++) {
          await runner.framesLater(1);
          call("ui2.tick");   // (UI2's present: its layout, paint, and the events the mod hears at its next frame)
          if (standInThrew) {
            const e = standInThrew;
            standInThrew = null;
            throw e;
          }
          const all = faults();
          if (strict && all.length > faultsTold) {
            const f = all[faultsTold];
            faultsTold = all.length;
            const err = new Error(`the mod threw in ${f.where} at frame ${f.frame}: ${f.name}: ${f.message}`);
            throw err;
          }
        }
        if (dt !== undefined)
          call("dt", null);
        return self();
      },
      stop() {
        stoppedByTest = true;
        call("stop");
        return self();
      },
      /** The player switches the mod off in the Mods tab: it stops at the next step (mods.json's entry written). */
      async turnOff() {
        stoppedByTest = true;
        turnedOff = true;
        switches[info.id] = false;
        call("switch", false);
        await runner.framesLater(1);
        return self();
      },
      /** The player turns it on again: its entry runs afresh, as at the game's start (mods.json's entry written) */
      async turnOn() {
        switches[info.id] = true;
        if (!turnedOff)
          return self();
        turnedOff = false;
        stoppedByTest = false;
        faultsTold = faults().length;
        call("switch", true);
        const s = await new Promise((resolve) => startWaiters.push(resolve));
        if (!s.ok)
          throw startError(s.error);
        return self();
      },
      /** It was stopped by turnOff(), or its switch was off at the start */
      get turnedOff() { return turnedOff; },
      /** mods.json's switches (id -> on): what the start takes, what turnOff() and turnOn() write */
      get switches() { return switches; },
      set switches(v) {
        if (!v || typeof v !== "object")
          throw new TypeError("game.switches: { [id]: on }");
        switches = v;
      },
      /** longshot_options.ini's lines (key -> text) a system mod's legacyOption settings and legacySwitch take, once,
       *  at the start */
      get optionsFile() { return optionsFile; },
      set optionsFile(v) {
        if (!v || typeof v !== "object")
          throw new TypeError("game.optionsFile: { [key]: text }");
        optionsFile = v;
      },
      enterMap(map, { age = "child", timeOfDay = 12 } = {}) {
        call("enterMap", { map, age, timeOfDay });
        return self();
      },
      toTitle() {
        call("toTitle");
        return self();
      },
      setState(partial) {
        finite(partial, "setState");
        call("setState", partial ?? {});
        return self();
      },
      setPlayer(partial) {
        finite(partial, "setPlayer");
        call("setPlayer", partial);
        return self();
      },
      setFlag(name, value, { kind } = {}) {
        call("setFlag", { name, value, kind: kind ?? null });
        return self();
      },
      flag(name) {
        const v = call("flag", name);
        return v === null ? undefined : v;
      },
      revoke(...permissions) {
        call("revoke", permissions);
        return self();
      },
      grant(...permissions) {
        call("grant", permissions);
        return self();
      },
      get granted() { return new Set(call("granted")); },
      setSetting(id, value) {
        call("setSetting", { id, value });
        return self();
      },
      setting(id) {
        return call("setting", id);
      },
      menuRow(id) {
        return call("menuRow", id);
      },
      optionsLine(key) {
        return call("optionsLine", key);
      },
      setOptionsLine(key, text) {
        call("setOptionsLine", { key, text });
        return self();
      },
      set devMode(on) { call("dev", !!on); },
      storedData(scope, slot) {
        return call("storedData", { scope, slot: slot ?? null });
      },
      get claims() { return call("claims"); },
      claimHeldBy(claim, mod) {
        call("claimHeldBy", { claim, mod: mod ?? null });
        return self();
      },
      removeFeature(...features) {
        call("removeFeature", features);
        return self();
      },
      setActor(key, actor = {}) {
        call("setActor", { key, spec: actor });
        return self();
      },
      get actorWrites() { return call("actorWrites"); },
      get writes() { return call("writes"); },
      get hostLogs() { return call("hostLogs"); },
      get rules() { return call("rules"); },
      answers(query) { return call("answers", query); },
      get spawned() { return call("spawned"); },
      dropFor(location, item) { return call("dropFor", { location, item }); },
      get rewards() { return call("rewards"); },
      hasFeature(name) { return call("hasFeature", name); },
      showText(text) { call("showText", text); return self(); },
      get texts() { return call("texts"); },
      allowTextShown() { call("allowTextShown"); return self(); },
      setGamePaused(on) { call("setGamePaused", !!on); return self(); },
      setGameHudShown(on) { call("setGameHudShown", !!on); return self(); },
      get paused() { return call("paused"); },
      get hudHidden() { return call("hudHidden"); },
      allowPause(on = true) { call("allowPause", !!on); return self(); },
      allowHideHud(on = true) { call("allowHideHud", !!on); return self(); },
      get audio() {
        return {
          get plays() { return call("audio").plays; },
          get voices() { return call("audio").voices.map(({ id, at, actor, ...v }) => v); },
          get sounds() { return call("audio").sounds; },
        };
      },
      get memory() {
        const m = {
          map(address, sizeOrBytes, { kind = "data" } = {}) {
            call("memMap", { at: address, bytes: typeof sizeOrBytes === "number" ? sizeOrBytes : Array.from(sizeOrBytes), kind });
            return m;
          },
          unmap(address) { call("memUnmap", address); return m; },
          poke(address, bytes) { call("memPoke", { at: address, bytes: Array.from(bytes) }); return m; },
          peek(address, length) {
            const b = call("memPeek", { at: address, length });
            return b === null ? null : new Uint8Array(b);
          },
        };
        return m;
      },
      refuseSpawn(name) {
        call("refuseSpawn", name);
        return self();
      },
      get rulesPublished() { return call("rulesPublished"); },
      get grants() { return call("grants"); },
      get content() { return call("content"); },
      /** The game's data content.read answers from (tables, texts by archive code, components, maps, language) */
      contentData(data) {
        call("contentData", data ?? {});
        return self();
      },
      /** The fake RomFS's names the content stage is checked against: `actors` (null: every actor has a pack) */
      get romfs() { return romfs; },
      /** The numbers the mods gave Longshot (player.provideStat), as Longshot uses them: the last given, null for none */
      get stats() { return call("stats"); },
      get sites() { return sites; },
      /** The mod's attachments as the game has them: { live, ended }, by the test's actor keys */
      get attached() { return call("attached"); },
      /** The game holds this actor bound itself: attach() of it returns false */
      holdActor(key) {
        call("holdActor", key);
        return self();
      },
      /** The permission prompt the Mods tab draws now, a row a permission it asks for */
      get prompts() { return call("prompts"); },
      /** The player answers the prompt drawn (true: allow): applied at the next frame */
      answer(allow) {
        call("answer", allow === true);
        return self();
      },
      get net() { return net; },
      /** What longshot/time gameStarted() gives, Unix seconds */
      get gameStarted() { return gameStarted; },
      set gameStarted(at) {
        if (!Number.isSafeInteger(at))
          throw new TypeError(`game.gameStarted = ${at}: Unix seconds, a whole number`);
        call("gameStarted", at);
        gameStarted = at;
      },
      /** What longshot's version says for the session: { longshot, gameBuild }, each left as it is when left out */
      setVersion(partial) {
        for (const k of Object.keys(partial ?? {}))
          if ((k !== "longshot" && k !== "gameBuild") || typeof partial[k] !== "string")
            throw new TypeError(`setVersion({ ${k} }): longshot or gameBuild, a string`);
        call("setVersion", partial ?? {});
        return self();
      },
      /** longshot/ipc's fake programs (docs/modding/ipc.md): listen, unset, platform, attempts, connections */
      get ipc() { return ipc; },
      /** A fake Discord app on the PC at `endpoint` (Discord's first on Linux by default), as the Discord app speaks its
       *  IPC: { handshakes, activities, pongs, last(), stop() }. last(): the activity it shows now (null none). */
      discord({ endpoint = "unix:$XDG_RUNTIME_DIR/discord-ipc-0", ready = true } = {}) {
        call("discord", { endpoint, ready });
        const state = () => call("discordState", { endpoint }) ?? { handshakes: [], activities: [], pongs: [] };
        return {
          get handshakes() { return state().handshakes; },
          get activities() { return state().activities; },
          get pongs() { return state().pongs; },
          last() {
            const a = state().activities;
            return a.length ? a[a.length - 1].json.args?.activity ?? null : null;
          },
          stop() { call("discordStop", { endpoint }); },
        };
      },
      systemMod(name, { off = false } = {}) {
        const { id } = call("systemMod", { name, off });
        return {
          id,
          setSetting(key, value) {
            call("systemSetSetting", { name, id: key, value });
            return this;
          },
          get logs() {
            return call("logs", { mod: id }).filter((l) => !/^fault in |^stopped after /.test(l.text));
          },
        };
      },
      saveGame(slot) {
        call("saveGame", { slot: slot ?? null });
        return self();
      },
      loadSlot(slot) {
        call("loadSlot", { slot });
        return self();
      },
      reload() {
        call("reload", {});
        return self();
      },
      deleteSlot(slot) {
        call("deleteSlot", { slot });
        return self();
      },
      copySlot(from, to) {
        call("copySlot", { from, to });
        return self();
      },
      get saveSlot() { return call("saveSlot"); },
      seedStorage(scope, data, options = {}) {
        call("seedStorage", { scope, data, options });
        return self();
      },
      get gfx() {
        const effects = () => call("gfxEffects");
        return {
          get effects() { return effects(); },
          report(effect, report = {}) {
            call("gfxReport", { id: effect.id, report });
            return this;
          },
          setRenderer(state = {}) {
            call("gfxRenderer", state);
            return this;
          },
          get reshadeSplit() { return call("gfxReshadeSplit"); },
          info(id) {
            const e = effects().find((x) => x.id === id);
            return e ? { at: e.at, enabled: e.enabled, state: e.state, reason: e.reason, gpuMs: e.gpuMs } : null;
          },
          world: {
            get shapes() { return call("gfxShapes"); },
            items() { return call("gfxItems"); },
          },
        };
      },
      checkPlace(id, { resets = false } = {}) {
        call("checkPlace", { id, resets });
        return self();
      },
      takeItem(item, count = 1, reason = "pickedUp") {
        call("takeItem", { item, count, reason });
        return self();
      },
      setHeld(item, count) {
        call("setHeld", { item, count });
        return self();
      },
      removeActor(key) {
        call("removeActor", key);
        return self();
      },
      damage(hit) {
        return call("damage", hit ?? {});
      },
    };
    for (const [k, d] of Object.entries(Object.getOwnPropertyDescriptors(members)))
      Object.defineProperty(g, k, { ...d, enumerable: true, configurable: true });
  }

  return { extend, stepped };
})
