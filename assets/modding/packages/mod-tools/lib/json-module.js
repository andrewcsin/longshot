// A JSON module of the fake game (host/modapi/runtime.c json_module): a node:vm SyntheticModule, so the fake game's alone
// (lib/fake-files.js, which the commands run under the game exe import too, has the game's rules without node:vm).

import path from "node:path";
import vm from "./vm.js";   // (node:vm in Node, the game's realms under the game: lib/host.js)
import { pathToFileURL } from "node:url";
import { loadFile, parseJson, pathProblem, textOf } from "./fake-files.js";

/** The JSON module of a file of the mod's (absolute): a SyntheticModule whose default export is its value, made in the
 *  realm of `context`. Throws why not (the game's ReferenceError or SyntaxError words) */
export function jsonModule(modDir, file, context) {
  const rel = path.relative(modDir, file).split(path.sep).join("/");
  const problem = rel.startsWith("..") || path.isAbsolute(rel) ? "outside the mod's folder" : pathProblem(rel);
  if (problem)
    throw new ReferenceError(`import "${rel}": ${problem}`);
  let bytes;
  try {
    bytes = loadFile(modDir, rel, "import");
  } catch (err) {
    throw new ReferenceError(`import "${rel}": ${err.message.replace(/^longshot\/files import: /, "")}`);
  }
  const text = textOf(bytes);
  const j = text === null ? { why: "not UTF-8 text" } : parseJson(text);
  if (j.why)
    throw new SyntaxError(`${rel}: ${j.why}`);
  const value = vm.runInContext("JSON.parse", context)(text);   // (the realm's own objects, as the game's are)
  return new vm.SyntheticModule(["default"], function init() {
    this.setExport("default", value);
  }, { context, identifier: pathToFileURL(file).href });
}
