// The fake game's services: what each function of the schema does here, against the state a test scripted, and what
// each event carries. lib/fake-game.js refuses to start when this does not match lib/schema.json exactly, so a
// function added to the schema needs its fake here in the same change (docs/modding/api-schema.md).
//
// Each service gets the FakeGame, then the arguments the prelude already checked against the schema. What it returns
// is checked against the schema's return type before the script sees it.

export class ApiError extends Error {
  /** An error a script sees by name (one of the schema's errors). */
  constructor(name, message) {
    super(message);
    Object.defineProperty(this, "name", { value: name, writable: true, configurable: true });
  }
}

export const services = {
  "has": (game, feature) => game.hasFeature(feature),

  "log.debug": (game, ...parts) => game._log("debug", parts),
  "log.info": (game, ...parts) => game._log("info", parts),
  "log.warn": (game, ...parts) => game._log("warn", parts),
  "log.error": (game, ...parts) => game._log("error", parts),

  "game.state": (game) => structuredClone(game._state),
  "game.version": (game) => structuredClone(game._version),

  "game.flags.get": (game, name) => {
    if (!game._flags.has(name))
      throw new ApiError("UnknownName", `no flag named ${JSON.stringify(name)} in this build's name list `
        + "(in the fake game, a flag exists once a test sets it with game.setFlag)");
    return game._flags.get(name);
  },
  "game.flags.exists": (game, name) => game._flags.has(name),

  "player.state": (game) => structuredClone(game._player),
};

export const events = {
  "game.frame": (game) => ({ frame: game.frame, dt: game.lastDt }),
  "game.update": (game) => ({ frame: game.frame }),
};
