// The fake game's services: what each function of the schema does here, against the state a test scripted, what
// each event carries, and the value of each constant the host provides. lib/fake-game.js refuses to start when this
// does not match lib/schema.json exactly, so a function added to the schema needs its fake here in the same change
// (docs/modding/api-schema.md).
//
// Each service gets the FakeGame, then the arguments the prelude already checked against the schema. What it returns
// is checked against the schema's return type before the script sees it. Storage's are lib/storage.js's (game._storage):
// one fake a binding of the Store interface, each telling it which scope.
//
// An event's payload is built only when something listens; undefined means it did not happen in this frame.

export class ApiError extends Error {
  /**
   * An error a script sees as the API's class of that name (one of the schema's errors), with its fields.
   * @param {string} name  the class: "UnknownNameError"
   * @param {string} message
   * @param {Record<string, string>} [fields]  the class's fields: { list, value }
   */
  constructor(name, message, fields = {}) {
    super(message);
    Object.defineProperty(this, "name", { value: name, writable: true, configurable: true });
    this.fields = fields;
  }
}

export const services = {
  "has": (game, feature) => game.hasFeature(feature),

  "log.debug": (game, ...parts) => game._log("debug", parts),
  "log.info": (game, ...parts) => game._log("info", parts),
  "log.warn": (game, ...parts) => game._log("warn", parts),
  "log.error": (game, ...parts) => game._log("error", parts),

  "game.state": (game) => ({ ...structuredClone(game._state), frame: game.frame }),

  "game.flags.get": (game, name) => {
    if (!game._flags.has(name))
      throw new ApiError("UnknownNameError", `no flag named ${JSON.stringify(name)} in this build's name list `
        + "(in the fake game, a flag exists once a test sets it with game.setFlag)", { list: "flags", value: name });
    return game._flags.get(name);
  },
  "game.flags.has": (game, name) => game._flags.has(name),

  "player.state": (game) => (game._player ? { ...structuredClone(game._player), frame: game.frame } : null),

  "storage.global.get": (game, key) => game._storage.get("global", key),
  "storage.global.has": (game, key) => game._storage.has("global", key),
  "storage.global.set": (game, key, value) => game._storage.set("global", key, value),
  "storage.global.remove": (game, key) => game._storage.remove("global", key),
  "storage.global.keys": (game) => game._storage.keys("global"),
  "storage.global.usedBytes": (game) => game._storage.usedBytes("global"),
  "storage.global.dataVersion": (game) => game._storage.dataVersion("global"),
  "storage.global.setDataVersion": (game, version) => game._storage.setDataVersion("global", version),
  "storage.profile.get": (game, key) => game._storage.get("profile", key),
  "storage.profile.has": (game, key) => game._storage.has("profile", key),
  "storage.profile.set": (game, key, value) => game._storage.set("profile", key, value),
  "storage.profile.remove": (game, key) => game._storage.remove("profile", key),
  "storage.profile.keys": (game) => game._storage.keys("profile"),
  "storage.profile.usedBytes": (game) => game._storage.usedBytes("profile"),
  "storage.profile.dataVersion": (game) => game._storage.dataVersion("profile"),
  "storage.profile.setDataVersion": (game, version) => game._storage.setDataVersion("profile", version),
  "storage.save.get": (game, key) => game._storage.get("save", key),
  "storage.save.has": (game, key) => game._storage.has("save", key),
  "storage.save.set": (game, key, value) => game._storage.set("save", key, value),
  "storage.save.remove": (game, key) => game._storage.remove("save", key),
  "storage.save.keys": (game) => game._storage.keys("save"),
  "storage.save.usedBytes": (game) => game._storage.usedBytes("save"),
  "storage.save.dataVersion": (game) => game._storage.dataVersion("save"),
  "storage.save.setDataVersion": (game, version) => game._storage.setDataVersion("save", version),
  "storage.save.slot": (game) => game._storage.slot,
};

export const events = {
  "game.frame": (game) => ({ frame: game.frame, dt: game.lastDt }),
  "game.update": (game) => ({ frame: game.frame, dt: game.lastDt }),
  // (undefined: it did not happen in this frame, so it does not fire)
  "storage.save.loaded": (game) => (game._loaded && game._loaded.frame === game.frame
    ? { slot: game._loaded.slot } : undefined),
};

export const constants = {
  "version": (game) => ({ ...game._version }),
};
