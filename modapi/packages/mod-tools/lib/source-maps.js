// The fake game's twin of host/modapi/sourcemap.c: a mod's stack frames named by its source maps (spec 7.2).
// - A TypeScript module, compiled as it was loaded (lib/compile.js): its frame ("file:///.../src/main.ts:40:3", a
//   position in the compiled code) becomes "src/main.ts:12:5", the line and column of the source, through the compile's
//   own map, as the game's log says it.
// - A JavaScript module that ships a map: "file:///.../lib/main.js:40:3" becomes "src/main.ts:12:5 (lib/main.js:40:3)".
//   Its map is its last "//# sourceMappingURL=" comment (a path relative to it, or a data:application/json;base64 URL),
//   else <module>.map beside it; read at the first frame of that module, once.
// The paths are relative to the mod's folder (Node's SourceMap over each map). A map that cannot be read is said once in
// the warnings given back, and the frames stay as they were.

import fs from "node:fs";
import path from "node:path";
import { SourceMap } from "node:module";
import { fileURLToPath } from "node:url";
import { compiledMap, isTypeScript } from "./compile.js";

const MAP_MAX = 8 << 20;   // (host/modapi/modrt_internal.h MODRT_SRCMAP_MAX)
const FRAME = /(file:\/\/[^\s()]+?\.(?:m?js|[mc]?ts|tsx)):(\d+):(\d+)/g;

export class SourceMaps {
  /** @param {string} root the mod's folder; @param {(line: string) => void} [warn] told once of a map left out */
  constructor(root, warn) {
    this.root = path.resolve(root);
    this.warn = warn ?? (() => {});
    this.maps = new Map();   // module's file -> SourceMap, or null
    this.told = false;
  }

  _rel(file) {
    return path.relative(this.root, file).split(path.sep).join("/");
  }

  _bad(file, why) {
    if (this.told)
      return;
    this.told = true;
    this.warn(`the source map of ${this._rel(file)} is left out: ${why} (its stack lines name the built file)`);
  }

  _map(file) {
    if (this.maps.has(file))
      return this.maps.get(file);
    let map = null;
    this.maps.set(file, null);
    const rel = path.relative(this.root, file);
    if (rel.startsWith("..") || path.isAbsolute(rel))
      return null;   // (another mod's, or the fake game's own)
    if (isTypeScript(file)) {   // (compiled in memory: the compile's map, its source the module's own path)
      const own = compiledMap(file);
      if (!own)
        return null;
      map = new SourceMap({ version: 3, sources: [file], names: own.names ?? [], mappings: own.mappings });
      this.maps.set(file, map);
      return map;
    }
    let src = "";
    try {
      src = fs.readFileSync(file, "utf8");
    } catch {
      return null;
    }
    let url = null;
    for (const m of src.matchAll(/\/\/[#@] sourceMappingURL=(\S+)/g))
      url = m[1];
    let text = null;
    let mapFile = `${file}.map`;
    if (url && url.startsWith("data:")) {
      const comma = url.indexOf(",");
      if (comma < 0 || !url.slice(0, comma).endsWith(";base64"))
        return this._bad(file, "its data: URL is not base64 JSON"), null;
      text = Buffer.from(url.slice(comma + 1), "base64").toString("utf8");
      mapFile = file;
    } else {
      if (url)
        mapFile = path.resolve(path.dirname(file), decodeURIComponent(url));
      const mrel = path.relative(this.root, mapFile);
      if (mrel.startsWith("..") || path.isAbsolute(mrel))
        return url ? (this._bad(file, `${url} is outside the mod's folder`), null) : null;
      try {
        if (fs.statSync(mapFile).size > MAP_MAX)
          return this._bad(file, `${this._rel(mapFile)} is over ${MAP_MAX} bytes`), null;
        text = fs.readFileSync(mapFile, "utf8");
      } catch (err) {
        if (url)
          this._bad(file, `${this._rel(mapFile)}: ${err.code ?? err.message}`);
        return null;
      }
    }
    try {
      const payload = JSON.parse(text);
      if (payload.sections)
        throw new Error("an index map (\"sections\"), which is not read");
      if (payload.version !== 3 || !Array.isArray(payload.sources) || typeof payload.mappings !== "string")
        throw new Error("not a version 3 map with sources and mappings");
      const dir = path.dirname(mapFile);
      const root = typeof payload.sourceRoot === "string" ? payload.sourceRoot : "";
      payload.sources = payload.sources.map((s) => (typeof s === "string" ? path.resolve(dir, root, s) : s));
      delete payload.sourceRoot;
      delete payload.sourcesContent;
      map = new SourceMap(payload);
    } catch (err) {
      this._bad(file, `${this._rel(mapFile)}: ${err.message}`);
      return null;
    }
    this.maps.set(file, map);
    return map;
  }

  /** text with each frame of the mod's own modules named by its map first (unchanged when none is mapped) */
  text(text) {
    if (typeof text !== "string" || !text.includes("file://"))
      return text;
    return text.replace(FRAME, (all, url, line, col) => {
      let file;
      try {
        file = fileURLToPath(url);
      } catch {
        return all;
      }
      const map = this._map(file);
      const e = map ? map.findEntry(Number(line) - 1, Number(col) - 1) : null;
      if (!e || typeof e.originalSource !== "string" || e.generatedLine !== Number(line) - 1)
        return all;
      const source = path.isAbsolute(e.originalSource) ? this._rel(e.originalSource) : e.originalSource;
      if (isTypeScript(file))
        return `${source}:${e.originalLine + 1}:${e.originalColumn + 1}`;
      return `${source}:${e.originalLine + 1}:${e.originalColumn + 1} (${this._rel(file)}:${line}:${col})`;
    });
  }
}
