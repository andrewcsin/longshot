// @longshot/mod-tools: the fake game and the longshot-mod commands (spec 13). docs/modding/scripting.md.
export { FakeGame, readManifest, schema } from "./fake-game.js";
export { ApiError } from "./services.js";
export { runTests } from "./test-runner.js";
export { gameTestFiles, parseReplay, runGameTests, SAVES } from "./game-test.js";
export { envTypes, writeEnvTypes } from "./env-types.js";
export { linkCheck } from "./link.js";
export { check } from "./check.js";
export { pack, packFiles, nameProblem } from "./pack.js";
export { CompileError, compileSource, loadCompiler, NoCompilerError, OXC_OPTIONS, OXC_VERSION } from "./compile.js";
export { lint, lintMod } from "./lint.js";
export { dev } from "./dev.js";
export { add } from "./add.js";
export { publish } from "./publish.js";
export { sitesPort } from "./sites.js";
export { portalFetch, portalUpload, PortalNotThereError } from "./registry.js";
