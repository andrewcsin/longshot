// Made-up game files, written here (nothing comes from the game): BYML documents, SARC archives, and a RomFS of two
// actors' packs (zstd, by the zstd command). test/components.test.mjs reads them, and tests/test_modtool_parity.py has
// `longshot-mod types --game` read the RomFS in Node and in the game's QuickJS (node test/romfs-fixture.mjs <folder>
// writes one and prints its folder).
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

// ---- made-up files: BYML (little-endian, version 7) and SARC
export const I = (v) => ({ t: "int", v });
export const F = (v) => ({ t: "float", v });
export function byml(root) {
  const keys = new Set(), strs = new Set();
  const walk = (v) => {
    if (Array.isArray(v))
      v.forEach(walk);
    else if (typeof v === "string")
      strs.add(v);
    else if (v && typeof v === "object" && !("t" in v))
      for (const [k, x] of Object.entries(v))
        keys.add(k), walk(x);
  };
  walk(root);
  const K = [...keys].sort(), S = [...strs].sort();
  const out = [];
  let size = 16;
  const table = (list) => {
    const at = size;
    const offs = [];
    let p = 4 + 4 * (list.length + 1);
    for (const s of list)
      offs.push(p), p += Buffer.byteLength(s) + 1;
    offs.push(p);
    const b = Buffer.alloc((p + 3) & ~3);
    b[0] = 0xc2;
    b.writeUIntLE(list.length, 1, 3);
    offs.forEach((o, i) => b.writeUInt32LE(o, 4 + 4 * i));
    list.forEach((s, i) => b.write(s, offs[i]));
    out.push(b);
    size += b.length;
    return at;
  };
  const kt = table(K), st = S.length ? table(S) : 0;
  const scalar = (v) => (typeof v === "string" ? [0xa0, S.indexOf(v)] : typeof v === "boolean" ? [0xd0, v ? 1 : 0]
    : v.t === "int" ? [0xd1, v.v >>> 0] : (() => { const f = Buffer.alloc(4); f.writeFloatLE(v.v); return [0xd2, f.readUInt32LE(0)]; })());
  const node = (v) => {   // (a container: written after its children, its offset returned)
    const isArr = Array.isArray(v);
    const entries = isArr ? v.map((x, i) => [i, x]) : Object.keys(v).sort().map((k) => [k, v[k]]);
    const vals = entries.map(([, x]) => (x && typeof x === "object" && !("t" in x) ? [Array.isArray(x) ? 0xc0 : 0xc1, node(x)] : scalar(x)));
    const at = size;
    let b;
    if (isArr) {
      b = Buffer.alloc(4 + ((entries.length + 3) & ~3) + 4 * entries.length);
      b[0] = 0xc0;
      vals.forEach(([t], i) => (b[4 + i] = t));
      vals.forEach(([, w], i) => b.writeUInt32LE(w, 4 + ((entries.length + 3) & ~3) + 4 * i));
    } else {
      b = Buffer.alloc(4 + 8 * entries.length);
      b[0] = 0xc1;
      entries.forEach(([k], i) => {
        b.writeUIntLE(K.indexOf(k), 4 + 8 * i, 3);
        b[7 + 8 * i] = vals[i][0];
        b.writeUInt32LE(vals[i][1], 8 + 8 * i);
      });
    }
    b.writeUIntLE(entries.length, 1, 3);
    out.push(b);
    size += b.length;
    return at;
  };
  const root_at = node(root);
  const head = Buffer.alloc(16);
  head.write("YB", 0);
  head.writeUInt16LE(7, 2);
  head.writeUInt32LE(kt, 4);
  head.writeUInt32LE(st, 8);
  head.writeUInt32LE(root_at, 12);
  return Buffer.concat([head, ...out]);
}
export function sarc(members) {
  const hash = (s) => [...Buffer.from(s)].reduce((h, c) => (Math.imul(h, 0x65) + c) >>> 0, 0);
  const names = Object.keys(members).sort((a, b) => hash(a) - hash(b));
  const nameBlobs = names.map((n) => { const b = Buffer.alloc((Buffer.byteLength(n) + 4) & ~3); b.write(n); return b; });
  const sfnt = Buffer.concat([Buffer.from("SFNT\x08\x00\x00\x00", "latin1"), ...nameBlobs]);
  const sfat = Buffer.alloc(12 + 16 * names.length);
  sfat.write("SFAT", 0);
  sfat.writeUInt16LE(12, 4);
  sfat.writeUInt16LE(names.length, 6);
  sfat.writeUInt32LE(0x65, 8);
  let nameAt = 0, dataAt = 0;
  const datas = [];
  names.forEach((n, i) => {
    const d = members[n];
    sfat.writeUInt32LE(hash(n), 12 + 16 * i);
    sfat.writeUInt32LE((1 << 24) | (nameAt / 4), 16 + 16 * i);
    sfat.writeUInt32LE(dataAt, 20 + 16 * i);
    sfat.writeUInt32LE(dataAt + d.length, 24 + 16 * i);
    nameAt += nameBlobs[i].length;
    const pad = Buffer.alloc((8 - (d.length % 8)) % 8);
    datas.push(d, pad);
    dataAt += d.length + pad.length;
  });
  let start = 0x14 + sfat.length + sfnt.length;
  start += (8 - (start % 8)) % 8;
  const head = Buffer.alloc(0x14);
  head.write("SARC", 0);
  head.writeUInt16LE(0x14, 4);
  head.writeUInt16LE(0xfeff, 6);
  head.writeUInt32LE(start, 0x0c);
  head.writeUInt16LE(0x100, 0x10);
  const body = Buffer.concat([head, sfat, sfnt, Buffer.alloc(start - 0x14 - sfat.length - sfnt.length), ...datas]);
  body.writeUInt32LE(body.length, 8);
  return body;
}

export function madeUpRomfs(base = os.tmpdir()) {
  const dir = fs.mkdtempSync(path.join(base, "longshot-components-"));
  const romfs = path.join(dir, "romfs"), packs = path.join(romfs, "Pack", "Actor");
  fs.mkdirSync(packs, { recursive: true });
  const write = (actor, members) => {
    const raw = path.join(packs, actor + ".sarc");
    fs.writeFileSync(raw, sarc(members));
    const r = spawnSync("zstd", ["-q", "-f", "--rm", "-o", path.join(packs, actor + ".pack.zs"), raw]);
    assert.equal(r.status, 0, String(r.stderr));
  };
  write("Enemy_Test", {
    "Actor/Enemy_Test.engine__actor__ActorParam.bgyml": byml({ Components: {
      LifeRef: "?Component/LifeParam/Enemy_Test.game__component__LifeParam.bgyml",
      DropRef: "?Component/DropParam/Gone.game__component__DropParam.bgyml" } }),
    "Component/LifeParam/Enemy_Test.game__component__LifeParam.bgyml": byml({
      $parent: "Work/Component/LifeParam/Default.game__component__LifeParam.gyml",
      LifeParameters: "Work/Life/LifeParameters/Enemy_Test.game__life__LifeParameters.gyml", Extra: I(1) }),
    "Life/LifeParameters/Enemy_Test.game__life__LifeParameters.bgyml": byml({ MaxLife: I(4), Speed: F(1.5), Tags: ["a"] }),
  });
  write("Obj_Test", {
    "Actor/Obj_Test.engine__actor__ActorParam.bgyml": byml({ Components: {
      LifeRef: "?Component/LifeParam/Obj_Test.game__component__LifeParam.bgyml", CppExecutorParam: "",
      DropRef: "?Component/DropParam/Obj_Test.game__component__DropParam.bgyml" } }),
    "Component/LifeParam/Obj_Test.game__component__LifeParam.bgyml": byml({ Extra: I(2), On: true }),
    "Component/DropParam/Obj_Test.game__component__DropParam.bgyml": byml({ List: ["Work/Drop/T/A.game__drop__T.gyml"] }),
    "Drop/T/A.game__drop__T.bgyml": byml({ Items: [{ Name: "x", Count: I(1) }] }),
  });
  return dir;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url))
  console.log(madeUpRomfs(process.argv[2] ?? os.tmpdir()));
