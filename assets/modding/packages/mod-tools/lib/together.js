// The fake game's mods together (spec 9.8), network (9.4) and workers (7.4): the host side of longshot/mods,
// longshot/net and longshot/worker, as host/modapi/together.c, net.c and worker.c keep it in the game. lib/prelude.js
// makes the native object lib/together-runtime.js is called with inside each realm; what it asks crosses as text to
// togetherBridge() here, and what the host delivers goes back through the realm's dispatch ("together:settle",
// "together:serve", "together:deliver").
//
// One Together belongs to the game a test made (the primary FakeGame); every mod it runs (game.addMod) and every
// stand-in (game.fakeMod) shares it. Its step() is the frame's "together" step: after the update listeners and the
// items, before the UI's flush and the writes, as in the game. It runs rounds (a call's answer, an event an event's
// listener emitted) until nothing is left, at most ROUNDS a frame; what is left waits for the next frame.
//
// Fidelity, not realism: a call, a connection, a request and a worker's message all complete within the frame's step,
// in a fixed order, so a test is the same every run. In the game a connection takes the network's time and a worker
// runs on a host thread while the game goes on; here a worker's turn runs synchronously between the frame's rounds.
// The rules are the game's: the same refusals, in the same order, with the same errors.

import { ApiError } from "./services.js";
import { checkValue } from "./values.js";
import { FakeIpc, IPC_LIMITS, FAKE_PID } from "./fake-ipc.js";

const ROUNDS = 8;
const tick = () => new Promise((resolve) => setImmediate(resolve));

// The limits of host/modapi/together.c, net.c (host/broker_net.h) and worker.c
export const NET_LIMITS = Object.freeze({ connections: 8, messageBytes: 1048576, bytesPerSecond: 1048576 });
export { WORKER_QUEUE_BYTES };
export const WORKER_LIMITS = Object.freeze({ workers: 2, messageBytes: 1048576, queue: 64, callMs: 10000 });
const REGISTRY_ENTRY_BYTES = 65536;
const REGISTRY_ENTRIES = 256;   // one mod's, in one registry
const WORKER_FAULTS = 3;
const REDIRECTS = 5;
const BUILT_IN_REGISTRIES = ["keybinds", "hud", "markers", "commands", "items", "locations", "actors"];
const LOCAL = /^[a-z][A-Za-z0-9]{0,63}$/;
const REGISTRIES_CREATED = 16;           // registries one mod may create
const REGISTRY_BYTES = 1 << 20;          // one mod's entries in all registries, as JSON
const WORKER_QUEUE_BYTES = 8 << 20;      // messages waiting for one worker, each way
// (raw game data: romfs.read, memory.read and memory.read.*, in permissions or optionalPermissions; spec 12.5)
const isRaw = (p) => p === "romfs.read" || p === "memory.read" || (typeof p === "string" && p.startsWith("memory.read."));
const isNetPermission = (p) => typeof p === "string" && (p.startsWith("net:") || p === "net.lan");
// (a way off the PC, spec 12.5: the network, ipc (another program here, such as Discord, sends it on),
//  discord.status (what it sets shows on the player's Discord profile) and session (what it sends reaches the other
//  players of a room); host/modapi/together.c modtogether_has_net)
const isOutPermission = (p) => isNetPermission(p) || p === "ipc" || p === "discord.status" || p === "session";

// ---- the manifest's parts these need ----

/** "? owner/name >= 1.0.0" -> { kind, id }: required, optional, hidden, incompatible or unordered (host/mod_manifest.h). */
export function parseDependency(text) {
  const m = /^\s*(\(\?\)|\?|!|~)?\s*([^\s<>=!~?()]+)/.exec(String(text));
  if (!m)
    return null;
  const kind = { "?": "optional", "(?)": "hidden", "!": "incompatible", "~": "unordered" }[m[1]] ?? "required";
  return { kind, id: m[2] };
}

export function dependencies(manifest) {
  return (Array.isArray(manifest.dependencies) ? manifest.dependencies : []).map(parseDependency).filter(Boolean);
}

/**
 * An origin of a URL: { scheme, origin, rest } with the scheme and the host in lower case and the default port (443)
 * dropped, or null when it is not wss: or https: or not well formed (as host/broker_net.h bnet_origin_of).
 */
export function originOf(url) {
  const m = /^(wss|https):\/\/([A-Za-z0-9.-]+|\[[0-9A-Fa-f:.]+\])(?::(\d{1,5}))?([/?#][^\s]*)?$/.exec(String(url));
  if (!m || /[\u0000-\u001f\u007f]/.test(url))
    return null;
  const scheme = m[1].toLowerCase();
  const host = m[2].toLowerCase();
  if (!host.startsWith("[") && (host.startsWith(".") || host.endsWith(".") || host.startsWith("-") || host.includes("..")))
    return null;
  const port = m[3] === undefined || Number(m[3]) === 443 ? "" : ":" + Number(m[3]);
  if (m[3] !== undefined && (Number(m[3]) < 1 || Number(m[3]) > 65535))
    return null;
  return { scheme, origin: `${scheme}://${host}${port}`, rest: m[4] ?? "/" };
}

/**
 * An origin as a manifest writes it ("wss://host[:port]", "https://host[:port]": a lower-case host, a port of 1 to 65535
 * with no leading zero, no path), as host/mod_manifest.c's net_origin takes it: its normalized origin (the default port,
 * 443, dropped, as host/broker_net.c bnet_origin_of and the host's grants compare it), or null. An explicit ":443" is
 * taken and is the same origin as none.
 */
export function originDecl(s) {
  const m = typeof s === "string" ? /^(wss|https):\/\/([a-z0-9.-]{1,253})(?::([1-9][0-9]{0,4}))?$/.exec(s) : null;
  if (!m || m[2].startsWith(".") || m[2].startsWith("-") || m[2].endsWith(".") || m[2].endsWith("-") || m[2].includes(".."))
    return null;
  if (m[3] !== undefined && Number(m[3]) > 65535)
    return null;
  return `${m[1]}://${m[2]}${m[3] === undefined || Number(m[3]) === 443 ? "" : ":" + Number(m[3])}`;
}

/** Whether a string is a permission to one origin, "net:wss://host[:port]" or "net:https://host[:port]". */
export function isOriginPermission(p) {
  return typeof p === "string" && p.startsWith("net:") && originDecl(p.slice(4)) !== null;
}

/**
 * The permissions the manifest's "net" implies: "net:<origin>" for each origin, "net:*" for "*", required unless that
 * permission is in "optionalPermissions" (docs/modding/net.md).
 */
export function netPermissions(manifest) {
  const optional = new Set(Array.isArray(manifest.optionalPermissions) ? manifest.optionalPermissions : []);
  const out = [];
  for (const o of Array.isArray(manifest.net) ? manifest.net : []) {
    const p = o === "*" ? "net:*" : "net:" + o;
    if (!optional.has(p))
      out.push(p);
  }
  return out;
}

/** The manifest's "net" and "exports", checked as host/mod_manifest.c checks them: the problems, as text. */
export function manifestProblems(manifest) {
  const problems = [];
  if (manifest.exports !== undefined) {
    const e = manifest.exports;
    if (!Array.isArray(e) || e.length > 256 || e.some((n) => typeof n !== "string" || !/^[A-Za-z_$][A-Za-z0-9_$]{0,63}$/.test(n)
      || n === "default"))
      problems.push(`"exports" must be a list of at most 256 names the entry module exports (JavaScript names, not `
        + `"default")`);
    else if (new Set(e).size !== e.length)
      problems.push(`"exports" names an export twice`);
  }
  if (manifest.net !== undefined) {
    const n = manifest.net;
    if (!Array.isArray(n) || n.some((o) => typeof o !== "string" || (o !== "*" && originDecl(o) === null)))
      problems.push(`"net" must be a list of origins, "wss://host[:port]" or "https://host[:port]" in lower case with no `
        + `path, or "*" (any server)`);
    else if (new Set(n).size !== n.length)
      problems.push(`"net" names an origin twice`);
  }
  // (a net: permission listed without a "net" entry declares its origin as well, as host/mod_manifest.c takes it)
  // raw game data and a way out of the PC are never held together (spec 12.5): refused, field "permissions"
  const all = [...(Array.isArray(manifest.permissions) ? manifest.permissions : []),
    ...(Array.isArray(manifest.optionalPermissions) ? manifest.optionalPermissions : [])];
  const raw = all.find(isRaw);
  const out = all.find(isOutPermission)
    ?? (Array.isArray(manifest.net) && manifest.net.length ? `"net": ${JSON.stringify(manifest.net[0])}` : undefined);
  if (raw && out)
    problems.push(`"permissions": ${raw} cannot be held together with ${out} (game data stays on the PC, spec 12.5)`);
  // (who in a room needs the mod: host/mod_manifest.c's rule, "local" by default; a mod that changes the shared game
  //  cannot be one player's own choice)
  const mp = manifest.multiplayer ?? "local";
  if (!["local", "all", "host"].includes(mp))
    problems.push(`"multiplayer": ${JSON.stringify(mp)} is not "local", "all" or "host"`);
  else if (mp === "local")
    for (const p of ["state.write", "items.grant", "content.add", "actors.spawn", "actors.remove"])
      if (all.includes(p)) {
        problems.push(`"multiplayer": a mod with ${p} cannot be "local" (say "all" or "host"; "local" is the default)`);
        break;
      }
  return problems;
}

// (net: the permissions granted now, as the host keeps them at run time; a stand-in holds what its spec lists. raw: the
//  manifest's, in either list)
const hasNet = (m) => (m.isStandIn ? m.manifest.permissions : [...m.granted]).some(isOutPermission);
const hasRaw = (m) => (m.manifest.permissions ?? []).concat(m.manifest.optionalPermissions ?? []).some(isRaw);
/** The game-data rule (spec 12.5): no value from a mod holding raw game data reaches a mod holding the network. */
export const flowOk = (from, to) => !(hasRaw(from) && hasNet(to));

// (a system mod of Longshot's, as fake-game.js tells by its folder; a stand-in never is one)
const isSystem = (m) => !m.isStandIn && m.system === true;
/** inspect()'s lastSlow from what a test set (game.modStats(id, { lastSlow })): host/modapi/inspect.c put_slow's fields, the
 *  calls the costliest 8 by ms, the API's time their sum unless given, its own JavaScript the rest of the wall clock */
function slowFrame(s, frame) {
  const calls = (s.calls ?? []).map((c) => ({ name: String(c.name), ms: c.ms ?? 0, count: c.count ?? 1 }))
    .sort((a, b) => b.ms - a.ms).slice(0, 8);
  const cpuMs = s.cpuMs ?? 0, wallMs = s.wallMs ?? cpuMs, gcMs = s.gcMs ?? 0;
  const apiMs = s.apiMs ?? calls.reduce((t, c) => t + c.ms, 0);
  return { frame: s.frame ?? frame, faulted: s.faulted ?? false, cpuMs, wallMs, apiMs,
    apiCalls: s.apiCalls ?? calls.reduce((t, c) => t + c.count, 0), calls, gcMs, gcRuns: s.gcRuns ?? 0,
    ownMs: s.ownMs ?? Math.max(0, wallMs - apiMs - gcMs), pageFaults: s.pageFaults === undefined ? 0 : s.pageFaults };
}
const callError = (mod, reason, message) => ({ name: "ModCallError", message, fields: { mod, reason } });
const netError = (url, reason, message) => ({ name: "NetError", message, fields: { url, reason } });
const bytesOfText = (s) => Buffer.byteLength(s, "utf8");

/** The mods' load order: each after the mods it depends on (required, optional, hidden; not "~"), else as added. */
export function loadOrder(mods) {
  const byId = new Map(mods.map((m) => [m.manifest.id, m]));
  const after = new Map(mods.map((m) => [m, dependencies(m.manifest)
    .filter((d) => d.kind === "required" || d.kind === "optional" || d.kind === "hidden")
    .map((d) => byId.get(d.id)).filter((x) => x && x !== m)]));
  const out = [];
  const placed = new Set();
  while (out.length < mods.length) {
    const next = mods.find((m) => !placed.has(m) && after.get(m).every((d) => placed.has(d)))
      ?? mods.find((m) => !placed.has(m));   // (a cycle: the resolver keeps both off; here, as added)
    placed.add(next);
    out.push(next);
  }
  return out;
}

// ---- a stand-in mod (game.fakeMod) ----

/** A mod a test stands in by plain functions: its exports, events it emits and hears, registry entries, claims. */
export class FakeModStandIn {
  constructor(together, id, spec = {}) {
    this._t = together;
    this.manifest = {
      id, ...(spec.name === undefined ? {} : { name: spec.name }), version: spec.version ?? "1.0.0", api: "0.1", runtime: "js", entry: "(stand-in)",
      exports: Object.keys(spec.exports ?? {}), permissions: [...(spec.permissions ?? [])], claims: [...(spec.claims ?? [])],
      net: spec.net, dependencies: [],
    };
    this.isStandIn = true;
    this._exports = { ...(spec.exports ?? {}) };
    this._listeners = new Map();
    /** Every call another mod made to it: { caller, name, args }. */
    this.calls = [];
    /** Every event it heard: { name, data, from }. */
    this.heard = [];
    this.started = false;
    this.stopped = false;
  }

  get running() {
    return this.started && !this.stopped;
  }

  /** Emits its event `name` (heard as "<id>:<name>"), with data copied. */
  emit(name, data) {
    if (!LOCAL.test(name))
      throw new Error(`emit: "${name}" is not an event's short name`);
    const err = checkValue(this._t.schema, { kind: "value" }, data, "emit's data");
    if (err)
      throw new Error(err);
    this._t.emits.push({ from: this, full: `${this.manifest.id}:${name}`, data: JSON.stringify(data) });
    return this;
  }

  /** Hears a mod's event by its full name ("owner/name:event"); `fn(data, from)`. */
  on(fullName, fn) {
    if (!this._listeners.has(fullName))
      this._listeners.set(fullName, []);
    this._listeners.get(fullName).push(fn);
    return this;
  }

  /** Adds an entry to a registry; returns a function that removes it. */
  addEntry(name, entry) {
    const id = this._t.regAdd(this, name, JSON.stringify(entry));
    return () => this._t.regRemove(this, name, id);
  }

  /** Stops it: calls to it are refused (not-running), its entries go, its events are no longer heard. */
  stop() {
    if (!this.stopped) {
      this.stopped = true;
      this._t.gone(this);
    }
    return this;
  }
}

// ---- the network ----

/** A fake server at one origin (game.net.server): WebSocket connections and HTTPS routes a test scripts. */
export class FakeServer {
  constructor(net, origin, local) {
    this._net = net;
    this.origin = origin;
    this.local = local;
    this._on = { connect: [] };
    this._routes = [];
    /** Every socket a mod opened to it, open or closed. */
    this.sockets = [];
    /** Every request made to it: { method, url, path, query, headers, body, text }. */
    this.requests = [];
  }

  /** "connect": `fn(socket)` for each WebSocket a mod opens; returning false refuses the handshake. */
  on(event, fn) {
    if (event !== "connect")
      throw new Error(`server.on: "${event}" is not an event of a server ("connect"; a socket has "message" and "close")`);
    this._on.connect.push(fn);
    return this;
  }

  /** An HTTPS route: `handler(request)` returns (or resolves to) { status, headers, body }. path has no query. */
  route(method, path, handler) {
    this._routes.push({ method: method.toUpperCase(), path, handler });
    return this;
  }
}

/** The server's side of one WebSocket. */
export class FakeServerSocket {
  constructor(net, sock) {
    this._net = net;
    this._sock = sock;
    this.url = sock.url;
    /** The protocols the mod offered; set `protocol` in the connect handler to choose one. */
    this.protocols = sock.protocols;
    this.protocol = "";
    /** Every message the mod sent: { text, bytes }. */
    this.messages = [];
    this._on = { message: [], close: [] };
  }

  get open() {
    return this._sock.state === "open" || this._sock.state === "opening";
  }

  /** "message": `fn({ text, bytes })`; "close": `fn(code, reason)` when the mod closed it or stopped. */
  on(event, fn) {
    if (!(event in this._on))
      throw new Error(`socket.on: "${event}" is not "message" or "close"`);
    this._on[event].push(fn);
    return this;
  }

  /** A message to the mod (a string as text, a Uint8Array as binary), heard at the next serial phase. */
  send(data) {
    if (!this.open)
      throw new Error("socket.send: the socket is closed");
    const binary = typeof data !== "string";
    const bytes = binary ? Uint8Array.from(data) : null;
    const size = binary ? bytes.length : bytesOfText(data);
    if (size > NET_LIMITS.messageBytes) {   // (the broker closes a socket whose message is over the limit)
      this._net._closeFromServer(this._sock, 1009, "", `a message of ${size} bytes, over the ${NET_LIMITS.messageBytes} a `
        + "message may be");
      return this;
    }
    this._net.toClient.push({ sock: this._sock, text: binary ? null : data, bytes: bytes ? Array.from(bytes) : null });
    return this;
  }

  /** Closes it from the server's side: the mod hears `closed` with this code and reason. */
  close(code = 1000, reason = "") {
    if (this.open)
      this._net._closeFromServer(this._sock, code, reason, null);
    return this;
  }
}

class FakeNet {
  constructor(together) {
    this._t = together;
    this.servers = new Map();
    this.sockets = new Map();   // socket id -> its state
    this.nextSocket = 1;
    this.opens = [];
    this.fetches = [];
    this.fetchesDone = [];
    this.toServer = [];
    this.toClient = [];
    this.closing = [];   // (sockets the mod closed: the server hears it, then the mod)
  }

  /** The fake server at an origin ("wss://echo.example.org", "https://api.example.org"); { local: true } for one on the
   *  player's own network, which only net.lan reaches. Made at its first call. */
  server(origin, { local = false } = {}) {
    const decl = originDecl(origin);   // (":443" is the default port: the same server as none)
    if (decl === null)
      throw new Error(`net.server: "${origin}" is not an origin ("wss://host[:port]" or "https://host[:port]", lower case, `
        + "no path)");
    origin = decl;
    if (!this.servers.has(origin))
      this.servers.set(origin, new FakeServer(this, origin, local));
    const s = this.servers.get(origin);
    s.local = local || s.local;
    return s;
  }

  // (a grant as the manifest wrote it, "net:wss://x.org:443", compared normalized, as host/modapi/loader.c keeps it)
  _granted(mod, origin) {
    if (mod.granted.has("net:*"))
      return true;
    for (const p of mod.granted)
      if (isOriginPermission(p) && originDecl(p.slice(4)) === origin)
        return true;
    return false;
  }

  _inFlight(mod) {
    let n = 0;
    for (const s of this.sockets.values())
      if (s.mod === mod && s.state !== "closed")
        n++;
    return n + this.fetches.filter((f) => f.mod === mod).length + mod._fetching;
  }

  // the order of the host's checks (host/modapi/net.c): the URL (ArgumentError), the grant (PermissionError), the limit
  // (LimitError); then (in the step) the address and the server (NetError)
  _admit(mod, url, scheme, what) {
    const o = originOf(url);
    if (!o || o.scheme !== scheme)
      throw new ApiError("ArgumentError", `longshot/net ${what}: ${JSON.stringify(url)} is not a ${scheme}:// URL (a mod's `
        + "network is wss: and https: only)");
    if (!this._granted(mod, o.origin))
      throw new ApiError("PermissionError", `longshot/net ${what}: ${o.origin} is not an origin this mod was granted: it `
        + `needs the permission "net:${o.origin}" (declared in mod.json's "net", granted by the player)`,
      { permission: "net:" + o.origin });
    if (this._inFlight(mod) >= NET_LIMITS.connections)
      throw new ApiError("LimitError", `longshot/net ${what}: a mod may have ${NET_LIMITS.connections} connections at once`);
    return o;
  }

  connect(mod, url, protocols) {
    const o = this._admit(mod, url, "wss", "connect()");
    const sock = { id: this.nextSocket++, mod, url, origin: o.origin, protocols, state: "opening", settled: false,
      server: null, promise: mod._promise() };
    this.sockets.set(sock.id, sock);
    this.opens.push(sock);
    return sock.promise;
  }

  fetch(mod, url, options) {
    const o = this._admit(mod, url, "https", "fetch()");
    const body = options.body === null ? null : options.body.text !== undefined ? Buffer.from(options.body.text, "utf8")
      : Buffer.from(options.body.bytes);
    if (body && body.length > NET_LIMITS.messageBytes)
      throw new ApiError("LimitError", `longshot/net fetch(): a body of ${body.length} bytes, over the `
        + `${NET_LIMITS.messageBytes} a body may be`);
    const promise = mod._promise();
    this.fetches.push({ mod, url, origin: o.origin, method: options.method, headers: options.headers, body,
      timeout: options.timeout, promise });
    return promise;
  }

  _own(mod, idText, what) {
    const sock = this.sockets.get(Number(idText));
    if (!sock || sock.mod !== mod || sock.state !== "open")
      throw new ApiError("ContextError", `socket ${what}: the socket is closed`);
    return sock;
  }

  send(mod, idText, data) {
    const sock = this._own(mod, idText, "send()");
    const size = data.text !== undefined ? bytesOfText(data.text) : data.bytes.length;
    if (size > NET_LIMITS.messageBytes)
      throw new ApiError("LimitError", `socket send(): a message of ${size} bytes, over the ${NET_LIMITS.messageBytes} `
        + "a message may be");
    const second = Math.floor(mod.time);
    if (mod._netRate.second !== second)
      mod._netRate = { second, bytes: 0 };
    if (mod._netRate.bytes + size > NET_LIMITS.bytesPerSecond)
      throw new ApiError("LimitError", `socket send(): past the ${NET_LIMITS.bytesPerSecond} bytes a second a mod may send`);
    mod._netRate.bytes += size;
    this.toServer.push({ sock, text: data.text ?? null, bytes: data.bytes ? Uint8Array.from(data.bytes) : null });
  }

  close(mod, idText, { code, reason }) {
    const sock = this.sockets.get(Number(idText));
    if (!sock || sock.mod !== mod || sock.state !== "open")
      return;
    sock.state = "closing";
    sock.clientGone = true;
    this.closing.push({ sock, code, reason });
  }

  _closeFromServer(sock, code, reason, error) {
    if (sock.state === "closed")
      return;
    sock.state = "closed";
    this.toClient.push({ sock, close: { code, reason, error } });
  }

  // A mod gone: its sockets closed (the server hears 1001), its requests dropped
  gone(mod) {
    for (const sock of this.sockets.values())
      if (sock.mod === mod && sock.state !== "closed") {
        sock.state = "closed";
        sock.clientGone = true;
        if (sock.server)
          for (const fn of sock.server._on.close)
            fn(1001, "the mod stopped");
      }
    this.fetches = this.fetches.filter((f) => f.mod !== mod);
  }

  async step() {
    let did = false;
    // (1) to the mods, for sockets whose connect() settled in an earlier round (the mod's socket exists by then)
    const later = [];
    for (const m of this.toClient.splice(0)) {
      if (!m.sock.settled) {
        later.push(m);
        continue;
      }
      did = true;
      if (m.sock.mod.stopped)
        continue;
      if (m.close) {
        m.sock.mod._deliver(["net-close", m.sock.id, m.close.code, m.close.reason, m.close.error], "socket closed");
      } else if (!m.sock.clientGone) {   // (what the server sent before it closed still arrives, in order)
        m.sock.mod._deliver(["net-message", m.sock.id, m.text, m.bytes], "socket message");
      }
    }
    this.toClient.push(...later);
    // (2) to the servers, in order
    for (const m of this.toServer.splice(0)) {
      did = true;
      if (!m.sock.server)
        continue;
      m.sock.server.messages.push({ text: m.text, bytes: m.bytes });
      for (const fn of m.sock.server._on.message)
        fn({ text: m.text, bytes: m.bytes });
    }
    for (const c of this.closing.splice(0)) {
      did = true;
      c.sock.state = "closed";
      if (c.sock.server)
        for (const fn of c.sock.server._on.close)
          fn(c.code, c.reason);
      this.toClient.push({ sock: c.sock, close: { code: c.code, reason: c.reason, error: null } });
    }
    // (3) the connections asked for: the address, the server, its handshake
    for (const sock of this.opens.splice(0)) {
      did = true;
      const mod = sock.mod;
      if (mod.stopped || sock.state !== "opening")
        continue;
      const server = this.servers.get(sock.origin);
      let error = null;
      if (server && server.local && !mod.granted.has("net.lan"))
        error = netError(sock.url, "address", `longshot/net connect(): ${sock.origin} is on the player's own network, `
          + "which a mod reaches only with net.lan");
      else if (!server)
        error = netError(sock.url, "failed", `longshot/net connect(): nothing answers at ${sock.origin} (in the fake game, `
          + "a test makes a server with game.net.server(origin))");
      let serverSock = null;
      if (!error) {
        serverSock = new FakeServerSocket(this, sock);
        sock.server = serverSock;
        server.sockets.push(serverSock);
        for (const fn of server._on.connect)
          if (fn(serverSock) === false)
            error = netError(sock.url, "failed", `longshot/net connect(): ${sock.origin} refused the WebSocket handshake`);
      }
      if (error) {
        sock.state = "closed";
        sock.server = null;
        mod._settle(sock.promise, false, error);
        continue;
      }
      if (sock.state === "opening")   // (a server that closed it in its connect handler: open, then its close follows)
        sock.state = "open";
      mod._settle(sock.promise, true, [sock.id, serverSock.protocol, sock.url]);
      sock.settled = true;   // (deliveries wait for the next round: the settle's reaction makes the mod's socket)
    }
    // (4) requests: each runs its route (which may be async) and settles when it is done
    for (const f of this.fetches.splice(0)) {
      did = true;
      f.mod._fetching++;
      this._fetch(f).then((r) => this.fetchesDone.push({ f, ...r }));
    }
    for (const d of this.fetchesDone.splice(0)) {
      did = true;
      d.f.mod._fetching--;
      if (!d.f.mod.stopped)
        d.f.mod._settle(d.f.promise, d.ok, d.ok ? d.value : d.error, "fetch");
    }
    return did;
  }

  async _fetch(f) {
    let url = f.url, method = f.method, body = f.body;
    for (let hop = 0; ; hop++) {
      const o = originOf(url);
      const server = this.servers.get(o.origin);
      if (server && server.local && !f.mod.granted.has("net.lan"))
        return { ok: false, error: netError(url, "address", `longshot/net fetch(): ${o.origin} is on the player's own `
          + "network, which a mod reaches only with net.lan") };
      if (!server)
        return { ok: false, error: netError(url, "failed", `longshot/net fetch(): nothing answers at ${o.origin} (in the `
          + "fake game, a test makes a server with game.net.server(origin) and its routes)") };
      const q = o.rest.indexOf("?");
      const pathOnly = (q < 0 ? o.rest : o.rest.slice(0, q)).replace(/#.*$/, "") || "/";
      const headers = Object.create(null);
      for (const [k, v] of Object.entries(f.headers ?? {}))
        headers[k.toLowerCase()] = v;
      const request = { method, url, path: pathOnly, query: q < 0 ? "" : o.rest.slice(q + 1).replace(/#.*$/, ""), headers,
        body: body ? new Uint8Array(body) : null, text: body ? body.toString("utf8") : null };
      server.requests.push(request);
      const route = server._routes.find((r) => r.method === method && r.path === pathOnly);
      let res;
      try {
        res = route ? await route.handler(request) : { status: 404, body: "" };
      } catch (err) {
        return { ok: false, error: netError(url, "failed", `longshot/net fetch(): the server failed: ${err.message}`) };
      }
      res = res ?? {};
      const status = res.status ?? 200;
      const out = Object.create(null);
      for (const [k, v] of Object.entries(res.headers ?? {}))
        out[k.toLowerCase()] = String(v);
      if ([301, 302, 303, 307, 308].includes(status) && out.location !== undefined) {
        if (hop >= REDIRECTS)
          return { ok: false, error: netError(url, "redirect", `longshot/net fetch(): more than ${REDIRECTS} redirects`) };
        let next;
        try {
          next = new URL(out.location, url).href;
        } catch {
          next = out.location;
        }
        const n = originOf(next);
        if (!n || n.scheme !== "https" || !this._granted(f.mod, n.origin))
          return { ok: false, error: netError(url, "redirect", `longshot/net fetch(): ${url} redirects to ${next}, which is `
            + "not an origin this mod was granted (each redirect is checked again)") };
        url = next;
        if (status === 303 || ((status === 301 || status === 302) && method === "POST")) {
          method = "GET";
          body = null;
        }
        continue;
      }
      let bytes = res.body === undefined || res.body === null ? Buffer.alloc(0)
        : typeof res.body === "string" ? Buffer.from(res.body, "utf8") : Buffer.from(res.body);
      if (method === "HEAD")
        bytes = Buffer.alloc(0);
      if (bytes.length > NET_LIMITS.messageBytes)
        return { ok: false, error: netError(url, "limit", `longshot/net fetch(): a body of ${bytes.length} bytes, over the `
          + `${NET_LIMITS.messageBytes} a body may be`) };
      let text = null;
      try {
        text = new TextDecoder("utf-8", { fatal: true }).decode(bytes);
      } catch {
        text = null;
      }
      return { ok: true, value: { status, url, headers: out, body: Array.from(bytes), text } };
    }
  }
}

// ---- the world's side ----

export class Together {
  /** @param {import("./fake-game.js").FakeGame} primary  the game the test made */
  constructor(primary, schema) {
    this.primary = primary;
    this.schema = schema;
    /** Every mod, as added (the primary first); `order` is the load order once started. */
    this.mods = [primary];
    this.order = [primary];
    this.calls = [];
    this.returns = [];
    this.loads = [];
    this.emits = [];
    this.registries = new Map();
    this.inflight = new Map();   // call id -> { from, promise, to }
    this.nextCall = 1;
    this.nextEntry = 1;
    this.net = new FakeNet(this);
    /** longshot/ipc's host and the programs at its endpoints (lib/fake-ipc.js): game.ipc */
    this.ipc = new FakeIpc();
    /** (fake-game.js) makes a worker's host: (mod, record) -> FakeWorker */
    this.makeWorker = null;
    /** (a system mod's inspect()) the numbers a test set for each mod (game.modStats), and what mods.control asked */
    this.fakeStats = new Map();
    this.controls = [];
  }

  /** A system mod's inspect() (host/modapi/inspect.c's snapshot): every mod of the world, the system mods first */
  inspect() {
    const all = [...this.mods].sort((a, b) => Number(isSystem(b)) - Number(isSystem(a)));
    const out = [];
    let total = 0, average = 0, faults = 0, running = 0, nativeMs = 0;
    for (const m of all) {
      const st = this.fakeStats.get(m.manifest.id) ?? {};
      const faultList = m.isStandIn ? [] : m.faults;
      const last = faultList.length ? faultList[faultList.length - 1] : null;
      const state = m.isStandIn ? (m.stopped ? "stopped" : m.started ? "running" : "starting")
        : m.turnedOff ? "off" : m.stopped ? "stopped" : m.started ? "running" : "starting";
      const on = state === "running";
      const frameMs = on ? st.frameMs ?? 0 : 0, avg = on ? st.averageMs ?? frameMs : 0;
      out.push({
        id: m.manifest.id, name: m.manifest.name ?? m.manifest.id, version: m.manifest.version ?? "",
        system: isSystem(m), required: false, state, why: state === "stopped" && last ? `stopped after faults: ${last.message}` : "",
        live: true, canRestart: state === "stopped", canReload: !m.isStandIn && !isSystem(m) && on,
        frameMs, averageMs: avg, maxMs: on ? st.maxMs ?? frameMs : 0, budgetUsed: frameMs / 8,
        history: on ? [...(st.history ?? [])] : [], faults: st.faults ?? faultList.length, warnings: st.warnings ?? 0,
        lastFault: st.lastFault ?? (last ? `${last.where}: ${last.name}: ${last.message}` : ""),
        lastBreakdown: st.lastBreakdown ?? "", lastSlow: st.lastSlow ? slowFrame(st.lastSlow, this.primary.frame) : null,
        heapBytes: on ? st.heapBytes ?? 0 : 0, heapLimit: on ? 64 << 20 : 0,
        gcMs: on ? st.gcMs ?? 0 : 0, gcRuns: st.gcRuns ?? 0, subscriptions: on ? st.subscriptions ?? 0 : 0,
        ui: { nodes: 0, ops: 0, ...(st.ui ?? {}) }, claims: [...(st.claims ?? [])],
        native: st.native ? { frameMs: 0, averageMs: 0, maxMs: 0, sitesMs: 0, siteCalls: 0, totalMs: 0, on: true, ...st.native }
          : null,
      });
      const nat = out[out.length - 1].native;
      if (nat) nativeMs += nat.frameMs + nat.sitesMs;
      if (on)
        total += frameMs, average += avg, running++;
      faults += out[out.length - 1].faults;
    }
    return { frame: this.primary.frame, budget: { callbackMs: 5, frameWarnMs: 2, frameFaultMs: 8, allWarnMs: 4,
      heapBytes: 64 << 20 }, mods: out, totalMs: total, averageMs: average, nativeMs, faults, running };
  }

  byId(id) {
    return this.mods.find((m) => m.manifest.id === id) ?? null;
  }

  running(m) {
    return m !== null && m.started && !m.stopped;
  }

  _index(m) {
    const i = this.order.indexOf(m);
    return i < 0 ? this.order.length + this.mods.indexOf(m) : i;
  }

  /** One of the realm's asks (lib/prelude.js's native object): its value, or an ApiError thrown. */
  bridge(mod, op, a, b) {
    const inWorker = mod.isWorker === true;
    if (op === "togetherInfo")
      return { context: inWorker ? "worker" : "mod", self: mod.manifest.id };
    if (op === "netLimits")
      return { ...NET_LIMITS };
    if (op === "workerLimits")
      return { ...WORKER_LIMITS };
    if (op === "ipcLimits")
      return { ...IPC_LIMITS };
    if (op === "ipcPid")
      return FAKE_PID;
    if (op === "parentPost") {
      if (!inWorker)
        throw new ApiError("ContextError", "longshot/worker parent.post(): only a worker has a parent");
      return mod._post(b);
    }
    if (inWorker)
      throw new ApiError("ContextError", `${op}: a worker has no mods API and no network`);
    switch (op) {
    case "modsInspect":
    case "modsLogs":
    case "modsRestart":
    case "modsSetEnabled":
    case "modsReload": {
      const need = op === "modsInspect" || op === "modsLogs" ? "mods.inspect" : "mods.control";
      const what = { modsInspect: "inspect()", modsLogs: "logs()", modsRestart: "restart()", modsSetEnabled: "setEnabled()",
        modsReload: "reload()" }[op];
      if (!mod.system || !mod.granted.has(need))
        throw new ApiError("PermissionError", `longshot/mods ${what} needs ${need}, which only Longshot's built-in mods may `
          + "hold", { permission: need });
      if (op === "modsInspect")
        return this.inspect();
      const target = this.byId(a);
      if (!target)
        throw new ApiError("ArgumentError", `longshot/mods ${what}: "${a}" is no mod of this game's`);
      if (op === "modsLogs")   // (a stand-in's: the lines a test gave it, game.modStats(id, { logs }))
        return (target.isStandIn ? this.fakeStats.get(a)?.logs ?? [] : target.logs).slice(-50)
          .map((l) => ({ frame: l.frame, level: l.level, text: l.text }));
      const entry = op === "modsSetEnabled" ? { op: "setEnabled", id: a, on: b === "1" } : { op: what.slice(0, -2), id: a };
      this.controls.push(entry);
      if (op === "modsRestart")
        return !target.isStandIn && target.stopped && !target.turnedOff;
      if (op === "modsReload")
        return !target.isStandIn && !isSystem(target) && this.running(target);
      return true;
    }
    case "modsRunning":
      return this.running(this.byId(a));
    case "modsCallerHas": {
      const c = this.byId(a);
      if (!c)
        return false;
      return c.isStandIn ? c.manifest.permissions.includes(b) : c.granted.has(b);
    }
    case "modsCheckPermission":
      if (!this.primary.constructor.isPermission(a))
        throw new ApiError("ArgumentError", `longshot/mods guard(): "${a}" is not a permission of API ${this.schema.version}`);
      return null;
    case "modsLoad": {
      const dep = dependencies(mod.manifest).find((d) => d.id === a);
      if (!dep || dep.kind === "incompatible")
        throw new ApiError("ArgumentError", `longshot/mods load(): ${a} is not one of this mod's dependencies (a mod `
          + "loads only the mods its mod.json names in \"dependencies\")");
      const promise = mod._promise();
      this.loads.push({ mod, id: a, promise });
      return promise;
    }
    case "modsCall": {
      const { id, name } = JSON.parse(a);
      const promise = mod._promise();
      this.calls.push({ callId: this.nextCall++, from: mod, toId: id, name, args: b, promise });
      return promise;
    }
    case "modsReturn": {   // (a served call's answer, from the callee's realm)
      const call = this.inflight.get(Number(a));
      if (call) {
        this.inflight.delete(Number(a));
        this.returns.push({ call, result: JSON.parse(b) });
      }
      return null;
    }
    case "modsListen":
      if (b)
        mod._listening.add(a);
      else
        mod._listening.delete(a);
      return null;
    case "modsEmit":
      this.emits.push({ from: mod, full: `${mod.manifest.id}:${a}`, data: b });
      return null;
    case "regAdd":
      return this.regAdd(mod, a, b);
    case "regRemove":
      this.regRemove(mod, a, Number(b));
      return null;
    case "regList":
      return this.regList(mod, a);
    case "regWatch":
      if (b)
        this._registry(a, mod);   // (its own registry is made by watching it)
      if (b)
        mod._watching.add(a);
      else
        mod._watching.delete(a);
      return null;
    case "claimant": {
      const holder = this.order.find((m) => this.running(m) && (m.manifest.claims ?? []).includes(a));
      return holder ? holder.manifest.id : null;
    }
    case "claims":
      return [...(mod.manifest.claims ?? [])];
    case "netConnect":
      return this.net.connect(mod, a, JSON.parse(b));
    case "netFetch":
      return this.net.fetch(mod, a, JSON.parse(b));
    case "netSend":
      this.net.send(mod, a, JSON.parse(b));
      return null;
    case "netClose":
      this.net.close(mod, a, JSON.parse(b));
      return null;
    case "ipcConnect":
      return this.ipc.connect(mod, a);
    case "ipcSend":
      return this.ipc.send(mod, a, JSON.parse(b));
    case "ipcClose":
      this.ipc.close(mod, a);
      return null;
    case "ipcConnected":
      return this.ipc.connected(mod, a);
    case "workerStart":
      return this.workerStart(mod, a);
    case "workerPost": {
      const w = mod._workers.get(Number(a));
      if (!w || !w.running)
        throw new ApiError("ContextError", "worker post(): the worker has stopped");
      if (w.inbox.length >= WORKER_LIMITS.queue)
        throw new ApiError("LimitError", `worker post(): ${WORKER_LIMITS.queue} messages wait for the worker already`);
      if (w.inbox.reduce((n, t) => n + bytesOfText(t), 0) + bytesOfText(b) > WORKER_QUEUE_BYTES)
        throw new ApiError("LimitError", `worker post(): the messages waiting for the worker would pass ${WORKER_QUEUE_BYTES} `
          + "bytes");
      w.inbox.push(b);
      return null;
    }
    case "workerStop": {
      const w = mod._workers.get(Number(a));
      if (w)
        this._workerGone(w);
      return null;
    }
    }
    throw new Error(`unknown together operation ${op}`);
  }

  // ---- registries ----

  // A registry, or null when it does not exist. Longshot's always exist; a mod's exists once that mod added to it or
  // watched it (it creates it: at most REGISTRIES_CREATED a mod). create: the mod asking, which creates it when it is its own
  _registry(name, create = null) {
    if (!this.registries.has(name)) {
      const owner = name.slice(0, name.lastIndexOf(":"));
      if (!BUILT_IN_REGISTRIES.includes(name)) {
        if (!create || create.manifest.id !== owner)
          return null;
        const made = [...this.registries.values()].filter((r) => r.owner === create).length;
        if (made >= REGISTRIES_CREATED)
          throw new ApiError("LimitError", `registry "${name}": a mod may create ${REGISTRIES_CREATED} registries`);
      }
      this.registries.set(name, { entries: [], changed: false, owner: BUILT_IN_REGISTRIES.includes(name) ? null : create });
    }
    return this.registries.get(name);
  }

  regAdd(mod, name, entryText) {
    if (!BUILT_IN_REGISTRIES.includes(name) && !/^[a-z0-9][a-z0-9._-]*\/[a-z0-9][a-z0-9._-]*:[a-z][A-Za-z0-9]{0,63}$/.test(name))
      throw new ApiError("ArgumentError", `registry "${name}": not a registry's name`);
    const size = bytesOfText(entryText);
    if (size > REGISTRY_ENTRY_BYTES)
      throw new ApiError("LimitError", `registry "${name}" add(): an entry is at most ${REGISTRY_ENTRY_BYTES} bytes as JSON`);
    const r = this._registry(name, mod);
    if (!r)
      throw new ApiError("ArgumentError", `registry "${name}" add(): no such registry (${name.slice(0, name.lastIndexOf(":"))} `
        + "has not made it: a mod's registry exists once that mod adds to it or watches it)");
    if (r.entries.filter((e) => e.mod === mod).length >= REGISTRY_ENTRIES)
      throw new ApiError("LimitError", `registry "${name}" add(): a mod may have ${REGISTRY_ENTRIES} entries in one registry`);
    let used = 0;
    for (const x of this.registries.values())
      for (const e of x.entries)
        if (e.mod === mod)
          used += bytesOfText(e.entry);
    if (used + size > REGISTRY_BYTES)
      throw new ApiError("LimitError", `registry "${name}" add(): a mod's entries are at most ${REGISTRY_BYTES} bytes in all`);
    const id = this.nextEntry++;
    r.entries.push({ mod, id, entry: entryText });
    r.changed = true;
    return id;
  }

  regRemove(mod, name, id) {
    const r = this._registry(name);
    if (!r)
      return;
    const i = r.entries.findIndex((e) => e.mod === mod && e.id === id);
    if (i >= 0) {
      r.entries.splice(i, 1);
      r.changed = true;
    }
  }

  regList(mod, name) {
    const r = this._registry(name);
    if (!r)
      return [];
    return r.entries.filter((e) => this.running(e.mod) && flowOk(e.mod, mod))
      .map((e, k) => ({ e, k }))
      .sort((x, y) => this._index(x.e.mod) - this._index(y.e.mod) || x.k - y.k)
      .map(({ e }) => ({ mod: e.mod.manifest.id, entry: JSON.parse(e.entry) }));
  }

  // ---- workers ----

  workerStart(mod, path) {
    if (typeof path !== "string" || !/\.(m?js|[mc]?ts|tsx)$/.test(path) || /\.d\.[mc]?ts$/.test(path) || path.startsWith("/") || /^[A-Za-z]:/.test(path)
      || path.split(/[\\/]/).includes(".."))
      throw new ApiError("ArgumentError", `longshot/worker start(): ${JSON.stringify(path)} is not a module of this mod's `
        + "folder (a relative path to a .ts, .tsx, .js or .mjs file, such as \"src/worker.ts\")");
    const running = [...mod._workers.values()].filter((w) => w.running).length;
    if (running >= WORKER_LIMITS.workers)
      throw new ApiError("LimitError", `longshot/worker start(): a mod may run ${WORKER_LIMITS.workers} workers at once`);
    const w = { id: ++mod._workerSeq, mod, path, inbox: [], outbox: [], running: true, started: false, faults: 0, host: null };
    mod._workers.set(w.id, w);
    return w.id;
  }

  _workerGone(w) {
    w.running = false;
    w.inbox.length = 0;
    if (w.host)
      w.host.dispose();
    w.host = null;
    w.mod._workers.delete(w.id);
  }

  _workerFault(w, message) {
    w.faults++;
    const stopped = w.faults >= WORKER_FAULTS;
    w.mod._deliver(["worker-error", w.id, message, stopped], "worker error");
    if (stopped) {
      w.mod._deliver(["worker-exit", w.id], "worker exit");
      this._workerGone(w);
    }
  }

  // Each running worker's turn: started (its entry run) once, then the messages waiting for it, then what it posted
  // delivered to its mod. Synchronous between the frame's rounds (determinism over realism: in the game it runs on a
  // host thread while the game goes on)
  async _workers() {
    let did = false;
    for (const mod of this.order) {
      if (mod.isStandIn || mod.stopped)
        continue;
      for (const w of [...mod._workers.values()]) {
        if (!w.running)
          continue;
        if (!w.started) {
          did = true;
          w.started = true;
          try {
            w.host = this.makeWorker(mod, w);
            await w.host.start();
          } catch (err) {
            w.mod._deliver(["worker-error", w.id, `it did not start: ${err.message}`, true], "worker error");
            w.mod._deliver(["worker-exit", w.id], "worker exit");
            this._workerGone(w);
            continue;
          }
        }
        // (what it posted while handling a message reaches the mod before what the next message does: in order)
        const flush = () => {
          for (const text of w.outbox.splice(0)) {
            did = true;
            mod._deliver(["worker-message", w.id, JSON.parse(text)], "worker message");
          }
        };
        flush();   // (what its entry module posted)
        for (const text of w.inbox.splice(0)) {
          did = true;
          const faults = w.host.deliver(["parent-message", JSON.parse(text)]);
          flush();
          for (const fault of faults)
            if (w.running)
              this._workerFault(w, `${fault.name}: ${fault.message}`);
          if (!w.running)
            break;
        }
        for (const fault of w.host ? w.host.takeFaults() : [])
          if (w.running)
            this._workerFault(w, `${fault.name}: ${fault.message}`);
        flush();
      }
    }
    return did;
  }

  // ---- the step ----

  _settleCall(c, ok, valueOrError) {
    if (!c.from.stopped && !c.from.isStandIn)
      c.from._settle(c.promise, ok, valueOrError);
    else if (c.from.isStandIn && c.resolve)
      (ok ? c.resolve : c.reject)(valueOrError);
  }

  _serve(c) {
    const to = this.byId(c.toId);
    const name = `${c.toId} ${c.name}()`;
    if (!this.running(to))
      return this._settleCall(c, false, callError(c.toId, "not-running", `a call to ${name}: ${c.toId} is not running`));
    if (!(to.manifest.exports ?? []).includes(c.name))
      return this._settleCall(c, false, callError(c.toId, "no-export", `a call to ${name}: ${c.toId} exports no `
        + `${c.name} (its mod.json's "exports")`));
    if (!flowOk(c.from, to))
      return this._settleCall(c, false, callError(c.toId, "refused", `a call to ${name}: ${c.from.manifest.id} holds `
        + "raw game data, and no value of it may reach a mod with the network (spec 12.5)"));
    if (to.isStandIn) {
      const fn = to._exports[c.name];
      const args = JSON.parse(c.args);
      to.calls.push({ caller: c.from.manifest.id, name: c.name, args });
      Promise.resolve().then(() => fn.apply({ caller: c.from.manifest.id }, args)).then((v) => {
        const value = v === undefined ? null : v;
        const err = checkValue(this.schema, { kind: "value" }, value, `${c.name}()'s result`);
        this.returns.push({ call: { ...c, to }, result: err ? { ok: false, reason: "value", message: err }
          : { ok: true, value: JSON.stringify(value) } });
      }, (e) => this.returns.push({ call: { ...c, to }, result: { ok: false, reason: "threw", message: String(e?.stack ?? e) } }));
      return undefined;
    }
    this.inflight.set(c.callId, { ...c, to });
    const ran = to._realmServe({ callId: c.callId, name: c.name, args: c.args, caller: c.from.manifest.id });
    if (ran !== null && this.inflight.has(c.callId)) {
      // (it ran over its time: the caller's call faulted, as the game charges a call's time to the caller; the
      //  caller's promise rejects, and the fault is the caller's, not the callee's)
      this.inflight.delete(c.callId);
      this.returns.push({ call: { ...c, to }, result: { ok: false, reason: "timeout", message: `${c.toId} ${c.name}() `
        + `ran over its time (${ran})` } });
      if (!c.from.isStandIn)
        c.from._fault(`a call to ${c.toId} ${c.name}()`, { name: "Timeout", message: `${c.toId} ${c.name}() ran over its `
          + `time (${ran})`, stack: "" });
    }
    return undefined;
  }

  _return({ call, result }) {
    const to = call.to;
    const name = `${to.manifest.id} ${call.name}()`;
    // (the flow first, for an answer and an error alike: a refused answer carries nothing of the callee's, no text,
    //  no field, no value, as the host's answer_error and answer_thrown)
    if (result.reason !== "not-running" && result.reason !== "timeout" && !flowOk(to, call.from))
      return this._settleCall(call, false, callError(to.manifest.id, "refused", `a call to ${name}: ${to.manifest.id} `
        + "holds raw game data, and no value of it may reach a mod with the network (spec 12.5)"));
    if (!result.ok && result.api)   // (one of the API's own errors: passed on as it is, host/modapi/together.c answer_thrown)
      return this._settleCall(call, false, { name: result.api.name, message: `${to.manifest.id}'s ${call.name}: `
        + result.message, fields: result.api.fields });
    if (!result.ok) {
      const reason = result.reason === "timeout" ? "threw" : result.reason;
      const what = result.reason === "threw" ? `${name} threw: ${result.message}` : result.message;
      return this._settleCall(call, false, callError(to.manifest.id, reason, `a call to ${name}: ${what}`));
    }
    return this._settleCall(call, true, JSON.parse(result.value));
  }

  /** The frame's together step (in the game: after items, before the UI's flush and the writes). */
  async step() {
    for (let round = 0; round < ROUNDS; round++) {
      let did = await this._workers();
      did = (await this.net.step()) || did;
      this.ipc.frame = this.primary.frame;
      did = this.ipc.step() || did;
      for (const l of this.loads.splice(0)) {
        did = true;
        const to = this.byId(l.id);
        l.mod._settle(l.promise, true, this.running(to) ? [...(to.manifest.exports ?? [])] : null);
      }
      for (const c of this.calls.splice(0)) {
        did = true;
        this._serve(c);
      }
      for (const r of this.returns.splice(0)) {
        did = true;
        this._return(r);
      }
      for (const e of this.emits.splice(0)) {
        did = true;
        for (const m of this.order) {
          if (!this.running(m) || !flowOk(e.from, m))
            continue;
          if (m.isStandIn) {
            for (const fn of m._listeners.get(e.full) ?? []) {
              const data = JSON.parse(e.data);
              m.heard.push({ name: e.full, data, from: e.from.manifest.id });
              fn(data, e.from.manifest.id);
            }
          } else if (m._listening.has(e.full)) {
            m._deliver(["event", e.full, JSON.parse(e.data), e.from.manifest.id], `event ${e.full}`);
          }
        }
      }
      for (const [name, r] of this.registries) {
        if (!r.changed)
          continue;
        r.changed = false;
        did = true;
        for (const m of this.order)
          if (this.running(m) && !m.isStandIn && m._watching.has(name))
            m._deliver(["registry", name], `registry ${name}`);
      }
      await tick();
      if (!did)
        break;
    }
  }

  /** A mod stopped: calls to it refused, its entries gone, its sockets closed, its workers stopped. */
  gone(mod) {
    for (const [id, c] of this.inflight)
      if (c.to === mod) {
        this.inflight.delete(id);
        this.returns.push({ call: c, result: { ok: false, reason: "not-running", message: `${mod.manifest.id} stopped` } });
      }
    this.calls = this.calls.filter((c) => c.from !== mod);
    for (const r of this.registries.values())
      if (r.entries.some((e) => e.mod === mod)) {
        r.entries = r.entries.filter((e) => e.mod !== mod);
        r.changed = true;
      }
    this.net.gone(mod);
    this.ipc.gone(mod);
    if (mod._workers)
      for (const w of [...mod._workers.values()])
        this._workerGone(w);
  }
}
