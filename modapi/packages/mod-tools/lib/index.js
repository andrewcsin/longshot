// @longshot/mod-tools: the fake game and the longshot-mod commands (spec 13). docs/modding/scripting.md.
export { FakeGame, readManifest, schema } from "./fake-game.js";
export { ApiError } from "./services.js";
export { runTests } from "./test-runner.js";
export { envTypes, writeEnvTypes } from "./env-types.js";
export { build, compileMod } from "./build.js";
export { check } from "./check.js";
export { pack, packFiles, nameProblem } from "./pack.js";
export { compilerFor, NoCompilerError } from "./compile.js";
