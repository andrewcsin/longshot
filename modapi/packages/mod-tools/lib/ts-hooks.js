// Module hooks for `longshot-mod test` (registered with node:module's register): a test written in TypeScript, and
// the mod's TypeScript sources it imports, load as the JavaScript tsc made of them (the test runner compiles them with
// the mod's tsc first and sends it here, on the port the hooks were registered with); a file tsc did not make (or, with
// no tsc, every one) is compiled on the fly with Node's type stripping (lib/compile.js), in memory. They run on Node's
// hooks thread, with a cache of their own.
//
// - resolve: a relative import from a .ts file that names a built file (`../src/format.js`) is that file when it
//   exists, else its source (`../src/format.ts`), as the build will make it;
// - load: a .ts, .tsx or .mts file is loaded as an ES module: tsc's JavaScript of it, else its type-stripped source.

import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { receiveMessageOnPort } from "node:worker_threads";
import { compileFile, resolveSourceImport } from "./compile.js";

const isTs = (url) => url.startsWith("file:") && /\.(m?ts|tsx)$/.test(new URL(url).pathname) && !/\.d\.m?ts$/.test(url);

let port = null;
const built = new Map();   // source file -> the JavaScript tsc made of it

export function initialize(data) {
  port = data?.port ?? null;
  port?.unref?.();
}

// (what the test runner sent before the import that asked for this: [[file, code], ...] each)
function receive() {
  for (let m; port && (m = receiveMessageOnPort(port));)
    for (const [file, code] of m.message)
      built.set(file, code);
}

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
    receive();
    const file = fileURLToPath(url);
    return { format: "module", source: built.get(file) ?? compileFile(file), shortCircuit: true };
  }
  return nextLoad(url, context);
}
