// The value model's type check, from the schema's structured types (modapi/schema, docs/modding/api-schema.md).
//
// Used twice: by the fake game on what its services return, and inside each mod's realm on the arguments a script
// passes (lib/prelude.js gets this function's source). So it must stay self-contained: no imports, nothing from
// outside its own body, and only the language's built-ins.

/**
 * @param {object} schema  lib/schema.json
 * @param {object} type    a structured type ({kind: "int"}, {kind: "optional", of: ...}, {kind: "record", name: ...})
 * @param {unknown} value
 * @param {string} where   what to call the value in the message
 * @returns {string | null} what is wrong, or null
 */
export function checkValue(schema, type, value, where) {
  switch (type.kind) {
    case "optional":
      return value === null || value === undefined ? null : checkValue(schema, type.of, value, where);
    case "bool":
      return typeof value === "boolean" ? null : where + " must be a boolean";
    case "int":
      return Number.isSafeInteger(value) ? null : where + " must be a whole number within ±2^53";
    case "number":
      // (finite only, as in the C bindings: JSON would turn NaN and the infinities into null. -0 may come back as 0)
      return Number.isFinite(value) ? null : where + " must be a finite number (not NaN or an infinity)";
    case "string":
      if (typeof value !== "string")
        return where + " must be a string";
      // (a lone surrogate has no UTF-8 form: the C bindings refuse it, so the fake does too)
      return /[\uD800-\uDBFF](?![\uDC00-\uDFFF])|(?<![\uD800-\uDBFF])[\uDC00-\uDFFF]/.test(value)
        ? where + " must be well-formed text (it has a lone surrogate)" : null;
    case "bytes": {
      // (a Uint8Array or an ArrayBuffer, of the realm's or the fake game's: by its tag, as the realms differ)
      const tag = Object.prototype.toString.call(value);
      if (tag !== "[object Uint8Array]" && tag !== "[object ArrayBuffer]")
        return where + " must be a Uint8Array or an ArrayBuffer";
      return value.byteLength > 4194304 ? where + " is more than 4194304 bytes" : null;
    }
    case "value": {
      // A structured value (api.toml [value]): JSON's data, refused rather than changed, within the limits. (Log's
      // parts are a variadic `value` the prelude turns into text first, so they never reach here.) The C adapter
      // (host/modapi/bindings.c to_json) makes the same refusals with the same messages; a Proxy it refuses too,
      // which a script cannot tell from here.
      const limits = schema.value || { depth: 64, bytes: 262144 };
      const lone = /[\uD800-\uDBFF](?![\uDC00-\uDFFF])|(?<![\uD800-\uDBFF])[\uDC00-\uDFFF]/;
      const at = (path, k) => /^[A-Za-z_$][A-Za-z0-9_$]*$/.test(k) ? path + "." + k : path + "[" + JSON.stringify(k) + "]";
      const walk = (v, path, depth) => {
        if (v === null || typeof v === "boolean")
          return null;
        if (typeof v === "number")
          return Number.isFinite(v) ? null : path + " is " + String(v) + ": a value's numbers are finite";
        if (typeof v === "string")
          return lone.test(v) ? path + " is a string with a lone surrogate (it has no UTF-8 form)" : null;
        if (v === undefined)
          return path + " is undefined: leave it out, or use null";
        if (typeof v !== "object")
          return path + " is a " + typeof v + ": a value is data (null, booleans, numbers, strings, lists, objects)";
        if (depth >= limits.depth)
          return path + " is nested deeper than " + limits.depth + " lists and objects";
        if (Array.isArray(v)) {
          for (let i = 0; i < v.length; i++) {
            if (!(i in v))
              return path + "[" + i + "] is a hole: use null";
            const err = walk(v[i], path + "[" + i + "]", depth + 1);
            if (err)
              return err;
          }
          return null;
        }
        const proto = Object.getPrototypeOf(v);
        if (proto !== Object.prototype && proto !== null)
          return path + " is not a plain object (" + Object.prototype.toString.call(v).slice(8, -1)
            + "): a value's objects are plain ones, {...}";
        for (const k of Object.keys(v)) {
          if (lone.test(k))
            return at(path, k) + "'s key has a lone surrogate (it has no UTF-8 form)";
          const err = walk(v[k], at(path, k), depth + 1);
          if (err)
            return err;
        }
        return null;
      };
      const err = walk(value, where, 0);
      if (err)
        return err;
      let bytes = 0;
      const text = JSON.stringify(value);
      for (let i = 0; i < text.length; i++) {
        const c = text.charCodeAt(i);
        bytes += c < 0x80 ? 1 : c < 0x800 ? 2 : c >= 0xD800 && c <= 0xDBFF ? (i++, 4) : 3;
      }
      return bytes > limits.bytes ? where + " is " + bytes + " bytes as JSON, more than " + limits.bytes : null;
    }
    case "unit":
      return checkValue(schema, type.of, value, where);
    case "feature":
      // (any text: a name this API version does not have is no feature here, and has() says false, as the game's
      // lsapi_arg_feature does; the types keep the closed list)
      if (typeof value !== "string")
        return where + " must be a string";
      return null;
    case "list": {
      if (!Array.isArray(value))
        return where + " must be a list";
      for (let i = 0; i < value.length; i++) {
        const err = checkValue(schema, type.of, value[i], where + "[" + i + "]");
        if (err)
          return err;
      }
      return null;
    }
    case "handle":
      // (a handle crosses the fake game's bridge as its id (one with methods of its own: an Action), or as
      //  {$handle, id, generation} (a module's methods': an Actor, a Rule); the prelude turns either into the opaque object a
      //  script holds, and checks a script's handle arguments itself, so a script never makes one of these)
      if (Number.isSafeInteger(value) && value > 0)
        return null;
      return value !== null && typeof value === "object" && value.$handle === type.name && Number.isSafeInteger(value.id)
        && value.id > 0 && Number.isSafeInteger(value.generation) ? null : where + " must be a " + type.name + " handle";
    case "enum": {
      const e = schema.enums.find((x) => x.name === type.name);
      return e.values.includes(value) ? null : where + " must be one of " + e.values.map((v) => JSON.stringify(v)).join(", ");
    }
    case "record": {
      const r = schema.records.find((x) => x.name === type.name);
      if (value === null || typeof value !== "object" || Array.isArray(value))
        return where + " must be a " + r.name + " record";
      for (const f of r.fields) {
        if (f.feature && value[f.name] === null)
          continue;  // (a field whose feature the build lacks reads null)
        if (r.options && value[f.name] === undefined)
          continue;  // (an options record's field may be left out: player.set's changes)
        const err = checkValue(schema, f.type, value[f.name], where + "." + f.name);
        if (err)
          return err;
      }
      for (const k of Object.keys(value))
        if (!r.fields.some((f) => f.name === k) && !(r.options && value[k] === undefined))
          return where + " has no field " + JSON.stringify(k) + " (" + r.name + ")";
      return null;
    }
    default:
      return where + ": unknown type kind " + JSON.stringify(type.kind);
  }
}

/** The zero of a type: what the fake game's state starts from (a field whose feature a build lacks reads null). */
export function zeroOf(schema, type) {
  switch (type.kind) {
    case "optional":
      return null;
    case "bool":
      return false;
    case "int":
    case "number":
    case "unit":
      return 0;
    case "string":
      return "";
    case "list":
      return [];
    case "enum":
      return schema.enums.find((x) => x.name === type.name).values[0];
    case "record": {
      const r = schema.records.find((x) => x.name === type.name);
      return Object.fromEntries(r.fields.map((f) => [f.name, zeroOf(schema, f.type)]));
    }
    default:
      return null;
  }
}
