// The setup API a test's `game` has in both places (docs/modding/testing.md): the fake game (lib/game-test.js) and the
// real game's test mode (modapi/testing/runner.js). Written by hand; index.d.ts merges it into FakeGame.
import type { ActorInfo, ActorQuery, Age, GameState, GrantResult, PadButton, PlayerState, Vec3 } from "longshot";
import type { Assert, FakeGame } from "./index.js";

/** One step of a replay: buttons held from `at` (frames after the replay starts) for `frames`, sticks from -1 to 1. */
export interface ReplayStep {
  readonly at: number;
  readonly frames?: number;
  readonly buttons?: readonly PadButton[];
  readonly left?: { readonly x?: number; readonly y?: number } | null;
  readonly right?: { readonly x?: number; readonly y?: number } | null;
}

/**
 * A replay: HOS_INPUT_SCRIPT's names timed in game frames, "<at>:<input>[+<input>...][/<frames>],..." (frames 6 when
 * left out): buttons A B X Y L R ZL ZR PLUS MINUS LS RS LEFT UP RIGHT DOWN, stick edges LUP LDOWN LLEFT LRIGHT RUP RDOWN
 * RLEFT RRIGHT, axes LX= LY= RX= RY= (-1 to 1). Or its steps.
 */
export type Replay = string | readonly ReplayStep[];

/** The setup API: how a test reaches the state it needs, the same way in the fake game and in the real game. */
export interface GameSetup {
  /** false against the fake game, true in the real game (where the fake game's own helpers throw FakeOnlyError). */
  readonly isReal: boolean;
  /** The run started from this repository save (assets/saves/<name>): in the fake game, Link where it puts him; in the
   *  game, the test goes on once in play when the run started from it (HOS_MOD_TESTS_SAVE), and is skipped otherwise. */
  loadSave(name: string): Promise<this>;
  /** Link taken to a map (the debug teleport's destination with that map, for his age; the game's own map names) and,
   *  with a position, placed there (player.setPosition). Resolves once he is in play there. */
  teleport(map: string, position?: Vec3): Promise<this>;
  /** Link placed (player.setPosition), two frames later in the game. */
  setPosition(position: Vec3): Promise<this>;
  /** Link's age switched (the Debug tab's Switch age: the map reloads). */
  switchAge(age: Age): Promise<this>;
  /** A button pressed for `frames` (6), the frames waited. */
  press(button: PadButton, frames?: number): Promise<this>;
  /** A button held from the next frame for `frames` (6), not waited for. */
  hold(button: PadButton, frames?: number): this;
  /** Every button the setup API holds let go. */
  release(): this;
  /** A replay played from the next frame, its length waited. */
  replay(replay: Replay): Promise<this>;
  /** The controller for `frames`, as a replay's steps: in the game what the player holds (before any filter: a route
   *  played by hand, to replay later), in the fake game what the game read. */
  record(frames: number): Promise<ReplayStep[]>;
  /** An event's next payload ("actors.damaged", "game.mapLoaded"; "game.textShown": the text shown), optionally
   *  filtered as the event's own filter (fields equal), or the first truthy value of a predicate polled each frame.
   *  Throws WaitTimeout after `timeoutFrames` (600). */
  waitFor<T = any>(event: string | (() => T), timeoutFrames?: number, filter?: object): Promise<T>;
  /** What the game is doing now (game.state()). */
  state(): GameState;
  /** Link now (player.state()), or null. */
  player(): PlayerState | null;
  /** The actors around (actors.list()). */
  actors(query?: ActorQuery): readonly ActorInfo[];
  /** An item given to Link, as items.grant gives it: its Promise, settled when the item has arrived. */
  give(item: string, count?: number): Promise<GrantResult>;
  /** Ends the test as skipped, saying why (a feature this build lacks: `if (!game.hasFeature("world.ray"))`). */
  skip(reason: string): never;
}

/** A test with options: where it runs (`fake: true` the fake game only, `game: true` the real game only), its timeout in
 *  game frames (3600), or why it is skipped. */
export interface TestSpec {
  run(game: FakeGame, assert: Assert): void | Promise<void>;
  readonly fake?: boolean;
  readonly game?: boolean;
  readonly timeout?: number;
  readonly skip?: string;
}

/** The repository saves the fake game stands in for (loadSave). */
export declare const SAVES: { readonly [name: string]: { map: string; age: Age; timeOfDay: number; player: object } };
export declare function parseReplay(replay: Replay): Required<ReplayStep>[];
export declare function gameTestFiles(modDir: string): string[];
export declare function runGameTests(options?: { modDir?: string; game?: string; save?: string; window?: boolean;
  print?: (line: string) => void }): Promise<number>;
