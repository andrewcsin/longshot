// Module hooks for `longshot-mod test` (registered with node:module's register): a test written in TypeScript, and
// the mod's TypeScript sources it imports, are compiled on the fly with the mod's compiler (lib/compile.js), in
// memory, so a TypeScript mod is tested without a build. They run on Node's hooks thread, with a cache of their own.
//
// - resolve: a relative import from a .ts file that names a built file (`../src/format.js`) is that file when it
//   exists, else its source (`../src/format.ts`), as the build will make it;
// - load: a .ts, .tsx or .mts file is compiled and loaded as an ES module.

import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { compileFile, resolveSourceImport } from "./compile.js";

const isTs = (url) => url.startsWith("file:") && /\.(m?ts|tsx)$/.test(new URL(url).pathname) && !/\.d\.m?ts$/.test(url);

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
    return { format: "module", source: compileFile(file), shortCircuit: true };
  }
  return nextLoad(url, context);
}
