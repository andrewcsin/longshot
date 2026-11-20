// The fake game's longshot/gfx (as host/modapi/gfx.c): screen effects a mod makes, their params by name, and what the
// renderer would say of them. Nothing is drawn: a test reads game.gfx.effects (each effect's shader, point, params and
// switch, in the order the renderer would run them) and can play the renderer with game.gfx.report().
//
// The checks made at gfx.effect() are the host's, in its order: the options, the path (inside the mod, a .glsl file),
// the compiled .spv beside it, the GLSL it was compiled from (glslang's -g keeps it) equal to the .glsl, then its params
// block read from the SPIR-V. The rest of the effect template (gpu/vk/fx_spirv.h: resources, instructions, counted loops)
// is checked by the game alone, not here: a shader this fake takes can still be refused there with the reason.

import fs from "node:fs";
import path from "node:path";
import { ApiError } from "./services.js";
import { FakeWorld } from "./fake-world.js";

export const EFFECTS_PER_MOD = 8;
export const EFFECT_POINTS = ["beforeUpscale", "afterUpscale", "beforeHud"];
const PARAM_BYTES = 128;
const WHERE = "longshot/gfx effect()";

/** The params block and the source text of a SPIR-V module, as gpu/vk/fx_spirv.h reads them: null when not SPIR-V. */
export function reflect(bytes) {
  if (bytes.length < 20 || bytes.length % 4)
    return null;
  const w = new Uint32Array(bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.length));
  if (w[0] !== 0x07230203)
    return null;
  const str = (at, end) => {
    const b = Buffer.from(w.buffer, at * 4, (end - at) * 4);
    const z = b.indexOf(0);
    return b.subarray(0, z < 0 ? b.length : z).toString("utf8");
  };
  const types = new Map(), names = new Map(), offsets = new Map(), blocks = new Set();
  let push = 0, source = null;
  for (let i = 5; i < w.length;) {
    const op = w[i] & 0xffff, len = w[i] >>> 16;
    if (!len || i + len > w.length)
      return null;
    if (op === 3 && len > 4)   // OpSource with its text
      source = str(i + 4, i + len);
    else if (op === 2 && source !== null)   // OpSourceContinued
      source += str(i + 1, i + len);
    else if (op === 6)   // OpMemberName
      names.set(`${w[i + 1]}:${w[i + 2]}`, str(i + 3, i + len));
    else if (op === 72 && w[i + 3] === 35)   // OpMemberDecorate Offset
      offsets.set(`${w[i + 1]}:${w[i + 2]}`, w[i + 4]);
    else if (op === 71 && w[i + 2] === 2)   // OpDecorate Block
      blocks.add(w[i + 1]);
    else if (op === 22)
      types.set(w[i + 1], { kind: "float", width: w[i + 2] });
    else if (op === 23)
      types.set(w[i + 1], { kind: "vector", of: w[i + 2], n: w[i + 3] });
    else if (op === 30)
      types.set(w[i + 1], { kind: "struct", members: Array.from(w.subarray(i + 2, i + len)) });
    else if (op === 32)
      types.set(w[i + 1], { kind: "pointer", sc: w[i + 2], to: w[i + 3] });
    else if (op === 59 && w[i + 3] === 9)   // OpVariable PushConstant
      push = types.get(w[i + 1])?.to ?? -1;
    i += len;
  }
  const params = [];
  if (push) {
    const t = types.get(push);
    if (!t || t.kind !== "struct" || !blocks.has(push))
      return { params: null, source, why: "the params are a `layout(push_constant) uniform` block" };
    for (let m = 0; m < t.members.length; m++) {
      const mt = types.get(t.members[m]);
      const n = mt?.kind === "float" ? 1 : mt?.kind === "vector" && types.get(mt.of)?.kind === "float" ? mt.n : 0;
      const name = names.get(`${push}:${m}`), offset = offsets.get(`${push}:${m}`);
      if (!n || n > 4)
        return { params: null, source, why: `the params are floats and vec2, vec3 or vec4 (member ${m} is not)` };
      if (!name)
        return { params: null, source, why: "a member of the params block has no name: compile with glslang's -g, as "
          + "longshot-mod shaders does" };
      if (offset === undefined || offset % 4 || offset + 4 * n > PARAM_BYTES)
        return { params: null, source, why: `the params block passes 128 bytes, or a member has no offset (${name})` };
      params.push({ name, offset, components: n });
    }
  }
  if (source !== null) {
    const mark = source.indexOf("#line 1\n");
    if (mark >= 0)
      source = source.slice(mark + 8);
  }
  return { params, source, why: null };
}

const lf = (s) => s.replace(/\r\n/g, "\n");

export class FakeGfx {
  constructor(game) {
    this._game = game;
    this._next = 1;
    /** The live effects, in the order the renderer runs them: { id, shader, at, params, enabled, state, reason, gpuMs }.
     *  params: each param's numbers by name (a float as a list of one). */
    this.effects = [];
    /** The world layer (lib/fake-world.js, as host/modapi/gfx_world.c): its shapes, and items(), this frame's primitives. */
    this.world = new FakeWorld(game);
  }

  _options(options) {
    if (options === null || typeof options !== "object" || Array.isArray(options))
      throw new ApiError("ArgumentError", `${WHERE}: options is an object { shader, at?, params? }`);
    for (const k of Object.keys(options))
      if (!["shader", "at", "params"].includes(k))
        throw new ApiError("ArgumentError", `${WHERE}: options has no field "${k}" (shader, at, params)`);
    if (typeof options.shader !== "string")
      throw new ApiError("ArgumentError", `${WHERE}: options.shader is the path of a .glsl file in the mod's folder`);
    const at = options.at ?? "afterUpscale";
    if (!EFFECT_POINTS.includes(at))
      throw new ApiError("ArgumentError", `${WHERE}: options.at is one of ${EFFECT_POINTS.join(", ")}, not ${JSON.stringify(at)}`);
    return at;
  }

  // The shader's file and its compiled module: the reflection, or an ArgumentError naming what is wrong
  _shader(rel) {
    const bad = (why) => { throw new ApiError("ArgumentError", `${WHERE}: ${rel}: ${why}`); };
    const parts = rel.split("/");
    if (!rel || rel.startsWith("/") || rel.length > 1024 || rel.includes("\\") || rel.includes(":") ||
        parts.some((p) => !p || p === "." || p === ".."))
      bad("not a path inside the mod's folder ('/'-separated, no '..')");
    if (!rel.endsWith(".glsl"))
      bad("a shader is a .glsl file (compiled beside it into .glsl.spv by longshot-mod shaders)");
    const root = this._game.modDir;
    const file = path.join(root, ...parts);
    let glsl, spv;
    try {
      glsl = fs.readFileSync(file, "utf8");
    } catch {
      bad("no such file in the mod's folder");
    }
    try {
      spv = fs.readFileSync(file + ".spv");
    } catch {
      bad(`not compiled: run longshot-mod shaders, which writes ${parts[parts.length - 1]}.spv beside it`);
    }
    if (spv.length > (1 << 18))
      bad("the compiled shader passes 256 KB");
    const r = reflect(spv);
    if (!r)
      bad("its .spv is not SPIR-V");
    if (r.source === null)
      bad("its .spv keeps no source: compile it with longshot-mod shaders (glslang's -g)");
    if (lf(r.source) !== lf(glsl))
      bad("its .spv was compiled from another version of it: run longshot-mod shaders again");
    if (!r.params)
      bad(r.why);
    return r.params;
  }

  // values by name into the effect's params, checked as host/modapi/gfx.c checks them
  _apply(where, shape, into, params) {
    if (params === undefined)
      return;
    if (params === null || typeof params !== "object" || Array.isArray(params))
      throw new ApiError("ArgumentError", `${where}: params is an object of numbers and lists of numbers, by name`);
    for (const [name, v] of Object.entries(params)) {
      const p = shape.find((x) => x.name === name);
      if (!p)
        throw new ApiError("ArgumentError", `${where}: the shader has no param "${name}" (it has ${
          shape.length ? shape.map((x) => x.name).join(", ") : "none"})`);
      // (a float takes a number, never a list; a vector a list of exactly its size, never a number)
      const list = p.components === 1 ? (typeof v === "number" ? [v] : null) : (Array.isArray(v) ? v : null);
      if (!list || list.length !== p.components || !list.every((x) => typeof x === "number" && Number.isFinite(x)))
        throw new ApiError("ArgumentError", `${where}: param "${name}" is ${p.components === 1 ? "a number" :
          `a list of ${p.components} numbers`}`);
      into[name] = list.slice();
    }
  }

  _effect(options) {
    const at = this._options(options);
    if (this.effects.length >= EFFECTS_PER_MOD)
      throw new ApiError("LimitError", `${WHERE}: the mod has ${EFFECTS_PER_MOD} effects already: release one first`);
    const shape = this._shader(options.shader);
    const params = Object.fromEntries(shape.map((p) => [p.name, new Array(p.components).fill(0)]));
    this._apply(WHERE, shape, params, options.params);
    const id = this._next++;
    this.effects.push({ id, shader: options.shader, at, params, enabled: true, state: "waiting", reason: null, gpuMs: null,
                        _shape: shape });
    this._order();
    return id;
  }

  // (the renderer's order: by point, then the order they were made in)
  _order() {
    this.effects.sort((a, b) => EFFECT_POINTS.indexOf(a.at) - EFFECT_POINTS.indexOf(b.at) || a.id - b.id);
  }

  _live(id, method) {
    const e = this.effects.find((x) => x.id === id);
    if (!e)
      throw new ApiError("StaleHandleError", `Effect.${method}(): the effect was released`);
    return e;
  }

  _set(id, params) {
    const e = this._live(id, "set");
    const next = { ...e.params };
    this._apply("Effect.set()", e._shape, next, params);
    e.params = next;
  }

  _setEnabled(id, on) {
    const e = this._live(id, "setEnabled");
    e.enabled = on;
    if (!on && e.state === "running")
      e.state = "waiting";
  }

  /** What the effect's handle's info() answers now: {at, enabled, state, reason, gpuMs}. */
  info(id) {
    return this._info(id);
  }

  _info(id) {
    const e = this._live(id, "info");
    return { at: e.at, enabled: e.enabled, state: e.state, reason: e.reason, gpuMs: e.gpuMs };
  }

  _release(id) {
    this.effects = this.effects.filter((x) => x.id !== id);
  }

  _gone() {
    this.effects = [];
    this.world._gone();
  }

  /**
   * What the renderer says of an effect, as the game's would at its next frame: { state, reason?, gpuMs? }. The effect is
   * the handle the mod holds, or the id in game.gfx.effects.
   */
  report(effect, { state = "running", reason = null, gpuMs = null } = {}) {
    const id = typeof effect === "number" ? effect : effect?.id;
    const e = this.effects.find((x) => x.id === id);
    if (!e)
      throw new Error("report: no such live effect");
    if (!["waiting", "running", "stopped", "unsupported"].includes(state))
      throw new Error(`report: state is waiting, running, stopped or unsupported, not ${state}`);
    Object.assign(e, { state, reason, gpuMs });
  }
}
