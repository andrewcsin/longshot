// The node:* subset of `longshot mod` (host/modtool/shim.js) on fixtures: tests/test_modtool_shim.py runs this in Node
// and under the game's QuickJS, and the two results must be the same. main(argv): argv[0] a folder to work in, made
// empty; the zlib fixtures (Python's) in it.
import fs from "node:fs";
import path from "node:path";
import zlib from "node:zlib";
import crypto from "node:crypto";
import { Buffer } from "node:buffer";
import os from "node:os";
import { createRequire } from "node:module";

const PATHS = ["", ".", "..", "/", "//", "a", "a/b", "a/b/", "/a/b/c", "/a/b/../c", "a/./b//c/", "../a/../../b", "/..",
  "a/b/c.txt", "a/.hidden", "a/b.tar.gz", "a/b.", ".bashrc", "..b", "a/b/c/", "/a//b"];
const WIN = ["C:\\", "C:", "C:\\a\\b", "C:/a/b/../c", "c:\\A\\b\\", "\\\\server\\share\\x\\y", "\\\\server\\share",
  "a\\b", "..\\a", "C:a\\b", "\\a\\b", "C:\\a\\.\\b\\..\\c.txt", "a/b\\c", "C:\\a\\b.tar.gz"];

function errCode(fn) {
  try {
    fn();
    return "none";
  } catch (e) {
    return e.code ?? e.name;
  }
}

export async function main(argv) {
  const dir = argv[0], out = {};
  const p = path.posix, w = path.win32;
  out.posix = PATHS.map((x) => [p.normalize(x), p.dirname(x), p.basename(x), p.basename(x, ".txt"), p.extname(x),
    p.isAbsolute(x), p.join("/r", x), p.join(x, "z"), p.relative("/a/b", p.resolve("/a", x)), p.resolve("/q/r", x)]);
  out.posixParse = ["/a/b/c.txt", "a/b.tar.gz", "/x", "c.txt"].map((x) => p.parse(x));
  out.posixRelative = [["/a/b/c", "/a/d"], ["/a", "/a/b/c"], ["/a/b", "/a"], ["/", "/a"], ["/a/bc", "/a/b"]].map(([a, b]) => p.relative(a, b));
  out.win = WIN.map((x) => [w.normalize(x), w.dirname(x), w.basename(x), w.extname(x), w.isAbsolute(x), w.join(x, "z"),
    w.join("C:\\r", x)]);
  out.winResolve = [["C:\\a", "b"], ["C:\\a", "..\\b"], ["C:\\a", "D:\\x"], ["C:\\a\\b", "\\c"]].map((a) => w.resolve(...a));
  out.winRelative = [["C:\\a\\b\\c", "C:\\a\\d"], ["C:\\A\\b", "c:\\a\\b\\c"], ["C:\\a", "D:\\b"]].map(([a, b]) => w.relative(a, b));
  out.sep = [p.sep, w.sep, p.delimiter, w.delimiter];

  const texts = ["", "plain", "héllo wörld", "日本語", "emoji 😀!", "a\u0000b"];
  out.buffer = texts.map((t) => {
    const b = Buffer.from(t);
    return [b.length, b.toString("hex"), b.toString("base64"), b.toString("base64url"), Buffer.from(b.toString("base64"), "base64").toString(),
      Buffer.from(b.toString("hex"), "hex").toString(), Buffer.byteLength(t), b.toString("latin1").length];
  });
  out.bufferBad = [[0xff], [0xc3, 0x28], [0xe2, 0x82], [0xf0, 0x9f, 0x98], [0xed, 0xa0, 0x80], [0x61, 0x80, 0x62]].map((a) =>
    Buffer.from(a).toString());
  const n = Buffer.alloc(12);
  n.writeUInt32LE(0xdeadbeef, 0), n.writeInt32LE(-5, 4), n.writeUInt16BE(0x1234, 8), n.writeUInt8(255, 10);
  out.ints = [n.toString("hex"), n.readUInt32LE(0), n.readInt32LE(4), n.readUInt16BE(8), n.readUInt8(10), n.readUInt32BE(0)];
  out.concat = Buffer.concat([Buffer.from("ab"), Buffer.from([0x63]), Buffer.from("d")]).toString();
  out.compare = [Buffer.compare(Buffer.from("a"), Buffer.from("b")), Buffer.from("abc").equals(Buffer.from("abc")),
    Buffer.from("hello world").indexOf("o w"), Buffer.isBuffer(Buffer.alloc(1)), Buffer.from("xyz").subarray(1).toString(),
    Buffer.alloc(3, "ab").toString(), JSON.stringify(Buffer.from([1, 2]))];

  fs.mkdirSync(path.join(dir, "a", "b", "c"), { recursive: true });
  fs.writeFileSync(path.join(dir, "a", "t.txt"), "first\n");
  fs.appendFileSync(path.join(dir, "a", "t.txt"), "second\n");
  fs.writeFileSync(path.join(dir, "a", "b", "bytes.bin"), Buffer.from([0, 1, 2, 255]));
  fs.copyFileSync(path.join(dir, "a", "t.txt"), path.join(dir, "a", "b", "copy.txt"));
  fs.renameSync(path.join(dir, "a", "b", "copy.txt"), path.join(dir, "a", "b", "moved.txt"));
  const st = fs.statSync(path.join(dir, "a", "t.txt"));
  out.fs = {
    text: fs.readFileSync(path.join(dir, "a", "t.txt"), "utf8"),
    bytes: [...fs.readFileSync(path.join(dir, "a", "b", "bytes.bin"))],
    isBuffer: Buffer.isBuffer(fs.readFileSync(path.join(dir, "a", "t.txt"))),
    exists: [fs.existsSync(path.join(dir, "a")), fs.existsSync(path.join(dir, "nope"))],
    stat: [st.isFile(), st.isDirectory(), st.size, fs.statSync(path.join(dir, "a")).isDirectory()],
    noEntry: fs.statSync(path.join(dir, "nope"), { throwIfNoEntry: false }) ?? "undefined",
    list: fs.readdirSync(path.join(dir, "a")).sort(),
    dirents: fs.readdirSync(path.join(dir, "a", "b"), { withFileTypes: true }).map((d) => [d.name, d.isFile(), d.isDirectory()])
      .sort((x, y) => (x[0] < y[0] ? -1 : 1)),
    recursive: fs.readdirSync(path.join(dir, "a"), { recursive: true }).sort(),
    errors: [errCode(() => fs.readFileSync(path.join(dir, "nope"))), errCode(() => fs.mkdirSync(path.join(dir, "a"))),
      errCode(() => fs.readdirSync(path.join(dir, "nope"))), errCode(() => fs.rmSync(path.join(dir, "nope"))),
      errCode(() => fs.rmSync(path.join(dir, "nope"), { force: true }))],
    realpath: fs.realpathSync(path.join(dir, "a", "b", "..")) === fs.realpathSync(path.join(dir, "a")),
  };
  fs.rmSync(path.join(dir, "a"), { recursive: true });
  out.fs.gone = fs.existsSync(path.join(dir, "a"));
  out.fs.promises = await fs.promises.readFile(path.join(dir, "raw.bin")).then((b) => b.length);

  const text = fs.readFileSync(path.join(dir, "text.txt"), "utf8");
  out.zlib = {
    raw: zlib.inflateRawSync(fs.readFileSync(path.join(dir, "raw.bin"))).toString() === text,
    zlib: zlib.inflateSync(fs.readFileSync(path.join(dir, "zlib.bin"))).toString() === text,
    gzip: zlib.gunzipSync(fs.readFileSync(path.join(dir, "gzip.bin"))).toString() === text,
    roundRaw: zlib.inflateRawSync(zlib.deflateRawSync(Buffer.from(text))).toString() === text,
    roundZlib: zlib.inflateSync(zlib.deflateSync(Buffer.from(text), { level: 9 })).toString() === text,
    roundGzip: zlib.gunzipSync(zlib.gzipSync(text)).toString() === text,
    empty: zlib.inflateRawSync(zlib.deflateRawSync(Buffer.alloc(0))).length,
    crc: [zlib.crc32("hello"), zlib.crc32(Buffer.from(text)), zlib.crc32("world", zlib.crc32("hello "))],
    bad: errCode(() => zlib.inflateRawSync(Buffer.from([0xff, 0xff, 0xff, 0xff]))) !== "none",
  };
  fs.writeFileSync(path.join(dir, "made.raw"), zlib.deflateRawSync(Buffer.from(text)));
  // (zstd: the zstd command's frames, one, two after each other, and one with a raw dictionary; when it was there)
  const zf = (name) => path.join(dir, name);
  if (fs.existsSync(zf("zstd.bin")))
    out.zstd = {
      plain: zlib.zstdDecompressSync(fs.readFileSync(zf("zstd.bin"))).toString() === text,
      frames: zlib.zstdDecompressSync(fs.readFileSync(zf("zstd2.bin"))).toString() === text + text,
      dict: zlib.zstdDecompressSync(fs.readFileSync(zf("zstd-dict.bin")), { dictionary: fs.readFileSync(zf("dict.bin")) })
        .toString() === text,
      bad: errCode(() => zlib.zstdDecompressSync(Buffer.from([0x28, 0xb5, 0x2f, 0xfd, 1, 2, 3]))) !== "none",
    };
  const r = Buffer.from([1, 2, 3, 4, 5, 6, 7, 0x88, 9, 10, 11, 12, 13, 14, 15, 16]);
  out.reads = [r.readUIntLE(1, 3), r.readUIntBE(1, 3), String(r.readBigInt64LE(0)), String(r.readBigInt64BE(0)),
    String(r.readBigUInt64BE(0)), r.readDoubleBE(0), r.readFloatBE(4), r.readInt16LE(6)];
  const fd = fs.openSync(zf("text.txt"), "r"), into = Buffer.alloc(10);
  out.fd = [fs.readSync(fd, into, 0, 10, 0), fs.readSync(fd, into, 2, 4, 5), into.toString("latin1"),
    fs.fstatSync(fd).size, fs.readSync(fd, into, 0, 3, null), into.subarray(0, 3).toString("latin1")];
  fs.closeSync(fd);
  out.module = [errCode(() => createRequire(import.meta.url).resolve("no-such-package-of-longshot")),
    import.meta.url.startsWith("file:///")];
  out.crypto = [crypto.createHash("sha256").update("abc").digest("hex"),
    crypto.createHash("sha256").update("a").update(Buffer.from("bc")).digest("base64"), crypto.randomBytes(16).length,
    /^[0-9a-f-]{36}$/.test(crypto.randomUUID())];
  out.os = [typeof os.homedir(), os.EOL.length > 0, ["linux", "win32"].includes(os.platform())];
  process.stdout.write(JSON.stringify(out) + "\n");
  return 0;
}
