// The fake game's own interface, for tests written in TypeScript (`import type { FakeGame } from "@longshot/mod-tools"`).
// The API a mod's script calls is in @longshot/api's longshot.d.ts, generated from the schema; this file is the test
// harness around it and is written by hand (lib/fake-game.js).
/// <reference types="@longshot/api" />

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

export interface FakeGameOptions {
  modDir?: string;
  manifest?: object;
  grant?: longshot.Permission[];
  strict?: boolean;
  dt?: number;
  echo?: boolean;
}

export declare class FakeGame {
  constructor(options?: FakeGameOptions);
  /** The mod's folder, and the manifest the game was made with: what a second, lenient game for the same mod takes. */
  readonly modDir: string;
  readonly manifest: object;
  readonly frame: number;
  readonly time: number;
  readonly logs: LogLine[];
  readonly faults: Fault[];
  readonly started: boolean;
  readonly stopped: boolean;
  grant(...permissions: longshot.Permission[]): this;
  revoke(...permissions: longshot.Permission[]): this;
  removeFeature(...features: longshot.Feature[]): this;
  setState(partial: Partial<longshot.GameState>): this;
  setPlayer(partial: Partial<Omit<longshot.Player, "pos" | "vel">> & { pos?: Partial<longshot.Vec3>; vel?: Partial<longshot.Vec3> }): this;
  enterMap(map: string, options?: { age?: longshot.Age; timeOfDay?: number }): this;
  toTitle(): this;
  setFlag(name: string, value: number): this;
  setVersion(partial: Partial<longshot.GameVersion>): this;
  hasFeature(name: string): boolean;
  start(): Promise<this>;
  frames(count?: number, options?: { dt?: number }): Promise<this>;
  stop(): this;
}

export type Test = (game: FakeGame, assert: typeof import("node:assert/strict")) => void | Promise<void>;

export declare function runTests(options?: { modDir?: string; filter?: string; echo?: boolean; print?: (line: string) => void }): Promise<number>;
export declare function readManifest(modDir: string): { manifest: object; warnings: string[] };
export declare const schema: object;
export declare class ApiError extends Error {
  constructor(name: longshot.ErrorName, message: string);
}
