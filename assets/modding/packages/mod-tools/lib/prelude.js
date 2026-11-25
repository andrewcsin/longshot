// The fake game's prelude: evaluated inside each mod's own realm (a node:vm context) before the mod's code, the way
// the game's runtime prepares a QuickJS context (spec 7.2, 12.3). It builds the API's objects from the schema (one per
// namespace; a module's own is its default export), the error classes, takes the language cuts, and freezes the
// built-ins and the API. lib/fake-game.js reads this file as text and wraps it, with lib/values.js's checkValue, as
// `return (<this expression>)`: so it is one function expression, with no `;` after it. The fake game then makes one
// vm.SyntheticModule per specifier ("longshot", "longshot/game"...) from the objects this returns: nothing goes on the
// global, as in the game.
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
  // Symbol.dispose, for `using` and a subscription's [Symbol.dispose] (QuickJS-ng has it; Node before 24 may not, and a
  // realm of its own then gets one that TypeScript's compiled `using` finds)
  if (typeof Symbol.dispose !== "symbol")
    Object.defineProperty(Symbol, "dispose", { value: Symbol("Symbol.dispose"), writable: false, enumerable: false,
      configurable: false });

  // ---- the error classes: LongshotError extends Error, the others extend it; `name` is each one's own ----
  const classes = Object.create(null);
  const fieldsOf = Object.create(null);
  const baseSpec = schema.errors.find((e) => e.base);
  const Base = { [baseSpec.name]: class extends Error {
    constructor(message, options) {
      super(message, options !== null && typeof options === "object" && "cause" in options
        ? { cause: options.cause } : undefined);
    }
  } }[baseSpec.name];
  Object.defineProperty(Base.prototype, "name", { value: baseSpec.name, writable: true, enumerable: false,
    configurable: true });
  classes[baseSpec.name] = Base;
  fieldsOf[baseSpec.name] = [];
  for (const spec of schema.errors) {
    if (spec.base)
      continue;
    const fields = spec.fields;
    const C = { [spec.name]: class extends Base {
      constructor(message, options) {
        super(message, options);
        for (const f of fields) {
          const v = options !== null && typeof options === "object" ? options[f] : undefined;
          Object.defineProperty(this, f, { value: v === undefined ? "" : String(v), writable: false, enumerable: true,
            configurable: false });
        }
      }
    } }[spec.name];
    Object.defineProperty(C.prototype, "name", { value: spec.name, writable: true, enumerable: false,
      configurable: true });
    classes[spec.name] = C;
    fieldsOf[spec.name] = fields;
  }

  function makeError(name, message, fields) {
    const C = classes[name] || Base;
    const options = Object.create(null);
    for (const f of fieldsOf[name] || [])
      options[f] = fields ? fields[f] : undefined;
    const err = new C(message, options);
    if (typeof Error.captureStackTrace === "function")
      Error.captureStackTrace(err, makeError);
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

  // (a callback the host called inside a call threw: its own exception goes on to the caller, as in the game)
  let rethrow = null;
  function ask(op, a, b) {
    const reply = JSON.parse(bridge(op, a, b));
    if (reply && reply.error && reply.error.name === "__rethrow") {
      const e = rethrow;
      rethrow = null;
      throw e;
    }
    if (reply && reply.error)
      throw makeError(reply.error.name, reply.error.message, reply.error.fields);
    return reply ? reply.value : null;
  }

  // ---- callbacks (a `callback` argument: the host keeps it and calls it later, or at once) and the API's Promises ----
  const callbacks = new Map();   // id -> the mod's function
  let callbackSerial = 0;
  const promises = new Map();    // id -> { resolve, reject }
  const keptHere = new Map();    // dev.keep's values this instance holds, by key (the same object each time)

  function callbackAdd(fn) {
    ask("callbackAdd", "", "");   // (LimitError past the mod's subscriptions, as in the game: they share one count)
    const id = ++callbackSerial;
    callbacks.set(id, fn);
    return id;
  }
  function callbackRelease(id) {
    if (callbacks.delete(id))
      ask("callbackOff", String(id), "");
  }
  function subscriptionOf(id) {
    const off = { off() {
      callbackRelease(id);
    } }.off;
    return Object.freeze({ off, [Symbol.dispose]: off });
  }
  function promiseOf(id) {
    let resolve, reject;
    const p = new Promise((res, rej) => {
      resolve = res;
      reject = rej;
    });
    promises.set(id, { resolve, reject });
    return p;
  }
  /** A callback called now, inside the host's call (dev.keep's init): its result as JSON, or why not */
  function callNow(id) {
    const fn = callbacks.get(id);
    if (!fn)
      return JSON.stringify({ problem: "the callback is not this call's" });
    let r;
    try {
      r = fn();
    } catch (err) {
      rethrow = err;
      return JSON.stringify({ threw: true });
    }
    const err = checkValue(schema, { kind: "value" }, r, "the callback's result");
    if (err)
      return JSON.stringify({ problem: err });
    return JSON.stringify({ value: r });
  }

  const seen = new Set();
  function freeze(o) {
    if (o === null || (typeof o !== "object" && typeof o !== "function") || seen.has(o))
      return o;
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
    return o;
  }
  // (a record the API hands over: frozen through, without walking into the shared prototypes again)
  function freezeRecord(v) {
    if (v !== null && typeof v === "object") {
      for (const k of Object.keys(v))
        freezeRecord(v[k]);
      Object.freeze(v);
    }
    return v;
  }

  // What names a member in a message: "longshot/game flags.get()", as the C bindings name it
  const what = (ns, name, suffix) => ns.module + " " + (ns.parent ? ns.member + "." : "") + name + suffix;

  // Handles (types.toml [[handle]]): objects with no data of their own and no prototype but their type's, whose only
  // members are their methods (as host/modapi/bindings.c makes them). What a handle is, {$handle, id, generation} as the
  // fake game's services give it, stays here where the script cannot reach it; a handle argument must be one of these.
  const handleWire = new WeakMap();
  const handleProtos = Object.create(null);
  for (const h of schema.handles || [])
    handleProtos[h.name] = Object.create(null);
  function makeWireHandle(w) {
    return makeHandle(w.$handle, w.id, { $handle: w.$handle, id: w.id, generation: w.generation });
  }
  // (a result or a payload from the fake game: its handles made objects, everywhere inside it)
  function fromWire(v) {
    if (Array.isArray(v))
      return v.map(fromWire);
    if (v !== null && typeof v === "object") {
      if (typeof v.$handle === "string" && v.$handle in handleProtos)
        return makeWireHandle(v);
      for (const k of Object.keys(v))
        v[k] = fromWire(v[k]);
    }
    return v;
  }

  // A function of a namespace (self undefined), or a handle's method (self its id, which the fake gets first). name is
  // what messages call it: "longshot/game flags.get()", "CameraOverride.setPosition()"
  // The functions whose service numbers its result for the frame (lsapi_ctx.result_key), and how many a mod keeps
  const KEYED = new Set(["actors.list"]);
  const KEPT = 8;
  /** A value as text with every object's keys in order: equal fields, equal text, whatever order they were written in */
  function canonical(v) {
    if (Array.isArray(v))
      return "[" + v.map(canonical).join(",") + "]";
    if (v !== null && typeof v === "object")
      return "{" + Object.keys(v).sort().filter((k) => v[k] !== undefined)
        .map((k) => JSON.stringify(k) + ":" + canonical(v[k])).join(",") + "}";
    return JSON.stringify(v);
  }

  function makeFunction(f, name, self) {
    const fixed = f.params.filter((p) => !p.variadic);
    const variadic = f.params.find((p) => p.variadic);
    const optional = fixed.length > 0 && fixed[fixed.length - 1].optional === true;
    const required = optional ? fixed.length - 1 : fixed.length;
    let cached = null;   // { frame, value }: a function cached per frame (f.cache === "frame")
    // (a result its service numbers for the frame, host/modapi/actors.c: asked again in the frame with the same fields, the
    //  same frozen array; the last KEPT of them, as host/modapi/bindings.c keeps MODRT_KEYED)
    const keyed = KEYED.has(f.path) ? [] : null;
    const holder = {
      [f.name](...args) {
        if (f.cache === "frame" && !args.length && cached && cached.frame === ask("frame", "", ""))
          return cached.value;
        // The order of the C thunks: context, permission and feature first (the host), then the arguments.
        ask("enter", f.path, "");
        // (a trailing options record may be left out, or given as undefined: its fields all absent; as the C adapter)
        if (optional && args.length === fixed.length && args[args.length - 1] === undefined)
          args.pop();
        if (args.length < required || (!variadic && args.length > fixed.length))
          throw makeError("ArgumentError", name + " takes " + (required === fixed.length ? fixed.length
            : required + " or " + fixed.length) + " argument(s), given " + args.length);
        const sent = [];
        for (let i = 0; i < Math.min(fixed.length, args.length); i++) {
          if (fixed[i].type.kind === "callback") {   // (kept below, once every other argument passed)
            if (typeof args[i] !== "function")
              throw makeError("ArgumentError", name + ": argument " + (i + 1) + " is not a function");
            sent.push(null);
            continue;
          }
          if (fixed[i].type.kind === "handle") {   // (one the API gave, of its type: never a look-alike object)
            const w = (args[i] !== null && typeof args[i] === "object") ? handleWire.get(args[i]) : undefined;
            if (!w || w.$handle !== fixed[i].type.name)
              throw makeError("ArgumentError", name + ": argument " + (i + 1) + " is not a " + fixed[i].type.name
                + " (a handle the API gave)");
            sent.push(w);
            continue;
          }
          const err = checkValue(schema, fixed[i].type, args[i], name + "'s " + fixed[i].name);
          if (err)
            throw makeError("ArgumentError", err);
          if (fixed[i].type.kind === "bytes") {   // (copied now, as the game's adapter copies it)
            sent.push({ $bytes: Array.from(new Uint8Array(args[i])) });
            continue;
          }
          sent.push(args[i]);
        }
        if (variadic)
          for (let i = fixed.length; i < args.length; i++) {
            const v = variadic.type.kind === "value" ? display(args[i]) : args[i];
            const err = checkValue(schema, variadic.type.kind === "value" ? { kind: "string" } : variadic.type, v,
              name + "'s " + variadic.name + "[" + (i - fixed.length) + "]");
            if (err)
              throw makeError("ArgumentError", err);
            sent.push(v);
          }
        // (dev.keep: a value this instance holds already is the same object again, init not called: host/modapi/dev.c)
        if (f.path === "dev.keep" && keptHere.has(args[0]))
          return keptHere.get(args[0]);
        const cb = f.callback !== null && f.callback < args.length ? callbackAdd(args[f.callback]) : 0;
        if (cb)
          sent[f.callback] = cb;
        if (self !== undefined)   // (a handle's method: its handle first, ahead of the script's arguments)
          sent.unshift(self);
        let value, keyedAt = null;
        try {
          const raw = ask("call", f.path, JSON.stringify(sent));
          if (keyed) {
            keyedAt = { frame: ask("frame", "", ""), args: canonical(sent), text: JSON.stringify(raw) };
            const hit = keyed.find((e) => e.frame === keyedAt.frame && e.args === keyedAt.args && e.text === keyedAt.text);
            if (hit)
              return hit.value;
          }
          value = fromWire(raw);
        } catch (err) {
          if (cb)
            callbackRelease(cb);
          throw err;
        }
        if (f.subscribes)
          return subscriptionOf(cb);
        if (cb)
          callbackRelease(cb);
        if (f.async)   // (the host's Promise: settled at a frame, lib/fake-game.js _settle)
          return promiseOf(value);
        if (f.path === "dev.keep") {
          keptHere.set(args[0], value);
          return value;
        }
        if (!f.returns)   // (a function with no result gives null, as the game's adapter does: host/modapi/bindings.c)
          return null;
        if (f.returns.kind === "bytes")   // (a fresh ArrayBuffer of the mod's, frozen, as the game's adapter makes it)
          return Object.freeze(new Uint8Array(value.$bytes).buffer);
        if (f.returns.kind === "handle")   // (an id; one given as { $handle, ... } is an object already: fromWire)
          return typeof value === "number" ? makeHandle(f.returns.name, value) : value;
        if (f.returns.kind === "list" && f.returns.of.kind === "record") {
          freezeRecord(value);   // (a list of records is snapshots: frozen, each and all, as in the game)
          if (keyed) {
            keyed.push({ ...keyedAt, value });
            if (keyed.length > KEPT)
              keyed.shift();
          }
          return value;
        }
        if (f.cache === "frame") {
          freezeRecord(value);
          cached = { frame: ask("frame", "", ""), value };
        }
        return value;
      },
    };
    return holder[f.name];
  }

  const listeners = new Map();  // event path (a handle's: "action.pressed#<id>") -> [{ listener, active }]
  const filters = new Map();    // filter path -> [{ fn, active, exclusive }]

  function subscribeOn(key, listener) {
    const entry = { listener, active: true };
    if (!listeners.has(key))
      listeners.set(key, []);
    listeners.get(key).push(entry);
    return entry;
  }

  function checkNoOptions(name, listener, options, count) {
    if (typeof listener !== "function")
      throw makeError("ArgumentError", name + " needs a function as its first argument");
    if (count > 2)
      throw makeError("ArgumentError", name + " takes a listener and its options, given " + count + " arguments");
    if (options !== undefined) {
      if (options === null || typeof options !== "object")
        throw makeError("ArgumentError", name + ": its options are an object (SubscribeOptions)");
      const keys = Object.keys(options);
      if (keys.length)
        throw makeError("ArgumentError", name + ": its options have no field " + JSON.stringify(keys[0])
          + " in API " + schema.version);
    }
  }

  // A handle's object (types.toml [[handle]]): of its type's prototype (the namespace's methods that take it first), its
  // own methods and events (self, the id, goes to the fake first), and [Symbol.dispose] its release, frozen. wire is what
  // crosses back when it is an argument ({ $handle, id, generation }: the actors' and rules' services give it so)
  function makeHandle(typeName, id, wire) {
    const h = schema.handles.find((x) => x.name === typeName);
    const obj = Object.create(handleProtos[typeName] || null);
    handleWire.set(obj, wire || { $handle: typeName, id });
    for (const f of h.functions)
      obj[f.name] = makeFunction(f, typeName + "." + f.name + "()", id);
    for (const e of h.events) {
      const name = typeName + "." + e.name + ".on()";
      obj[e.name] = Object.freeze({
        on(listener, options) {
          ask("enterHandleEvent", e.path, "");
          checkNoOptions(name, listener, options, arguments.length);
          ask("subscribe", e.path, "");
          const key = e.path + "#" + id;
          const entry = subscribeOn(key, listener);
          const off = { off() {
            if (!entry.active)
              return;
            entry.active = false;
            const list = listeners.get(key);
            list.splice(list.indexOf(entry), 1);
            ask("unsubscribe", e.path, "");
          } }.off;
          return Object.freeze({ off, [Symbol.dispose]: off });
        },
      });
    }
    // (a game object's has no release, its methods say when it is gone; one whose release is its module's method
    //  (a Rule's remove) has it, and its [Symbol.dispose], on its prototype)
    if (!h.release || !h.functions.some((f) => f.name === h.release))
      return Object.freeze(obj);
    // (released, its events' subscriptions go with it, as the host drops them: they would never fire again)
    const release = obj[h.release];
    obj[h.release] = { [h.release]() {
      const r = release();
      for (const e of h.events) {
        const key = e.path + "#" + id;
        for (const entry of listeners.get(key) || [])
          if (entry.active) {
            entry.active = false;
            ask("unsubscribe", e.path, "");
          }
        listeners.delete(key);
      }
      return r;
    } }[h.release];
    Object.defineProperty(obj, Symbol.dispose, { value: obj[h.release], enumerable: false });
    return Object.freeze(obj);
  }

  // A filter's subscribe (spec 8.2): name(filter, options?), options' exclusive taking the filter's claim
  function makeFilter(x, ns) {
    const name = what(ns, x.name, "()");
    return { [x.name](fn, options) {
      ask("enterFilter", x.path, "");
      if (typeof fn !== "function")
        throw makeError("ArgumentError", name + " needs a function as its first argument");
      if (arguments.length > 2)
        throw makeError("ArgumentError", name + " takes a filter and its options, given " + arguments.length
          + " arguments");
      let exclusive = false;
      if (options !== undefined) {
        if (options === null || typeof options !== "object" || Array.isArray(options))
          throw makeError("ArgumentError", name + ": its options are an object (FilterOptions)");
        for (const k of Object.keys(options)) {
          if (k !== "exclusive")
            throw makeError("ArgumentError", name + ": its options have no field " + JSON.stringify(k) + " in API "
              + schema.version);
          if (options[k] !== undefined && typeof options[k] !== "boolean")
            throw makeError("ArgumentError", name + ": its options' exclusive is a boolean");
          exclusive = options[k] === true;
        }
      }
      if (exclusive && !x.claim)
        throw makeError("ArgumentError", name + ": no filter here may be exclusive");
      if (exclusive)
        ask("claim", x.claim, name);
      ask("subscribe", x.path, "");
      const entry = { fn, active: true, exclusive };
      if (!filters.has(x.path))
        filters.set(x.path, []);
      filters.get(x.path).push(entry);
      const off = { off() {
        if (!entry.active)
          return;
        entry.active = false;
        const list = filters.get(x.path);
        list.splice(list.indexOf(entry), 1);
        ask("unsubscribe", x.path, "");
        if (entry.exclusive)
          ask("unclaim", x.claim, "");
      } }.off;
      return Object.freeze({ off, [Symbol.dispose]: off });
    } }[x.name];
  }

  // A draft of a record (spec 8.2): plain objects, sealed, the fixed fields not writable, with cancel()
  function makeDraft(value, readonly, state) {
    const seal = (o) => {
      for (const k of Object.keys(o))
        if (o[k] !== null && typeof o[k] === "object")
          seal(o[k]);
      return Object.seal(o);
    };
    const d = JSON.parse(JSON.stringify(value));
    for (const k of Object.keys(d))
      if (d[k] !== null && typeof d[k] === "object" && !readonly.includes(k))
        seal(d[k]);
    for (const k of readonly)
      Object.defineProperty(d, k, { value: d[k], writable: false, enumerable: true, configurable: false });
    Object.defineProperty(d, "cancel", { value: () => { state.cancelled = true; }, enumerable: false });
    return Object.seal(d);
  }

  function makeEvent(e, ns) {
    const name = what(ns, e.name, ".on()");
    return {
      on(listener, options) {
        ask("enterEvent", e.path, "");  // (where it runs, the permission and the feature first, as in the C bindings)
        if (typeof listener !== "function")
          throw makeError("ArgumentError", name + " needs a function as its first argument");
        if (arguments.length > 2)
          throw makeError("ArgumentError", name + " takes a listener and its options, given " + arguments.length
            + " arguments");
        // a filtered event's filter: its record, checked as an argument is, kept as the fields it gave
        let filter = null;
        if (e.filter && options !== undefined) {
          const err = checkValue(schema, { kind: "record", name: e.filter }, options, name + "'s filter");
          if (err)
            throw makeError("ArgumentError", err);
          filter = {};
          for (const k of Object.keys(options))
            if (options[k] !== undefined)
              filter[k] = options[k];
        } else if (e.filterRequired) {   // (a watched event: what the listener is to be told of, named)
          throw makeError("ArgumentError", name + " needs its filter (" + e.filter + ") as its second argument");
        } else if (options !== undefined) {
          if (options === null || typeof options !== "object")
            throw makeError("ArgumentError", name + ": its options are an object (SubscribeOptions)");
          const keys = Object.keys(options);
          if (keys.length)
            throw makeError("ArgumentError", name + ": its options have no field " + JSON.stringify(keys[0])
              + " in API " + schema.version);
        }
        if (e.filterRequired && !Object.keys(filter).length)
          throw makeError("ArgumentError", name + ": its filter (" + e.filter + ") names nothing: give one of its fields");
        // (a watched event's filter goes to the game, which watches what it names and may refuse it, as the host does)
        let watch = e.filterRequired ? JSON.stringify(filter) : "";
        const kept = ask("subscribe", e.path, watch);
        if (e.filterRequired && kept) {   // (as the game keeps it: flagChanged's ":id" as the flag's game name)
          filter = kept;
          watch = JSON.stringify(kept);
        }
        const entry = { listener, active: true, filter };
        if (!listeners.has(e.path))
          listeners.set(e.path, []);
        listeners.get(e.path).push(entry);
        const off = { off() {
          if (!entry.active)
            return;
          entry.active = false;
          const list = listeners.get(e.path);
          list.splice(list.indexOf(entry), 1);
          ask("unsubscribe", e.path, watch);
        } }.off;
        return Object.freeze({ off, [Symbol.dispose]: off });
      },
    };
  }

  // The API's objects, from the schema: one per namespace, a nested one on its parent
  const objects = Object.create(null);
  for (const ns of schema.namespaces) {
    const obj = {};
    objects[ns.name] = obj;
    if (ns.parent)
      objects[ns.parent][ns.member] = obj;
    for (const c of ns.constants)
      obj[c.name] = c.value !== null ? c.value : freezeRecord(ask("constant", c.path, ""));
    for (const f of ns.functions)
      obj[f.name] = makeFunction(f, what(ns, f.name, "()"));
    for (const e of ns.events)
      obj[e.name] = makeEvent(e, ns);
    for (const x of ns.filters)
      obj[x.name] = makeFilter(x, ns);
  }
  const modules = Object.create(null);
  for (const m of schema.modules)
    if (!m.reserved && !m.js)   // (the JavaScript ones are made at their first import: uiModules)
      modules[m.name] = objects[m.namespace];
  for (const name of Object.keys(classes))
    Object.defineProperty(modules.longshot, name, { value: classes[name], writable: false, enumerable: true,
      configurable: false });
  // each handle's methods: its module's functions with the handle first, and its [Symbol.dispose]
  for (const ns of schema.namespaces)
    for (const f of ns.functions) {
      if (!f.method)
        continue;
      const fn = objects[ns.name][f.name];
      const method = { [f.name](...args) {
        return fn(this, ...args);
      } }[f.name];
      Object.defineProperty(handleProtos[f.method], f.name, { value: method, enumerable: true });
      if (f.dispose)
        Object.defineProperty(handleProtos[f.method], Symbol.dispose, { value: method });
    }
  for (const name of Object.keys(handleProtos))
    freeze(handleProtos[name]);

  // ---- longshot/ui's native part, as host/modapi/ui.c modui_js_define makes it (commit, onEvents), with the two the
  // reconciler asks the host for (requestFlush, and settings: longshot/settings' own, as host/modapi/ui_module.c gives it):
  // made in this realm, so the reconciler gets no host object. The reconciler itself (lib/ui-runtime.js, generated from
  // modapi/ui/runtime.js) is evaluated by the fake game in this realm the first time the mod imports "longshot/ui" or its
  // jsx-runtime, and called with this.
  const uiFns = { events: null, flush: null };
  function uiModules(factory) {
    const native = Object.assign(Object.create(null), {   // (no prototype, as the host's: host/modapi/ui_module.c)
      commit(ops) {
        return ask("uiCommit", JSON.stringify(ops), "") === true;
      },
      onEvents(fn) {
        if (fn !== null && typeof fn !== "function")
          throw new TypeError("longshot/ui onEvents: a function (or null)");
        uiFns.events = fn;
      },
      requestFlush(fn) {
        uiFns.flush = fn;
        ask("uiRequestFlush", "", "");
      },
      project(x, y, z) {   // (host/modapi/ui.c js_project)
        return ask("uiProject", JSON.stringify({ x: +x, y: +y, z: +z }), "");
      },
      actorRef(v) {   // (host/modapi/ui.c js_actor_ref: an Actor handle's slot and generation, which only the host knows)
        const w = v !== null && typeof v === "object" ? handleWire.get(v) : undefined;
        return w && w.$handle === "Actor" ? [w.id, w.generation] : null;
      },
      settings: Object.freeze(Object.assign(Object.create(null), {
        get: modules["longshot/settings"].get,
        set: modules["longshot/settings"].set,
        onChange(fn) {
          return modules["longshot/settings"].changed.on(fn);
        },
        spec(id) {   // (<SettingRow>'s description of a declared setting: script::natives' setting_spec_json)
          return ask("uiSettingSpec", String(id), "");
        },
      })),
    });
    // (the game's HUD hidden: only where the fake game is told the game can, as the host gives it only where it can)
    if (ask("hudHidable", "", "") === true)
      native.hideGameHud = function hideGameHud() {
        ask("hideHud", "", "");
        let shown = false;
        return () => {
          if (!shown) {
            shown = true;
            ask("showHud", "", "");
          }
        };
      };
    return factory(native, { game: modules["longshot/game"], longshot: modules.longshot,
      permissions: modules["longshot/permissions"] });
  }

  // ---- longshot/behaviour's native part, as host/modapi/ui_module.c makes it: attached(), the [type, component] pairs of
  // the mod's content declarations (content.actor's scripts)
  function behaviourModules(factory) {
    const native = Object.assign(Object.create(null), {
      attached: () => ask("behaviourAttached", "", ""),
    });
    return factory(native, { longshot: modules.longshot, actors: modules["longshot/actors"], game: modules["longshot/game"],
      log: modules["longshot/log"] });
  }


  // ---- longshot/mods, longshot/net and longshot/worker's native part, as host/modapi/together.c makes it: made in this
  // realm, so lib/together-runtime.js (generated from modapi/together/runtime.js) gets no host object. Values cross to
  // the fake game as JSON text, after the checks the host's adapter makes (values.js's checkValue); a promise the host
  // settles later is kept here by its number until the fake game settles it ("together:settle"). Bytes cross as lists of
  // numbers, in the net calls' own fields only.
  const tg = { deliver: null, pending: new Map(), caller: null, exports: null, info: null };
  const VALUE = { kind: "value" };
  const WORKER_LIMITS = { value: { depth: (schema.value || {}).depth || 64, bytes: 1048576 } };
  function togetherInfo() {
    if (!tg.info)
      tg.info = ask("togetherInfo", "", "");
    return tg.info;
  }
  function pending(op, a, b) {
    const id = ask(op, a, b);
    return new Promise((resolve, reject) => tg.pending.set(id, { resolve, reject }));
  }
  const bytesOf = (data) => (typeof data === "string" ? { text: data } : { bytes: Array.from(data) });
  // A call to another mod's export: never throws, rejects (ModCallError, reason "value" for an argument that cannot cross)
  function modsCall(id, name, args) {
    try {
      for (let i = 0; i < args.length; i++) {
        const err = checkValue(schema, VALUE, args[i], name + "()'s argument " + (i + 1));
        if (err)
          throw makeError("ModCallError", "a call to " + id + " " + name + "(): " + err, { mod: id, reason: "value" });
      }
      return pending("modsCall", JSON.stringify({ id, name }), JSON.stringify(args));
    } catch (e) {
      return Promise.reject(e);
    }
  }
  // (a worker's message past its size is LimitError, a limit of workers; any other refusal is ArgumentError, as the
  //  host's adapter refuses a value)
  function checked(v, where, limits) {
    const err = checkValue(limits || schema, VALUE, v, where);
    if (err)
      throw makeError(limits && / bytes as JSON, more than /.test(err) ? "LimitError" : "ArgumentError", err);
    return JSON.stringify(v);
  }
  function togetherModules(factory) {
    const info = togetherInfo();
    const native = Object.assign(Object.create(null), {
      context: info.context,
      self: info.self,
      onDeliver(fn) {
        tg.deliver = fn;
      },
      running: (id) => ask("modsRunning", id, ""),
      caller: () => tg.caller,
      callerHas: (permission) => (tg.caller === null ? false : ask("modsCallerHas", tg.caller, permission)),
      checkPermission: (permission) => ask("modsCheckPermission", permission, ""),
      load: (id) => pending("modsLoad", id, ""),
      call: modsCall,
      listen: (full, on) => ask("modsListen", full, on ? "1" : ""),
      emit: (name, data) => ask("modsEmit", name, checked(data, "event \"" + name + "\" emit()'s data")),
      regAdd: (name, entry) => ask("regAdd", name, checked(entry, "registry \"" + name + "\" add()'s entry")),
      regRemove: (name, id) => ask("regRemove", name, String(id)),
      regList: (name) => ask("regList", name, ""),
      regWatch: (name, on) => ask("regWatch", name, on ? "1" : ""),
      claimant: (claim) => ask("claimant", claim, ""),
      claims: () => ask("claims", "", ""),
      // (system mods only: mods.inspect and mods.control; the fake game checks them as host/modapi/inspect.c does)
      inspect: () => {   // (one snapshot a frame, the same object, as the host keeps it)
        const frame = ask("frame", "", "");
        if (!tg.snapshot || tg.snapshotFrame !== frame)
          tg.snapshot = ask("modsInspect", "", ""), tg.snapshotFrame = frame;
        return tg.snapshot;
      },
      logs: (id) => ask("modsLogs", id, ""),
      restart: (id) => ask("modsRestart", id, ""),
      setEnabled: (id, on) => ask("modsSetEnabled", id, on ? "1" : ""),
      reload: (id) => ask("modsReload", id, ""),
      netConnect: (url, protocols) => pending("netConnect", url, JSON.stringify(protocols)),
      netFetch: (url, method, headers, body, timeout) => pending("netFetch", url,
        JSON.stringify({ method, headers, body: body === null ? null : bytesOf(body), timeout })),
      netSend: (id, data) => ask("netSend", String(id), JSON.stringify(bytesOf(data))),
      netClose: (id, code, reason) => ask("netClose", String(id), JSON.stringify({ code, reason })),
      netLimits: () => ask("netLimits", "", ""),
      ipcConnect: (endpoint) => ask("ipcConnect", endpoint, ""),
      ipcSend: (id, bytes) => ask("ipcSend", String(id), JSON.stringify(Array.from(bytes))),
      ipcClose: (id) => ask("ipcClose", String(id), ""),
      ipcConnected: (id) => ask("ipcConnected", String(id), ""),
      ipcLimits: () => ask("ipcLimits", "", ""),
      ipcPid: () => ask("ipcPid", "", ""),
      workerStart: (path) => ask("workerStart", path, ""),
      workerPost: (id, value) => ask("workerPost", String(id), checked(value, "worker post()'s value", WORKER_LIMITS)),
      workerStop: (id) => ask("workerStop", String(id), ""),
      parentPost: (value) => ask("parentPost", "", checked(value, "parent.post()'s value", WORKER_LIMITS)),
      workerLimits: () => ask("workerLimits", "", ""),
    });
    return factory(native, { longshot: modules.longshot });
  }
  // The functions of an import "mod:<id>": each an async function calling it through the host, made in this realm
  function modImports(id, namesText) {
    const o = Object.create(null);
    for (const name of JSON.parse(namesText))
      o[name] = { [name]: (...args) => modsCall(id, name, args) }[name];
    return Object.freeze(o);
  }
  // The fake game serves a call into this mod's exports: the export's synchronous part runs with caller() set; its
  // result (or what it threw) is told back through "modsReturn" once it is known
  // (one of the API's own errors the export threw, PermissionError, LimitError...: the caller gets that error with its
  //  fields, as host/modapi/together.c answer_thrown passes it on; anything else is ModCallError "threw")
  function thrown(e) {
    const name = e !== null && typeof e === "object" ? e.name : undefined;
    if (typeof name === "string" && Object.prototype.hasOwnProperty.call(fieldsOf, name) && name !== "LongshotError"
        && name !== "ModCallError" && name !== "HostError" && e instanceof classes[name]) {
      const fields = {};
      for (const f of fieldsOf[name])
        if (typeof e[f] === "string")
          fields[f] = e[f];
      return { ok: false, reason: "threw", message: display(e), api: { name, fields } };
    }
    return { ok: false, reason: "threw", message: display(e) };
  }
  function serve(p) {
    const back = (r) => bridge("modsReturn", String(p.callId), JSON.stringify(r));
    const fn = tg.exports !== null && Object.prototype.hasOwnProperty.call(tg.exports, p.name) ? tg.exports[p.name]
      : undefined;
    if (typeof fn !== "function") {
      back({ ok: false, reason: "no-export", message: p.name + " is not a function the entry module exports" });
      return;
    }
    const args = JSON.parse(p.args);
    let r;
    tg.caller = p.caller;
    try {
      r = fn(...args);
    } catch (e) {
      tg.caller = null;
      back(thrown(e));
      return;
    }
    tg.caller = null;
    Promise.resolve(r).then((v) => {
      const value = v === undefined ? null : v;
      const err = checkValue(schema, VALUE, value, p.name + "()'s result");
      back(err ? { ok: false, reason: "value", message: err } : { ok: true, value: JSON.stringify(value) });
    }, (e) => back(thrown(e)));
  }
  function togetherDispatch(path, payloadText) {
    tg.caller = null;   // (a serve the host's time limit cut short never reset it)
    const p = JSON.parse(payloadText);
    if (path === "together:settle") {
      const h = tg.pending.get(p.id);
      if (!h)
        return "[]";
      tg.pending.delete(p.id);
      if (p.ok) {
        let v = p.value;
        if (p.kind === "fetch")
          v = { ...v, body: new Uint8Array(v.body) };
        h.resolve(v);
      } else {
        h.reject(makeError(p.error.name, p.error.message, p.error.fields));
      }
      return "[]";
    }
    if (path === "together:serve") {
      serve(p);
      return "[]";
    }
    // together:deliver: [kind, a, b, c, d]
    if (p[0] === "net-message" && p[3] !== null)
      p[3] = new Uint8Array(p[3]);
    if (p[0] === "ipc-data")
      p[2] = new Uint8Array(p[2]);
    try {
      if (tg.deliver)
        tg.deliver(p[0], p[1], p[2], p[3], p[4]);
      return "[]";
    } catch (err) {
      return JSON.stringify([describe(err)]);
    }
  }

  // Calls the event's listeners, each with its own copy of the payload; returns the faults as JSON. The paths "ui:events"
  // and "ui:flush" call longshot/ui's functions instead (the fake game's host side); "callback:fire" a callback ({ id,
  // once }: a timer's), "promise:settle" settles one of the API's Promises ({ id, value } or { id, error }); "together:*"
  // are the host side of lib/together-runtime.js and of calls into this mod's exports.
  // A filter's chain (path "filter:<path>", payload {draft, readonly, record}): each filter in subscribe order, then the
  // exclusive ones, each on what the one before left; a throw or a field of the wrong type skips that one (a fault).
  // Returns {faults, draft, cancelled}
  function runFilters(path, payload) {
    const faults = [];
    let draft = payload.draft;
    const list = (filters.get(path) || []).slice();
    for (const pass of [false, true])
      for (const entry of list) {
        if (!entry.active || entry.exclusive !== pass)
          continue;
        const state = { cancelled: false };
        const d = makeDraft(draft, payload.readonly, state);
        try {
          entry.fn(d);
        } catch (err) {
          faults.push(describe(err));
          continue;
        }
        if (state.cancelled)
          return JSON.stringify({ faults, draft: null, cancelled: true });
        const plain = JSON.parse(JSON.stringify(d));
        const err = checkValue(schema, { kind: "record", name: payload.record }, plain, "its draft");
        if (err) {
          faults.push({ name: "Fault", message: err + " (a value of another type, or not finite)", stack: "" });
          continue;
        }
        draft = plain;
      }
    return JSON.stringify({ faults, draft, cancelled: false });
  }

  // A listener of one of the mod's sites (longshot/hooks, host/modapi/hooks.c): its arguments a frozen object, or a filter's
  // sealed draft read back field by field (a value of another type: a fault, nothing written back). 64-bit integers cross
  // as decimal text and stay text here, as the game gives them (game/DESIGN.md, "Serial in-place listeners")
  const SITE_RANGE = { ptr: [0, 2 ** 53 - 1], u32: [0, 4294967295], i32: [-2147483648, 2147483647], u16: [0, 65535],
    i16: [-32768, 32767], u8: [0, 255], i8: [-128, 127] };
  function siteCall(p) {
    const fn = callbacks.get(p.id);
    if (!fn)
      return JSON.stringify({ gone: true, faults: [] });
    const o = {};
    for (const [name, type] of p.types) {
      const v = p.args[name];
      o[name] = type === "u64" || type === "i64" ? String(v) : v;
    }
    if (p.draft)
      Object.seal(o);
    else
      Object.freeze(o);
    let r;
    try {
      r = fn(o, p.answer === true);   // (the answer so far: host/modapi/hooks.c passes it second)
    } catch (err) {
      return JSON.stringify({ faults: [describe(err)], args: null, answer: false });
    }
    if (!p.draft)
      return JSON.stringify({ faults: [], args: null, answer: false });
    const back = {};
    for (const [name, type] of p.types) {
      const v = o[name];
      let ok;
      if (type === "bool")
        ok = typeof v === "boolean";
      else if (type === "u64")
        ok = typeof v === "string" && /^[0-9]{1,20}$/.test(v) && BigInt(v) < 2n ** 64n;
      else if (type === "i64")
        ok = typeof v === "string" && /^-?[0-9]{1,19}$/.test(v) && BigInt(v) >= -(2n ** 63n) && BigInt(v) < 2n ** 63n;
      else if (type === "f32" || type === "f64")
        ok = Number.isFinite(v);
      else
        ok = Number.isInteger(v) && v >= SITE_RANGE[type][0] && v <= SITE_RANGE[type][1];
      if (!ok)
        return JSON.stringify({ faults: [{ name: "Fault", message: "its draft came back with a field of another type (or "
          + "not finite): nothing is written back", stack: "" }], args: null, answer: false });
      back[name] = type === "f32" ? Math.fround(v) : v;
    }
    return JSON.stringify({ faults: [], args: back, answer: r === true || (r !== undefined && r !== null && !!r),
      given: r !== undefined && r !== null });
  }

  // A hook of longshot/actors' answer() asked about one actor (host/modapi/attach.c ask): its snapshot, then its answer:
  // true or false, or null (null or undefined: the game's own). A throw or another value is a fault, and no answer
  function answerCall(p) {
    const fn = callbacks.get(p.id);
    if (!fn)
      return JSON.stringify({ gone: true, faults: [], answer: null });
    let r;
    try {
      r = fn(fromWire(p.actor));
    } catch (err) {
      return JSON.stringify({ faults: [describe(err)], answer: null });
    }
    if (r === true || r === false)
      return JSON.stringify({ faults: [], answer: r });
    if (r === null || r === undefined)
      return JSON.stringify({ faults: [], answer: null });
    return JSON.stringify({ faults: [{ name: "Fault", message: "its answer is true or false, or null or undefined for the "
      + "game's own: nothing answered", stack: "" }], answer: null });
  }

  function dispatch(path, payloadText) {
    if (path === "callback:site")
      return siteCall(JSON.parse(payloadText));
    if (path === "callback:answer")
      return answerCall(JSON.parse(payloadText));
    if (path === "callback:live")
      return JSON.stringify({ live: callbacks.has(JSON.parse(payloadText).id) });
    if (path === "callback:fire") {
      const p = JSON.parse(payloadText);
      const fn = callbacks.get(p.id);
      if (p.once)
        callbacks.delete(p.id);   // (the host let it go: its count with it)
      if (!fn)
        return "[]";
      try {
        const r = fn();
        if (r !== null && typeof r === "object" && typeof r.then === "function")
          r.then(undefined, (err) => bridge("fault", path, JSON.stringify(describe(err))));
        return "[]";
      } catch (err) {
        return JSON.stringify([describe(err)]);
      }
    }
    if (path === "promise:settle") {
      const p = JSON.parse(payloadText);
      const waiting = promises.get(p.id);
      if (!waiting)
        return "[]";
      promises.delete(p.id);
      if (p.error)
        waiting.reject(makeError(p.error.name, p.error.message, p.error.fields));
      else if (p.bytes)   // (files.bytes: a frozen ArrayBuffer of the mod's, as a bytes result is)
        waiting.resolve(Object.freeze(new Uint8Array(p.bytes).buffer));
      else
        waiting.resolve(p.value);
      return "[]";
    }
    if (path.startsWith("filter:"))
      return runFilters(path.slice(7), JSON.parse(payloadText));
    if (path.startsWith("together:"))
      return togetherDispatch(path, payloadText);
    if (path === "ui:events" || path === "ui:flush") {
      const fn = path === "ui:events" ? uiFns.events : uiFns.flush;
      if (path === "ui:flush")
        uiFns.flush = null;
      try {
        if (fn)
          fn(JSON.parse(payloadText));
        return "[]";
      } catch (err) {
        return JSON.stringify([describe(err)]);
      }
    }
    const faults = [];
    const raw = JSON.parse(payloadText);
    for (const entry of (listeners.get(path) || []).slice()) {
      if (!entry.active)
        continue;
      // (a filtered event: only the payloads equal to every field the listener's filter gave)
      if (entry.filter && Object.keys(entry.filter).some((k) => raw[k] !== entry.filter[k]))
        continue;
      try {
        const r = entry.listener(fromWire(JSON.parse(payloadText)));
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
  for (const name of Object.keys(modules))
    freeze(modules[name]);

  return {
    modules,
    dispatch,
    uiModules,
    behaviourModules,
    callNow,
    togetherModules,
    modImports,
    // (the entry module's namespace: the exports another mod's call reaches)
    setExports(ns) {
      tg.exports = ns;
    },
    describe(err) {
      return JSON.stringify(describe(err));
    },
    /** dev.keep's values this instance holds, as JSON for the next instance ({ key: { value } or { problem } }) */
    takeKept() {
      const out = {};
      for (const [key, v] of keptHere) {
        const err = checkValue(schema, { kind: "value" }, v, "dev.keep(" + JSON.stringify(key) + ")'s value");
        out[key] = err ? { problem: err } : { value: v };
      }
      return JSON.stringify(out);
    },
    dispose() {
      for (const list of listeners.values())
        for (const entry of list)
          entry.active = false;
      listeners.clear();
      callbacks.clear();
      promises.clear();
      keptHere.clear();
      for (const list of filters.values())
        for (const entry of list)
          entry.active = false;
      filters.clear();
      uiFns.events = uiFns.flush = null;
      tg.deliver = null;
      tg.pending.clear();
      tg.exports = null;
    },
  };
})
