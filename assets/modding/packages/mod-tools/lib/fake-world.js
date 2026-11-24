// The fake game's gfx.world (as host/modapi/gfx_world.c): the world layer's shapes a mod makes, checked and capped as the
// host checks them, and the list of primitives the host would hand the renderer this frame (gpu/vk/mod_world.h). Nothing
// is drawn: a test reads game.gfx.world.shapes (each shape as the mod set it) or game.gfx.world.items() (the frame's
// primitives: a box as its 12 edges, a circle as its 48 segments, a shape that follows an actor at the actor's place).
// A mod's glTF models (gfx.model, as api::services::models) are looked at, not read: the path and the file's first bytes
// are checked (a .glb's magic, a .gltf's JSON with asset.version 2.x), and game.gfx.world.models lists them; what the
// game's reader refuses inside a file (content::assets::gltf) and the triangles' cap are the game's to say.

import fs from "node:fs";
import path from "node:path";

import { ApiError } from "./services.js";
import { imagePathProblem } from "./fake-ui.js";
import { look, pathProblem } from "./fake-files.js";

export const WORLD_CAPS = Object.freeze({ shapes: 2000, items: 16384, text: 128, segments: 48, distance: 2000,
  origin: 100000, widthMin: 0.5, widthMax: 16, sizeMin: 0.02, sizeMax: 50, pixelsMin: 4, pixelsMax: 540, radius: 1000,
  modelFile: 64 << 20, scaleMin: 0.001, scaleMax: 1000, angle: 3600 });
const OCCLUDE = ["hide", "fade", "none"];
const KINDS = ["line", "box", "circle", "billboard", "model"];
const handleId = (h) => (h !== null && typeof h === "object" ? h.id : h);
const utf8 = (s) => Buffer.byteLength(s, "utf8");

function point(where, what, v) {
  const ok = v !== null && typeof v === "object" && ["x", "y", "z"].every((k) => typeof v[k] === "number" &&
    Number.isFinite(v[k]) && Math.abs(v[k]) <= WORLD_CAPS.origin);
  if (!ok)
    throw new ApiError("ArgumentError", `${where}: ${what} is a point {x, y, z} in metres, each a number within `
      + `${WORLD_CAPS.origin} of the world's origin`);
  return { x: v.x, y: v.y, z: v.z };
}

/** "#rrggbb" or "#rrggbbaa" as its number 0xRRGGBBAA, or null (host/modapi/gfx_world.c modrt_world_color) */
export function worldColor(s) {
  if (typeof s !== "string" || !/^#([0-9a-fA-F]{6}|[0-9a-fA-F]{8})$/.test(s))
    return null;
  return s.length === 7 ? ((parseInt(s.slice(1), 16) * 256) + 255) >>> 0 : parseInt(s.slice(1), 16) >>> 0;
}

function color(where, what, s) {
  const c = worldColor(s);
  if (c === null)
    throw new ApiError("ArgumentError", `${where}: ${what} is a colour "#rrggbb" or "#rrggbbaa", given ${JSON.stringify(s)}`);
  return c;
}

function fields(where, what, o, known) {
  if (o === undefined || o === null)
    return {};
  if (typeof o !== "object" || Array.isArray(o))
    throw new ApiError("ArgumentError", `${where}: ${what} is an object`);
  for (const k of Object.keys(o))
    if (!known.includes(k))
      throw new ApiError("ArgumentError", `${where}: ${what} has no field "${k}" (${known.join(", ")})`);
  return o;
}

export class FakeWorld {
  constructor(game) {
    this._game = game;
    this._next = 1;
    /** The live shapes, in the order they were made: { id, kind, a, b, radius, color, width, occlude, maxDistance, fade,
     *  image, text, background, size, pixels, visible, follow: {id, generation} | null }. */
    this.shapes = [];
    /** The mod's models: { id, path, ready, released } (read at the call: none waits, as 4 may in the game). */
    this.models = [];
  }

  /** gfx.model(path): the path and the file's first bytes checked, the Promise settled with the model's handle */
  _model(p, promise) {
    const where = "longshot/gfx model()";
    const why = pathProblem(p);
    if (why)
      throw new ApiError("ArgumentError", `${where}: ${why}`);
    if (!/\.(glb|gltf)$/i.test(p))
      throw new ApiError("ArgumentError", `${where}: ${p}: a model is a glTF file, .glb or .gltf`);
    const l = look(this._game.modDir, p);
    if (l.kind !== "file") {
      promise.reject("NotFoundError", `${where}: ${l.kind === "folder" ? `${p} is a folder, not a file` : l.why}`);
      return;
    }
    if (l.size > WORLD_CAPS.modelFile) {
      promise.reject("ArgumentError", `${where}: ${p}: ${l.size} bytes: a model is at most ${WORLD_CAPS.modelFile} with its files`);
      return;
    }
    const bytes = fs.readFileSync(path.join(this._game.modDir, ...p.split("/")));
    let ok = bytes.subarray(0, 4).toString("latin1") === "glTF";
    if (!ok) {
      try {
        ok = /^2\./.test(String(JSON.parse(bytes.toString("utf8"))?.asset?.version ?? ""));
      } catch {
        ok = false;
      }
    }
    if (!ok) {
      promise.reject("ArgumentError", `${where}: ${p}: not glTF 2.0`);
      return;
    }
    const m = { id: this._next++, path: p, ready: true, released: false };
    this.models.push(m);
    promise.resolve({ $handle: "Model", id: m.id, generation: 1 });
  }

  _liveModel(h, method) {
    const m = this.models.find((x) => x.id === handleId(h) && !x.released);
    if (!m)
      throw new ApiError("StaleHandleError", `Model.${method}(): the model was released`);
    return m;
  }

  _modelInfo(h) {
    this._liveModel(h, "info");
    // (the fake does not read the file: its size is the game's to say)
    return { triangles: 0, vertices: 0, textures: 0, bytes: 0, min: { x: 0, y: 0, z: 0 }, max: { x: 0, y: 0, z: 0 } };
  }

  _modelRelease(h) {
    const m = this.models.find((x) => x.id === handleId(h));
    if (m)
      m.released = true;
  }

  _rotation(where, what, r) {
    const ok = r !== null && typeof r === "object" && ["yaw", "pitch", "roll"].every((k) => typeof r[k] === "number" &&
      Number.isFinite(r[k]) && Math.abs(r[k]) <= WORLD_CAPS.angle);
    if (!ok)
      throw new ApiError("ArgumentError", `${where}: ${what} is {yaw, pitch, roll} in degrees, each a number within ${WORLD_CAPS.angle}`);
    return { yaw: r.yaw, pitch: r.pitch, roll: r.roll };
  }

  _scale(where, what, k) {
    if (typeof k !== "number" || !(k >= WORLD_CAPS.scaleMin && k <= WORLD_CAPS.scaleMax))
      throw new ApiError("ArgumentError", `${where}: ${what} is from ${WORLD_CAPS.scaleMin} to ${WORLD_CAPS.scaleMax}`);
    return k;
  }

  /** gfx.world.model(model, at, options?) */
  _modelShape(model, at, options) {
    const where = "gfx.world.model()";
    const m = this._liveModel(model, "draw");
    const s = this._new("model");
    s.model = m.path;
    s.a = point(where, "at", at);
    const o = fields(where, "options", options, ["yaw", "pitch", "roll", "scale", "color", "occlude", "maxDistance", "fade"]);
    s.rotation = this._rotation(where, "options' yaw, pitch and roll", { yaw: o.yaw ?? 0, pitch: o.pitch ?? 0, roll: o.roll ?? 0 });
    if (o.scale !== undefined)
      s.scale = this._scale(where, "options.scale", o.scale);
    if (o.color !== undefined)
      s.color = color(where, "options.color", o.color);
    if (o.occlude !== undefined) {
      if (!OCCLUDE.includes(o.occlude))
        throw new ApiError("ArgumentError", `${where}: options.occlude is one of ${OCCLUDE.join(", ")}`);
      s.occlude = o.occlude;
    }
    this._distances(where, o, s);
    this._room(where, true, this._cost(s));
    return this._add(s);
  }

  _setRotation(id, rotation) {
    const s = this._live(id, "setRotation");
    if (s.kind !== "model")
      throw new ApiError("ArgumentError", `WorldShape.setRotation(): setRotation is a model's; this is a ${s.kind}`);
    s.rotation = this._rotation("WorldShape.setRotation()", "rotation", rotation);
  }

  _setScale(id, scale) {
    const s = this._live(id, "setScale");
    if (s.kind !== "model")
      throw new ApiError("ArgumentError", `WorldShape.setScale(): setScale is a model's; this is a ${s.kind}`);
    s.scale = this._scale("WorldShape.setScale()", "scale", scale);
  }

  _items() {
    return this.shapes.reduce((n, s) => n + this._cost(s), 0);
  }

  _cost(s) {
    if (s.kind === "line" || s.kind === "model") return 1;
    if (s.kind === "box") return 12;
    if (s.kind === "circle") return WORLD_CAPS.segments;
    return s.text !== null ? utf8(s.text) + (s.background !== null ? 1 : 0) : 1;
  }

  _room(where, more, items) {
    if (more && this.shapes.length >= WORLD_CAPS.shapes)
      throw new ApiError("LimitError", `${where}: the mod has ${this.shapes.length} world shapes already: release one first`);
    if (this._items() + items > WORLD_CAPS.items)
      throw new ApiError("LimitError", `${where}: the mod's world shapes would come to ${this._items() + items} primitives, `
        + `over the ${WORLD_CAPS.items} a mod may have`);
  }

  _distances(where, o, s) {
    if (o.maxDistance !== undefined) {
      if (typeof o.maxDistance !== "number" || !(o.maxDistance >= 1 && o.maxDistance <= WORLD_CAPS.distance))
        throw new ApiError("ArgumentError", `${where}: maxDistance is from 1 to ${WORLD_CAPS.distance} metres`);
      s.maxDistance = o.maxDistance;
      if (o.fade === undefined && s.fade !== null && s.fade > s.maxDistance)
        s.fade = null;
    }
    if (o.fade !== undefined) {
      if (typeof o.fade !== "number" || !(o.fade >= 0 && o.fade <= s.maxDistance))
        throw new ApiError("ArgumentError", `${where}: fade is from 0 to maxDistance (${s.maxDistance} metres)`);
      s.fade = o.fade;
    }
  }

  _style(where, style, s) {
    const o = fields(where, "style", style, ["color", "width", "occlude", "maxDistance", "fade"]);
    const t = { ...s };
    if (o.color !== undefined)
      t.color = color(where, "style.color", o.color);
    if (o.width !== undefined) {
      if (t.kind === "billboard" || t.kind === "model")
        throw new ApiError("ArgumentError", `${where}: style.width is a line's: a billboard's size is its options' size or `
          + "pixels, a model's its scale");
      if (typeof o.width !== "number" || !(o.width >= WORLD_CAPS.widthMin && o.width <= WORLD_CAPS.widthMax))
        throw new ApiError("ArgumentError", `${where}: style.width is from ${WORLD_CAPS.widthMin} to ${WORLD_CAPS.widthMax} pixels`);
      t.width = o.width;
    }
    if (o.occlude !== undefined) {
      if (!OCCLUDE.includes(o.occlude))
        throw new ApiError("ArgumentError", `${where}: style.occlude is one of ${OCCLUDE.join(", ")}`);
      t.occlude = o.occlude;
    }
    this._distances(where, o, t);
    Object.assign(s, t);
  }

  _new(kind) {
    return { id: 0, kind, a: null, b: null, radius: null, color: kind === "billboard" || kind === "model" ? 0xffffffff
      : 0xffcc00ff, width: 2, occlude: "hide", maxDistance: 60, fade: null, image: null, text: null, background: null,
      size: 0.5, pixels: null, visible: true, follow: null, model: null, rotation: null, scale: 1 };
  }

  _add(s) {
    s.id = this._next++;
    this.shapes.push(s);
    return s.id;
  }

  _two(kind, a, b, style) {
    const where = `gfx.world.${kind}()`;
    const [an, bn] = kind === "box" ? ["min", "max"] : ["from", "to"];
    const s = this._new(kind);
    s.a = point(where, an, a), s.b = point(where, bn, b);
    if (kind === "box" && (s.a.x > s.b.x || s.a.y > s.b.y || s.a.z > s.b.z))
      throw new ApiError("ArgumentError", `${where}: a box's min is not more than its max on any axis`);
    this._style(where, style, s);
    this._room(where, true, this._cost(s));
    return this._add(s);
  }

  _line(from, to, style) { return this._two("line", from, to, style); }
  _box(min, max, style) { return this._two("box", min, max, style); }

  _circle(center, radius, style) {
    const where = "gfx.world.circle()";
    const s = this._new("circle");
    s.a = point(where, "center", center);
    if (typeof radius !== "number" || !(radius > 0 && radius <= WORLD_CAPS.radius))
      throw new ApiError("ArgumentError", `${where}: radius is more than 0 and at most ${WORLD_CAPS.radius} metres`);
    s.radius = radius;
    this._style(where, style, s);
    this._room(where, true, this._cost(s));
    return this._add(s);
  }

  _billboard(at, options) {
    const where = "gfx.world.billboard()";
    const s = this._new("billboard");
    s.a = point(where, "at", at);
    const o = fields(where, "options", options, ["image", "text", "background", "color", "size", "pixels", "occlude",
      "maxDistance", "fade"]);
    if (o.image !== undefined && o.text !== undefined)
      throw new ApiError("ArgumentError", `${where}: a billboard shows an image or a text, not both: make two billboards`);
    if (o.size !== undefined && o.pixels !== undefined)
      throw new ApiError("ArgumentError", `${where}: a billboard's height is in metres (size) or on the screen (pixels), not both`);
    if (o.size !== undefined) {
      if (typeof o.size !== "number" || !(o.size >= WORLD_CAPS.sizeMin && o.size <= WORLD_CAPS.sizeMax))
        throw new ApiError("ArgumentError", `${where}: options.size is from ${WORLD_CAPS.sizeMin} to ${WORLD_CAPS.sizeMax} metres`);
      s.size = o.size;
    }
    if (o.pixels !== undefined) {
      if (typeof o.pixels !== "number" || !(o.pixels >= WORLD_CAPS.pixelsMin && o.pixels <= WORLD_CAPS.pixelsMax))
        throw new ApiError("ArgumentError", `${where}: options.pixels is from ${WORLD_CAPS.pixelsMin} to ${WORLD_CAPS.pixelsMax}`);
      s.size = null, s.pixels = o.pixels;
    }
    if (o.color !== undefined)
      s.color = color(where, "options.color", o.color);
    if (o.background !== undefined) {
      if (o.text === undefined)
        throw new ApiError("ArgumentError", `${where}: options.background is a text's: this billboard has no text`);
      s.background = color(where, "options.background", o.background);
    }
    if (o.occlude !== undefined) {
      if (!OCCLUDE.includes(o.occlude))
        throw new ApiError("ArgumentError", `${where}: options.occlude is one of ${OCCLUDE.join(", ")}`);
      s.occlude = o.occlude;
    }
    this._distances(where, o, s);
    if (o.text !== undefined) {
      if (typeof o.text !== "string" || utf8(o.text) > WORLD_CAPS.text || o.text.includes("\0"))
        throw new ApiError("ArgumentError", `${where}: a billboard's text is at most ${WORLD_CAPS.text} bytes, with no NUL`);
      s.text = o.text;
    }
    this._room(where, true, this._cost(s));
    if (o.image !== undefined) {
      const why = typeof o.image === "string" ? imagePathProblem(o.image) : null;
      if (typeof o.image !== "string" || why)
        throw new ApiError("ArgumentError", `${where}: options.image: ${why ?? "a path of the mod's folder"}`);
      s.image = o.image;
    }
    return this._add(s);
  }

  _live(id, method) {
    const s = this.shapes.find((x) => x.id === id);
    if (!s)
      throw new ApiError("StaleHandleError", `WorldShape.${method}(): the world shape was released`);
    return s;
  }

  _moveTo(id, at) {
    const s = this._live(id, "moveTo");
    const p = point("WorldShape.moveTo()", "at", at);
    if (s.b) {
      const b = { x: s.b.x + p.x - s.a.x, y: s.b.y + p.y - s.a.y, z: s.b.z + p.z - s.a.z };
      s.b = point("WorldShape.moveTo()", "its other point", b);
    }
    s.a = p;
  }

  _setPoints(id, a, b) {
    const s = this._live(id, "setPoints");
    const where = "WorldShape.setPoints()";
    if (s.kind !== "line" && s.kind !== "box")
      throw new ApiError("ArgumentError", `${where}: a ${s.kind} has one point: moveTo(at) moves it`);
    const pa = point(where, s.kind === "box" ? "min" : "from", a), pb = point(where, s.kind === "box" ? "max" : "to", b);
    if (s.kind === "box" && (pa.x > pb.x || pa.y > pb.y || pa.z > pb.z))
      throw new ApiError("ArgumentError", `${where}: a box's min is not more than its max on any axis`);
    s.a = pa, s.b = pb;
  }

  _setStyle(id, style) {
    this._style("WorldShape.setStyle()", style, this._live(id, "setStyle"));
  }

  _setText(id, text) {
    const s = this._live(id, "setText");
    const where = "WorldShape.setText()";
    if (s.kind !== "billboard" || s.text === null)
      throw new ApiError("ArgumentError", `${where}: setText is a text billboard's (made with options.text); this is a ${s.kind}`);
    if (typeof text !== "string" || utf8(text) > WORLD_CAPS.text || text.includes("\0"))
      throw new ApiError("ArgumentError", `${where}: a billboard's text is at most ${WORLD_CAPS.text} bytes, with no NUL`);
    const cost = utf8(text) + (s.background !== null ? 1 : 0);
    this._room(where, false, cost - this._cost(s));
    s.text = text;
  }

  _follow(id, actor) {
    const s = this._live(id, "follow");
    s.follow = actor && typeof actor === "object" ? { id: actor.id, generation: actor.generation } : null;
  }

  _unfollow(id) { this._live(id, "unfollow").follow = null; }

  _setVisible(id, visible) { this._live(id, "setVisible").visible = !!visible; }

  _release(id) { this.shapes = this.shapes.filter((x) => x.id !== id); }

  _gone() {
    this.shapes = [];
    this.models = [];
  }

  /**
   * The primitives the host would hand the renderer this frame, in order: { kind: "line" | "quad" | "text", a, b?, color,
   * size, occlude, maxDistance, fade, text?, image?, background?, pixels, shape } (shape: the id it came from). Hidden shapes
   * and those whose actor is gone are left out, as the host leaves them out.
   */
  items() {
    const out = [];
    for (const s of this.shapes) {
      if (!s.visible)
        continue;
      let base = { x: 0, y: 0, z: 0 };
      if (s.follow) {
        const a = this._game._actorList.find((x) => x.id === s.follow.id && x.generation === s.follow.generation && !x.dead);
        if (!a || !a.position)
          continue;
        base = a.position;
      }
      const at = (p) => ({ x: p.x + base.x, y: p.y + base.y, z: p.z + base.z });
      const fade = s.fade ?? s.maxDistance * 0.2;
      const common = { color: s.color, occlude: s.occlude, maxDistance: s.maxDistance, fade, shape: s.id };
      const line = (p, q) => out.push({ kind: "line", a: at(p), b: at(q), size: s.width, ...common });
      if (s.kind === "line")
        line(s.a, s.b);
      else if (s.kind === "box") {
        const c = [];
        for (let i = 0; i < 8; i++)
          c.push({ x: (i & 1 ? s.b : s.a).x, y: (i & 2 ? s.b : s.a).y, z: (i & 4 ? s.b : s.a).z });
        for (let i = 0; i < 8; i++)
          for (let bit = 1; bit < 8; bit <<= 1)
            if (!(i & bit))
              line(c[i], c[i | bit]);
      } else if (s.kind === "model") {
        // (following an actor: the offset from the actor's place; the fake does not turn it with the actor's facing)
        out.push({ kind: "model", a: at(s.a), model: s.model, rotation: s.rotation, scale: s.scale, ...common });
      } else if (s.kind === "circle") {
        const n = WORLD_CAPS.segments;
        for (let i = 0; i < n; i++) {
          const t0 = 2 * Math.PI * i / n, t1 = 2 * Math.PI * (i + 1) / n;
          line({ x: s.a.x + s.radius * Math.cos(t0), y: s.a.y, z: s.a.z + s.radius * Math.sin(t0) },
            { x: s.a.x + s.radius * Math.cos(t1), y: s.a.y, z: s.a.z + s.radius * Math.sin(t1) });
        }
      } else if (s.text === null || s.text !== "") {
        out.push({ kind: s.text !== null ? "text" : "quad", a: at(s.a), size: s.pixels ?? s.size, pixels: s.pixels !== null,
          text: s.text, image: s.image, background: s.background, ...common });
      }
    }
    return out;
  }
}

export const WORLD_KINDS = KINDS;
