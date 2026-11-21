"""(longshot) The cloth batch kernels read symbolically from the game's image, for nx2/cloth_gen.py: the capsule collidable's
f_81b8c000 and the sphere collidable's f_81c1a240 (mode 0), decoded with capstone (as nx2/lift.py decodes the game).

Nothing here holds anything of the game but guest addresses: the routines are read from the image the build was given.

- Func: a routine's instructions cut into basic blocks; the contact-set jump tables of each mode resolved (adr xR, base;
  ldrh wT, [xTab, xI, lsl #1]; add xR, xR, xT, lsl #2; br xR: the table address from the adrp/add pair that sets xTab).
- Exec: a lane-level symbolic executor over the instructions mode 0 uses. Values are hash-consed nodes; a vector register
  is four 32-bit lane nodes, an x register one 64-bit node, the frame (sp-relative) a map of 4-byte words, other memory a
  list of stores (a load after a store to the same address node sees it; loads of array slots are keyed by the record's
  store count, so a reload after a store is a different node until nx2/cloth_gen.py applies the uniqueness argument:
  distinct particle indices, disjoint arrays). Nodes keep operand order (the NaN an operation returns depends on it).
- Canon: which particle a lane node belongs to (its index load, its position / previous position slot, its radius and
  friction), for the per-particle forms.
Anything the executor does not know stops it (Unknown, or an assertion): nx2/cloth_gen.py then makes no tables.
"""
import re
import struct

try:
    import capstone
except ImportError:   # (a tree with no game has no need of it: nx2/cloth_gen.py then makes no tables, and says why)
    capstone = None

M64 = (1 << 64) - 1

FUNCS = {
    # name: (entry, instructions)
    'capsule': (0x81b8c000, 17446),   # (to its RETAB at 0x81b9d094)
    'sphere': (0x81c1a240, 17063),    # (to its RETAB at 0x81c2acd8)
}


class Image:
    """the game's image (nx2/lift.py writes it: <work>/sa/image/image.bin, its first byte at `base`)"""

    def __init__(self, data, base):
        self.data, self.base = data, base

    def has(self, addr, n):
        return self.base <= addr and addr - self.base + n <= len(self.data)

    def u16(self, addr):
        if not self.has(addr, 2):
            raise Unknown('%#x outside the image' % addr)
        o = addr - self.base
        return int.from_bytes(self.data[o:o + 2], 'little')

    def disasm(self, lo, n):
        if not self.has(lo, 4 * n):
            raise Unknown('%#x outside the image' % lo)
        if capstone is None:
            raise Unknown('capstone is not installed')
        md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
        md.detail = False
        o = lo - self.base
        out = list(md.disasm(self.data[o:o + 4 * n], lo))
        if len(out) != n:
            raise Unknown('%#x: %d of %d instructions decode' % (lo, len(out), n))
        return out


def ops_of(i):
    return [o.strip() for o in re.split(r',\s*(?![^\[]*\])', i.op_str)] if i.op_str else []


def imm(s):
    s = s.strip().lstrip('#')
    return int(s, 0)


class Func:
    def __init__(self, name, img):
        self.name = name
        self.img = img
        self.entry, self.n = FUNCS[name]
        self.ins = img.disasm(self.entry, self.n)
        self.at = {i.address: i for i in self.ins}
        self.end = self.entry + 4 * self.n
        self.tables = {}      # br address -> its table, base, index register and 15 targets
        self._resolve_tables()
        self._blocks()

    def _resolve_tables(self):
        for k, i in enumerate(self.ins):
            if i.mnemonic != 'br':
                continue
            reg = i.op_str.strip()
            # walk back in the same straight line for adr / ldrh / add
            base = tab_reg = idx = None
            for j in range(k - 1, max(k - 40, -1), -1):
                p = self.ins[j]
                o = ops_of(p)
                if p.mnemonic == 'adr' and o[0] == reg:
                    base = imm(o[1])
                    break
                if p.mnemonic == 'ldrh' and tab_reg is None and 'lsl #1' in p.op_str:
                    m = re.match(r'\[(x\d+), (x\d+), lsl #1\]', o[1])
                    tab_reg, idx = m.group(1), m.group(2)
            assert base is not None and tab_reg, hex(i.address)
            # the table register's value: the last adrp/add pair before the br (any distance back)
            tab = None
            for j in range(k - 1, -1, -1):
                p = self.ins[j]
                o = ops_of(p)
                if p.mnemonic == 'add' and o[0] == tab_reg and o[1] == tab_reg and o[2].startswith('#'):
                    q = self.ins[j - 1] if self.ins[j - 1].mnemonic == 'adrp' else None
                    for jj in range(j - 1, max(j - 8, -1), -1):   # (adrp may not be adjacent)
                        pp = self.ins[jj]
                        if pp.mnemonic == 'adrp' and ops_of(pp)[0] == tab_reg:
                            q = pp
                            break
                    assert q is not None, hex(p.address)
                    tab = imm(ops_of(q)[1]) + imm(o[2])
                    break
            assert tab is not None, hex(i.address)
            self.tables[i.address] = dict(table=tab, base=base, idx=idx, reg=reg,
                                          targets=[base + 4 * self.img.u16(tab + 2 * e) for e in range(15)])

    def succ(self, i):
        """successor addresses of instruction i"""
        mn = i.mnemonic
        o = ops_of(i)
        nxt = i.address + 4
        if mn == 'b':
            return [imm(o[0])]
        if mn.startswith('b.') or mn in ('cbz', 'cbnz', 'tbz', 'tbnz'):
            return [nxt, imm(o[-1])]
        if mn == 'br':
            return list(self.tables[i.address]['targets'])
        if mn in ('ret', 'retab'):
            return []
        return [nxt]

    def _blocks(self):
        leaders = {self.entry}
        for i in self.ins:
            s = self.succ(i)
            if i.mnemonic in ('b', 'br', 'ret', 'retab') or i.mnemonic.startswith('b.') or \
                    i.mnemonic in ('cbz', 'cbnz', 'tbz', 'tbnz'):
                leaders.update(a for a in s if self.entry <= a < self.end)
                leaders.add(i.address + 4)
        leaders = sorted(a for a in leaders if self.entry <= a < self.end)
        self.blocks = {}
        for k, a in enumerate(leaders):
            b = leaders[k + 1] if k + 1 < len(leaders) else self.end
            self.blocks[a] = [self.at[x] for x in range(a, b, 4)]
        self.bsucc = {a: [s for s in self.succ(ins[-1])] for a, ins in self.blocks.items()}


class Nodes:
    def __init__(self):
        self.ids, self.defs = {}, []

    def __call__(self, *key):
        i = self.ids.get(key)
        if i is None:
            i = self.ids[key] = len(self.defs)
            self.defs.append(key)
        return i

    def const(self, v):
        return self('c', v)

    def val(self, n):
        k = self.defs[n]
        return k[1] if k[0] == 'c' else None


def f32bits(f):
    return struct.unpack('<I', struct.pack('<f', f))[0]


class Unknown(Exception):
    pass


class State:
    """registers and memory of one path. x: {name: node}, v: {i: [4 nodes]}, frame: {off: node}, stores: [...]"""

    def __init__(self, N, prefix='in'):
        self.N = N
        self.x = {}
        self.v = {}
        self.frame = {}
        self.stores = []      # (addr node, size, [lane nodes] or node, kind)
        self.events = []      # ('ld'|'st', addr node, size, info)
        self.nzcv = None
        self.prefix = prefix
        self.wx, self.wv, self.wf = set(), set(), set()   # written registers / frame words
        self.ux, self.uv, self.uf = set(), set(), set()   # read before written (upward exposed)
        self.wn = False

    def copy(self):
        s = State(self.N, self.prefix)
        s.x, s.v, s.frame = dict(self.x), {k: list(v) for k, v in self.v.items()}, dict(self.frame)
        s.stores, s.events, s.nzcv = list(self.stores), list(self.events), self.nzcv
        s.wx, s.wv, s.wf, s.ux, s.uv, s.uf, s.wn = (set(self.wx), set(self.wv), set(self.wf), set(self.ux), set(self.uv),
                                                    set(self.uf), self.wn)
        return s

    def getx(self, r):
        if r in ('xzr', 'wzr'):
            return self.N.const(0)
        r = 'x' + r[1:] if r[0] == 'w' else r
        if r not in self.x:
            self.x[r] = self.N(self.prefix, r)
            self.ux.add(r)
        return self.x[r]

    def setx(self, r, n, w=False):
        if r in ('xzr', 'wzr'):
            return
        if r[0] == 'w':
            r, w = 'x' + r[1:], True
        if w:
            n = self.N('zx32', n) if self.N.defs[n][0] not in ('zx32', 'c') else n
            if self.N.defs[n][0] == 'c':
                n = self.N.const(self.N.val(n) & 0xffffffff)
        self.x[r] = n
        self.wx.add(r)

    def getv(self, i):
        if i not in self.v:
            self.v[i] = [self.N(self.prefix, 'v%d.%d' % (i, k)) for k in range(4)]
            self.uv.add(i)
        return list(self.v[i])

    def setv(self, i, lanes):
        assert len(lanes) == 4
        self.v[i] = list(lanes)
        self.wv.add(i)

    def fr_get(self, off):
        if off not in self.frame:
            self.frame[off] = self.N(self.prefix, 'sp+%#x' % off)
            self.uf.add(off)
        return self.frame[off]

    def fr_set(self, off, n):
        self.frame[off] = n
        self.wf.add(off)


def sp_off(N, a):
    """the frame offset of address node a, or None"""
    d = N.defs[a]
    if d == ('in', 'sp') or d == ('st', 'sp'):
        return 0
    if d[0] == 'add' and N.defs[d[1]] in (('in', 'sp'), ('st', 'sp')) and N.defs[d[2]][0] == 'c':
        return N.defs[d[2]][1]
    return None


def add(N, a, b):
    """address / integer add, normalised: constants folded, (base + c1) + c2 -> base + (c1 + c2); terms in a canonical
    order by node id so that x + y and y + x meet"""
    da, db = N.defs[a], N.defs[b]
    if da[0] == 'c' and db[0] == 'c':
        return N.const((da[1] + db[1]) & M64)
    if da[0] == 'c':
        a, b, da, db = b, a, db, da
    if db[0] == 'c':
        if db[1] == 0:
            return a
        if da[0] == 'add' and N.defs[da[2]][0] == 'c':
            return add(N, da[1], N.const((N.defs[da[2]][1] + db[1]) & M64))
        return N('add', a, b)
    # two non-constant terms: base + (x + c) -> (base + x) + c
    if db[0] == 'add' and N.defs[db[2]][0] == 'c':
        return add(N, add(N, a, db[1]), db[2])
    if da[0] == 'add' and N.defs[da[2]][0] == 'c':
        return add(N, add(N, da[1], b), da[2])
    x, y = sorted((a, b))
    return N('add', x, y)


class Exec:
    def __init__(self, func):
        self.f = func
        self.N = Nodes()

    @staticmethod
    def vreg(s):
        m = re.match(r'[vqdsbh](\d+)', s)
        return int(m.group(1))

    def mem(self, st, op):
        """address node of a memory operand, and the writeback (reg, node) for pre/post index"""
        N = self.N
        m = re.match(r'\[(\w+)(?:, (#?-?(?:0x)?[0-9a-f]+|[xw]\d+)(?:, (lsl|sxtw|uxtw) #(\d+))?)?\](!)?$', op)
        assert m, op
        base = st.getx(m.group(1)) if m.group(1) != 'sp' else st.getx('sp')
        a = base
        if m.group(2):
            if m.group(2)[0] in 'xw':
                idx = st.getx(m.group(2))
                if m.group(3) == 'sxtw':
                    idx = N('sxtw', idx)
                if m.group(4):
                    idx = self.shl(idx, int(m.group(4)))
                a = add(N, base, idx)
            else:
                a = add(N, base, N.const(imm(m.group(2)) & M64))
        wb = (m.group(1), a) if m.group(5) else None
        return a, wb

    def shl(self, n, k):
        N = self.N
        if N.defs[n][0] == 'c':
            return N.const((N.defs[n][1] << k) & M64)
        return N('lsl', n, k)

    def load(self, st, a, size, lanes=1):
        """size bytes at a, as 32-bit lanes (size 16/8/4) or one node (8 bytes as x, 2 as h)"""
        N = self.N
        off = sp_off(N, a)
        if off is not None and size in (4, 8, 16):
            out = [st.fr_get(off + 4 * k) for k in range(size // 4)]
            st.events.append(('ld', a, size, 'frame'))
            if lanes:
                return out
            if size == 8:
                d0, d1 = N.defs[out[0]], N.defs[out[1]]
                if d0[0] == 'lo32' and d1[0] == 'hi32' and d0[1] == d1[1]:
                    return d0[1]
                return N('cat64', out[0], out[1])
            return out[0]
        for (sa, ssz, sv, _) in reversed(st.stores):   # (other memory: a store to the very same address node, latest first)
            if sa == a and ssz == size:
                st.events.append(('ld', a, size, 'forwarded'))
                return list(sv) if isinstance(sv, list) else sv
        k = len(st.stores)
        st.events.append(('ld', a, size, k))
        if lanes and size in (4, 8, 16):
            return [N('ld', a, size, i, k) for i in range(size // 4)]
        return N('ld', a, size, 0, k)

    def store(self, st, a, size, vals, kind):
        N = self.N
        off = sp_off(N, a)
        if off is not None:
            if isinstance(vals, list):
                for k, v in enumerate(vals):
                    st.fr_set(off + 4 * k, v)
            else:   # an x register (8) or w (4)
                if size == 8:
                    st.fr_set(off, N('lo32', vals))
                    st.fr_set(off + 4, N('hi32', vals))
                else:
                    st.fr_set(off, N('lo32', vals))
            st.events.append(('st', a, size, 'frame'))
            return
        st.stores.append((a, size, vals, kind))
        st.events.append(('st', a, size, len(st.stores) - 1))

    def step(self, st, i):
        N = self.N
        mn, ops = i.mnemonic, ops_of(i)
        Z = N.const(0)

        def vl(o):    # lanes of a vector operand (arrangement ignored: the lanes are 32-bit everywhere here)
            return st.getv(self.vreg(o))

        def arr(o):
            m = re.search(r'\.(\d+)([bshd])', o)
            return (int(m.group(1)), m.group(2)) if m else None

        def elem(o):
            m = re.match(r'v(\d+)\.s\[(\d)\]$', o)
            return st.getv(int(m.group(1)))[int(m.group(2))] if m else None

        def wr(o, lanes, n):   # write n lanes (2 or 4), the rest zero
            st.setv(self.vreg(o), lanes[:n] + [Z] * (4 - n))

        if mn in ('prfm', 'nop'):
            return None
        if mn in ('fadd', 'fsub', 'fmul', 'fmax', 'fmin', 'frsqrts', 'fcmge') and ops[0].startswith('v'):
            n = arr(ops[0])[0]
            a = vl(ops[1])
            e = elem(ops[2])
            b = [e] * 4 if e is not None else vl(ops[2])
            wr(ops[0], [N(mn, a[k], b[k]) for k in range(4)], n)
            return None
        if mn in ('fadd', 'fsub', 'fmul') and ops[0][0] == 's':   # scalar
            a, b = st.getv(self.vreg(ops[1]))[0], st.getv(self.vreg(ops[2]))[0]
            st.setv(self.vreg(ops[0]), [N(mn, a, b), Z, Z, Z])
            return None
        if mn == 'faddp':
            assert arr(ops[0]) == (2, 's'), i
            a, b = vl(ops[1]), vl(ops[2])
            wr(ops[0], [N('fadd', a[0], a[1]), N('fadd', b[0], b[1])], 2)
            return None
        if mn == 'fcmlt':
            assert ops[2] == '#0.0', i
            n = arr(ops[0])[0]
            a = vl(ops[1])
            wr(ops[0], [N('fcmlt0', a[k]) for k in range(4)], n)
            return None
        if mn == 'frsqrte':
            n = arr(ops[0])[0]
            a = vl(ops[1])
            wr(ops[0], [N('frsqrte', a[k]) for k in range(4)], n)
            return None
        if mn in ('and', 'bic', 'orr') and ops[0].startswith('v'):
            a, b = vl(ops[1]), vl(ops[2])
            n = 4 if arr(ops[0])[0] == 16 else 2
            if mn == 'orr' and ops[1] == ops[2]:
                wr(ops[0], a, n)
            else:
                wr(ops[0], [N(mn, a[k], b[k]) for k in range(4)], n)
            return None
        if mn == 'mov' and ops[0].startswith('v') and ops[1].startswith('v') and '[' not in ops[0]:
            wr(ops[0], vl(ops[1]), 4 if arr(ops[0])[0] == 16 else 2)
            return None
        if mn in ('mov', 'ins') and re.match(r'v\d+\.[sd]\[\d\]$', ops[0]):
            m = re.match(r'v(\d+)\.([sd])\[(\d)\]$', ops[0])
            d, t, k = int(m.group(1)), m.group(2), int(m.group(3))
            lanes = st.getv(d)
            if ops[1] in ('wzr', 'xzr'):
                src = [Z, Z]
            else:
                m2 = re.match(r'v(\d+)\.([sd])\[(\d)\]$', ops[1])
                if m2:
                    s = st.getv(int(m2.group(1)))
                    kk = int(m2.group(3))
                    src = s[2 * kk:2 * kk + 2] if m2.group(2) == 'd' else [s[kk]]
                else:   # from a w / x register
                    xv = st.getx(ops[1])
                    src = [N('lo32', xv), N('hi32', xv)] if ops[1][0] == 'x' else [N('lo32', xv)]
            if t == 'd':
                lanes[2 * k:2 * k + 2] = src[:2]
            else:
                lanes[k] = src[0]
            st.setv(d, lanes)
            return None
        if mn == 'dup':
            n = arr(ops[0])[0]
            e = elem(ops[1])
            if e is None:   # from a register
                e = N('lo32', st.getx(ops[1]))
            wr(ops[0], [e] * 4, n)
            return None
        if mn == 'ext':
            n, t = arr(ops[0])
            k = imm(ops[3])
            a, b = vl(ops[1]), vl(ops[2])
            assert k % 4 == 0, i
            if n == 16:
                cat = a + b
                wr(ops[0], cat[k // 4:k // 4 + 4], 4)
            else:
                cat = a[:2] + b[:2]
                wr(ops[0], cat[k // 4:k // 4 + 2], 2)
            return None
        if mn in ('zip1', 'zip2'):
            assert arr(ops[0]) == (2, 's'), i
            a, b = vl(ops[1]), vl(ops[2])
            h = 0 if mn == 'zip1' else 1
            wr(ops[0], [a[h], b[h]], 2)
            return None
        if mn == 'addv':
            a = vl(ops[1])
            st.setv(self.vreg(ops[0]), [N('addv', *a), Z, Z, Z])
            return None
        if mn == 'movi':
            o = ops[0]
            if o[0] == 'd' or o.endswith('.2d'):
                assert imm(ops[1]) == 0, i
                st.setv(self.vreg(o), [Z] * 4)
            elif o.endswith('.4s') and len(ops) == 3 and ops[2].startswith('msl'):
                v = (imm(ops[1]) << imm(ops[2].split('#')[1])) | ((1 << imm(ops[2].split('#')[1])) - 1)
                st.setv(self.vreg(o), [N.const(v)] * 4)
            else:
                raise Unknown(str(i))
            return None
        if mn == 'fmov':
            if ops[0][0] in 'wx' and ops[1][0] == 's':
                st.setx(ops[0], st.getv(self.vreg(ops[1]))[0], w=True)
            elif ops[0][0] == 's' and ops[1][0] == 'w':
                st.setv(self.vreg(ops[0]), [N('lo32', st.getx(ops[1])), Z, Z, Z])
            elif ops[0][0] == 's' and ops[1].startswith('#'):
                st.setv(self.vreg(ops[0]), [N.const(f32bits(float(ops[1][1:]))), Z, Z, Z])
            else:
                raise Unknown(str(i))
            return None
        if mn == 'fcmp':
            a = st.getv(self.vreg(ops[0]))[0]
            st.nzcv = N('fcmp', a, st.getv(self.vreg(ops[1]))[0]) if ops[1] != '#0.0' else N('fcmp0', a)
            st.wn = True
            return None
        if mn == 'fcsel':
            a, b = st.getv(self.vreg(ops[1]))[0], st.getv(self.vreg(ops[2]))[0]
            st.setv(self.vreg(ops[0]), [N('fcsel', ops[3], st.nzcv, a, b), Z, Z, Z])
            return None
        if mn == 'ld1r':
            m = re.match(r'\{v(\d+)\.(\d)s\}, (\[.*\])$', i.op_str)
            a, _ = self.mem(st, m.group(3))
            v = self.load(st, a, 4)[0]
            n = int(m.group(2))
            st.setv(int(m.group(1)), [v] * n + [Z] * (4 - n))
            return None
        if mn in ('ldr', 'ldur', 'ldrh', 'str', 'stur', 'ldp', 'stp'):
            return self.ldst(st, i, mn, ops)
        # ---- integer
        if mn in ('add', 'sub'):
            a = st.getx(ops[1]) if ops[1] != 'sp' else st.getx('sp')
            if ops[2].startswith('#'):
                b = N.const(imm(ops[2]) & M64)
                if len(ops) > 3:
                    b = N.const((imm(ops[2]) << int(ops[3].split('#')[1])) & M64)
            else:
                b = st.getx(ops[2])
                if len(ops) > 3:
                    m = re.match(r'lsl #(\d+)', ops[3])
                    assert m, i
                    b = self.shl(b, int(m.group(1)))
            if mn == 'sub':
                if N.defs[b][0] == 'c':
                    b = N.const((-N.defs[b][1]) & M64)
                else:
                    st.setx(ops[0], N('sub', a, b), w=ops[0][0] == 'w')
                    return None
            r = add(N, a, b)
            if ops[0][0] == 'w':
                r = N('w32', r) if N.defs[r][0] != 'c' else N.const(N.val(r) & 0xffffffff)
            st.setx(ops[0] if ops[0] != 'sp' else 'sp', r)
            return None
        if mn == 'lsl' and ops[2].startswith('#'):
            st.setx(ops[0], self.shl(st.getx(ops[1]), imm(ops[2])), w=ops[0][0] == 'w')
            return None
        if mn == 'mov' and ops[0][0] in 'wx':
            if ops[1].startswith('#'):
                st.setx(ops[0], N.const(imm(ops[1]) & M64), w=ops[0][0] == 'w')
            else:
                st.setx(ops[0], st.getx(ops[1]), w=ops[0][0] == 'w')
            return None
        if mn in ('adrp', 'adr'):
            st.setx(ops[0], N.const(imm(ops[1])))
            return None
        if mn in ('cmp', 'subs', 'ands', 'cmn', 'adds', 'tst'):
            a = st.getx(ops[1] if mn not in ('cmp', 'cmn', 'tst') else ops[0])
            src = ops[2] if mn not in ('cmp', 'cmn', 'tst') else ops[1]
            b = N.const(imm(src) & M64) if src.startswith('#') else st.getx(src)
            wd = (ops[0][0] == 'w')
            r = N(mn, a, b, wd)
            st.nzcv = N('nzcv', r)
            st.wn = True
            if mn in ('subs', 'ands', 'adds'):
                st.setx(ops[0], N('res', r), w=wd)
            return None
        if mn in ('ubfx', 'ubfiz', 'csel', 'and', 'asr', 'lsr', 'sxtw', 'orr', 'neg', 'madd', 'mul'):
            srcs = [st.getx(o) if re.match(r'[wx]\d+$|[wx]zr$', o) else N.const(imm(o) & M64) if o.startswith('#') else o
                    for o in ops[1:]]
            if mn == 'csel':
                srcs.append(st.nzcv)
            st.setx(ops[0], N(mn, *srcs), w=ops[0][0] == 'w')
            return None
        raise Unknown(str(i))

    def ldst(self, st, i, mn, ops):
        N = self.N
        pair = mn in ('ldp', 'stp')
        regs = ops[:2] if pair else ops[:1]
        memop = ops[2] if pair else ops[1]
        post = None
        if len(ops) > (3 if pair else 2):   # post-index: [xN], #imm
            post = imm(ops[-1])
        a, wb = self.mem(st, memop)
        r0 = regs[0]
        size = {'q': 16, 'd': 8, 's': 4, 'x': 8, 'w': 4, 'h': 2}[r0[0]] if mn != 'ldrh' else 2
        for k, r in enumerate(regs):
            ak = add(N, a, N.const(k * size)) if k else a
            if mn.startswith('ld'):
                if r[0] in 'qds':
                    lanes = self.load(st, ak, size)
                    st.setv(self.vreg(r), lanes + [N.const(0)] * (4 - len(lanes)))
                elif mn == 'ldrh':
                    st.setx(r, N('zx16', self.load(st, ak, 2, lanes=0)), w=True)
                elif r[0] == 'x':
                    lv = self.load(st, ak, 8, lanes=0)
                    if isinstance(lv, list):   # (from the frame: two words)
                        lv = N('cat64', lv[0], lv[1])
                    st.setx(r, lv)
                else:
                    lv = self.load(st, ak, 4, lanes=0)
                    if isinstance(lv, list):
                        lv = lv[0]
                    st.setx(r, lv, w=True)
            else:
                if r[0] in 'qds':
                    lanes = st.getv(self.vreg(r))[:size // 4]
                    self.store(st, ak, size, lanes, r[0])
                elif r[0] in 'xw':
                    self.store(st, ak, size, st.getx(r), r[0])
                else:
                    raise Unknown(str(i))
        if wb:
            st.setx(wb[0], a)
        if post is not None:
            m = re.match(r'\[(\w+)\]$', memop)
            st.setx(m.group(1), add(N, st.getx(m.group(1)), N.const(post & M64)))
        return None

    def run_block(self, st, addr):
        """execute block addr (its terminating branch is not taken: the caller picks the successor)"""
        if addr not in self.f.blocks:
            raise Unknown('%#x: no block starts there' % addr)
        for i in self.f.blocks[addr]:
            if i.mnemonic in ('b', 'br', 'ret', 'retab', 'cbz', 'cbnz', 'tbz', 'tbnz') or i.mnemonic.startswith('b.'):
                if i.mnemonic in ('cbz', 'cbnz'):
                    return ('cb', i.mnemonic, st.getx(ops_of(i)[0]))
                if i.mnemonic.startswith('b.'):
                    return ('bc', i.mnemonic[2:], st.nzcv)
                if i.mnemonic == 'br':
                    return ('br', st.getx(ops_of(i)[0]))
                return ('b',)
            self.step(st, i)
        return None


ALL_NODE_KINDS = {'fadd', 'fsub', 'fmul', 'fmax', 'fmin', 'frsqrts', 'fcmge', 'fcmlt0', 'frsqrte', 'and', 'bic', 'orr', 'addv',
                  'add', 'sub', 'zx32', 'w32', 'zx16', 'lo32', 'hi32', 'cat64', 'sxtw', 'fcmp', 'fcmp0', 'nzcv', 'res'}


def kids(N, n):
    d = N.defs[n]
    k = d[0]
    if k in ALL_NODE_KINDS:
        return [a for a in d[1:]]
    if k in ('ld', 'lsl'):
        return [d[1]]
    if k == 'fcsel':
        return [d[2], d[3], d[4]]
    if k in ('cmp', 'subs', 'ands', 'cmn', 'adds', 'tst'):
        return [d[1], d[2]]
    if k in ('ubfx', 'ubfiz', 'csel', 'asr', 'lsr', 'madd', 'mul', 'neg'):
        return [a for a in d[1:] if isinstance(a, int)]
    return []


def text(N, n, depth=0):
    """a node as text (an array's base pointer names its kind: Canon.leaf)"""
    d = N.defs[n]
    if d[0] == 'c':
        return '%#x' % d[1]
    if d[0] in ('in', 'st'):
        return d[1]
    if depth > 60:
        return '...'
    k = d[0]
    if k == 'ld':
        return 'ld%d[%s]%s%s' % (d[2], text(N, d[1], depth + 1), '.%d' % d[3] if d[2] >= 4 else '', '@%d' % d[4] if d[4] else '')
    if k == 'lsl':
        return '(%s<<%d)' % (text(N, d[1], depth + 1), d[2])
    if k == 'add':
        return '(%s+%s)' % (text(N, d[1], depth + 1), text(N, d[2], depth + 1))
    if k == 'fcsel':
        return 'fcsel.%s(%s, %s, %s)' % (d[1], text(N, d[2], depth + 1), text(N, d[3], depth + 1), text(N, d[4], depth + 1))
    return '%s(%s)' % (k, ', '.join(text(N, a, depth + 1) for a in kids(N, n)))


class Canon:
    """which particle a lane node belongs to"""

    def __init__(self, N):
        self.N = N
        self.leafmemo = {}

    def idx_of(self, n):
        """particle j if n is zx16(ld2[x8 + 2j]) (a record's index load), else None"""
        N = self.N
        d = N.defs[n]
        if d[0] == 'zx32':
            return self.idx_of(d[1])
        if d[0] != 'zx16':
            return None
        ld = N.defs[d[1]]
        if ld[0] != 'ld' or ld[2] != 2:
            return None
        a = N.defs[ld[1]]
        if a == ('in', 'x8'):
            return 0
        if a[0] == 'add' and N.defs[a[1]] == ('in', 'x8') and N.defs[a[2]][0] == 'c':
            return N.defs[a[2]][1] // 2
        if a[0] == 'add' and N.defs[a[2]] == ('in', 'x8') and N.defs[a[1]][0] == 'c':
            return N.defs[a[1]][1] // 2
        return None

    def leaf(self, n):
        """(kind, particle, lane) for a particle's own input lane, ('shared', None, None) for an input of the record as a
        whole, None for an inner node"""
        if n in self.leafmemo:
            return self.leafmemo[n]
        N = self.N
        d = N.defs[n]
        r = None
        j = self.idx_of(n)
        if j is not None:
            r = ('IDX', j, 0)
        elif d[0] == 'ld' and d[2] == 16:
            terms = self.terms(d[1])
            idx = [t for t in terms if N.defs[t][0] == 'lsl']
            if len(idx) == 1:
                j = self.idx_of(N.defs[idx[0]][1])
                rest = sorted(N.defs[t][1] if N.defs[t][0] == 'in' else str(N.defs[t]) for t in terms if t != idx[0])
                if j is not None:
                    kind = {('x11',): 'P', ('x10',): 'Q'}.get(tuple(rest), 'A:' + ','.join(rest))
                    r = (kind, j, d[3])
            if r is None:
                # an array of 16 floats a record: base + x9 + 16 k, lane l -> particle 4 k + l
                base = [t for t in terms if N.defs[t] != ('in', 'x9') and N.defs[t][0] != 'c']
                consts = [N.defs[t][1] for t in terms if N.defs[t][0] == 'c']
                if any(N.defs[t] == ('in', 'x9') for t in terms) and len(base) == 1:
                    off = sum(consts)
                    kind = 'R' if self.is_frame_ptr(base[0], 0x288) else 'F' if self.is_ptr_chain(base[0], 0x228) else \
                        'ARR:' + text(N, base[0])
                    r = (kind, off // 4 + d[3], 0)
        elif d[0] == 'in':
            r = ('shared', None, None)
        self.leafmemo[n] = r
        return r

    def terms(self, a):
        N = self.N
        d = N.defs[a]
        if d[0] == 'add':
            return self.terms(d[1]) + self.terms(d[2])
        return [a]

    def is_frame_ptr(self, n, off):
        """n = the 64-bit word at sp + off (loaded from the frame)"""
        d = self.N.defs[n]
        return d[0] == 'cat64' and self.N.defs[d[1]] == ('in', 'sp+%#x' % off)

    def is_ptr_chain(self, n, off):
        """n = ld8[[sp + off]]"""
        d = self.N.defs[n]
        return d[0] == 'ld' and d[2] == 8 and self.is_frame_ptr(d[1], off)

    def particles(self, n, seen=None):
        """the particles n depends on"""
        seen = {} if seen is None else seen
        if n in seen:
            return seen[n]
        lf = self.leaf(n)
        if lf is not None:
            r = frozenset([lf[1]]) if lf[0] != 'shared' else frozenset()
        else:
            r = frozenset()
            for k in kids(self.N, n):
                r |= self.particles(k, seen)
        seen[n] = r
        return r
