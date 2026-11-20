// The fake game's longshot/ipc (spec 9.4.1, docs/modding/ipc.md): the host side of a mod's local endpoints, as
// host/modapi/net.c and the engine (host/broker_net.c) keep it in the game, and a stand-in for the programs at the other
// end. A test puts a fake program at an endpoint with game.ipc.listen(endpoint, onConnect); a mod's connect() there
// reaches it at the next together step, and bytes go each way one step later, in order. The grammar of the patterns is
// host/ipc_endpoint.h's, the limits host/broker_net.h's, the refusals and their errors net.c's, in the same order.
//
// Fidelity, not realism: there is no environment and no file system. An endpoint is the text the mod connects to, its
// variable left as it is ("unix:$XDG_RUNTIME_DIR/x-0"); game.ipc.unset("$XDG_RUNTIME_DIR") makes a variable unset (its
// endpoints close "unavailable"), and game.ipc.platform ("linux", the default, or "windows") which of unix: and pipe:
// is "unavailable".

import { ApiError } from "./services.js";

export const IPC_LIMITS = Object.freeze({ connections: 4, messageBytes: 65536, bytesPerSecond: 262144, connectsPer10s: 40 });
const ENDPOINT_MAX = 200, RANGES_MAX = 4;
const VARS = ["$XDG_RUNTIME_DIR", "$TMPDIR", "$HOME"];
export const FAKE_PID = 4242;

const nameChar = (c) => /[A-Za-z0-9._-]/.test(c);
function numberAt(s, i) {   // a whole number at s[i] with no leading 0, at most 65535: [value, length] or null
  const m = /^[0-9]{1,6}/.exec(s.slice(i));
  if (!m || m[0].length > 5 || (m[0].length > 1 && m[0][0] === "0") || Number(m[0]) > 65535)
    return null;
  return [Number(m[0]), m[0].length];
}
function rangeAt(s, i) {   // "{a-b}" at s[i]: [a, b, length] or null
  if (s[i] !== "{")
    return null;
  const a = numberAt(s, i + 1);
  if (!a || s[i + 1 + a[1]] !== "-")
    return null;
  const b = numberAt(s, i + 2 + a[1]);
  if (!b || s[i + 2 + a[1] + b[1]] !== "}" || a[0] > b[0])
    return null;
  return [a[0], b[0], 3 + a[1] + b[1]];
}

/** Why p is not a pattern (ranges true) or an endpoint (ranges false), or null when it is one (host/ipc_endpoint.h). */
export function ipcProblem(p, ranges) {
  if (typeof p !== "string" || !p.length || Buffer.byteLength(p, "utf8") > ENDPOINT_MAX)
    return `an endpoint is 1 to ${ENDPOINT_MAX} bytes`;
  let unix = false, i;
  if (p.startsWith("unix:"))
    unix = true, i = 5;
  else if (p.startsWith("pipe:"))
    i = 5;
  else
    return `"${p.slice(0, 40)}" is neither unix:<path> nor pipe:<name>`;
  if (unix) {
    const v = VARS.find((x) => p.startsWith(x, i));
    if (p[i] === "/")
      i++;
    else if (v && p[i + v.length] === "/")
      i += v.length + 1;
    else
      return "a unix: path is absolute, or starts with $XDG_RUNTIME_DIR/, $TMPDIR/ or $HOME/";
  }
  let nranges = 0;
  for (;;) {
    const start = i;
    let dots = 0, others = false;
    while (i < p.length && p[i] !== "/") {
      if (p[i] === "{") {
        if (!ranges)
          return "an endpoint has a number where its pattern has a range: no \"{\"";
        const r = rangeAt(p, i);
        if (!r)
          return "a range is {a-b}: whole numbers 0 to 65535 with no leading 0, a no more than b";
        if (++nranges > RANGES_MAX)
          return `at most ${RANGES_MAX} ranges a pattern`;
        i += r[2], others = true;
        continue;
      }
      if (!nameChar(p[i]))
        return `'${p[i]}' is not a letter, a digit, '.', '_' or '-'`;
      if (p[i] === ".")
        dots++;
      else
        others = true;
      i++;
    }
    const n = i - start;
    if (!n)
      return unix ? "a path has no empty part (no \"//\", nothing after a last \"/\")" : "a pipe has a name";
    if (!others && n === dots && dots <= 2)
      return "a path has no \".\" or \"..\" part";
    if (i >= p.length)
      return null;
    if (!unix)
      return "a pipe's name has no \"/\"";
    i++;
  }
}

function matchAt(p, pi, e, ei) {
  for (;;) {
    const r = p[pi] === "{" ? rangeAt(p, pi) : null;
    if (r) {
      let v = 0;
      for (let k = 1; k <= 5 && ei + k - 1 < e.length && /[0-9]/.test(e[ei + k - 1]); k++) {
        v = v * 10 + Number(e[ei + k - 1]);
        if (k > 1 && e[ei] === "0")
          break;
        if (v >= r[0] && v <= r[1] && matchAt(p, pi + r[2], e, ei + k))
          return true;
        if (v > r[1])
          break;
      }
      return false;
    }
    if (pi >= p.length || ei >= e.length)
      return pi >= p.length && ei >= e.length;
    if (p[pi] !== e[ei])
      return false;
    pi++, ei++;
  }
}

/** Whether endpoint e is one of pattern p's (both well formed). */
export function ipcMatches(p, e) {
  return ipcProblem(p, true) === null && ipcProblem(e, false) === null && matchAt(p, 0, e, 0);
}

/** A connection as the fake program at the endpoint has it. */
export class FakeIpcConnection {
  constructor(ipc, link) {
    this._ipc = ipc;
    this._link = link;
    this.endpoint = link.endpoint;
    /** Every piece the mod sent, in order (Uint8Array). */
    this.received = [];
    this._on = { data: [], close: [] };
    this.closed = false;
  }

  /** The bytes the mod sent, all of them joined. */
  bytes() {
    return Buffer.concat(this.received.map((b) => Buffer.from(b)));
  }

  /** fn(bytes) for each piece the mod sends; fn() when the mod closes it ("close"). */
  on(event, fn) {
    if (!this._on[event])
      throw new Error(`ipc connection.on: "${event}" is "data" or "close"`);
    this._on[event].push(fn);
    return this;
  }

  /** Bytes to the mod (a Uint8Array, a Buffer or a list of numbers): its data event, at the next step. */
  send(bytes) {
    if (this.closed)
      return false;
    this._ipc.toMod.push({ link: this._link, bytes: Uint8Array.from(bytes) });
    return true;
  }

  /** The program ends it: the mod's closed fires with error null, after what was sent before. */
  close() {
    if (this.closed)
      return;
    this.closed = true;
    this._ipc.toMod.push({ link: this._link, close: { reason: "closed by the other end", error: null } });
  }
}

export class FakeIpc {
  constructor() {
    this._peers = new Map();       // endpoint -> onConnect
    this._unset = new Set();
    /** "linux" (the default) or "windows": the other's endpoints are "unavailable". */
    this.platform = "linux";
    /** Every endpoint a mod asked for, in order: { frame, mod, endpoint }. */
    this.attempts = [];
    this._links = new Map();       // id -> link
    this._next = 1;
    this.opens = [];
    this.toPeer = [];
    this.toMod = [];
    this.frame = 0;
  }

  /** A fake program listening at endpoint (as the mod writes it): onConnect(conn) for each connection, conn a
   *  FakeIpcConnection; returns an object whose close() stops listening (and closes nothing already open). */
  listen(endpoint, onConnect = () => {}) {
    const why = ipcProblem(endpoint, false);
    if (why)
      throw new Error(`ipc.listen: ${why}`);
    this._peers.set(endpoint, onConnect);
    return { close: () => this._peers.delete(endpoint) };
  }

  /** A variable ("$XDG_RUNTIME_DIR", "$TMPDIR", "$HOME") not set: its endpoints close "unavailable". */
  unset(variable) {
    this._unset.add(variable);
    return this;
  }

  /** The connections open now at an endpoint, as their programs have them. */
  connections(endpoint) {
    return [...this._links.values()].filter((l) => l.peer && !l.peer.closed && l.endpoint === endpoint).map((l) => l.peer);
  }

  _tries(mod) {
    if (!mod._ipcTries)
      mod._ipcTries = [];
    const now = mod.time * 1000;
    mod._ipcTries = mod._ipcTries.filter((t) => now - t < 10000);
    return mod._ipcTries;
  }

  // the order of host/modapi/net.c's checks: the permission, the endpoint (ArgumentError), the declaration
  // (PermissionError), the connections, the attempt rate (LimitError)
  connect(mod, endpoint) {
    const patterns = Array.isArray(mod.manifest.ipc) ? mod.manifest.ipc : [];
    if (!mod.system || !mod.granted.has("ipc") || !patterns.length)
      throw new ApiError("PermissionError", "longshot/ipc connect() needs the permission \"ipc\" and the endpoints in "
        + "mod.json's \"ipc\" (Longshot's own built-in mods only, for now)", { permission: "ipc" });
    if (ipcProblem(endpoint, false) !== null)
      throw new ApiError("ArgumentError", `longshot/ipc connect(): "${String(endpoint).slice(0, 200)}" is not an endpoint `
        + "(\"unix:<path>\" or \"pipe:<name>\", a number in place of each range)");
    if (!patterns.some((p) => ipcMatches(p, endpoint)))
      throw new ApiError("PermissionError", `longshot/ipc connect(): ${mod.manifest.id} does not declare "${endpoint}" (its `
        + "mod.json's \"ipc\" names the endpoints it may reach)", { permission: "ipc" });
    if ([...this._links.values()].filter((l) => l.mod === mod).length >= IPC_LIMITS.connections)
      throw new ApiError("LimitError", `longshot/ipc connect(): a mod has ${IPC_LIMITS.connections} connections at once`);
    const tries = this._tries(mod);
    if (tries.length >= IPC_LIMITS.connectsPer10s)
      throw new ApiError("LimitError", `longshot/ipc connect(): more than ${IPC_LIMITS.connectsPer10s} attempts in 10 s`);
    tries.push(mod.time * 1000);
    const link = { id: this._next++, mod, endpoint, connected: false, peer: null };
    this._links.set(link.id, link);
    this.opens.push(link);
    this.attempts.push({ frame: this.frame, mod: mod.manifest.id, endpoint });
    return link.id;
  }

  send(mod, idText, bytes) {
    const link = this._links.get(Number(idText));
    if (!link || link.mod !== mod)
      return false;
    if (bytes.length > IPC_LIMITS.messageBytes)
      throw new ApiError("LimitError", `connection send(): at most ${IPC_LIMITS.messageBytes} bytes a send`);
    const second = Math.floor(mod.time);
    if (!mod._ipcRate || mod._ipcRate.second !== second)
      mod._ipcRate = { second, bytes: 0 };
    if (mod._ipcRate.bytes + bytes.length > IPC_LIMITS.bytesPerSecond)
      throw new ApiError("LimitError", `connection send(): more than ${IPC_LIMITS.bytesPerSecond} bytes a second sent (wait `
        + "for the next frames)");
    mod._ipcRate.bytes += bytes.length;
    this.toPeer.push({ link, bytes: Uint8Array.from(bytes) });
    return true;
  }

  connected(mod, idText) {
    const link = this._links.get(Number(idText));
    return !!link && link.mod === mod && link.connected;
  }

  close(mod, idText) {
    const link = this._links.get(Number(idText));
    if (!link || link.mod !== mod)
      return;
    this._drop(link, true);
  }

  _drop(link, byMod) {
    this._links.delete(link.id);
    if (link.peer && !link.peer.closed) {
      link.peer.closed = true;
      if (byMod)
        for (const fn of link.peer._on.close)
          fn();
    }
  }

  _closed(link, reason, error) {
    this._drop(link, false);
    if (!link.mod.stopped)
      link.mod._deliver(["ipc-closed", link.id, reason, error], "connection closed");
  }

  gone(mod) {
    for (const link of [...this._links.values()])
      if (link.mod === mod)
        this._drop(link, true);
  }

  _unavailable(endpoint) {
    if (endpoint.startsWith("unix:") && this.platform === "windows")
      return "unix: endpoints are not reached on Windows";
    if (endpoint.startsWith("pipe:") && this.platform !== "windows")
      return "pipe: endpoints are Windows' named pipes";
    const v = VARS.find((x) => endpoint.startsWith(x, 5));
    if (v && this._unset.has(v))
      return `${v} is not set`;
    return null;
  }

  /** The frame's together step: what each side sent, then the connections asked for. True when anything moved. */
  step() {
    let did = false;
    for (const m of this.toMod.splice(0)) {
      did = true;
      if (!this._links.has(m.link.id) || m.link.mod.stopped)
        continue;
      if (m.close)
        this._closed(m.link, m.close.reason, m.close.error);
      else
        m.link.mod._deliver(["ipc-data", m.link.id, Array.from(m.bytes)], "connection data");
    }
    const waiting = [];
    for (const m of this.toPeer.splice(0)) {
      did = true;
      const peer = m.link.peer;
      if (!peer && this._links.has(m.link.id)) {
        waiting.push(m);   // (sent before it was connected: it waits for the connection, in order)
        continue;
      }
      if (!peer || peer.closed || !this._links.has(m.link.id))
        continue;
      peer.received.push(m.bytes);
      for (const fn of peer._on.data)
        fn(m.bytes);
    }
    for (const link of this.opens.splice(0)) {
      did = true;
      if (!this._links.has(link.id) || link.mod.stopped)
        continue;
      const why = this._unavailable(link.endpoint);
      const onConnect = this._peers.get(link.endpoint);
      if (why || !onConnect) {
        this._closed(link, why ?? `nothing listens at ${link.endpoint} (in the fake game, a test listens there with `
          + "game.ipc.listen(endpoint, onConnect))", why ? "unavailable" : "failed");
        continue;
      }
      link.connected = true;
      link.peer = new FakeIpcConnection(this, link);
      link.mod._deliver(["ipc-open", link.id], "connection open");
      onConnect(link.peer);
    }
    // (what the mod sent before it was connected reaches the program now, in order; one never connected, it goes)
    for (const m of waiting) {
      const peer = m.link.peer;
      if (!peer || peer.closed || !this._links.has(m.link.id))
        continue;
      peer.received.push(m.bytes);
      for (const fn of peer._on.data)
        fn(m.bytes);
    }
    return did;
  }
}
