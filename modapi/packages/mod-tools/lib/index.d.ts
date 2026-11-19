// The fake game's own interface, for tests written in TypeScript (`import type { FakeGame } from "@longshot/mod-tools"`).
// The API a mod's script calls is in @longshot/api's longshot.d.ts, generated from the schema; this file is the test
// harness around it and is written by hand (lib/fake-game.js).
//
// It names the API's types by importing them from the module "longshot", which the mod's tsconfig.json brings in with
// "types": ["@longshot/api"]. (No `/// <reference types>` here: npm links a file: dependency, and from this file's
// real folder @longshot/api would not be found.)
import type { Age, ErrorName, Feature, GameState, Permission, PlayerState, Value, Vec3, Version } from "longshot";

export interface LogLine {
  readonly level: "debug" | "info" | "warn" | "error";
  readonly text: string;
  readonly frame: number;
}

export interface Fault {
  readonly frame: number;
  readonly time: number;
  readonly where: string;
  readonly name: string;
  readonly message: string;
  readonly stack: string;
}

/** One write the mod tried (game.flags.set, player.set): the fake game's twin of the game's dev-mode trace. */
export interface WriteRecord {
  readonly frame: number;
  readonly call: "game.flags.set" | "player.set";
  readonly flag: string;
  /** The flag's value before, or null when the write was refused before it was read. */
  readonly before: number | null;
  readonly value: number;
  /** "ok" (taken: made after that frame's update), "later" (not in play: the call returned false), or the name of the
   *  error the mod got. */
  readonly result: "ok" | "later" | ErrorName;
}

export type FlagKind = "bool" | "int" | "enum" | "uint" | "float" | "text";

/** mod.json as the fake game read it (spec 5.2; docs/modding/manifest.md has every field). */
export interface Manifest {
  readonly id: string;
  readonly version?: string;
  readonly api: string;
  readonly runtime: "js";
  readonly entry: string;
  readonly permissions?: readonly string[];
  readonly requires?: readonly string[];
  readonly dependencies?: readonly string[];
  readonly [field: string]: unknown;
}
export interface FakeGameOptions {
  modDir?: string;
  manifest?: Manifest;
  grant?: Permission[];
  strict?: boolean;
  dt?: number;
  echo?: boolean;
  /** The mod's stored data as an earlier game left it (`storageSnapshot()`): a restart. */
  storage?: StorageSnapshot;
}

/** What the disk holds for the mod: its global and profile data, and each slot's committed data. */
export interface StorageSnapshot {
  readonly global: object;
  readonly profile: object;
  readonly slots: { readonly [slot: string]: object };
}

export type StorageScope = "global" | "profile" | "save";

export declare class FakeGame {
  constructor(options?: FakeGameOptions);
  /** The mod's folder, and the manifest the game was made with: what a second, lenient game for the same mod takes. */
  readonly modDir: string;
  readonly manifest: Manifest;
  readonly frame: number;
  readonly time: number;
  readonly logs: LogLine[];
  readonly faults: Fault[];
  readonly writes: WriteRecord[];
  readonly started: boolean;
  readonly stopped: boolean;
  grant(...permissions: Permission[]): this;
  revoke(...permissions: Permission[]): this;
  removeFeature(...features: Feature[]): this;
  setState(partial: Partial<Omit<GameState, "frame">>): this;
  /** Link's fields (he is there from then on); null takes him away, as on the title screen. */
  setPlayer(partial: null | (Partial<{ [K in Exclude<keyof PlayerState, "frame" | "position" | "velocity">]: number }>
    & { position?: Partial<Vec3>; velocity?: Partial<Vec3> })): this;
  enterMap(map: string, options?: { age?: Age; timeOfDay?: number }): this;
  toTitle(): this;
  setFlag(name: string, value: number, options?: { kind?: FlagKind }): this;
  /** A flag's value now (after the mod's writes), or undefined when the fake game has no such flag. */
  flag(name: string): number | undefined;
  /** Before start(): what `version` says for the session. */
  setVersion(partial: Partial<Omit<Version, "api">>): this;
  hasFeature(name: string): boolean;
  /** The game saves into a slot (default: the playthrough's own, else 0): storage.save's data is committed to it. */
  saveGame(slot?: number): this;
  /** The game loads a slot: storage.save holds that slot's committed data. */
  loadSlot(slot: number): this;
  /** The game goes back to the last save: storage.save's changes since are dropped. */
  reload(): this;
  copySlot(from: number, to: number): this;
  deleteSlot(slot: number): this;
  /** The stored data as plain values; for "save" with a slot, that slot's committed data (null when none). */
  storedData(scope: StorageScope, slot?: number): { [key: string]: Value } | null;
  seedStorage(scope: StorageScope, data: { [key: string]: Value },
    options?: { dataVersion?: number; modVersion?: string; slot?: number }): this;
  storageSnapshot(): StorageSnapshot;
  start(): Promise<this>;
  frames(count?: number, options?: { dt?: number }): Promise<this>;
  stop(): this;
}

/**
 * node:assert/strict as a test gets it: the calls the examples use, typed here so a mod's tests need no @types/node.
 * (It is Node's own module at run time: every other export of node:assert/strict is there too.) Plain `void`
 * results, not assertion signatures, which TypeScript only allows through a name with a written type.
 */
export interface Assert {
  (value: unknown, message?: string | Error): void;
  ok(value: unknown, message?: string | Error): void;
  equal(actual: unknown, expected: unknown, message?: string | Error): void;
  notEqual(actual: unknown, expected: unknown, message?: string | Error): void;
  deepEqual(actual: unknown, expected: unknown, message?: string | Error): void;
  notDeepEqual(actual: unknown, expected: unknown, message?: string | Error): void;
  strictEqual(actual: unknown, expected: unknown, message?: string | Error): void;
  deepStrictEqual(actual: unknown, expected: unknown, message?: string | Error): void;
  match(value: string, regexp: RegExp, message?: string | Error): void;
  doesNotMatch(value: string, regexp: RegExp, message?: string | Error): void;
  throws(fn: () => unknown, error?: RegExp | Function | object | Error, message?: string | Error): void;
  doesNotThrow(fn: () => unknown, message?: string | Error): void;
  rejects(promiseOrFn: Promise<unknown> | (() => Promise<unknown>), error?: RegExp | Function | object | Error,
    message?: string | Error): Promise<void>;
  doesNotReject(promiseOrFn: Promise<unknown> | (() => Promise<unknown>), message?: string | Error): Promise<void>;
  fail(message?: string | Error): never;
}

export type Test = (game: FakeGame, assert: Assert) => void | Promise<void>;

/**
 * A test file's default export: each test's name to its function. Write `export default { ... } satisfies Tests;`
 * so each test's `game` and `assert` are typed.
 */
export type Tests = Record<string, Test>;

/** The longshot-mod commands; each resolves to its exit code (77: a TypeScript mod and no compiler). */
export declare function build(options?: { modDir?: string; check?: boolean; print?: (line: string) => void }): Promise<number>;
export declare function check(options?: { modDir?: string; print?: (line: string) => void }): number;
export declare function pack(options?: { modDir?: string; out?: string; withSource?: boolean; noBuild?: boolean; print?: (line: string) => void }): Promise<number>;
export declare function runTests(options?: { modDir?: string; filter?: string; echo?: boolean; print?: (line: string) => void }): Promise<number>;
export declare function readManifest(modDir: string): { manifest: Manifest; warnings: string[] };
export declare const schema: object;
/** An error the fake game's services throw: the script sees the API's class of that name, with these fields. */
export declare class ApiError extends Error {
  constructor(name: ErrorName, message: string, fields?: Record<string, string>);
  readonly fields: Record<string, string>;
}
/** The text of a mod's longshot-env.d.ts for the features its mod.json requires (`longshot-mod types`). */
export declare function envTypes(requires: readonly string[]): string;
/** Writes <modDir>/longshot-env.d.ts from its mod.json's "requires". */
export declare function writeEnvTypes(modDir: string): { file: string; warnings: string[] };
