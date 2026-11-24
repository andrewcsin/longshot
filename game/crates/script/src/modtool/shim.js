// (longshot) The node:* subset `longshot mod` gives mod-tools' JavaScript in QuickJS-ng (game/crates/script/src/modtool:
// the game binary's mod tool), made over the natives of longshot:native (modtool/natives.rs). Only what is listed here
// exists; a tool that needs more is a Node tool still. Each behaves as Node's does for what the tools use.
//
//   node:fs             readFileSync writeFileSync appendFileSync existsSync statSync lstatSync readdirSync mkdirSync
//                       rmSync rmdirSync unlinkSync renameSync copyFileSync cpSync realpathSync mkdtempSync accessSync
//                       openSync readSync closeSync fstatSync (reading only)
//                       and fs.promises (readFile writeFile appendFile mkdir readdir stat lstat rm rename copyFile access)
//   node:path           posix and win32: resolve normalize join relative dirname basename extname isAbsolute parse format
//                       sep delimiter toNamespacedPath
//   node:os             platform homedir tmpdir (the run's scratch folder) hostname arch type EOL
//   node:zlib           deflateRawSync inflateRawSync deflateSync inflateSync gzipSync gunzipSync crc32
//                       zstdDecompressSync (with { dictionary })
//   node:crypto         createHash("sha256") randomBytes randomUUID
//   node:child_process  spawnSync execFileSync spawn (detached and stdio "ignore" only)
//   node:process        argv env exit exitCode cwd chdir platform arch pid version versions execPath stdout stderr stdin
//                       nextTick on (a no-op)
//   node:buffer         Buffer (a Uint8Array: from alloc allocUnsafe concat isBuffer byteLength compare; toString and
//                       write in utf8, hex, base64, base64url, latin1, ascii; the integer reads and writes, readUIntLE
//                       and BE, the 64-bit and float ones; equals copy
//                       fill indexOf includes toJSON)
//   node:url            fileURLToPath pathToFileURL
//   node:util           format inspect
//   node:module         createRequire (a require that finds nothing: the game folder has no node_modules)
//                       builtinModules isBuiltin SourceMap (findEntry: the fake game's stack lines) register (nothing
//                       to do: the game's loader compiles TypeScript itself)
//   globals             process Buffer console setTimeout clearTimeout setInterval clearInterval setImmediate
//                       queueMicrotask TextEncoder TextDecoder structuredClone URL (parsing and resolving: no
//                       searchParams)
import * as N from "longshot:native";

const sys = N.system();
const win = sys.platform === "win32";

// ---- path (Node's lib/path.js, as it reads) ----

const SLASH = 47, BACK = 92, DOT = 46, COLON = 58;
const isPosixSep = (c) => c === SLASH;
const isWinSep = (c) => c === SLASH || c === BACK;
const isDrive = (c) => (c >= 65 && c <= 90) || (c >= 97 && c <= 122);
function str(p, name = "path") {
  if (typeof p !== "string") {
    const e = new TypeError(`The "${name}" argument must be of type string. Received ${p === null ? "null" : typeof p}`);
    e.code = "ERR_INVALID_ARG_TYPE";
    throw e;
  }
  return p;
}

function normalizeString(path, allowAboveRoot, separator, isSep) {
  let res = "", lastSegmentLength = 0, lastSlash = -1, dots = 0, code = 0;
  for (let i = 0; i <= path.length; ++i) {
    if (i < path.length) code = path.charCodeAt(i);
    else if (isSep(code)) break;
    else code = SLASH;
    if (isSep(code)) {
      if (lastSlash === i - 1 || dots === 1) {
        // (nothing)
      } else if (dots === 2) {
        if (res.length < 2 || lastSegmentLength !== 2 || res.charCodeAt(res.length - 1) !== DOT ||
            res.charCodeAt(res.length - 2) !== DOT) {
          if (res.length > 2) {
            const at = res.lastIndexOf(separator);
            if (at === -1) res = "", lastSegmentLength = 0;
            else res = res.slice(0, at), lastSegmentLength = res.length - 1 - res.lastIndexOf(separator);
            lastSlash = i, dots = 0;
            continue;
          } else if (res.length !== 0) {
            res = "", lastSegmentLength = 0, lastSlash = i, dots = 0;
            continue;
          }
        }
        if (allowAboveRoot) {
          res += res.length > 0 ? `${separator}..` : "..";
          lastSegmentLength = 2;
        }
      } else {
        if (res.length > 0) res += `${separator}${path.slice(lastSlash + 1, i)}`;
        else res = path.slice(lastSlash + 1, i);
        lastSegmentLength = i - lastSlash - 1;
      }
      lastSlash = i, dots = 0;
    } else if (code === DOT && dots !== -1) {
      ++dots;
    } else {
      dots = -1;
    }
  }
  return res;
}

function basenameOf(path, suffix, isSep, start0) {
  let start = start0, end = -1, matchedSlash = true;
  if (suffix !== undefined && suffix.length > 0 && suffix.length <= path.length) {
    if (suffix === path) return "";
    let extIdx = suffix.length - 1, firstNonSlashEnd = -1;
    for (let i = path.length - 1; i >= start0; --i) {
      const code = path.charCodeAt(i);
      if (isSep(code)) {
        if (!matchedSlash) {
          start = i + 1;
          break;
        }
      } else {
        if (firstNonSlashEnd === -1) matchedSlash = false, firstNonSlashEnd = i + 1;
        if (extIdx >= 0) {
          if (code === suffix.charCodeAt(extIdx)) {
            if (--extIdx === -1) end = i;
          } else {
            extIdx = -1, end = firstNonSlashEnd;
          }
        }
      }
    }
    if (start === end) end = firstNonSlashEnd;
    else if (end === -1) end = path.length;
    return path.slice(start, end);
  }
  for (let i = path.length - 1; i >= start0; --i) {
    if (isSep(path.charCodeAt(i))) {
      if (!matchedSlash) {
        start = i + 1;
        break;
      }
    } else if (end === -1) {
      matchedSlash = false, end = i + 1;
    }
  }
  return end === -1 ? "" : path.slice(start, end);
}

function extnameOf(path, isSep, start0) {
  let startDot = -1, startPart = start0, end = -1, matchedSlash = true, preDotState = 0;
  for (let i = path.length - 1; i >= start0; --i) {
    const code = path.charCodeAt(i);
    if (isSep(code)) {
      if (!matchedSlash) {
        startPart = i + 1;
        break;
      }
      continue;
    }
    if (end === -1) matchedSlash = false, end = i + 1;
    if (code === DOT) {
      if (startDot === -1) startDot = i;
      else if (preDotState !== 1) preDotState = 1;
    } else if (startDot !== -1) {
      preDotState = -1;
    }
  }
  if (startDot === -1 || end === -1 || preDotState === 0 ||
      (preDotState === 1 && startDot === end - 1 && startDot === startPart + 1))
    return "";
  return path.slice(startDot, end);
}

function formatOf(sep, o) {
  const dir = o.dir || o.root;
  const base = o.base || `${o.name || ""}${o.ext ? (o.ext[0] === "." ? "" : ".") + o.ext : ""}`;
  if (!dir) return base;
  return dir === o.root ? `${dir}${base}` : `${dir}${sep}${base}`;
}

const posix = {
  sep: "/",
  delimiter: ":",
  resolve(...args) {
    let resolved = "", absolute = false;
    for (let i = args.length - 1; i >= -1 && !absolute; i--) {
      const p = i >= 0 ? str(args[i], `paths[${i}]`) : N.cwd();
      if (p.length === 0) continue;
      resolved = `${p}/${resolved}`;
      absolute = p.charCodeAt(0) === SLASH;
    }
    resolved = normalizeString(resolved, !absolute, "/", isPosixSep);
    if (absolute) return `/${resolved}`;
    return resolved.length > 0 ? resolved : ".";
  },
  normalize(p) {
    str(p);
    if (p.length === 0) return ".";
    const absolute = p.charCodeAt(0) === SLASH, trailing = p.charCodeAt(p.length - 1) === SLASH;
    p = normalizeString(p, !absolute, "/", isPosixSep);
    if (p.length === 0) return absolute ? "/" : trailing ? "./" : ".";
    if (trailing) p += "/";
    return absolute ? `/${p}` : p;
  },
  isAbsolute: (p) => str(p).length > 0 && p.charCodeAt(0) === SLASH,
  join(...args) {
    let joined;
    for (const a of args) {
      if (str(a).length > 0) joined = joined === undefined ? a : `${joined}/${a}`;
    }
    return joined === undefined ? "." : posix.normalize(joined);
  },
  relative(from, to) {
    str(from, "from"), str(to, "to");
    if (from === to) return "";
    from = posix.resolve(from), to = posix.resolve(to);
    if (from === to) return "";
    const fromStart = 1, fromEnd = from.length, fromLen = fromEnd - fromStart, toStart = 1, toLen = to.length - toStart;
    const length = fromLen < toLen ? fromLen : toLen;
    let lastCommonSep = -1, i = 0;
    for (; i < length; i++) {
      const c = from.charCodeAt(fromStart + i);
      if (c !== to.charCodeAt(toStart + i)) break;
      else if (c === SLASH) lastCommonSep = i;
    }
    if (i === length) {
      if (toLen > length) {
        if (to.charCodeAt(toStart + i) === SLASH) return to.slice(toStart + i + 1);
        if (i === 0) return to.slice(toStart + i);
      } else if (fromLen > length) {
        if (from.charCodeAt(fromStart + i) === SLASH) lastCommonSep = i;
        else if (i === 0) lastCommonSep = 0;
      }
    }
    let out = "";
    for (i = fromStart + lastCommonSep + 1; i <= fromEnd; ++i)
      if (i === fromEnd || from.charCodeAt(i) === SLASH) out += out.length === 0 ? ".." : "/..";
    return `${out}${to.slice(toStart + lastCommonSep)}`;
  },
  dirname(p) {
    str(p);
    if (p.length === 0) return ".";
    const hasRoot = p.charCodeAt(0) === SLASH;
    let end = -1, matchedSlash = true;
    for (let i = p.length - 1; i >= 1; --i) {
      if (p.charCodeAt(i) === SLASH) {
        if (!matchedSlash) {
          end = i;
          break;
        }
      } else {
        matchedSlash = false;
      }
    }
    if (end === -1) return hasRoot ? "/" : ".";
    if (hasRoot && end === 1) return "//";
    return p.slice(0, end);
  },
  basename: (p, suffix) => basenameOf(str(p), suffix, isPosixSep, 0),
  extname: (p) => extnameOf(str(p), isPosixSep, 0),
  parse(p) {
    str(p);
    const root = p.charCodeAt(0) === SLASH ? "/" : "";
    if (!p) return { root: "", dir: "", base: "", ext: "", name: "" };
    const base = posix.basename(p), ext = posix.extname(p);
    let dir = posix.dirname(p);
    if (dir === "." && !p.startsWith(".") && !p.includes("/")) dir = "";
    return { root, dir, base, ext, name: ext ? base.slice(0, base.length - ext.length) : base };
  },
  format: (o) => formatOf("/", o),
  toNamespacedPath: (p) => p,
};

function winRoot(path) {   // (the device and the root's end of a Windows path, as Node's win32 functions read it)
  const len = path.length;
  let rootEnd = 0, device = "", absolute = false;
  const code = path.charCodeAt(0);
  if (len === 1) {
    if (isWinSep(code)) rootEnd = 1, absolute = true;
  } else if (isWinSep(code)) {
    absolute = true;
    if (isWinSep(path.charCodeAt(1))) {
      let j = 2, last = j;
      while (j < len && !isWinSep(path.charCodeAt(j))) j++;
      if (j < len && j !== last) {
        const first = path.slice(last, j);
        last = j;
        while (j < len && isWinSep(path.charCodeAt(j))) j++;
        if (j < len && j !== last) {
          last = j;
          while (j < len && !isWinSep(path.charCodeAt(j))) j++;
          if (j === len || j !== last) device = `\\\\${first}\\${path.slice(last, j)}`, rootEnd = j;
        }
      }
    } else {
      rootEnd = 1;
    }
  } else if (isDrive(code) && path.charCodeAt(1) === COLON) {
    device = path.slice(0, 2), rootEnd = 2;
    if (len > 2 && isWinSep(path.charCodeAt(2))) absolute = true, rootEnd = 3;
  }
  return { rootEnd, device, absolute };
}

const win32 = {
  sep: "\\",
  delimiter: ";",
  resolve(...args) {
    let resolvedDevice = "", resolvedTail = "", resolvedAbsolute = false;
    for (let i = args.length - 1; i >= -1; i--) {
      let p;
      if (i >= 0) {
        p = str(args[i], `paths[${i}]`);
        if (p.length === 0) continue;
      } else if (resolvedDevice.length === 0) {
        p = N.cwd();
      } else {
        p = processEnv[`=${resolvedDevice}`] || N.cwd();
        if (p === undefined || (p.slice(0, 2).toLowerCase() !== resolvedDevice.toLowerCase() && p.charCodeAt(2) === BACK))
          p = `${resolvedDevice}\\`;
      }
      const { rootEnd, device, absolute } = winRoot(p);
      if (device.length > 0) {
        if (resolvedDevice.length > 0) {
          if (device.toLowerCase() !== resolvedDevice.toLowerCase()) continue;
        } else {
          resolvedDevice = device;
        }
      }
      if (resolvedAbsolute) {
        if (resolvedDevice.length > 0) break;
      } else {
        resolvedTail = `${p.slice(rootEnd)}\\${resolvedTail}`;
        resolvedAbsolute = absolute;
        if (absolute && resolvedDevice.length > 0) break;
      }
    }
    resolvedTail = normalizeString(resolvedTail, !resolvedAbsolute, "\\", isWinSep);
    return resolvedAbsolute ? `${resolvedDevice}\\${resolvedTail}` : `${resolvedDevice}${resolvedTail}` || ".";
  },
  normalize(p) {
    str(p);
    const len = p.length;
    if (len === 0) return ".";
    if (len === 1) return isPosixSep(p.charCodeAt(0)) ? "\\" : p;
    let { rootEnd, device, absolute } = winRoot(p);
    if (isWinSep(p.charCodeAt(0)) && isWinSep(p.charCodeAt(1)) && !device) {
      // (a UNC root with no share: \\server\ alone is the whole root)
      let j = 2, last = j;
      while (j < len && !isWinSep(p.charCodeAt(j))) j++;
      if (j < len && j !== last) {
        const first = p.slice(last, j);
        last = j;
        while (j < len && isWinSep(p.charCodeAt(j))) j++;
        if (j < len && j !== last) {
          last = j;
          while (j < len && !isWinSep(p.charCodeAt(j))) j++;
          if (j === len) return `\\\\${first}\\${p.slice(last)}\\`;
        }
      }
      rootEnd = isWinSep(p.charCodeAt(0)) && !device ? rootEnd : rootEnd;
    }
    if (device && rootEnd === p.length && device.startsWith("\\\\")) return `${device}\\`;
    let tail = rootEnd < len ? normalizeString(p.slice(rootEnd), !absolute, "\\", isWinSep) : "";
    if (tail.length === 0 && !absolute) tail = ".";
    if (tail.length > 0 && isWinSep(p.charCodeAt(len - 1))) tail += "\\";
    if (!device) return absolute ? `\\${tail}` : tail;
    return absolute ? `${device}\\${tail}` : `${device}${tail}`;
  },
  isAbsolute(p) {
    const len = str(p).length;
    if (len === 0) return false;
    const code = p.charCodeAt(0);
    return isWinSep(code) || (len > 2 && isDrive(code) && p.charCodeAt(1) === COLON && isWinSep(p.charCodeAt(2)));
  },
  join(...args) {
    let joined, firstPart;
    for (const a of args) {
      if (str(a).length > 0) {
        if (joined === undefined) joined = firstPart = a;
        else joined += `\\${a}`;
      }
    }
    if (joined === undefined) return ".";
    let needsReplace = true, slashCount = 0;
    if (isWinSep(firstPart.charCodeAt(0))) {
      ++slashCount;
      if (firstPart.length > 1 && isWinSep(firstPart.charCodeAt(1))) {
        ++slashCount;
        if (firstPart.length > 2) {
          if (isWinSep(firstPart.charCodeAt(2))) ++slashCount;
          else needsReplace = false;
        }
      }
    }
    if (needsReplace) {
      while (slashCount < joined.length && isWinSep(joined.charCodeAt(slashCount))) slashCount++;
      if (slashCount >= 2) joined = `\\${joined.slice(slashCount)}`;
    }
    return win32.normalize(joined);
  },
  relative(from, to) {
    str(from, "from"), str(to, "to");
    if (from === to) return "";
    const fromOrig = win32.resolve(from), toOrig = win32.resolve(to);
    if (fromOrig === toOrig) return "";
    from = fromOrig.toLowerCase(), to = toOrig.toLowerCase();
    if (from === to) return "";
    let fromStart = 0;
    while (fromStart < from.length && from.charCodeAt(fromStart) === BACK) fromStart++;
    let fromEnd = from.length;
    while (fromEnd - 1 > fromStart && from.charCodeAt(fromEnd - 1) === BACK) fromEnd--;
    const fromLen = fromEnd - fromStart;
    let toStart = 0;
    while (toStart < to.length && to.charCodeAt(toStart) === BACK) toStart++;
    let toEnd = to.length;
    while (toEnd - 1 > toStart && to.charCodeAt(toEnd - 1) === BACK) toEnd--;
    const toLen = toEnd - toStart;
    const length = fromLen < toLen ? fromLen : toLen;
    let lastCommonSep = -1, i = 0;
    for (; i < length; i++) {
      const c = from.charCodeAt(fromStart + i);
      if (c !== to.charCodeAt(toStart + i)) break;
      else if (c === BACK) lastCommonSep = i;
    }
    if (i !== length) {
      if (lastCommonSep === -1) return toOrig;
    } else {
      if (toLen > length) {
        if (to.charCodeAt(toStart + i) === BACK) return toOrig.slice(toStart + i + 1);
        if (i === 2) return toOrig.slice(toStart + i);
      }
      if (fromLen > length) {
        if (from.charCodeAt(fromStart + i) === BACK) lastCommonSep = i;
        else if (i === 2) lastCommonSep = 3;
      }
      if (lastCommonSep === -1) lastCommonSep = 0;
    }
    let out = "";
    for (i = fromStart + lastCommonSep + 1; i <= fromEnd; ++i)
      if (i === fromEnd || from.charCodeAt(i) === BACK) out += out.length === 0 ? ".." : "\\..";
    toStart += lastCommonSep;
    if (out.length > 0) return `${out}${toOrig.slice(toStart, toEnd)}`;
    if (toOrig.charCodeAt(toStart) === BACK) ++toStart;
    return toOrig.slice(toStart, toEnd);
  },
  dirname(p) {
    str(p);
    const len = p.length;
    if (len === 0) return ".";
    let rootEnd = -1, offset = 0;
    const code = p.charCodeAt(0);
    if (len === 1) return isWinSep(code) ? p : ".";
    if (isWinSep(code)) {
      rootEnd = offset = 1;
      if (isWinSep(p.charCodeAt(1))) {
        let j = 2, last = j;
        while (j < len && !isWinSep(p.charCodeAt(j))) j++;
        if (j < len && j !== last) {
          last = j;
          while (j < len && isWinSep(p.charCodeAt(j))) j++;
          if (j < len && j !== last) {
            last = j;
            while (j < len && !isWinSep(p.charCodeAt(j))) j++;
            if (j === len) return p;
            if (j !== last) rootEnd = offset = j + 1;
          }
        }
      }
    } else if (isDrive(code) && p.charCodeAt(1) === COLON) {
      rootEnd = len > 2 && isWinSep(p.charCodeAt(2)) ? 3 : 2;
      offset = rootEnd;
    }
    let end = -1, matchedSlash = true;
    for (let i = len - 1; i >= offset; --i) {
      if (isWinSep(p.charCodeAt(i))) {
        if (!matchedSlash) {
          end = i;
          break;
        }
      } else {
        matchedSlash = false;
      }
    }
    if (end === -1) {
      if (rootEnd === -1) return ".";
      end = rootEnd;
    }
    return p.slice(0, end);
  },
  basename(p, suffix) {
    str(p);
    const start = p.length >= 2 && isDrive(p.charCodeAt(0)) && p.charCodeAt(1) === COLON ? 2 : 0;
    return basenameOf(p, suffix, isWinSep, start);
  },
  extname(p) {
    str(p);
    const start = p.length >= 2 && isDrive(p.charCodeAt(0)) && p.charCodeAt(1) === COLON ? 2 : 0;
    return extnameOf(p, isWinSep, start);
  },
  parse(p) {
    str(p);
    if (!p) return { root: "", dir: "", base: "", ext: "", name: "" };
    const { rootEnd } = winRoot(p);
    const root = p.slice(0, rootEnd), base = win32.basename(p), ext = win32.extname(p);
    let dir = win32.dirname(p);
    if (dir === "." && !/[\\/]/.test(p) && !p.startsWith(".")) dir = root;
    return { root, dir, base, ext, name: ext ? base.slice(0, base.length - ext.length) : base };
  },
  format: (o) => formatOf("\\", o),
  toNamespacedPath: (p) => p,
};
posix.posix = win32.posix = posix;
posix.win32 = win32.win32 = win32;
const path = win ? win32 : posix;

// ---- Buffer ----

const B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
const B64_INDEX = new Int16Array(256).fill(-1);
for (let i = 0; i < 64; i++) B64_INDEX[B64.charCodeAt(i)] = i;
B64_INDEX[45] = 62, B64_INDEX[95] = 63;   // (base64url's - and _)
function encodingOf(e) {
  const n = (e ?? "utf8").toLowerCase();
  if (n === "utf8" || n === "utf-8") return "utf8";
  if (n === "hex" || n === "base64" || n === "base64url" || n === "latin1" || n === "ascii") return n;
  if (n === "binary") return "latin1";
  if (n === "ucs2" || n === "ucs-2" || n === "utf16le" || n === "utf-16le") return "utf16le";
  const err = new TypeError(`Unknown encoding: ${e}`);
  err.code = "ERR_UNKNOWN_ENCODING";
  throw err;
}
function bytesOfString(s, enc) {
  switch (encodingOf(enc)) {
    case "utf8": return new Uint8Array(N.utf8Encode(s));
    case "hex": {
      const n = s.length >>> 1, out = new Uint8Array(n);
      let k = 0;
      for (; k < n; k++) {
        const v = parseInt(s.substr(k * 2, 2), 16);
        if (Number.isNaN(v) || !/^[0-9a-fA-F]{2}$/.test(s.substr(k * 2, 2))) break;
        out[k] = v;
      }
      return out.subarray(0, k);
    }
    case "base64": case "base64url": {
      const out = new Uint8Array(Math.ceil(s.length * 3 / 4));
      let k = 0, acc = 0, bits = 0;
      for (let i = 0; i < s.length; i++) {
        const v = B64_INDEX[s.charCodeAt(i) & 255];
        if (s.charCodeAt(i) === 61) break;   // (=: the end)
        if (v < 0 || s.charCodeAt(i) > 255) continue;
        acc = (acc << 6) | v, bits += 6;
        if (bits >= 8) bits -= 8, out[k++] = (acc >> bits) & 255;
      }
      return out.subarray(0, k);
    }
    case "latin1": case "ascii": {
      const out = new Uint8Array(s.length);
      for (let i = 0; i < s.length; i++) out[i] = s.charCodeAt(i) & 255;
      return out;
    }
    case "utf16le": {
      const out = new Uint8Array(s.length * 2);
      for (let i = 0; i < s.length; i++) out[i * 2] = s.charCodeAt(i) & 255, out[i * 2 + 1] = s.charCodeAt(i) >> 8;
      return out;
    }
  }
}
function stringOfBytes(b, enc, start = 0, end = b.length) {
  const v = b.subarray(start, end);
  switch (encodingOf(enc)) {
    case "utf8": return N.utf8Decode(v);
    case "hex": {
      let s = "";
      for (let i = 0; i < v.length; i++) s += (v[i] < 16 ? "0" : "") + v[i].toString(16);
      return s;
    }
    case "base64": case "base64url": {
      const url = encodingOf(enc) === "base64url";
      let s = "";
      for (let i = 0; i < v.length; i += 3) {
        const n = (v[i] << 16) | ((v[i + 1] ?? 0) << 8) | (v[i + 2] ?? 0);
        s += B64[(n >> 18) & 63] + B64[(n >> 12) & 63];
        s += i + 1 < v.length ? B64[(n >> 6) & 63] : url ? "" : "=";
        s += i + 2 < v.length ? B64[n & 63] : url ? "" : "=";
      }
      return url ? s.replace(/\+/g, "-").replace(/\//g, "_") : s;
    }
    case "latin1": {
      let s = "";
      for (let i = 0; i < v.length; i++) s += String.fromCharCode(v[i]);
      return s;
    }
    case "ascii": {
      let s = "";
      for (let i = 0; i < v.length; i++) s += String.fromCharCode(v[i] & 127);
      return s;
    }
    case "utf16le": {
      let s = "";
      for (let i = 0; i + 1 < v.length; i += 2) s += String.fromCharCode(v[i] | (v[i + 1] << 8));
      return s;
    }
  }
}

class Buffer extends Uint8Array {
  static from(value, encOrOffset, length) {
    if (typeof value === "string") {
      const b = bytesOfString(value, encOrOffset);
      return new Buffer(b.buffer, b.byteOffset, b.length);
    }
    if (value instanceof ArrayBuffer) {
      const off = encOrOffset ?? 0;
      return new Buffer(value, off, length ?? value.byteLength - off);
    }
    if (ArrayBuffer.isView(value)) {
      const b = new Buffer(value.byteLength);
      b.set(new Uint8Array(value.buffer, value.byteOffset, value.byteLength));
      return b;
    }
    if (Array.isArray(value)) {
      const b = new Buffer(value.length);
      for (let i = 0; i < value.length; i++) b[i] = value[i] & 255;
      return b;
    }
    if (value && value.type === "Buffer" && Array.isArray(value.data)) return Buffer.from(value.data);
    throw new TypeError("Buffer.from: a string, an array, an ArrayBuffer or a typed array");
  }
  static alloc(n, fill, enc) {
    const b = new Buffer(n);
    if (fill !== undefined && fill !== 0) b.fill(fill, 0, n, enc);
    return b;
  }
  static allocUnsafe(n) { return new Buffer(n); }
  static isBuffer(v) { return v instanceof Buffer; }
  static isEncoding(e) {
    try { encodingOf(e); return true; } catch { return false; }
  }
  static byteLength(v, enc) {
    if (typeof v === "string") return bytesOfString(v, enc).length;
    return v.byteLength;
  }
  static concat(list, total) {
    if (total === undefined) total = list.reduce((n, b) => n + b.length, 0);
    const out = Buffer.alloc(total);
    let at = 0;
    for (const b of list) {
      if (at >= total) break;
      const part = b.length > total - at ? b.subarray(0, total - at) : b;
      out.set(part, at);
      at += part.length;
    }
    return out;
  }
  static compare(a, b) { return a.compare(b); }
  toString(enc, start, end) { return stringOfBytes(this, enc, start ?? 0, end ?? this.length); }
  toJSON() { return { type: "Buffer", data: Array.from(this) }; }
  equals(o) { return this.compare(o) === 0; }
  compare(o) {
    const n = Math.min(this.length, o.length);
    for (let i = 0; i < n; i++) if (this[i] !== o[i]) return this[i] < o[i] ? -1 : 1;
    return this.length < o.length ? -1 : this.length > o.length ? 1 : 0;
  }
  write(s, offset = 0, length, enc) {
    if (typeof offset === "string") enc = offset, offset = 0;
    else if (typeof length === "string") enc = length, length = undefined;
    const b = bytesOfString(s, enc);
    const n = Math.min(b.length, length ?? this.length - offset, this.length - offset);
    this.set(b.subarray(0, n), offset);
    return n;
  }
  copy(target, targetStart = 0, start = 0, end = this.length) {
    const part = this.subarray(start, Math.min(end, start + target.length - targetStart));
    target.set(part, targetStart);
    return part.length;
  }
  fill(v, start = 0, end = this.length, enc) {
    if (typeof start === "string") enc = start, start = 0, end = this.length;
    if (typeof v === "string") {
      const b = v.length ? bytesOfString(v, enc) : new Uint8Array([0]);
      for (let i = start, k = 0; i < end; i++, k = (k + 1) % b.length) this[i] = b[k];
      return this;
    }
    return super.fill(typeof v === "number" ? v & 255 : 0, start, end);
  }
  indexOf(v, from = 0, enc) {
    if (typeof v === "number") return super.indexOf(v & 255, from);
    const needle = typeof v === "string" ? bytesOfString(v, enc) : v;
    if (from < 0) from = Math.max(0, this.length + from);
    outer: for (let i = from; i + needle.length <= this.length; i++) {
      for (let j = 0; j < needle.length; j++) if (this[i + j] !== needle[j]) continue outer;
      return i;
    }
    return -1;
  }
  includes(v, from, enc) { return this.indexOf(v, from, enc) !== -1; }
  slice(start, end) { return this.subarray(start, end); }
  get _view() { return new DataView(this.buffer, this.byteOffset, this.byteLength); }
  readUInt8(o = 0) { return this._view.getUint8(o); }
  readInt8(o = 0) { return this._view.getInt8(o); }
  readUInt16LE(o = 0) { return this._view.getUint16(o, true); }
  readUInt16BE(o = 0) { return this._view.getUint16(o, false); }
  readInt16LE(o = 0) { return this._view.getInt16(o, true); }
  readInt16BE(o = 0) { return this._view.getInt16(o, false); }
  readUInt32LE(o = 0) { return this._view.getUint32(o, true); }
  readUInt32BE(o = 0) { return this._view.getUint32(o, false); }
  readInt32LE(o = 0) { return this._view.getInt32(o, true); }
  readInt32BE(o = 0) { return this._view.getInt32(o, false); }
  readFloatLE(o = 0) { return this._view.getFloat32(o, true); }
  readDoubleLE(o = 0) { return this._view.getFloat64(o, true); }
  readBigUInt64LE(o = 0) { return this._view.getBigUint64(o, true); }
  readBigUInt64BE(o = 0) { return this._view.getBigUint64(o, false); }
  readBigInt64LE(o = 0) { return this._view.getBigInt64(o, true); }
  readBigInt64BE(o = 0) { return this._view.getBigInt64(o, false); }
  readFloatBE(o = 0) { return this._view.getFloat32(o, false); }
  readDoubleBE(o = 0) { return this._view.getFloat64(o, false); }
  readUIntLE(o, n) {
    let v = 0;
    for (let i = n - 1; i >= 0; i--) v = v * 256 + this.readUInt8(o + i);
    return v;
  }
  readUIntBE(o, n) {
    let v = 0;
    for (let i = 0; i < n; i++) v = v * 256 + this.readUInt8(o + i);
    return v;
  }
  writeUInt8(v, o = 0) { this._view.setUint8(o, v); return o + 1; }
  writeInt8(v, o = 0) { this._view.setInt8(o, v); return o + 1; }
  writeUInt16LE(v, o = 0) { this._view.setUint16(o, v, true); return o + 2; }
  writeUInt16BE(v, o = 0) { this._view.setUint16(o, v, false); return o + 2; }
  writeInt16LE(v, o = 0) { this._view.setInt16(o, v, true); return o + 2; }
  writeUInt32LE(v, o = 0) { this._view.setUint32(o, v, true); return o + 4; }
  writeUInt32BE(v, o = 0) { this._view.setUint32(o, v, false); return o + 4; }
  writeInt32LE(v, o = 0) { this._view.setInt32(o, v, true); return o + 4; }
  writeFloatLE(v, o = 0) { this._view.setFloat32(o, v, true); return o + 4; }
  writeDoubleLE(v, o = 0) { this._view.setFloat64(o, v, true); return o + 8; }
  writeBigUInt64LE(v, o = 0) { this._view.setBigUint64(o, v, true); return o + 8; }
  writeBigInt64LE(v, o = 0) { this._view.setBigInt64(o, v, true); return o + 8; }
}
for (const [a, b] of [["readUint8", "readUInt8"], ["readUint16LE", "readUInt16LE"], ["readUint32LE", "readUInt32LE"],
  ["writeUint8", "writeUInt8"], ["writeUint16LE", "writeUInt16LE"], ["writeUint32LE", "writeUInt32LE"],
  ["readUint32BE", "readUInt32BE"], ["writeUint32BE", "writeUInt32BE"], ["readUintLE", "readUIntLE"],
  ["readUintBE", "readUIntBE"], ["readBigUint64LE", "readBigUInt64LE"], ["readBigUint64BE", "readBigUInt64BE"]])
  Buffer.prototype[a] = Buffer.prototype[b];
const asBuffer = (ab) => new Buffer(ab, 0, ab.byteLength);
const bytesOf = (data, enc) => (typeof data === "string" ? bytesOfString(data, enc) : data);

// ---- fs ----

const encOf = (o) => (typeof o === "string" ? o : o?.encoding ?? null);
class Stats {
  constructor(s) {
    this._type = s.type, this.size = s.size, this.mtimeMs = s.mtimeMs, this.mode = s.mode;
    this.mtime = new Date(s.mtimeMs);
  }
  isFile() { return this._type === "file"; }
  isDirectory() { return this._type === "dir"; }
  isSymbolicLink() { return this._type === "link"; }
}
class Dirent {
  constructor(name, parent, type) { this.name = name, this.parentPath = this.path = parent, this._type = type; }
  isFile() { return this._type === "file"; }
  isDirectory() { return this._type === "dir"; }
  isSymbolicLink() { return this._type === "link"; }
}
function enoent(what, p) {
  const e = new Error(`ENOENT: no such file or directory, ${what} '${p}'`);
  e.code = "ENOENT", e.errno = -2, e.syscall = what, e.path = p;
  return e;
}
const pathArg = (p) => (typeof p === "string" ? p : p && typeof p.href === "string" ? url.fileURLToPath(p) : str(p));
const fs = {
  readFileSync(p, o) {
    const b = asBuffer(N.readFile(pathArg(p)));
    const enc = encOf(o);
    return enc ? b.toString(enc) : b;
  },
  writeFileSync(p, data, o) { N.writeFile(pathArg(p), bytesOf(data, encOf(o)), false); },
  appendFileSync(p, data, o) { N.writeFile(pathArg(p), bytesOf(data, encOf(o)), true); },
  existsSync(p) {
    try { return N.stat(pathArg(p), true) !== null; } catch { return false; }
  },
  statSync(p, o) {
    const s = N.stat(pathArg(p), true);
    if (!s) {
      if (o?.throwIfNoEntry === false) return undefined;
      throw enoent("stat", p);
    }
    return new Stats(s);
  },
  lstatSync(p, o) {
    const s = N.stat(pathArg(p), false);
    if (!s) {
      if (o?.throwIfNoEntry === false) return undefined;
      throw enoent("lstat", p);
    }
    return new Stats(s);
  },
  readdirSync(p, o) {
    p = pathArg(p);
    const names = N.readdir(p).sort();
    const recursive = o?.recursive;
    const out = [];
    const walk = (dir, rel) => {
      for (const name of rel === "" ? names : N.readdir(dir).sort()) {
        const full = path.join(dir, name), s = N.stat(full, false);
        const shown = rel ? path.join(rel, name) : name;
        out.push(o?.withFileTypes ? new Dirent(name, dir, s?.type ?? "other") : shown);
        if (recursive && s?.type === "dir") walk(full, shown);
      }
    };
    walk(p, "");
    return out;
  },
  mkdirSync(p, o) {
    p = pathArg(p);
    const recursive = typeof o === "object" ? o?.recursive : false;
    if (!recursive) return N.mkdir(p), undefined;
    const made = [];
    let at = path.resolve(p);
    while (!N.stat(at, true)) {
      made.unshift(at);
      const up = path.dirname(at);
      if (up === at) break;
      at = up;
    }
    const s = N.stat(at, true);
    if (s && s.type !== "dir") {
      const e = new Error(`ENOTDIR: not a directory, mkdir '${p}'`);
      e.code = "ENOTDIR", e.path = p;
      throw e;
    }
    for (const d of made) {
      try { N.mkdir(d); } catch (e) { if (e.code !== "EEXIST") throw e; }
    }
    return made[0];
  },
  rmSync(p, o) {
    p = pathArg(p);
    const s = N.stat(p, false);
    if (!s) {
      if (o?.force) return;
      throw enoent("rm", p);
    }
    if (s.type === "dir") {
      if (!o?.recursive) {
        const e = new Error(`ERR_FS_EISDIR: Path is a directory: rm returned EISDIR (is a directory) ${p}`);
        e.code = "ERR_FS_EISDIR";
        throw e;
      }
      for (const name of N.readdir(p)) fs.rmSync(path.join(p, name), o);
      N.rmdir(p);
    } else {
      N.unlink(p);
    }
  },
  rmdirSync(p) { N.rmdir(pathArg(p)); },
  unlinkSync(p) { N.unlink(pathArg(p)); },
  renameSync(a, b) { N.rename(pathArg(a), pathArg(b)); },
  copyFileSync(a, b) { N.copyFile(pathArg(a), pathArg(b)); },
  cpSync(a, b, o) {
    a = pathArg(a), b = pathArg(b);
    const s = N.stat(a, true);
    if (!s) throw enoent("cp", a);
    if (s.type === "dir") {
      if (!o?.recursive) {
        const e = new Error(`Recursive option is required to copy a directory: ${a}`);
        e.code = "ERR_FS_EISDIR";
        throw e;
      }
      fs.mkdirSync(b, { recursive: true });
      for (const name of N.readdir(a)) fs.cpSync(path.join(a, name), path.join(b, name), o);
    } else {
      if (o?.filter && !o.filter(a, b)) return;
      N.copyFile(a, b);
    }
  },
  realpathSync(p) { return N.realpath(pathArg(p)); },
  mkdtempSync(prefix) {
    for (let i = 0; i < 100; i++) {
      const p = prefix + Buffer.from(N.randomBytes(4)).toString("hex").slice(0, 6);
      try {
        N.mkdir(p);
        return p;
      } catch (e) {
        if (e.code !== "EEXIST") throw e;
      }
    }
    throw new Error("mkdtemp: no free name");
  },
  accessSync(p) {
    if (!N.stat(pathArg(p), true)) throw enoent("access", p);
  },
  // (reading only: a file opened is read whole once, and readSync copies from it)
  openSync(p, flags = "r") {
    p = pathArg(p);
    if (flags !== "r" && flags !== "rs")
      throw new Error(`fs.openSync: longshot mod opens a file for reading only, not "${flags}"`);
    const bytes = asBuffer(N.readFile(p));
    const fd = nextFd++;
    openFiles.set(fd, { path: p, bytes, at: 0 });
    return fd;
  },
  readSync(fd, buf, offset = 0, length = buf.length - offset, position = null) {
    if (typeof offset === "object" && offset !== null) ({ offset = 0, length = buf.length - offset, position = null } = offset);
    const f = openFiles.get(fd);
    if (!f) throw Object.assign(new Error("EBADF: bad file descriptor, read"), { code: "EBADF" });
    const from = position === null || position === undefined ? f.at : Number(position);
    const part = f.bytes.subarray(from, Math.min(f.bytes.length, from + length));
    buf.set(part, offset);
    if (position === null || position === undefined) f.at += part.length;
    return part.length;
  },
  fstatSync(fd) {
    const f = openFiles.get(fd);
    if (!f) throw Object.assign(new Error("EBADF: bad file descriptor, fstat"), { code: "EBADF" });
    return fs.statSync(f.path);
  },
  closeSync(fd) { openFiles.delete(fd); },
  constants: { F_OK: 0, R_OK: 4, W_OK: 2, X_OK: 1 },
};
let nextFd = 100;
const openFiles = new Map();
fs.promises = {};
for (const [name, sync] of [["readFile", "readFileSync"], ["writeFile", "writeFileSync"], ["appendFile", "appendFileSync"],
  ["mkdir", "mkdirSync"], ["readdir", "readdirSync"], ["stat", "statSync"], ["lstat", "lstatSync"], ["rm", "rmSync"],
  ["rename", "renameSync"], ["copyFile", "copyFileSync"], ["access", "accessSync"], ["realpath", "realpathSync"],
  ["cp", "cpSync"]])
  fs.promises[name] = async (...a) => fs[sync](...a);

// ---- os, zlib, crypto ----

const os = {
  platform: () => sys.platform,
  homedir: () => sys.homedir,
  // (the run's own scratch folder in the system's temp folder: the one temp folder a confined command may use)
  tmpdir: () => N.tmpdir(),
  hostname: () => sys.hostname,
  arch: () => sys.arch,
  type: () => (win ? "Windows_NT" : "Linux"),
  EOL: win ? "\r\n" : "\n",
};

const zlib = {
  deflateRawSync: (b, o) => asBuffer(N.deflate(bytesOf(b), o?.level ?? 6, false)),
  inflateRawSync: (b) => asBuffer(N.inflate(bytesOf(b), false)),
  deflateSync: (b, o) => asBuffer(N.deflate(bytesOf(b), o?.level ?? 6, true)),
  inflateSync: (b) => asBuffer(N.inflate(bytesOf(b), true)),
  crc32: (b, value = 0) => N.crc32(bytesOf(b), value),
  gzipSync(b, o) {
    const data = bytesOf(b), body = new Uint8Array(N.deflate(data, o?.level ?? 6, false));
    const out = Buffer.alloc(10 + body.length + 8);
    out.set([0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, win ? 0x0a : 0x03]);
    out.set(body, 10);
    out.writeUInt32LE(N.crc32(data, 0), 10 + body.length);
    out.writeUInt32LE(data.length >>> 0, 14 + body.length);
    return out;
  },
  gunzipSync(b) {
    const d = Buffer.from(bytesOf(b));
    if (d[0] !== 0x1f || d[1] !== 0x8b || d[2] !== 8) {
      const e = new Error("incorrect header check");
      e.code = "Z_DATA_ERROR";
      throw e;
    }
    const flags = d[3];
    let at = 10;
    if (flags & 4) at += 2 + d.readUInt16LE(at);
    if (flags & 8) while (d[at++]);
    if (flags & 16) while (d[at++]);
    if (flags & 2) at += 2;
    return asBuffer(N.inflate(d.subarray(at, d.length - 8), false));
  },
  zstdDecompressSync: (b, o) => asBuffer(N.zstdDecompress(bytesOf(b), o?.dictionary ? bytesOf(o.dictionary) : null)),
  constants: { Z_NO_COMPRESSION: 0, Z_BEST_SPEED: 1, Z_BEST_COMPRESSION: 9, Z_DEFAULT_COMPRESSION: -1 },
};

const crypto = {
  createHash(algorithm) {
    if (String(algorithm).toLowerCase() !== "sha256") throw new Error(`Digest method not supported: ${algorithm} (sha256 only)`);
    const parts = [];
    return {
      update(data, enc) {
        parts.push(Buffer.from(bytesOf(data, enc)));
        return this;
      },
      digest(enc) {
        const hex = N.sha256(Buffer.concat(parts));
        return enc === "hex" ? hex : enc ? Buffer.from(hex, "hex").toString(enc) : Buffer.from(hex, "hex");
      },
    };
  },
  randomBytes: (n) => asBuffer(N.randomBytes(n)),
  randomUUID() {
    const b = Buffer.from(N.randomBytes(16));
    b[6] = (b[6] & 0x0f) | 0x40, b[8] = (b[8] & 0x3f) | 0x80;
    const h = b.toString("hex");
    return `${h.slice(0, 8)}-${h.slice(8, 12)}-${h.slice(12, 16)}-${h.slice(16, 20)}-${h.slice(20)}`;
  },
};

// ---- process, child_process ----

const processEnv = N.env();
const stream = (fd) => ({
  fd,
  isTTY: N.isatty(fd),
  write(chunk, enc, cb) {
    N.write(fd, typeof chunk === "string" ? chunk : bytesOf(chunk, enc));
    if (typeof enc === "function") enc();
    else if (typeof cb === "function") cb();
    return true;
  },
  on() { return this; },
  once() { return this; },
});
const process = {
  argv: N.argv,
  env: processEnv,
  exitCode: undefined,
  exit(code) {
    N.exit(code ?? process.exitCode ?? 0);
  },
  cwd: () => N.cwd(),
  chdir: (p) => N.chdir(p),
  platform: sys.platform,
  arch: sys.arch,
  pid: sys.pid,
  version: "v0.0.0-longshot",
  versions: { longshot: "1", quickjs: "ng" },
  execPath: N.argv[0],
  stdout: stream(1),
  stderr: stream(2),
  stdin: { fd: 0, isTTY: N.isatty(0), on() { return this; } },
  nextTick: (fn, ...a) => queueMicrotask(() => fn(...a)),
  on() { return process; },
  once() { return process; },
  off() { return process; },
  emitWarning() {},
  hrtime: { bigint: () => BigInt(Math.round(Date.now() * 1e6)) },
};

function envOf(o) { return o?.env ?? processEnv; }
const child_process = {
  spawnSync(file, args = [], o = {}) {
    if (!Array.isArray(args)) o = args ?? {}, args = [];
    const inherit = o.stdio === "inherit" || (Array.isArray(o.stdio) && o.stdio[1] === "inherit");
    const r = N.spawnSync(file, args.map(String), o.cwd, envOf(o), inherit, o.input === undefined ? null : bytesOf(o.input));
    const out = asBuffer(r.stdout), err = asBuffer(r.stderr);
    const enc = o.encoding && o.encoding !== "buffer" ? o.encoding : null;
    const res = { pid: 0, status: r.status, signal: null, stdout: enc ? out.toString(enc) : out,
      stderr: enc ? err.toString(enc) : err, output: [null, out, err] };
    if (r.error) {
      const e = new Error(`spawnSync ${file} ${r.error}`);
      e.code = r.error, e.syscall = `spawnSync ${file}`, e.path = file;
      res.error = e;
    }
    return res;
  },
  execFileSync(file, args = [], o = {}) {
    const r = child_process.spawnSync(file, args, o);
    if (r.error) throw r.error;
    if (r.status !== 0) {
      const e = new Error(`Command failed: ${file} ${args.join(" ")}\n${Buffer.from(r.stderr).toString()}`);
      e.status = r.status, e.stdout = r.stdout, e.stderr = r.stderr;
      throw e;
    }
    return r.stdout;
  },
  spawn(file, args = [], o = {}) {
    if (!o.detached || (o.stdio !== "ignore" && !(Array.isArray(o.stdio) && o.stdio.every((s) => s === "ignore"))))
      throw new Error("child_process.spawn: longshot mod starts a process detached, with stdio \"ignore\", only");
    const pid = N.spawnDetached(file, args.map(String), o.cwd, envOf(o), null);
    return { pid, unref() {}, on() { return this; }, once() { return this; } };
  },
};

// ---- url, util, console ----

const url = {
  fileURLToPath(u) {
    const s = typeof u === "string" ? u : u.href;
    if (!s.startsWith("file://")) throw new TypeError("The URL must be of scheme file");
    let p = decodeURIComponent(s.slice(7).replace(/^localhost/, ""));
    if (win) p = p.replace(/^\/([A-Za-z]:)/, "$1").replace(/\//g, "\\");
    return p;
  },
  pathToFileURL(p) {
    let s = path.resolve(p).replace(/\\/g, "/");
    if (!s.startsWith("/")) s = "/" + s;
    const href = "file://" + encodeURI(s).replace(/\?/g, "%3F").replace(/#/g, "%23");
    return typeof URL === "function" ? new URL(href) : { href, protocol: "file:", pathname: s, toString: () => href };
  },
};
function inspect(v, depth = 2) {
  if (typeof v === "string") return depth === 2 ? v : JSON.stringify(v);
  if (v instanceof Error) return v.stack ? `${v.name}: ${v.message}\n${v.stack}` : `${v.name}: ${v.message}`;
  if (typeof v === "function") return `[Function: ${v.name || "(anonymous)"}]`;
  if (typeof v === "bigint") return `${v}n`;
  if (v === undefined) return "undefined";
  if (typeof v !== "object" || v === null) return String(v);
  if (v instanceof Buffer) return `<Buffer ${Array.from(v.subarray(0, 50), (x) => x.toString(16).padStart(2, "0")).join(" ")}>`;
  try {
    return JSON.stringify(v, (k, x) => (typeof x === "bigint" ? `${x}n` : x), 2);
  } catch {
    return Object.prototype.toString.call(v);
  }
}
function format(...args) {
  if (typeof args[0] === "string" && /%[sdijfoO%]/.test(args[0])) {
    let i = 1;
    const head = args[0].replace(/%[sdijfoO%]/g, (m) => {
      if (m === "%%") return "%";
      if (i >= args.length) return m;
      const a = args[i++];
      return m === "%d" || m === "%i" ? String(Math.trunc(Number(a))) : m === "%f" ? String(Number(a))
        : m === "%j" ? JSON.stringify(a) : m === "%s" ? (typeof a === "string" ? a : inspect(a, 1)) : inspect(a, 1);
    });
    return [head, ...args.slice(i).map((a) => inspect(a))].join(" ");
  }
  return args.map((a) => inspect(a)).join(" ");
}
const util = { format, inspect: (v) => inspect(v, 1) };
const console = {
  log: (...a) => N.write(1, format(...a) + "\n"),
  info: (...a) => N.write(1, format(...a) + "\n"),
  debug: (...a) => N.write(1, format(...a) + "\n"),
  error: (...a) => N.write(2, format(...a) + "\n"),
  warn: (...a) => N.write(2, format(...a) + "\n"),
};

// ---- timers: run by modtool.c's loop between the jobs (__modtoolTimers: the ms to the next, -1 none) ----

let timerId = 0;
const timers = new Map();
function setTimeout(fn, ms = 0, ...a) {
  const id = ++timerId;
  timers.set(id, { at: Date.now() + Math.max(0, Number(ms) || 0), fn, a, every: 0 });
  return id;
}
function setInterval(fn, ms = 0, ...a) {
  const id = setTimeout(fn, ms, ...a);
  timers.get(id).every = Math.max(1, Number(ms) || 0);
  return id;
}
const clearTimeout = (id) => void timers.delete(typeof id === "object" ? id?.id : id);
globalThis.__modtoolTimers = () => {
  const now = Date.now();
  for (const [id, t] of [...timers]) {
    if (t.at > now) continue;
    if (t.every) t.at = now + t.every;
    else timers.delete(id);
    t.fn(...t.a);
  }
  let next = -1;
  for (const t of timers.values()) next = next < 0 || t.at - now < next ? Math.max(0, t.at - Date.now()) : next;
  return next;
};

if (typeof globalThis.TextEncoder !== "function") {
  globalThis.TextEncoder = class TextEncoder {
    get encoding() { return "utf-8"; }
    encode(s = "") { return new Uint8Array(N.utf8Encode(String(s))); }
  };
}
if (typeof globalThis.TextDecoder !== "function") {
  globalThis.TextDecoder = class TextDecoder {
    get encoding() { return "utf-8"; }
    decode(b) { return b ? N.utf8Decode(b) : ""; }
  };
}

// node:module: what mod-tools reads of it (lib/compile.js looks for oxc-transform beside itself with createRequire; under
// the game the compiler is the game's own, so nothing is found)
const builtinModules = ["buffer", "child_process", "crypto", "fs", "fs/promises", "module", "os", "path", "path/posix",
  "path/win32", "process", "url", "util", "zlib"];
const nodeModule = {
  builtinModules,
  createRequire(from) {
    const notFound = (id) => {
      const e = new Error(`Cannot find module '${id}' (longshot mod loads no package: the game folder has none)`);
      e.code = "MODULE_NOT_FOUND";
      return e;
    };
    const require = (id) => { throw notFound(id); };
    require.resolve = (id) => { throw notFound(id); };
    return require;
  },
  isBuiltin: (id) => builtinModules.includes(String(id).replace(/^node:/, "")),
};

// ---- node:module's SourceMap (version 3 maps: what lib/source-maps.js reads of it) ----

const VLQ = new Int8Array(128).fill(-1);
for (let i = 0; i < 64; i++) VLQ[B64.charCodeAt(i)] = i;
class SourceMap {
  #payload;
  #entries = [];
  constructor(payload) {
    this.#payload = payload;
    const sources = payload.sources ?? [], names = payload.names ?? [];
    let line = 0, src = 0, oLine = 0, oCol = 0, name = 0;
    for (const group of String(payload.mappings ?? "").split(";")) {
      let col = 0;
      for (const seg of group.split(",")) {
        if (!seg) continue;
        const v = [];
        let shift = 0, acc = 0;
        for (let i = 0; i < seg.length; i++) {
          const d = VLQ[seg.charCodeAt(i) & 127];
          if (d < 0) throw new Error(`a source map's mappings hold "${seg[i]}"`);
          acc += (d & 31) << shift;
          if (d & 32) shift += 5;
          else v.push(acc & 1 ? -(acc >>> 1) : acc >>> 1), acc = 0, shift = 0;
        }
        col += v[0];
        const e = { generatedLine: line, generatedColumn: col };
        if (v.length >= 4) {
          src += v[1], oLine += v[2], oCol += v[3];
          Object.assign(e, { originalSource: sources[src], originalLine: oLine, originalColumn: oCol });
          if (v.length >= 5) name += v[4], e.name = names[name];
        }
        this.#entries.push(e);
      }
      line++;
    }
    this.#entries.sort((a, b) => a.generatedLine - b.generatedLine || a.generatedColumn - b.generatedColumn);
  }
  get payload() { return this.#payload; }
  /** The mapping at or before (line, column), both 0-based, as Node's: {} when there is none */
  findEntry(line, column) {
    const list = this.#entries;
    let lo = 0, hi = list.length - 1, at = -1;
    while (lo <= hi) {
      const mid = (lo + hi) >> 1, e = list[mid];
      if (e.generatedLine < line || (e.generatedLine === line && e.generatedColumn <= column)) at = mid, lo = mid + 1;
      else hi = mid - 1;
    }
    return at < 0 ? {} : { ...list[at] };
  }
}
nodeModule.SourceMap = SourceMap;
nodeModule.register = () => {};   // (the game's loader compiles a TypeScript test itself: modtool/state.rs)
nodeModule.findSourceMap = () => undefined;

// ---- structuredClone (the HTML algorithm on what the fake game clones: plain data, Map, Set, Date, RegExp, buffers,
// typed arrays, errors; cycles kept; a function or a symbol refused with a DataCloneError), read by internal tag so a
// value of a mod's realm clones as one of the tools' ----

const tagOf = (v) => Object.prototype.toString.call(v).slice(8, -1);
function cloneError(what) {
  const e = new Error(`${what} could not be cloned.`);
  e.name = "DataCloneError";
  e.code = 25;
  return e;
}
function structuredCloneOf(value) {
  const seen = new Map();
  const clone = (v) => {
    if (typeof v === "symbol") throw cloneError(String(v));
    if (typeof v === "function") throw cloneError(`${v.toString().slice(0, 60)}`);
    if (v === null || typeof v !== "object") return v;
    if (seen.has(v)) return seen.get(v);
    const tag = tagOf(v);
    let out;
    if (tag === "Array") {
      out = new Array(v.length);
      seen.set(v, out);
      for (const k of Object.keys(v)) out[k] = clone(v[k]);
      return out;
    }
    if (tag === "Map") {
      out = new Map();
      seen.set(v, out);
      for (const [k, x] of Map.prototype.entries.call(v)) out.set(clone(k), clone(x));
      return out;
    }
    if (tag === "Set") {
      out = new Set();
      seen.set(v, out);
      for (const x of Set.prototype.values.call(v)) out.add(clone(x));
      return out;
    }
    if (tag === "Date") out = new Date(Date.prototype.getTime.call(v));
    else if (tag === "RegExp") out = new RegExp(v.source, v.flags);
    else if (tag === "ArrayBuffer") out = ArrayBuffer.prototype.slice.call(v, 0);
    else if (tag === "DataView") out = new DataView(clone(v.buffer), v.byteOffset, v.byteLength);
    else if (ArrayBuffer.isView(v)) {
      const Ctor = globalThis[tag] ?? Uint8Array;
      out = new Ctor(clone(v.buffer), v.byteOffset, v.length);
    } else if (tag === "Error") {
      const Ctor = { EvalError, RangeError, ReferenceError, SyntaxError, TypeError, URIError }[v.name] ?? Error;
      out = new Ctor(v.message);
      if (v.stack !== undefined) out.stack = v.stack;
      if ("cause" in v) out.cause = clone(v.cause);
    } else if (tag === "Boolean" || tag === "Number" || tag === "String") {
      out = Object(v.valueOf());
    } else if (tag === "Object" || tag === "Arguments") {
      out = {};
      seen.set(v, out);
      for (const k of Object.keys(v)) out[k] = clone(v[k]);
      return out;
    } else {
      throw cloneError(`#<${tag}>`);
    }
    seen.set(v, out);
    return out;
  };
  return clone(value);
}

// ---- URL: an absolute URL parsed, or a reference resolved against one (RFC 3986's way), for what the tools read of it
// (href, protocol, host, hostname, port, pathname, search, hash, origin) ----

const URL_PARTS = /^([a-zA-Z][a-zA-Z0-9+.-]*:)(?:\/\/([^/?#]*))?([^?#]*)(\?[^#]*)?(#.*)?$/;
function removeDots(path) {
  const out = [];
  for (const seg of path.split("/").slice(1)) {
    if (seg === "..") out.length > 0 && out.pop();
    else if (seg !== ".") out.push(seg);
  }
  const last = path.split("/").pop();
  return "/" + out.join("/") + (last === "." || last === ".." ? (out.length ? "/" : "") : "");
}
class MiniURL {
  constructor(input, base) {
    input = String(input).trim();
    let href = input;
    if (!/^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(input)) {
      if (base === undefined) {
        const e = new TypeError(`Invalid URL: ${input}`);
        e.code = "ERR_INVALID_URL";
        throw e;
      }
      const b = base instanceof MiniURL ? base : new MiniURL(base);
      if (input.startsWith("//")) href = b.protocol + input;
      else if (input.startsWith("/")) href = `${b.protocol}//${b.host}${removeDots(input.replace(/[?#].*$/, ""))}${input.match(/[?#].*$/)?.[0] ?? ""}`;
      else if (input.startsWith("?")) href = `${b.protocol}//${b.host}${b.pathname}${input}`;
      else if (input.startsWith("#")) href = `${b.protocol}//${b.host}${b.pathname}${b.search}${input}`;
      else if (input === "") href = `${b.protocol}//${b.host}${b.pathname}${b.search}`;
      else {
        const dir = b.pathname.slice(0, b.pathname.lastIndexOf("/") + 1);
        const rest = input.match(/[?#].*$/)?.[0] ?? "";
        href = `${b.protocol}//${b.host}${removeDots(dir + input.slice(0, input.length - rest.length))}${rest}`;
      }
    }
    const m = URL_PARTS.exec(href);
    if (!m) {
      const e = new TypeError(`Invalid URL: ${input}`);
      e.code = "ERR_INVALID_URL";
      throw e;
    }
    this.protocol = m[1].toLowerCase();
    this.host = (m[2] ?? "").toLowerCase();
    const colon = this.host.lastIndexOf(":");
    this.hostname = colon > 0 && !this.host.endsWith("]") ? this.host.slice(0, colon) : this.host;
    this.port = colon > 0 && !this.host.endsWith("]") ? this.host.slice(colon + 1) : "";
    const hierarchical = m[2] !== undefined;
    this.pathname = hierarchical ? removeDots(m[3] || "/") : m[3];
    this.search = m[4] && m[4] !== "?" ? m[4] : "";
    this.hash = m[5] && m[5] !== "#" ? m[5] : "";
    this.origin = hierarchical && this.protocol !== "file:" ? `${this.protocol}//${this.host}` : "null";
    this.href = `${this.protocol}${hierarchical ? "//" + this.host : ""}${this.pathname}${this.search}${this.hash}`;
  }
  toString() { return this.href; }
  toJSON() { return this.href; }
}

const buffer = { Buffer };
const modules = { fs, path, os, zlib, crypto, child_process, process, buffer, url, util, module: nodeModule,
  "fs/promises": fs.promises, "path/posix": posix, "path/win32": win32 };
// (modtool.c's loader: a node:<name> module is made of this object's keys, default the object itself)
globalThis.__modtoolExports = (name) => (Object.hasOwn(modules, name) ? Object.keys(modules[name]) : null);
globalThis.__modtoolModule = (name) => modules[name];

Object.assign(globalThis, { process, Buffer, console, setTimeout, clearTimeout, setInterval, clearInterval: clearTimeout,
  setImmediate: (fn, ...a) => setTimeout(fn, 0, ...a), clearImmediate: clearTimeout });
if (typeof globalThis.structuredClone !== "function") globalThis.structuredClone = structuredCloneOf;
if (typeof globalThis.URL !== "function") globalThis.URL = MiniURL;
if (typeof globalThis.queueMicrotask !== "function") globalThis.queueMicrotask = (fn) => void Promise.resolve().then(fn);
export { modules };
