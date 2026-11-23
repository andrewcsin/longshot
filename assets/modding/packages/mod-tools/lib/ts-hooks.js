// Module hooks for `longshot-mod test` (registered with node:module's register): a test written in TypeScript, and
// the mod's TypeScript sources it imports, load as the JavaScript oxc-transform makes of them with the game's options
// (lib/compile.js), in memory. They run on Node's hooks thread, with a cache of their own.
//
// - resolve: a relative import from a .ts file that names a .js file (`../src/format.js`) is that file when it exists,
//   else its source (`../src/format.ts`, or .tsx), as the game resolves it;
// - load: a .ts, .tsx, .mts or .cts file is loaded as an ES module, compiled.

import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { compileFile, isTypeScript, loadCompiler, modRootOf, resolveSourceImport } from "./compile.js";

const isTs = (url) => url.startsWith("file:") && isTypeScript(new URL(url).pathname);

export async function resolve(specifier, context, nextResolve) {
  const parent = context.parentURL;
  if (parent && isTs(parent) && (specifier.startsWith("./") || specifier.startsWith("../"))) {
    const target = path.resolve(path.dirname(fileURLToPath(parent)), specifier);
    const found = resolveSourceImport(target);
    if (found)
      return { url: pathToFileURL(found).href, format: isTs(pathToFileURL(found).href) ? "module" : undefined,
        shortCircuit: true };
  }
  return nextResolve(specifier, context);
}

export async function load(url, context, nextLoad) {
  if (isTs(url)) {
    const file = fileURLToPath(url);
    const modDir = modRootOf(file) ?? path.dirname(file);
    await loadCompiler(modDir);
    return { format: "module", source: compileFile(file, modDir), shortCircuit: true };
  }
  return nextLoad(url, context);
}
