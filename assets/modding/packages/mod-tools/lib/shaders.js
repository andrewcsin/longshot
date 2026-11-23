// longshot-mod shaders: a mod's screen effects compiled, each effects/**/*.glsl (any .glsl in the mod's folder outside
// node_modules) into a .glsl.spv beside it, with the pinned glslang (16.6.0, the one `mise run setup` installs) as
//
//     glslangValidator -V -g -S frag --target-env vulkan1.0 -o <file>.glsl.spv <file>.glsl
//
// -g keeps the GLSL inside the SPIR-V: the game compares it with the .glsl the mod ships and refuses a .spv made from
// another version (docs/modding/gfx.md). The game checks the SPIR-V against the effect template itself
// (gpu/vk/fx_spirv.h), whoever compiled it; the portal compiles a mod's shaders again from their sources. --check compares
// each .spv with a fresh compile instead of writing it. Without glslang it says where to get it and exits 77.

import { spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";

export const GLSLANG_VERSION = "16.6.0";
export const GLSLANG_ARGS = ["-V", "-g", "-S", "frag", "--target-env", "vulkan1.0"];

/** The mod's GLSL files, '/'-separated relative paths, sorted */
export function shaderFiles(modDir) {
  const out = [];
  const walk = (dir, rel) => {
    for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
      if (e.name.startsWith(".") || e.name === "node_modules" || e.name === "dist")
        continue;
      const r = rel ? `${rel}/${e.name}` : e.name;
      if (e.isDirectory())
        walk(path.join(dir, e.name), r);
      else if (e.isFile() && e.name.endsWith(".glsl"))
        out.push(r);
    }
  };
  walk(modDir, "");
  return out.sort();
}

/** glslang: LONGSHOT_GLSLANG, else glslangValidator or glslang on the PATH; null when there is none */
export function findGlslang() {
  const named = process.env.LONGSHOT_GLSLANG;
  const names = named ? [named] : ["glslangValidator", "glslang"];
  for (const n of names) {
    const r = spawnSync(n, ["--version"], { encoding: "utf8" });
    if (r.status === 0)
      return { exe: n, version: (/Glslang Version: \d+:([\d.]+)/.exec(r.stdout) ?? [])[1] ?? "?" };
  }
  return null;
}

export function shaders({ modDir = ".", check = false, print = (l) => console.log(l) } = {}) {
  modDir = path.resolve(modDir);
  const files = shaderFiles(modDir);
  if (!files.length) {
    print(`${modDir}: no .glsl files: nothing to compile`);
    return 0;
  }
  const glslang = findGlslang();
  if (!glslang) {
    print(`longshot-mod shaders: no glslang: install glslang ${GLSLANG_VERSION} (glslangValidator on the PATH, or `
      + "LONGSHOT_GLSLANG=<its path>); in Longshot's repository `mise run setup` fetches it");
    return 77;
  }
  if (glslang.version !== GLSLANG_VERSION)
    print(`warning: glslang ${glslang.version}, not the pinned ${GLSLANG_VERSION}: the .spv may differ from the portal's`);
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "longshot-shaders-"));
  let failed = 0;
  try {
    for (const rel of files) {
      const src = path.join(modDir, ...rel.split("/"));
      const out = check ? path.join(tmp, "out.spv") : `${src}.spv`;
      // (run from the shader's own folder with its own name, so the kept source names the file, not this PC's path)
      const r = spawnSync(glslang.exe, [...GLSLANG_ARGS, "-o", out, path.basename(src)],
        { cwd: path.dirname(src), encoding: "utf8" });
      if (r.status !== 0) {
        failed++;
        print(`${rel}: did not compile:\n${(r.stdout + r.stderr).trim()}`);
        continue;
      }
      if (check) {
        const was = fs.existsSync(`${src}.spv`) ? fs.readFileSync(`${src}.spv`) : null;
        if (!was || !was.equals(fs.readFileSync(out))) {
          failed++;
          print(`${rel}: its .spv is not what it compiles to now: run longshot-mod shaders`);
          continue;
        }
      }
      print(`${rel}${check ? ": up to date" : ` -> ${rel}.spv`}`);
    }
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
  return failed ? 1 : 0;
}
