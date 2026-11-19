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
    case "bytes":
      return Object.prototype.toString.call(value) === "[object Uint8Array]" ? null : where + " must be a Uint8Array";
    case "value":
      return null;
    case "unit":
      return checkValue(schema, type.of, value, where);
    case "feature":
      if (typeof value !== "string")
        return where + " must be a string";
      return schema.features.some((f) => f.name === value) ? null
        : where + " names no feature of API " + schema.version + " (" + JSON.stringify(value) + ")";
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
        const err = checkValue(schema, f.type, value[f.name], where + "." + f.name);
        if (err)
          return err;
      }
      for (const k of Object.keys(value))
        if (!r.fields.some((f) => f.name === k))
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
