// The fake game's prelude: evaluated inside each mod's own realm (a node:vm context) before the mod's code, the way
// the game's runtime prepares a QuickJS context (spec 7.2, 12.3). It builds the `longshot` global from the schema,
// takes the language cuts, and freezes the built-ins. lib/fake-game.js reads this file as text and wraps it, with
// lib/values.js's checkValue, as `return (<this expression>)`: so it is one function expression, with no `;` after it.
//
// Everything the API gives a script is made here, in the mod's realm, and only strings cross `bridge` (kept in a
// closure): the API itself hands a mod no object of the host's. That is fidelity to the game, not a sandbox:
// node:vm is not a security boundary, and the fake game runs a mod's code with the same rights as Node itself.
//
// `dispatchName` is the global (hidden, read-only) through which the fake game calls listeners with a time limit.
(function prelude(schemaText, bridge, dispatchName) {
  "use strict";
  const schema = JSON.parse(schemaText);
  const g = globalThis;

  // The language cuts: no eval, no shared memory, no WebAssembly (codeGeneration is off in the context too).
  for (const name of ["eval", "SharedArrayBuffer", "Atomics", "WebAssembly"]) {
    try {
      delete g[name];
    } catch (e) {
      // (a global that cannot be deleted is hidden instead)
    }
    if (name in g)
      Object.defineProperty(g, name, { value: undefined, writable: false, enumerable: false, configurable: false });
  }

  function makeError(name, message) {
    const err = new Error(message);
    Object.defineProperty(err, "name", { value: name, writable: true, configurable: true });
    return err;
  }

  function display(v) {
    if (typeof v === "string")
      return v;
    if (v === undefined)
      return "undefined";
    if (typeof v === "function")
      return "[function " + (v.name || "anonymous") + "]";
    if (v === null || typeof v !== "object")
      return String(v);
    if (v instanceof Error)
      return String(v.stack || v.name + ": " + v.message);
    try {
      return JSON.stringify(v);
    } catch (e) {
      return Object.prototype.toString.call(v);
    }
  }

  function describe(err) {
    if (err instanceof Error)
      return { name: String(err.name), message: String(err.message), stack: String(err.stack || "") };
    return { name: "Error", message: display(err), stack: "" };
  }

  function ask(op, a, b) {
    const reply = JSON.parse(bridge(op, a, b));
    if (reply && reply.error)
      throw makeError(reply.error.name, reply.error.message);
    return reply ? reply.value : null;
  }

  function makeFunction(f) {
    const fixed = f.params.filter((p) => !p.variadic);
    const variadic = f.params.find((p) => p.variadic);
    const name = "longshot." + f.path;
    const holder = {
      [f.name](...args) {
        // The order of the C thunks: context, permission and feature first (the host), then the arguments.
        ask("enter", f.path, "");
        if (args.length < fixed.length || (!variadic && args.length > fixed.length))
          throw makeError("BadArgument", name + " takes " + fixed.length + " argument(s), given " + args.length);
        const sent = [];
        for (let i = 0; i < fixed.length; i++) {
          const err = checkValue(schema, fixed[i].type, args[i], name + "'s " + fixed[i].name);
          if (err)
            throw makeError("BadArgument", err);
          sent.push(args[i]);
        }
        if (variadic)
          for (let i = fixed.length; i < args.length; i++) {
            const v = variadic.type.kind === "value" ? display(args[i]) : args[i];
            const err = checkValue(schema, variadic.type.kind === "value" ? { kind: "string" } : variadic.type, v,
              name + "'s " + variadic.name + "[" + (i - fixed.length) + "]");
            if (err)
              throw makeError("BadArgument", err);
            sent.push(v);
          }
        const value = ask("call", f.path, JSON.stringify(sent));
        return f.returns ? value : undefined;
      },
    };
    return holder[f.name];
  }

  const listeners = new Map();  // event path -> [{ listener, active }]

  function makeOn(ns) {
    const holder = {
      on(event, listener) {
        const e = ns.events.find((x) => x.name === event);
        if (!e)
          throw makeError("BadArgument", "longshot." + ns.name + " has no event "
            + (typeof event === "string" ? JSON.stringify(event) : display(event)) + " (it has " + ns.events.map((x) => JSON.stringify(x.name)).join(", ") + ")");
        ask("subscribe", e.path, "");  // (permission and feature first, as in the C bindings)
        if (typeof listener !== "function") {
          ask("unsubscribe", e.path, "");
          throw makeError("BadArgument", "longshot." + ns.name + ".on(" + JSON.stringify(e.name) + ", ...) needs a function");
        }
        const entry = { listener, active: true };
        if (!listeners.has(e.path))
          listeners.set(e.path, []);
        listeners.get(e.path).push(entry);
        return Object.freeze({
          off() {
            if (!entry.active)
              return;
            entry.active = false;
            const list = listeners.get(e.path);
            list.splice(list.indexOf(entry), 1);
            ask("unsubscribe", e.path, "");
          },
        });
      },
    };
    return holder.on;
  }

  // The namespaces, from the schema.
  const root = {};
  const byName = { longshot: root };
  for (const ns of schema.namespaces) {
    let obj = root;
    if (ns.name !== "longshot") {
      const dot = ns.name.lastIndexOf(".");
      const parent = dot < 0 ? root : byName[ns.name.slice(0, dot)];
      obj = {};
      parent[ns.name.slice(dot + 1)] = obj;
      byName[ns.name] = obj;
    }
    for (const c of ns.constants)
      obj[c.name] = c.value;
    for (const f of ns.functions)
      obj[f.name] = makeFunction(f);
    if (ns.events.length)
      obj.on = makeOn(ns);
  }
  Object.defineProperty(g, "longshot", { value: root, writable: false, enumerable: false, configurable: false });

  // Calls the event's listeners, each with its own copy of the payload; returns the faults as JSON.
  function dispatch(path, payloadText) {
    const faults = [];
    for (const entry of (listeners.get(path) || []).slice()) {
      if (!entry.active)
        continue;
      try {
        const r = entry.listener(JSON.parse(payloadText));
        if (r !== null && typeof r === "object" && typeof r.then === "function")
          r.then(undefined, (err) => bridge("fault", path, JSON.stringify(describe(err))));
      } catch (err) {
        faults.push(describe(err));
      }
    }
    return JSON.stringify(faults);
  }
  Object.defineProperty(g, dispatchName, { value: dispatch, writable: false, enumerable: false, configurable: false });

  // Freeze the built-ins and the API, deeply (spec 12.3). globalThis itself stays open for the mod's own names.
  const seen = new Set();
  function freeze(o) {
    if (o === null || (typeof o !== "object" && typeof o !== "function") || seen.has(o))
      return;
    seen.add(o);
    Object.freeze(o);
    for (const k of Reflect.ownKeys(o)) {
      const d = Object.getOwnPropertyDescriptor(o, k);
      if (!d)
        continue;
      if ("value" in d)
        freeze(d.value);
      else {
        freeze(d.get);
        freeze(d.set);
      }
    }
    freeze(Object.getPrototypeOf(o));
  }
  for (const k of Reflect.ownKeys(g)) {
    const d = Object.getOwnPropertyDescriptor(g, k);
    if (d && "value" in d && d.value !== g)
      freeze(d.value);
  }
  // (by name too, in case the realm's global does not list its built-ins as own properties)
  for (const name of ["Object", "Function", "Array", "String", "Number", "Boolean", "Symbol", "BigInt", "Error",
    "TypeError", "RangeError", "SyntaxError", "ReferenceError", "EvalError", "URIError", "AggregateError", "Promise",
    "Map", "Set", "WeakMap", "WeakSet", "WeakRef", "FinalizationRegistry", "RegExp", "Date", "JSON", "Math",
    "Reflect", "Proxy", "ArrayBuffer", "DataView", "Int8Array", "Uint8Array", "Uint8ClampedArray", "Int16Array",
    "Uint16Array", "Int32Array", "Uint32Array", "Float32Array", "Float64Array", "BigInt64Array", "BigUint64Array",
    "Intl"])
    freeze(g[name]);
  // (the prototypes no global names directly: iterators, generators, async functions)
  freeze(Object.getPrototypeOf([][Symbol.iterator]()));
  freeze(Object.getPrototypeOf(function* () {}));
  freeze(Object.getPrototypeOf(async function () {}));
  freeze(Object.getPrototypeOf(async function* () {}));

  return {
    dispatch,
    describe(err) {
      return JSON.stringify(describe(err));
    },
    dispose() {
      for (const list of listeners.values())
        for (const entry of list)
          entry.active = false;
      listeners.clear();
    },
  };
})
