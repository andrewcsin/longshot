// A library mod's published declarations (spec 9.8): what a dependent's TypeScript sees of `import { f } from
// "mod:owner/name"`. Every name in mod.json's "exports" is a function the entry module exports; a call to it crosses
// between mods through the host, so it is asynchronous: each return type R becomes Promise<Awaited<R>>. Its arguments
// and results are copied as the API's structured values (docs/modding/mods-together.md).
//
// `longshot-mod build` writes it as dist/mod.d.ts with the mod's own typescript (its type checker reads src/); without
// typescript it is skipped, saying so. The portal publishes this file with the release, and a dependent includes it in
// its tsconfig.json (lib-and-dependent's dependent does: "../lib/dist/mod.d.ts").
//
// Types are printed as the checker names them: a type the library declares itself is printed by its name, so a
// library's exports should take and return the API's types ("longshot"'s Value) or types written inline.

import fs from "node:fs";
import path from "node:path";
import { createRequire } from "node:module";
import { sourceOfBuilt } from "./compile.js";

function loadTypeScript(modDir) {
  try {
    const require = createRequire(path.join(path.resolve(modDir), "package.json"));
    const ts = require(require.resolve("typescript"));
    return typeof ts?.createProgram === "function" ? ts : null;
  } catch {
    return null;
  }
}

/**
 * The declarations of a mod's exports.
 * @returns {{ text: string | null, compiler: string | null, problems: string[], skipped: string | null }} text null
 *   when the mod declares no exports, or there is no typescript (skipped says so)
 */
export function modDeclarations(modDir, manifest) {
  modDir = path.resolve(modDir);
  const names = Array.isArray(manifest.exports) ? manifest.exports : [];
  if (!names.length)
    return { text: null, compiler: null, problems: [], skipped: null };
  const ts = loadTypeScript(modDir);
  if (!ts)
    return { text: null, compiler: null, problems: [], skipped: "no \"typescript\" package in the mod: its published "
      + "declarations (dist/mod.d.ts) are not written (npm install --save-dev typescript)" };
  const entry = sourceOfBuilt(modDir, path.join(modDir, manifest.entry));
  if (!entry)
    return { text: null, compiler: null, problems: [], skipped: "the entry is not built from src/: no declarations" };
  let options = { noEmit: true, strict: true, target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.NodeNext,
    moduleResolution: ts.ModuleResolutionKind.NodeNext };
  const configFile = path.join(modDir, "tsconfig.json");
  if (fs.existsSync(configFile)) {
    const read = ts.readConfigFile(configFile, ts.sys.readFile);
    if (!read.error)
      options = { ...ts.parseJsonConfigFileContent(read.config, ts.sys, modDir, undefined, configFile).options, noEmit: true };
  }
  const program = ts.createProgram([entry], options);
  const checker = program.getTypeChecker();
  const source = program.getSourceFile(entry);
  const moduleSymbol = source && checker.getSymbolAtLocation(source);
  const exported = new Map((moduleSymbol ? checker.getExportsOfModule(moduleSymbol) : []).map((s) => [s.getName(), s]));
  const flags = ts.TypeFormatFlags.NoTruncation | ts.TypeFormatFlags.UseFullyQualifiedType;
  const problems = [];
  const lines = [];
  for (const name of names) {
    let symbol = exported.get(name);
    if (!symbol) {
      problems.push(`mod.json's "exports" names ${name}, which the entry module (${path.relative(modDir, entry)}) does not export`);
      continue;
    }
    if (symbol.flags & ts.SymbolFlags.Alias)
      symbol = checker.getAliasedSymbol(symbol);
    const type = checker.getTypeOfSymbolAtLocation(symbol, source);
    const signatures = type.getCallSignatures();
    if (!signatures.length) {
      problems.push(`mod.json's "exports" names ${name}, which is not a function (another mod calls an export)`);
      continue;
    }
    const doc = ts.displayPartsToString(symbol.getDocumentationComment(checker));
    if (doc)
      lines.push(`  /** ${doc.replace(/\*\//g, "* /").split("\n").join("\n   *  ")} */`);
    for (const sig of signatures) {
      const params = sig.getParameters().map((p) => {
        const decl = p.valueDeclaration;
        const rest = decl && ts.isParameter(decl) && decl.dotDotDotToken ? "..." : "";
        const optional = decl && ts.isParameter(decl) && (decl.questionToken || decl.initializer) ? "?" : "";
        return `${rest}${p.getName()}${optional}: ${checker.typeToString(checker.getTypeOfSymbolAtLocation(p, source), undefined, flags)}`;
      });
      const ret = checker.typeToString(checker.getReturnTypeOfSignature(sig), undefined, flags);
      lines.push(`  export function ${name}(${params.join(", ")}): Promise<Awaited<${ret}>>;`);
    }
  }
  const text = `// The published declarations of ${manifest.id} ${manifest.version ?? ""}, written by longshot-mod build `
    + `(typescript ${ts.version}) from mod.json's "exports".\n`
    + "// A call to another mod is asynchronous: each export returns a Promise (docs/modding/mods-together.md).\n"
    + `declare module "mod:${manifest.id}" {\n` + lines.join("\n") + (lines.length ? "\n" : "") + "}\n";
  return { text, compiler: `typescript ${ts.version}`, problems, skipped: null };
}
