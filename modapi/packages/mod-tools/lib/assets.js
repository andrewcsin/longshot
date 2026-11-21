// A mod's own images, skeletons and animations on the author's PC (docs/modding/assets.md): `longshot-mod anim` (a glTF's
// animations written as an animation file the game reads, BFRES 10 of FSKA: the curves only, the mod's own), `longshot-mod
// skeleton --game` (the skeleton of a model of the author's own game as a glTF, to animate against: made of the game's
// file, never shipped) and the checks `longshot-mod check` runs on the mod's PNGs and glTF files.
//
// The animation file's layout is the game's own animation files', read on a PC with the game (docs/dev/reference/
// assets.md says which parts and how sure): the header "FRES    " 10.4.0 with no model; skeletal animations (FSKA, 0x50
// bytes each: flags 0x2200, quaternion rotations; bones bound by name, the bind index 0xffff) of bone animations (0x38
// bytes: base values scale, rotation, translation; curves); curves of 0x30 bytes, frames as 1/32 frames (16 bits), keys
// floats: a value and its slope a key for scale and translation (Hermite), a quaternion a key for rotation; the names in a
// string pool, the animations by name in a dictionary (nn::util::ResDic's radix tree) and every pointer in the relocation
// table. Nothing here comes from the game: the game's files are read only by skeletonOf, on the author's PC.

import fs from "node:fs";
import path from "node:path";

// ---- the radix tree of a dictionary (nn::util::ResDic) ----
/** bit i of a key: bit i % 8 of its byte len - 1 - i / 8 (0 past its start) */
function keyBit(key, i) {
  const at = key.length - 1 - (i >> 3);
  return at < 0 ? 0 : (key[at] >> (i & 7)) & 1;
}
function firstDiff(a, b) {
  const n = Math.max(a.length, b.length) * 8;
  for (let i = 0; i < n; i++)
    if (keyBit(a, i) !== keyBit(b, i))
      return i;
  return -1;
}
/** The nodes of a dictionary of names (in their order; node 0 the root, node k + 1 name k): { ref, left, right } */
export function resDic(names) {
  const keys = names.map((n) => Buffer.from(n, "utf8"));
  const nodes = [{ ref: -1, left: 0, right: 0, key: Buffer.alloc(0) }];
  const child = (n, key) => (n === 0 ? nodes[0].left : keyBit(key, nodes[n].ref) ? nodes[n].right : nodes[n].left);
  keys.forEach((key, k) => {
    if (keys.findIndex((x) => x.equals(key)) !== k)
      throw new Error(`the name ${names[k]} is in the dictionary twice`);
    let prev = 0, cur = nodes[0].left;
    while (nodes[cur].ref > nodes[prev].ref) {   // (down to the closest key)
      prev = cur;
      cur = child(cur, key);
    }
    const ref = firstDiff(nodes[cur].key, key);
    prev = 0, cur = nodes[0].left;
    while (nodes[cur].ref > nodes[prev].ref && nodes[cur].ref < ref) {   // (down to where the new node goes)
      prev = cur;
      cur = child(cur, key);
    }
    const me = nodes.length;
    nodes.push(keyBit(key, ref) ? { ref, left: cur, right: me, key } : { ref, left: me, right: cur, key });
    if (prev === 0)
      nodes[0].left = me;
    else if (keyBit(key, nodes[prev].ref))
      nodes[prev].right = me;
    else
      nodes[prev].left = me;
  });
  return nodes.map(({ ref, left, right }) => ({ ref, left, right }));
}

// ---- glTF ----
const FLOAT = 5126;
/** A glTF file's JSON and its buffers: a .glb, or a .gltf with its buffers in data: URIs or files beside it */
export function readGltf(file) {
  const b = fs.readFileSync(file);
  let json, bin = null;
  if (b.length >= 12 && b.readUInt32LE(0) === 0x46546c67) {   // ("glTF": a .glb)
    let at = 12;
    while (at + 8 <= b.length) {
      const len = b.readUInt32LE(at), type = b.readUInt32LE(at + 4);
      if (at + 8 + len > b.length)
        throw new Error(`${file}: a chunk past the file's end`);
      if (type === 0x4e4f534a)
        json = JSON.parse(b.subarray(at + 8, at + 8 + len).toString("utf8"));
      else if (type === 0x004e4942)
        bin = b.subarray(at + 8, at + 8 + len);
      at += 8 + len;
    }
    if (!json)
      throw new Error(`${file}: a .glb with no JSON chunk`);
  } else {
    json = JSON.parse(b.toString("utf8"));
  }
  if (!json.asset || typeof json.asset.version !== "string" || !json.asset.version.startsWith("2."))
    throw new Error(`${file}: not glTF 2.0 (its asset.version)`);
  const buffers = (json.buffers ?? []).map((buf, i) => {
    if (buf.uri === undefined) {
      if (!bin)
        throw new Error(`${file}: buffer ${i} has no uri and the file no binary chunk`);
      return bin;
    }
    const m = /^data:[^,]*;base64,(.*)$/s.exec(buf.uri);
    if (m)
      return Buffer.from(m[1], "base64");
    if (/^[a-z]+:/i.test(buf.uri) || buf.uri.includes(".."))
      throw new Error(`${file}: buffer ${i}'s uri is not a file beside it`);
    return fs.readFileSync(path.join(path.dirname(file), decodeURIComponent(buf.uri)));
  });
  return { json, buffers };
}
const COMPONENTS = { SCALAR: 1, VEC3: 3, VEC4: 4 };
/** An accessor's floats, as arrays of its type's components */
function floats({ json, buffers }, index, what) {
  const a = json.accessors?.[index];
  if (!a)
    throw new Error(`${what}: no accessor ${index}`);
  const k = COMPONENTS[a.type];
  if (a.componentType !== FLOAT || !k)
    throw new Error(`${what}: its accessor is not float SCALAR, VEC3 or VEC4 (normalized integers are not read: export floats)`);
  const v = json.bufferViews?.[a.bufferView];
  const buf = v && buffers[v.buffer];
  if (!buf)
    throw new Error(`${what}: its accessor has no buffer`);
  const stride = v.byteStride ?? 4 * k, start = (v.byteOffset ?? 0) + (a.byteOffset ?? 0);
  if (a.count < 1 || start + stride * (a.count - 1) + 4 * k > Math.min(buf.length, (v.byteOffset ?? 0) + v.byteLength))
    throw new Error(`${what}: its accessor is past its buffer`);
  const out = [];
  for (let i = 0; i < a.count; i++) {
    const e = [];
    for (let c = 0; c < k; c++)
      e.push(buf.readFloatLE(start + stride * i + 4 * c));
    out.push(e);
  }
  return out;
}

function slerp(a, b, t) {
  let d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
  const bb = d < 0 ? b.map((x) => -x) : b;
  d = Math.abs(d);
  if (d > 0.9995)
    return normalize(a.map((x, i) => x + (bb[i] - x) * t));
  const th = Math.acos(d), s = Math.sin(th);
  return a.map((x, i) => (x * Math.sin((1 - t) * th) + bb[i] * Math.sin(t * th)) / s);
}
function normalize(q) {
  const n = Math.hypot(...q) || 1;
  return q.map((x) => x / n);
}

/** a channel's value at time t (its sampler's interpolation) */
function sample(times, values, interp, t, rotation) {
  const cubic = interp === "CUBICSPLINE";
  const at = (i) => (cubic ? values[3 * i + 1] : values[i]);
  if (t <= times[0])
    return at(0);
  const last = times.length - 1;
  if (t >= times[last])
    return at(last);
  let i = 0;
  while (i < last - 1 && times[i + 1] <= t)
    i++;
  const dt = times[i + 1] - times[i], u = dt > 0 ? (t - times[i]) / dt : 0;
  if (interp === "STEP")
    return at(i);
  if (cubic) {   // (glTF's Hermite: the values and their out- and in-tangents, scaled by the interval)
    const p0 = values[3 * i + 1], m0 = values[3 * i + 2], p1 = values[3 * (i + 1) + 1], m1 = values[3 * (i + 1)];
    const u2 = u * u, u3 = u2 * u;
    const v = p0.map((x, c) => (2 * u3 - 3 * u2 + 1) * x + (u3 - 2 * u2 + u) * dt * m0[c] + (-2 * u3 + 3 * u2) * p1[c] + (u3 - u2) * dt * m1[c]);
    return rotation ? normalize(v) : v;
  }
  return rotation ? slerp(at(i), at(i + 1), u) : at(i).map((x, c) => x + (at(i + 1)[c] - x) * u);
}

/** Each of a glTF's animations, sampled at every frame: [{ name, frames, bones: [{ name, s, r, t }] }] (s, r, t: a value a
 *  frame, or null when the animation leaves it; r quaternions x, y, z, w) */
export function sampleGltf(gltf, { fps = 30, file = "the glTF" } = {}) {
  const { json } = gltf;
  const anims = json.animations ?? [];
  if (!anims.length)
    throw new Error(`${file} has no animations`);
  return anims.map((an, ai) => {
    const name = an.name;
    if (typeof name !== "string" || !/^[A-Za-z0-9_.-]{1,127}$/.test(name))
      throw new Error(`${file}: animation ${ai} has no name (letters, digits, _ . -): the game plays an animation by its name`);
    let end = 0;
    const channels = an.channels.map((ch, ci) => {
      const what = `${file}: animation ${name}'s channel ${ci}`;
      const node = json.nodes?.[ch.target?.node];
      if (!node || typeof node.name !== "string" || !node.name)
        throw new Error(`${what}: its node has no name (the game finds a bone by its name)`);
      const pathName = ch.target.path;
      if (!["translation", "rotation", "scale"].includes(pathName))
        throw new Error(`${what}: ${pathName} is not a bone's translation, rotation or scale (morph weights are not taken)`);
      const sm = an.samplers?.[ch.sampler];
      if (!sm)
        throw new Error(`${what}: no sampler`);
      const interp = sm.interpolation ?? "LINEAR";
      if (!["LINEAR", "STEP", "CUBICSPLINE"].includes(interp))
        throw new Error(`${what}: interpolation ${interp}`);
      const times = floats(gltf, sm.input, what).map((x) => x[0]);
      const values = floats(gltf, sm.output, what);
      if (values.length !== times.length * (interp === "CUBICSPLINE" ? 3 : 1) || values[0].length !== (pathName === "rotation" ? 4 : 3))
        throw new Error(`${what}: its values do not match its times`);
      for (let i = 1; i < times.length; i++)
        if (!(times[i] >= times[i - 1]))
          throw new Error(`${what}: its times are not in order`);
      end = Math.max(end, times.at(-1));
      return { bone: node.name, path: pathName, times, values, interp };
    });
    const frames = Math.max(1, Math.round(end * fps));
    if (frames > 1023)
      throw new Error(`${file}: animation ${name} is ${frames} frames: at most 1023 (34 s at 30 frames a second)`);
    const bones = new Map();
    for (const c of channels) {
      const b = bones.get(c.bone) ?? { name: c.bone, s: null, r: null, t: null };
      const key = c.path === "scale" ? "s" : c.path === "rotation" ? "r" : "t";
      if (b[key])
        throw new Error(`${file}: animation ${name} moves ${c.bone}'s ${c.path} twice`);
      b[key] = [];
      for (let f = 0; f <= frames; f++)
        b[key].push(sample(c.times, c.values, c.interp, f / fps, key === "r"));
      if (key === "r")   // (each quaternion on the side of the one before: no turn the long way round between frames)
        for (let f = 1; f <= frames; f++)
          if (b.r[f].reduce((s, x, i) => s + x * b.r[f - 1][i], 0) < 0)
            b.r[f] = b.r[f].map((x) => -x);
      bones.set(c.bone, b);
    }
    return { name, frames, bones: [...bones.values()] };
  });
}

// ---- the animation file ----
const SCALE_ONE = 1 << 24, VOLUME_ONE = 1 << 25, ROTATE_ZERO = 1 << 26, TRANSLATE_ZERO = 1 << 27;
const constant = (v) => v.every((x) => x.every((c, i) => Math.abs(c - v[0][i]) < 1e-6));

class Out {
  constructor() {
    this.b = Buffer.alloc(1 << 16);
    this.n = 0;
    this.ptrs = [];   // (offsets of the pointers the relocation table lists)
    this.strings = new Map();
    this.strRefs = [];   // ([offset of a pointer, string])
  }
  room(k) {
    while (this.n + k > this.b.length) {
      const g = Buffer.alloc(this.b.length * 2);
      this.b.copy(g);
      this.b = g;
    }
  }
  alloc(k, align = 8) {
    this.n = (this.n + align - 1) & ~(align - 1);
    this.room(k);
    const at = this.n;
    this.n += k;
    return at;
  }
  ptr(at, v) {
    this.b.writeBigUInt64LE(BigInt(v), at);
    this.ptrs.push(at);
  }
  str(at, s) {
    this.strRefs.push([at, s]);
    this.ptrs.push(at);
  }
}

/** The animation file (a Buffer, not compressed) of sampled animations (sampleGltf's), named name (its header's) */
export function writeAnimFile(anims, { name = "Animation", loop = false } = {}) {
  if (!anims.length || anims.length > 4096)
    throw new Error("an animation file holds 1 to 4096 animations");
  const o = new Out();
  o.alloc(0xf0);
  o.b.write("FRES    ", 0, "latin1");
  o.b.writeUInt32LE(0x000a0400, 8);
  o.b.writeUInt16LE(0xfeff, 0xc);
  o.b[0xe] = 3;
  o.str(0x20, name);
  const fska = o.alloc(0x50 * anims.length);
  o.ptr(0x58, fska);
  o.b.writeUInt16LE(anims.length, 0xe2);
  anims.forEach((an, ai) => {
    const a = fska + 0x50 * ai;
    o.b.write("FSKA", a, "latin1");
    o.b.writeUInt32LE(0x2200 | (loop ? 4 : 0), a + 4);   // (quaternion rotations, Maya's scale, looping or not)
    o.str(a + 8, an.name);
    o.str(a + 0x10, "");
    const nb = an.bones.length;
    if (!nb || nb > 1024)
      throw new Error(`animation ${an.name}: 1 to 1024 bones`);
    const bind = o.alloc(2 * nb);
    o.b.fill(0xff, bind, bind + 2 * nb);   // (bound by name when it plays)
    o.ptr(a + 0x20, bind);
    const boneAt = o.alloc(0x38 * nb);
    o.ptr(a + 0x28, boneAt);
    let curves = 0, baked = 0;
    an.bones.forEach((bone, bi) => {
      const p = boneAt + 0x38 * bi;
      const s = bone.s ?? [[1, 1, 1]], r = bone.r ?? [[0, 0, 0, 1]], t = bone.t ?? [[0, 0, 0]];
      if (!/^[A-Za-z0-9_.:-]{1,127}$/.test(bone.name))
        throw new Error(`animation ${an.name}: the bone name ${bone.name} is not one`);
      o.str(p, bone.name);
      // (its base values: only those the glTF gives, packed scale, rotation, translation, each flagged; a part left out is
      // the skeleton's own when it plays: UNCONFIRMED, the game's own files give all three)
      const vals = [...(bone.s ? s[0] : []), ...(bone.r ? normalize(r[0]) : []), ...(bone.t ? t[0] : [])];
      const base = o.alloc(4 * vals.length);
      vals.forEach((x, i) => o.b.writeFloatLE(x, base + 4 * i));
      o.ptr(p + 0x10, base);
      const list = [];   // (the curves: scale x, y, z, the rotation, translation x, y, z; each only where it moves)
      s[0].forEach((_, c) => bone.s && !constant(s.map((v) => [v[c]])) && list.push({ bit: 6 + c, off: 4 + 4 * c, v: s.map((v) => v[c]) }));
      if (bone.r && !constant(r))
        list.push({ bit: 12, off: 0x20, q: r.map(normalize) });
      t[0].forEach((_, c) => bone.t && !constant(t.map((v) => [v[c]])) && list.push({ bit: 13 + c, off: 0x10 + 4 * c, v: t.map((v) => v[c]) }));
      let flags = (bone.s ? 0x08 : 0) | (bone.r ? 0x10 : 0) | (bone.t ? 0x20 : 0);
      for (const c of list)
        flags |= 1 << c.bit;
      const moves = (bit0, n) => list.some((c) => c.bit >= bit0 && c.bit < bit0 + n);
      if (bone.s && !moves(6, 3) && s[0].every((x) => x === 1))
        flags |= SCALE_ONE | VOLUME_ONE;
      if (bone.r && !moves(12, 1) && normalize(r[0]).every((x, i) => x === [0, 0, 0, 1][i]))
        flags |= ROTATE_ZERO;
      if (bone.t && !moves(13, 3) && t[0].every((x) => x === 0))
        flags |= TRANSLATE_ZERO;
      o.b.writeUInt32LE(flags >>> 0, p + 0x28);
      o.b[p + 0x2c] = 3, o.b[p + 0x2d] = 4, o.b[p + 0x2e] = list.length, o.b[p + 0x2f] = (bone.s ? 3 : 0) + (bone.r ? 4 : 0);
      o.b.writeUInt32LE(curves, p + 0x30);
      if (list.length) {
        const cur = o.alloc(0x30 * list.length);
        o.ptr(p + 8, cur);
        list.forEach((c, k) => {
          const h = cur + 0x30 * k, n = an.frames + 1;
          const fr = o.alloc(2 * n);
          for (let f = 0; f < n; f++)
            o.b.writeInt16LE(f * 32, fr + 2 * f);   // (1/32 frames)
          o.ptr(h, fr);
          const keys = o.alloc((c.q ? 16 : 8) * n);
          for (let f = 0; f < n; f++) {
            if (c.q) {
              c.q[f].forEach((x, i) => o.b.writeFloatLE(x, keys + 16 * f + 4 * i));
            } else {   // (a value and its slope a frame: the mean of the slopes beside it, the ends' own)
              const v = c.v, slope = f === 0 ? v[1] - v[0] : f === n - 1 ? v[f] - v[f - 1] : (v[f + 1] - v[f - 1]) / 2;
              o.b.writeFloatLE(v[f], keys + 8 * f);
              o.b.writeFloatLE(slope, keys + 8 * f + 4);
            }
          }
          o.ptr(h + 8, keys);
          o.b.writeUInt16LE(c.q ? 0x4081 : 0x4001, h + 0x10);   // (frames 16-bit, keys float; a quaternion's curve)
          o.b.writeUInt16LE(n, h + 0x12);
          o.b.writeUInt32LE(c.off, h + 0x14);
          o.b.writeFloatLE(0, h + 0x18);
          o.b.writeFloatLE(an.frames, h + 0x1c);
          baked += 16 * n;
        });
      }
      curves += list.length;
    });
    o.b.writeUInt32LE(an.frames, a + 0x40);
    o.b.writeUInt32LE(curves, a + 0x44);
    o.b.writeUInt32LE(baked, a + 0x48);   // (UNCONFIRMED: the game's rule for this size is not known; an upper bound)
    o.b.writeUInt16LE(nb, a + 0x4c);
  });
  // the dictionary of the animations by name
  const nodes = resDic(anims.map((a) => a.name));
  const dic = o.alloc(8 + 16 * nodes.length);
  // (a BFRES's dictionaries have no magic, a BNTX's "_DIC")
  o.b.writeUInt32LE(anims.length, dic + 4);
  nodes.forEach((nd, i) => {
    o.b.writeInt32LE(nd.ref, dic + 8 + 16 * i);
    o.b.writeUInt16LE(nd.left, dic + 12 + 16 * i);
    o.b.writeUInt16LE(nd.right, dic + 14 + 16 * i);
    o.str(dic + 16 + 16 * i, i ? anims[i - 1].name : "");
  });
  o.ptr(0x60, dic);
  // the string pool: an empty string in its count's padding, then each name once
  const str = o.alloc(0x18);
  o.b.write("_STR", str, "latin1");
  o.strings.set("", str + 0x14);
  for (const [, s] of o.strRefs) {
    if (o.strings.has(s))
      continue;
    const bytes = Buffer.from(s, "utf8");
    const at = o.alloc(2 + bytes.length + 1, 2);
    o.b.writeUInt16LE(bytes.length, at);
    bytes.copy(o.b, at + 2);
    o.b[at + 2 + bytes.length] = 0;
    o.strings.set(s, at);
  }
  const poolEnd = (o.n + 1) & ~1;
  o.alloc(0, 2);
  o.b.writeUInt32LE(o.strings.size - 1, str + 0x10);
  for (const [at, s] of o.strRefs)
    o.b.writeBigUInt64LE(BigInt(o.strings.get(s)), at);
  o.b.writeUInt32LE(o.strings.get(name) + 2, 0x10);
  o.b.writeUInt16LE(str, 0x16);
  o.ptr(0xd0, str + 0x14);
  o.b.writeUInt32LE(poolEnd - str, 0xd8);
  // the relocation table: one section of every pointer (and the game's five empty ones after it), a pointer an entry
  const rlt = o.alloc(0x10 + 6 * 0x18 + 8 * o.ptrs.length);
  o.b.writeBigUInt64LE(BigInt(rlt - str), str + 8);
  o.b.write("_RLT", rlt, "latin1");
  o.b.writeUInt32LE(rlt, rlt + 4);
  o.b.writeUInt32LE(6, rlt + 8);
  const ptrs = [...o.ptrs].sort((x, y) => x - y);
  o.b.writeUInt32LE(0, rlt + 0x18);   // (section 0: from the start to the table, every entry)
  o.b.writeUInt32LE(rlt, rlt + 0x1c);
  o.b.writeUInt32LE(0, rlt + 0x20);
  o.b.writeUInt32LE(ptrs.length, rlt + 0x24);
  for (let k = 1; k < 6; k++) {
    const s = rlt + 0x10 + 0x18 * k;
    o.b.writeUInt32LE(rlt, s + 8);
    o.b.writeUInt32LE(ptrs.length, s + 0x10);
  }
  ptrs.forEach((at, i) => {
    const e = rlt + 0x10 + 6 * 0x18 + 8 * i;
    o.b.writeUInt32LE(at, e);
    o.b.writeUInt16LE(1, e + 4);
    o.b[e + 6] = 1;
  });
  o.b.writeUInt32LE(rlt, 0x18);
  o.b.writeUInt32LE(o.n, 0x1c);
  return o.b.subarray(0, o.n);
}

// ---- a model's skeleton, as a glTF ----
function eulerXyzToQuat(x, y, z) {   // (R = Rz Ry Rx: UNCONFIRMED as the game's order, docs/dev/reference/assets.md)
  const cx = Math.cos(x / 2), sx = Math.sin(x / 2), cy = Math.cos(y / 2), sy = Math.sin(y / 2), cz = Math.cos(z / 2), sz = Math.sin(z / 2);
  return [sx * cy * cz - cx * sy * sz, cx * sy * cz + sx * cy * sz, cx * cy * sz - sx * sy * cz, cx * cy * cz + sx * sy * sz];
}
/** The skeleton of a model file (BFRES 10, decompressed) as a glTF's JSON: a node a bone, with its name, its parent's
 *  children and its rest pose (translation, rotation, scale) */
export function skeletonGltf(b, { file = "the model" } = {}) {
  const q = (at) => Number(b.readBigUInt64LE(at));
  const str = (p) => b.subarray(p + 2, p + 2 + b.readUInt16LE(p)).toString("utf8");
  if (b.length < 0x100 || b.toString("latin1", 0, 8) !== "FRES    " || b[0xa] !== 10)
    throw new Error(`${file} is not a BFRES 10 model`);
  if (b.readUInt16LE(0xdc) !== 1)
    throw new Error(`${file} holds no model (an animation file?)`);
  const fmdl = q(0x28), fskl = q(fmdl + 0x18);
  if (b.toString("latin1", fskl, fskl + 4) !== "FSKL")
    throw new Error(`${file}'s model has no skeleton`);
  const bones = q(fskl + 0x10), n = b.readUInt16LE(fskl + 0x38);
  const nodes = [];
  for (let i = 0; i < n; i++) {
    const p = bones + 0x58 * i;
    const f = (k) => b.readFloatLE(p + k);
    const euler = (b.readUInt32LE(p + 0x2c) >> 12) & 1;
    const r = euler ? eulerXyzToQuat(f(0x3c), f(0x40), f(0x44)) : normalize([f(0x3c), f(0x40), f(0x44), f(0x48)]);
    nodes.push({ name: str(q(p)), parent: b.readInt16LE(p + 0x22), translation: [f(0x4c), f(0x50), f(0x54)], rotation: r,
      scale: [f(0x30), f(0x34), f(0x38)] });
  }
  const json = { asset: { version: "2.0", generator: "longshot-mod skeleton (made of your own game's model: never ship it)" },
    scene: 0, scenes: [{ nodes: [] }], nodes: nodes.map(({ name, translation, rotation, scale }) => ({ name, translation, rotation, scale })) };
  nodes.forEach((nd, i) => {
    if (nd.parent < 0 || nd.parent >= n)
      json.scenes[0].nodes.push(i);
    else
      (json.nodes[nd.parent].children ??= []).push(i);
  });
  return json;
}

/** The skeleton of a model of the game at gameDir (Model/<project>.<fmdb>.bfres.zs, model "<project>.<fmdb>"), read with the
 *  game's dictionary: the glTF's JSON */
export async function skeletonOf(gameDir, model) {
  const { romfsOf, decompress, readSarc } = await import("./components.js");
  const romfs = romfsOf(gameDir);
  const file = path.join(romfs, "Model", `${model}.bfres.zs`);
  if (!fs.existsSync(file))
    throw new Error(`the game has no Model/${model}.bfres.zs (a model's "<ModelProjectName>.<FmdbName>")`);
  const dicts = readSarc(decompress([path.join(romfs, "Pack", "ZsDic.pack.zs")], null)[0]);
  const dict = dicts.get ? dicts.get("zs.zsdic") : dicts["zs.zsdic"];
  return skeletonGltf(decompress([file], dict ?? null)[0], { file: `Model/${model}.bfres.zs` });
}

// ---- the checks of `longshot-mod check` ----
/** A PNG's problem for the game (its signature, size, at most 4096 a side, not interlaced), or null */
export function pngProblem(b) {
  if (b.length < 33 || !b.subarray(0, 8).equals(Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a])) ||
      b.toString("latin1", 12, 16) !== "IHDR")
    return "not a PNG";
  const w = b.readUInt32BE(16), h = b.readUInt32BE(20);
  if (!w || !h || w > 4096 || h > 4096)
    return `${w}x${h}: an image is 1 to 4096 pixels a side`;
  if (b[28] !== 0)
    return "interlaced: the game reads PNGs that are not";
  return null;
}
/** A glTF's problem as `longshot-mod anim` would take it, or null */
export function gltfProblem(file) {
  try {
    sampleGltf(readGltf(file), { file: path.basename(file) });
    return null;
  } catch (err) {
    return err.message;
  }
}
