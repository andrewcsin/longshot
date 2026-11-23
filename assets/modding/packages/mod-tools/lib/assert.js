// The assertions a mod's tests get (the second argument of each test: docs/modding/testing.md), the same on both hosts:
// Node's node:assert/strict for what the tests use (ok, equal, notEqual, deepEqual, notDeepEqual, strictEqual,
// notStrictEqual, deepStrictEqual, notDeepStrictEqual, throws, doesNotThrow, rejects, doesNotReject, match,
// doesNotMatch, fail), written here so a test runs under the game's QuickJS (longshot mod test) as in Node. Strict, as
// node:assert/strict: equal is Object.is, deepEqual compares prototypes, own enumerable keys, Map, Set, Date, RegExp,
// typed arrays, boxed primitives and errors' names and messages, with cycles. A failure is an AssertionError (code
// ERR_ASSERTION, actual, expected, operator), as Node's.

export class AssertionError extends Error {
  constructor({ message, actual, expected, operator }) {
    super(message);
    this.name = "AssertionError";
    this.code = "ERR_ASSERTION";
    this.actual = actual;
    this.expected = expected;
    this.operator = operator;
    this.generatedMessage = false;
  }
}

function show(v) {
  if (typeof v === "string") return JSON.stringify(v);
  if (typeof v === "bigint") return `${v}n`;
  if (typeof v === "function") return `[Function: ${v.name || "(anonymous)"}]`;
  if (typeof v === "symbol") return v.toString();
  if (v instanceof Error) return `${v.name}: ${v.message}`;
  if (v === undefined) return "undefined";
  if (typeof v === "number" && Object.is(v, -0)) return "-0";
  if (typeof v !== "object" || v === null) return String(v);
  try {
    const seen = new WeakSet();
    return JSON.stringify(v, (k, x) => {
      if (typeof x === "bigint") return `${x}n`;
      if (x instanceof Map) return { "[Map]": [...x] };
      if (x instanceof Set) return { "[Set]": [...x] };
      if (x === undefined) return "[undefined]";
      if (typeof x === "object" && x !== null) {
        if (seen.has(x)) return "[Circular]";
        seen.add(x);
      }
      return x;
    }, 2);
  } catch {
    return Object.prototype.toString.call(v);
  }
}

function fail(message, actual, expected, operator, generated) {
  if (message instanceof Error) throw message;
  const err = new AssertionError({ message: message ?? generated, actual, expected, operator });
  err.generatedMessage = message === undefined;
  throw err;
}

const tag = (v) => Object.prototype.toString.call(v);

function deepEq(a, b, memo) {
  if (Object.is(a, b)) return true;
  if (typeof a !== "object" || typeof b !== "object" || a === null || b === null) return false;
  if (Object.getPrototypeOf(a) !== Object.getPrototypeOf(b)) return false;
  if (tag(a) !== tag(b)) return false;
  const pair = memo.get(a);
  if (pair?.has(b)) return true;
  if (!pair) memo.set(a, new Set([b]));
  else pair.add(b);
  const t = tag(a);
  if (t === "[object Date]" && a.getTime() !== b.getTime()) return false;
  if (t === "[object RegExp]" && (a.source !== b.source || a.flags !== b.flags || a.lastIndex !== b.lastIndex)) return false;
  if ((t === "[object Number]" || t === "[object String]" || t === "[object Boolean]" || t === "[object BigInt]")
    && !Object.is(a.valueOf(), b.valueOf())) return false;
  if (a instanceof Error || t === "[object Error]")
    if (a.name !== b.name || a.message !== b.message) return false;
  if (ArrayBuffer.isView(a)) {
    if (a.byteLength !== b.byteLength) return false;
    const x = new Uint8Array(a.buffer, a.byteOffset, a.byteLength), y = new Uint8Array(b.buffer, b.byteOffset, b.byteLength);
    for (let i = 0; i < x.length; i++) if (x[i] !== y[i]) return false;
  }
  if (t === "[object ArrayBuffer]") {
    if (a.byteLength !== b.byteLength) return false;
    const x = new Uint8Array(a), y = new Uint8Array(b);
    for (let i = 0; i < x.length; i++) if (x[i] !== y[i]) return false;
  }
  if (Array.isArray(a) && a.length !== b.length) return false;
  if (t === "[object Map]") {
    if (a.size !== b.size) return false;
    for (const [k, v] of a) {
      if (b.has(k)) {
        if (!deepEq(v, b.get(k), memo)) return false;
        continue;
      }
      // (an object key: one of b's that is deeply equal, with an equal value)
      let found = false;
      for (const [k2, v2] of b)
        if (typeof k === "object" && k !== null && deepEq(k, k2, memo) && deepEq(v, v2, memo)) { found = true; break; }
      if (!found) return false;
    }
  }
  if (t === "[object Set]") {
    if (a.size !== b.size) return false;
    for (const v of a) {
      if (b.has(v)) continue;
      let found = false;
      for (const w of b)
        if (typeof v === "object" && v !== null && deepEq(v, w, memo)) { found = true; break; }
      if (!found) return false;
    }
  }
  const ka = Object.keys(a), kb = Object.keys(b);
  if (ka.length !== kb.length) return false;
  for (const k of ka) {
    if (!Object.prototype.hasOwnProperty.call(b, k)) return false;
    if (!deepEq(a[k], b[k], memo)) return false;
  }
  const sa = Object.getOwnPropertySymbols(a).filter((s) => Object.prototype.propertyIsEnumerable.call(a, s));
  const sb = Object.getOwnPropertySymbols(b).filter((s) => Object.prototype.propertyIsEnumerable.call(b, s));
  if (sa.length !== sb.length) return false;
  for (const s of sa) if (!deepEq(a[s], b[s], memo)) return false;
  return true;
}

/** Whether a and b are deeply and strictly equal, as node:util's isDeepStrictEqual */
export const isDeepStrictEqual = (a, b) => deepEq(a, b, new Map());

/** Whether err is what `expected` asks (a RegExp tested on String(err), a class, an object of properties, a function) */
function matches(err, expected, message, operator) {
  if (expected === undefined) return;
  if (expected instanceof RegExp) {
    if (!expected.test(String(err)))
      fail(message, err, expected, operator, `The input did not match the regular expression ${expected}. Input:\n\n${show(String(err))}\n`);
    return;
  }
  if (typeof expected === "function") {
    if (expected.prototype !== undefined && err instanceof expected) return;
    if (Error.isPrototypeOf(expected) || expected === Error)
      fail(message, err, expected, operator, `The error is expected to be an instance of "${expected.name}". Received "${err?.constructor?.name}"\n\nError message:\n\n${err?.message}`);
    const r = expected.call({}, err);
    if (r !== true)
      fail(message, err, expected, operator, `The ${expected.name ? `"${expected.name}" ` : ""}validation function is expected to return "true". Received ${show(r)}`);
    return;
  }
  if (typeof expected === "object" && expected !== null) {
    for (const k of Object.keys(expected)) {
      const want = expected[k], got = err?.[k];
      const ok = want instanceof RegExp && typeof got === "string" ? want.test(got) : deepEq(got, want, new Map());
      if (!ok)
        fail(message, err, expected, operator, `Expected values to be strictly deep-equal:\n+ actual - expected\n\n  ${k}: ${show(got)} !== ${show(want)}\n`);
    }
  }
}

function assert(value, message) {
  assert.ok(value, message);
}

Object.assign(assert, {
  AssertionError,
  ok(value, message) {
    if (!value)
      fail(message, value, true, "==", `The expression evaluated to a falsy value:\n\n  assert.ok(${show(value)})\n`);
  },
  equal(actual, expected, message) {
    if (!Object.is(actual, expected))
      fail(message, actual, expected, "strictEqual",
        `Expected values to be strictly equal:\n\n${show(actual)} !== ${show(expected)}\n`);
  },
  notEqual(actual, expected, message) {
    if (Object.is(actual, expected))
      fail(message, actual, expected, "notStrictEqual", `Expected "actual" to be strictly unequal to: ${show(expected)}`);
  },
  deepEqual(actual, expected, message) {
    if (!isDeepStrictEqual(actual, expected))
      fail(message, actual, expected, "deepStrictEqual",
        `Expected values to be strictly deep-equal:\n+ actual - expected\n\n+ ${show(actual)}\n- ${show(expected)}\n`);
  },
  notDeepEqual(actual, expected, message) {
    if (isDeepStrictEqual(actual, expected))
      fail(message, actual, expected, "notDeepStrictEqual", `Expected "actual" not to be strictly deep-equal to: ${show(expected)}`);
  },
  throws(fn, expected, message) {
    if (typeof expected === "string") message = expected, expected = undefined;
    try {
      fn();
    } catch (err) {
      matches(err, expected, message, "throws");
      return;
    }
    fail(message, undefined, expected, "throws", `Missing expected exception${expected?.name ? ` (${expected.name})` : ""}.`);
  },
  doesNotThrow(fn, message) {
    try {
      fn();
    } catch (err) {
      fail(typeof message === "string" ? message : undefined, err, undefined, "doesNotThrow",
        `Got unwanted exception.\nActual message: "${err?.message ?? err}"`);
    }
  },
  async rejects(promiseOrFn, expected, message) {
    if (typeof expected === "string") message = expected, expected = undefined;
    try {
      await (typeof promiseOrFn === "function" ? promiseOrFn() : promiseOrFn);
    } catch (err) {
      matches(err, expected, message, "rejects");
      return;
    }
    fail(message, undefined, expected, "rejects", `Missing expected rejection${expected?.name ? ` (${expected.name})` : ""}.`);
  },
  async doesNotReject(promiseOrFn, message) {
    try {
      await (typeof promiseOrFn === "function" ? promiseOrFn() : promiseOrFn);
    } catch (err) {
      fail(typeof message === "string" ? message : undefined, err, undefined, "doesNotReject",
        `Got unwanted rejection.\nActual message: "${err?.message ?? err}"`);
    }
  },
  match(string, regexp, message) {
    if (typeof string !== "string" || !regexp.test(string))
      fail(message, string, regexp, "match",
        `The input did not match the regular expression ${regexp}. Input:\n\n${show(string)}\n`);
  },
  doesNotMatch(string, regexp, message) {
    if (typeof string === "string" && regexp.test(string))
      fail(message, string, regexp, "doesNotMatch",
        `The input was expected to not match the regular expression ${regexp}. Input:\n\n${show(string)}\n`);
  },
  fail(message = "Failed") {
    fail(message, undefined, undefined, "fail", message);
  },
});
assert.strictEqual = assert.equal;
assert.notStrictEqual = assert.notEqual;
assert.deepStrictEqual = assert.deepEqual;
assert.notDeepStrictEqual = assert.notDeepEqual;
assert.strict = assert;

export default assert;
