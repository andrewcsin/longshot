// Built from src/main.ts by longshot-mod build (typescript 6.0.3). Do not edit: change the source and build again.
// Example Library: a small library mod, for local/example-dependent to depend on. It needs no permission.
//
// Its export is what another mod would import once mods can call each other (the spec's `mods` namespace, M7):
// `import { count } from "mod:local/example-lib"`. API 0.1 has no such calls, and the fake game refuses "mod:"
// imports, so today the dependency is the manifests' alone: the resolver loads this mod first.
//
// The import names the built file, ./format.js, which the build makes from ./format.ts.
import log from "longshot/log";
import { count } from "./format.js";
export { count };
log.info(`example-lib ready: ${count(1, "helper", "helpers")}`);
