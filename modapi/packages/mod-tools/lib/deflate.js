// A raw deflate stream (RFC 1951) of mod-tools' own, for `longshot-mod pack`: the same bytes for the same input on every
// host and every release of it. node:zlib's output is its zlib's (Node 22 and 26 bundle different ones), and the game's
// `longshot mod pack` has miniz's, so a package's bytes, and the sha256 its release record names, would be the tool's,
// not the mod's. Plain JavaScript, no node:* module: LZ77 over a 32 KiB window (hash chains, one step of lazy
// matching), each block of up to 16384 symbols written as whichever of dynamic Huffman codes, the fixed codes or stored
// is smallest. Any inflate reads it (the game's miniz, zlib, Python's): tests/test_modtool_parity.py checks Node's and
// the game's packages are the same bytes, and tests/test_mod_tools.py's packs are unpacked by Python's zipfile.

const LEN_BASE = [3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195,
  227, 258];
const LEN_EXTRA = [0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0];
const DIST_BASE = [1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
  4097, 6145, 8193, 12289, 16385, 24577];
const DIST_EXTRA = [0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13];
const CL_ORDER = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15];

const LEN_CODE = new Uint8Array(259);   // match length -> its code - 257
for (let c = 0; c < 29; c++)
  for (let l = LEN_BASE[c]; l < (c === 28 ? 259 : LEN_BASE[c + 1]); l++)
    LEN_CODE[l] = c;
LEN_CODE[258] = 28;
function distCode(d) {
  let c = 0;
  while (c < 29 && DIST_BASE[c + 1] <= d) c++;
  return c;
}

const WSIZE = 32768, WMASK = WSIZE - 1, HBITS = 15, HMASK = (1 << HBITS) - 1;
const MAX_CHAIN = 64, NICE = 128, LAZY = 32, MIN_MATCH = 3, MAX_MATCH = 258, BLOCK = 16384;

/** The LZ77 symbols of src: lens[i] 0 for a literal (vals[i] the byte), else a match's length (vals[i] its distance) */
function tokens(src) {
  const n = src.length;
  const head = new Int32Array(1 << HBITS).fill(-1), prev = new Int32Array(WSIZE).fill(-1);
  const lens = [], vals = [];
  const hash = (i) => ((src[i] << 10) ^ (src[i + 1] << 5) ^ src[i + 2]) & HMASK;
  const insert = (i) => {
    if (i + 2 < n) {
      const h = hash(i);
      prev[i & WMASK] = head[h];
      head[h] = i;
    }
  };
  const longest = (i) => {
    let best = 0, dist = 0;
    if (i + 2 >= n) return [0, 0];
    const max = Math.min(MAX_MATCH, n - i);
    let j = head[hash(i)], chain = MAX_CHAIN;
    while (j >= 0 && i - j <= WSIZE && chain-- > 0) {
      if (src[j + best] === src[i + best] && src[j] === src[i]) {
        let l = 0;
        while (l < max && src[j + l] === src[i + l]) l++;
        if (l > best) {
          best = l, dist = i - j;
          if (l >= NICE || l === max) break;
        }
      }
      const next = prev[j & WMASK];
      if (next >= j) break;   // (a slot written again since: the chain ends)
      j = next;
    }
    return best >= MIN_MATCH ? [best, dist] : [0, 0];
  };
  let i = 0, pending = false, pLen = 0, pDist = 0;
  while (i < n) {
    const [len, dist] = pending && pLen >= LAZY ? [0, 0] : longest(i);
    insert(i);
    if (pending) {
      if (len > pLen) {   // (the match one byte on is longer: the byte before it is a literal)
        lens.push(0), vals.push(src[i - 1]);
        pLen = len, pDist = dist, i++;
        continue;
      }
      lens.push(pLen), vals.push(pDist);
      const end = i - 1 + pLen;
      for (let k = i + 1; k < end; k++) insert(k);
      i = end, pending = false;
      continue;
    }
    if (len) pending = true, pLen = len, pDist = dist;
    else lens.push(0), vals.push(src[i]);
    i++;
  }
  if (pending) lens.push(pLen), vals.push(pDist);
  return { lens, vals };
}

/** Huffman code lengths of freq (at most limit bits), complete codes: two symbols at least get one */
function codeLengths(freq, limit) {
  const f = Array.from(freq);
  let used = f.reduce((k, x) => k + (x > 0), 0);
  for (let s = 0; used < 2; s++)
    if (!f[s]) f[s] = 1, used++;
  for (;;) {
    const leaves = [];
    for (let s = 0; s < f.length; s++)
      if (f[s]) leaves.push({ w: f[s], s });
    leaves.sort((a, b) => a.w - b.w || a.s - b.s);
    const nodes = [];   // (internal: in the order made, their weights never falling)
    let a = 0, b = 0;
    const take = () => (b >= nodes.length || (a < leaves.length && leaves[a].w <= nodes[b].w) ? leaves[a++] : nodes[b++]);
    while (leaves.length - a + nodes.length - b > 1) {
      const x = take(), y = take();
      nodes.push({ w: x.w + y.w, kids: [x, y] });
    }
    const lengths = new Uint8Array(freq.length);
    let deepest = 0;
    const walk = (node, d) => {
      if (node.kids) {
        walk(node.kids[0], d + 1), walk(node.kids[1], d + 1);
      } else {
        lengths[node.s] = d, deepest = Math.max(deepest, d);
      }
    };
    walk(nodes[nodes.length - 1], 0);
    if (deepest <= limit) return lengths;
    for (let s = 0; s < f.length; s++)   // (too deep: the weights flattened, and again)
      if (f[s]) f[s] = Math.max(1, f[s] >> 1);
  }
}

/** The canonical codes of these lengths, bit-reversed as deflate writes them */
function codesOf(lengths) {
  const count = new Uint16Array(16), next = new Uint16Array(16), codes = new Uint16Array(lengths.length);
  for (const l of lengths) if (l) count[l]++;
  for (let b = 1, c = 0; b < 16; b++) c = (c + count[b - 1]) << 1, next[b] = c;
  for (let s = 0; s < lengths.length; s++) {
    const l = lengths[s];
    if (!l) continue;
    let c = next[l]++, r = 0;
    for (let k = 0; k < l; k++) r = (r << 1) | (c & 1), c >>= 1;
    codes[s] = r;
  }
  return codes;
}

class Bits {
  constructor() { this.buf = new Uint8Array(1 << 16), this.n = 0, this.acc = 0, this.k = 0; }
  byte(b) {
    if (this.n === this.buf.length) {
      const g = new Uint8Array(this.buf.length * 2);
      g.set(this.buf);
      this.buf = g;
    }
    this.buf[this.n++] = b;
  }
  put(v, k) {
    this.acc |= v << this.k, this.k += k;
    while (this.k >= 8) this.byte(this.acc & 255), this.acc >>>= 8, this.k -= 8;
  }
  align() {
    if (this.k) this.byte(this.acc & 255);
    this.acc = 0, this.k = 0;
  }
  bytes() {
    this.align();
    return this.buf.subarray(0, this.n);
  }
}

const FIXED_LIT = new Uint8Array(288).map((_, s) => (s < 144 ? 8 : s < 256 ? 9 : s < 280 ? 7 : 8));
const FIXED_DIST = new Uint8Array(30).fill(5);
const FIXED_LIT_CODES = codesOf(FIXED_LIT), FIXED_DIST_CODES = codesOf(FIXED_DIST);

/** The code-length symbols of lengths (16: the last again, 17 and 18: zeros), [symbol, extra] each */
function runs(lengths) {
  const out = [];
  for (let i = 0; i < lengths.length;) {
    const l = lengths[i];
    let r = 1;
    while (i + r < lengths.length && lengths[i + r] === l) r++;
    let left = r;
    if (l === 0) {
      while (left >= 11) { const k = Math.min(138, left); out.push([18, k - 11]); left -= k; }
      if (left >= 3) out.push([17, left - 3]), left = 0;
    } else {
      out.push([l, 0]), left--;
      while (left >= 3) { const k = Math.min(6, left); out.push([16, k - 3]); left -= k; }
    }
    while (left-- > 0) out.push([l, 0]);
    i += r;
  }
  return out;
}
const CL_EXTRA = { 16: 2, 17: 3, 18: 7 };

/** src (bytes) as a raw deflate stream (a Uint8Array) */
export function deflateRaw(src) {
  src = src instanceof Uint8Array ? src : new Uint8Array(src);
  const { lens, vals } = tokens(src);
  const out = new Bits();
  if (!lens.length) {   // (nothing: one fixed block with its end alone)
    out.put(1, 1), out.put(1, 2), out.put(FIXED_LIT_CODES[256], 7);
    return out.bytes();
  }
  let at = 0;   // (the source's byte where the block starts)
  for (let t0 = 0; t0 < lens.length; t0 += BLOCK) {
    const t1 = Math.min(lens.length, t0 + BLOCK), last = t1 === lens.length;
    const lf = new Uint32Array(286), df = new Uint32Array(30);
    let bytes = 0, extra = 0;
    for (let t = t0; t < t1; t++) {
      if (!lens[t]) {
        lf[vals[t]]++, bytes++;
      } else {
        const lc = LEN_CODE[lens[t]], dc = distCode(vals[t]);
        lf[257 + lc]++, df[dc]++, bytes += lens[t], extra += LEN_EXTRA[lc] + DIST_EXTRA[dc];
      }
    }
    lf[256] = 1;
    const ll = codeLengths(lf, 15), dl = codeLengths(df, 15);
    let hlit = 286, hdist = 30;
    while (hlit > 257 && !ll[hlit - 1]) hlit--;
    while (hdist > 1 && !dl[hdist - 1]) hdist--;
    const rl = runs([...ll.subarray(0, hlit), ...dl.subarray(0, hdist)]);
    const cf = new Uint32Array(19);
    for (const [s] of rl) cf[s]++;
    const cl = codeLengths(cf, 7);
    let hclen = 19;
    while (hclen > 4 && !cl[CL_ORDER[hclen - 1]]) hclen--;
    const cost = (litL, distL) => {
      let c = extra;
      for (let s = 0; s < 286; s++) c += lf[s] * litL[s];
      for (let s = 0; s < 30; s++) c += df[s] * distL[s];
      return c;
    };
    let dynamic = 3 + 14 + 3 * hclen + cost(ll, dl);
    for (const [s] of rl) dynamic += cl[s] + (CL_EXTRA[s] ?? 0);
    const fixed = 3 + cost(FIXED_LIT, FIXED_DIST);
    const stored = (bytes + 5 * Math.ceil(bytes / 65535) + 1) * 8;
    if (stored < Math.min(dynamic, fixed)) {
      for (let from = at, end = at + bytes; from < end || from === at;) {
        const k = Math.min(65535, end - from), fin = last && from + k === end;
        out.put(fin ? 1 : 0, 1), out.put(0, 2), out.align();
        out.byte(k & 255), out.byte(k >> 8), out.byte(~k & 255), out.byte((~k >> 8) & 255);
        for (let i = 0; i < k; i++) out.byte(src[from + i]);
        from += k;
        if (!k) break;
      }
    } else {
      const useFixed = fixed <= dynamic;
      const lc = useFixed ? FIXED_LIT_CODES : codesOf(ll), ln = useFixed ? FIXED_LIT : ll;
      const dc = useFixed ? FIXED_DIST_CODES : codesOf(dl), dn = useFixed ? FIXED_DIST : dl;
      out.put(last ? 1 : 0, 1), out.put(useFixed ? 1 : 2, 2);
      if (!useFixed) {
        out.put(hlit - 257, 5), out.put(hdist - 1, 5), out.put(hclen - 4, 4);
        for (let i = 0; i < hclen; i++) out.put(cl[CL_ORDER[i]], 3);
        const cc = codesOf(cl);
        for (const [s, x] of rl) {
          out.put(cc[s], cl[s]);
          if (CL_EXTRA[s]) out.put(x, CL_EXTRA[s]);
        }
      }
      for (let t = t0; t < t1; t++) {
        if (!lens[t]) {
          out.put(lc[vals[t]], ln[vals[t]]);
        } else {
          const l = lens[t], d = vals[t], c = LEN_CODE[l], e = distCode(d);
          out.put(lc[257 + c], ln[257 + c]);
          if (LEN_EXTRA[c]) out.put(l - LEN_BASE[c], LEN_EXTRA[c]);
          out.put(dc[e], dn[e]);
          if (DIST_EXTRA[e]) out.put(d - DIST_BASE[e], DIST_EXTRA[e]);
        }
      }
      out.put(lc[256], ln[256]);
    }
    at += bytes;
  }
  return out.bytes();
}
