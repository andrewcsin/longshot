// The types of "longshot/mods", "longshot/net" and "longshot/worker", written by hand: the modules are JavaScript Longshot
// ships (modapi/together/runtime.js) over the host's own checks, not schema functions. modapi/generate.py includes this
// file in @longshot/api's longshot.d.ts. The guides are docs/modding/mods-together.md, net.md and workers.md.

declare module "longshot/mods" {
  import type { Event, Value, Permission } from "longshot";

  /** This mod's id, as its manifest says. */
  export const self: string;

  /** Whether a mod is running now: it loaded, its script started, and it has not stopped. */
  export function running(id: string): boolean;

  /**
   * The mod whose call into one of this mod's exports is running now, or null outside such a call. Set while the
   * export's function runs (its synchronous part: read it before the first `await`).
   */
  export function caller(): string | null;

  /**
   * The exports of a mod named in this mod's `dependencies` (an optional one, above all), each an async function, or
   * null when that mod is not running (not installed, off, failed, stopped). Resolved at the next serial phase.
   * A required dependency is imported instead: `import { f } from "mod:owner/name"`.
   */
  export function load<T extends object = ModExports>(id: string): Promise<Promised<T> | null>;

  /**
   * An export that needs a permission of its caller: the host checks that the calling mod holds it (and throws
   * PermissionError to the caller when not). Called from this mod itself, it runs as it is.
   */
  export function guard<A extends Value[], R>(permission: Permission, fn: (...args: A) => R): (...args: A) => R;

  /**
   * A mod's event. A short name (`"changed"`) is this mod's own, which it emits and any mod hears as
   * `"<this mod's id>:changed"`; a full name (`"owner/name:changed"`) is another mod's, which this mod only hears.
   * Listeners are called at the next serial phase, in the mods' load order, each with its own copy of the data.
   */
  export function event<T extends Value = Value>(name: string): ModEvent<T>;

  /** This mod's event emitted: `emit("changed", data)` is `event("changed").emit(data)`. */
  export function emit(name: string, data: Value): void;

  /**
   * A registry: a named list several mods add to, listed in the mods' load order (then the order each added). One of
   * Longshot's (`"keybinds"`, `"hud"`, `"markers"`, `"commands"`, `"items"`, `"locations"`, `"actors"`), this mod's own
   * (`"targets"`, which others name `"<this mod's id>:targets"`), or another mod's (`"owner/name:targets"`).
   */
  export function registry<T extends Value = Value>(name: string): Registry<T>;

  /** The running mod that holds a claim (its manifest's `claims`), or null when none does. */
  export function claimant(claim: string): string | null;

  /** The claims this mod holds. */
  export function claims(): readonly string[];

  /** Another mod's exports, as `load()` gives them: whatever each function returned, as a Promise. */
  export type ModExports = { readonly [name: string]: (...args: any[]) => Promise<Value> };

  /** A library's export types with every function made async, as calls across mods are. */
  export type Promised<T> = {
    readonly [K in keyof T]: T[K] extends (...args: infer A) => infer R ? (...args: A) => Promise<Awaited<R>> : never;
  };

  export interface ModEvent<T extends Value = Value> extends Event<T> {
    /** The full name: "owner/name:event". */
    readonly name: string;
    /** Emits it (this mod's own events only; ContextError for another mod's). The data is copied at the call. */
    emit(data: T): void;
  }

  export interface RegistryEntry<T extends Value = Value> {
    /** The mod that added it. */
    readonly mod: string;
    readonly entry: T;
  }

  export interface Registry<T extends Value = Value> {
    readonly name: string;
    /** Adds an entry (copied); `remove()` (or `using`) takes it out. A stopped mod's entries go with it. */
    add(entry: T): { remove(): void; [Symbol.dispose](): void };
    /** Every entry, in the mods' load order, then the order each mod added them. */
    list(): readonly RegistryEntry<T>[];
    /** Something was added or removed (heard at the next serial phase). */
    readonly changed: Event<void>;
  }

  const namespace: {
    readonly self: typeof self; readonly running: typeof running; readonly caller: typeof caller;
    readonly load: typeof load; readonly guard: typeof guard; readonly event: typeof event; readonly emit: typeof emit;
    readonly registry: typeof registry; readonly claimant: typeof claimant; readonly claims: typeof claims;
  };
  export default namespace;
}

declare module "longshot/net" {
  import type { Event } from "longshot";

  /**
   * A WebSocket to a `wss://` origin the mod declared in its manifest's `net` and the player granted
   * (`net:<origin>`). Resolves once it is open; rejects with NetError (refused, unreachable, the handshake failed) or
   * PermissionError (the origin is not granted).
   */
  export function connect(url: string, options?: ConnectOptions): Promise<Socket>;

  /** An HTTPS request to a granted `https://` origin; each redirect is checked against the grant again. */
  export function fetch(url: string, options?: FetchOptions): Promise<FetchResponse>;

  /** The limits a mod's network has (Modding API spec 9.4). */
  export const limits: NetLimits;

  export interface NetLimits {
    /** Open sockets and requests in flight, together. */
    readonly connections: number;
    /** Bytes of one message (sent or received) or one body. */
    readonly messageBytes: number;
    /** Bytes a second, each way. Past it a send throws LimitError, and receiving waits. */
    readonly bytesPerSecond: number;
  }

  export interface ConnectOptions {
    /** Sec-WebSocket-Protocol values to offer. */
    readonly protocols?: readonly string[];
  }

  export interface SocketMessage {
    /** A text message's text, or null for a binary one. */
    readonly text: string | null;
    /** A binary message's bytes, or null for a text one. */
    readonly bytes: Uint8Array | null;
  }

  export interface SocketClose {
    readonly code: number;
    readonly reason: string;
    /** Why it closed when it was not closed cleanly (the network, a limit, the mod stopped), else null. */
    readonly error: string | null;
  }

  export interface Socket {
    /** The URL it is connected to. */
    readonly url: string;
    /** The protocol the server chose, or "". */
    readonly protocol: string;
    readonly open: boolean;
    /** A message: a string as text, a Uint8Array as binary. Sent in order, from the broker. */
    send(data: string | Uint8Array): void;
    /** Closes it (1000, or 3000 to 4999). `closed` fires when it has. */
    close(code?: number, reason?: string): void;
    readonly message: Event<SocketMessage>;
    readonly closed: Event<SocketClose>;
  }

  export interface FetchOptions {
    readonly method?: "GET" | "HEAD" | "POST" | "PUT" | "PATCH" | "DELETE";
    readonly headers?: { readonly [name: string]: string };
    readonly body?: string | Uint8Array | null;
    /** Seconds, at most 120; 30 when left out. */
    readonly timeout?: number;
  }

  export interface FetchResponse {
    readonly status: number;
    /** 200 to 299. */
    readonly ok: boolean;
    /** The URL that answered (after redirects). */
    readonly url: string;
    /** Header names in lower case. */
    readonly headers: { readonly [name: string]: string };
    bytes(): Uint8Array;
    /** The body as UTF-8 text (NetError when it is not). */
    text(): string;
    json(): unknown;
  }

  const namespace: { readonly connect: typeof connect; readonly fetch: typeof fetch; readonly limits: typeof limits };
  export default namespace;
}

declare module "longshot/worker" {
  import type { Event, Value } from "longshot";

  /**
   * (mod) Starts a worker: the module at `path` (in this mod's folder) runs in an interpreter of its own on a host
   * thread, with no game API (only "longshot", "longshot/log" and this module). A mod may run two at once.
   */
  export function start(path: string): Worker;

  /** (worker) The mod that started this worker. */
  export const parent: Parent;

  export const limits: WorkerLimits;

  export interface WorkerLimits {
    /** Workers a mod may run at once. */
    readonly workers: number;
    /** Bytes of one message, as JSON. */
    readonly messageBytes: number;
    /** Messages waiting each way; past it a post throws LimitError. */
    readonly queue: number;
    /** Milliseconds one message's handling may take in a worker. */
    readonly callMs: number;
  }

  export interface WorkerFault {
    readonly message: string;
    /** It faulted too often, or could not start: it is gone. */
    readonly stopped: boolean;
  }

  export interface Worker {
    readonly running: boolean;
    /** A message to the worker (copied). */
    post(value: Value): void;
    /** Stops it at once; what it had not handled is dropped. */
    terminate(): void;
    /** A message from the worker, heard at a serial phase. */
    readonly message: Event<Value>;
    readonly error: Event<WorkerFault>;
  }

  export interface Parent {
    /** A message to the mod (copied), heard at the next serial phase. */
    post(value: Value): void;
    /** A message from the mod. */
    readonly message: Event<Value>;
  }

  const namespace: { readonly start: typeof start; readonly parent: typeof parent; readonly limits: typeof limits };
  export default namespace;
}
