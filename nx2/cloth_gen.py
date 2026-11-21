"""(longshot) HOS_NATIVE_CLOTH's tables, made at build time from the game's image: nothing made from the game is in the source tree.

Two pieces of host/ run on tables read from the routines' instructions, and those tables are the game's dataflow, so the
build makes them from the image the player's own lift wrote (<work>/sa/image/image.bin, the ExeFS patches applied), into
the lifted code's folder (<gen>/cloth/, which host/ includes as "cloth/..."):

  cloth_lastrec_tables.h, cloth_lastrec_code.inc   (host/cloth_lastrec.cpp) a batch kernel's record of 16 particles, its
      stores and its whole exit state, for the capsule collidable's f_81b8c000 and the sphere collidable's f_81c1a240,
      mode 0: per-particle forms (PF), record-level nodes (RL), where each value goes (LOC), the stores (ST), per table its
      ranges (TAB), the record's own branches (CTRL); as tables and as straight-line C++ (a statement a node).
  cloth_pm_tables.h   (host/cloth_matrices.cpp) where Prepare Matrices (f_81cdff40) leaves each value: its unrolled
      block's v registers and its 0xbe0-byte frame, its rest loop's v registers.
  cloth_gen.h   what was made: CLOTH_GEN_LASTREC, CLOTH_GEN_PM (1 or 0) and CLOTH_GEN_WHY.

Checks before a piece is used (each failing one turns that piece off: its hooks decline and the lifted code runs; the
build prints why and goes on):
  - the reader knows every instruction on the paths it follows, the jump tables resolve, and the branches go where the
    model says (an image of another version stops it);
  - the last record: the composition proof. The exit state of a record with contact sets (m0, m1, m2, m3) is the
    header's table, then group 0's for m0 over it, then group 1's, ...: checked node for node (every location the full
    path writes, its value, the stores in order) against the full path's own symbolic run, for every set with one or two
    groups in contact (1,411) and 2,000 random sets of three or four;
  - Prepare Matrices: the block's 16 entries and the rest loop compute the very graph host/cloth_matrices.cpp's kernel
    computes (PM_DEF, OUT_NODE; the block's entries 0..14 with node 51's operands the other way round), and every value
    the block and the rest loop leave is a node of one entry;
  - the made files are the ones the native code was proven exact on offline (their SHA-256 below: a digest says nothing
    of the game, it only names the files; another version of the game, a mod's patch to these routines or another
    capstone that reads them otherwise gives other files, and those were never proven).
The tables are made again only when the image, this script or capstone change (a stamp beside them); unchanged, a
build reads the stamp and the image's digest only.

    python -I nx2/cloth_gen.py --image <image.bin> --out <folder>      make (and check) the files there
    python -I nx2/cloth_gen.py ... --no-prove                           without the composition proof (tests)
"""
import argparse
import contextlib
import hashlib
import json
import os
import random
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
import cloth_sym as S  # noqa: E402

BASE = 0x80000000   # (the image's first byte at 0x80000000: the lift's layout without ASLR, as every guest address here)
SUB = "cloth"       # (<gen>/cloth: a folder of its own, so the lift's fingerprint of <gen> and the game code's header key
#                     (build.py: every <gen>/*.h) do not see these files)
FILES = ("cloth_gen.h", "cloth_lastrec_tables.h", "cloth_lastrec_code.inc", "cloth_pm_tables.h")
STAMP = "cloth_gen.stamp"
# the files the native code was proven exact on (the bodies after each file's first comment): see the module's text
PROVEN = {
    "lastrec": "ebef5e390b5a25e5bfaaef65e73c83539e7f8bfcca99934041d83dd1356e2793",
    "pm": "73b45baa7f5a97e482dcefe230de076a87f373830456d6a08aff460e7939a996",
}
ANY = False   # (--any, offline only: files that are not the proven ones are written too, for a new proof; a build never sets it)

# ==== the batch kernels' last record (f_81b8c000, f_81c1a240, mode 0) ======================================================
LAYOUT = {
    'capsule': dict(head=0x81b8c39c, nextrec=0x81b8c38c, loop_exit=0x81b918b4, groups=(0x81b8c9cc, 0x81b8de00, 0x81b8f240, 0x81b90660),
                    arrays={0x288: 'R', 0x228: 'F'}, lanes=((0x70, 'EPS'), (0x80, 'ONE')), frame=0x310),
    'sphere': dict(head=0x81c1a59c, nextrec=0x81c1a58c, loop_exit=0x81c1f84c, groups=(0x81c1a94c, 0x81c1bcf4, 0x81c1d168, 0x81c1e600),
                   arrays={0x178: 'R', 0x148: 'F'}, lanes=((0x90, 'EPS'),), frame=0x1e0),
}

SPECIAL_POS = {'ld': (1,), 'lsl': (1,), 'fcsel': (2, 3, 4), 'cmp': (1, 2), 'subs': (1, 2), 'ands': (1, 2), 'cmn': (1, 2),
               'adds': (1, 2), 'tst': (1, 2)}


def node_pos(d):
    """the argument positions of node def d that hold node ids"""
    k = d[0]
    if k in ('c', 'in', 'st'):
        return ()
    if k in SPECIAL_POS:
        return SPECIAL_POS[k]
    return tuple(i for i in range(1, len(d)) if isinstance(d[i], int) and not isinstance(d[i], bool))


def reg_key(r):
    return int(r[1:]) if r[1:].isdigit() else 99


class Model:
    """one routine's mode 0 record, symbolically"""

    def __init__(self, name, img):
        self.name = name
        self.f = S.Func(name, img)
        self.L = LAYOUT[name]
        self.E = S.Exec(self.f)
        self.N = self.E.N
        self.normo = {}

    def state(self):
        st = S.State(self.N)
        st.x['sp'] = self.N('in', 'sp')
        return st

    def norm(self, n):
        """n with every load's store count cleared (the value before the record: a load of a particle's slot after a store
        to ANOTHER slot reads the slot as it was, true when the record's 16 indices are distinct and the arrays written
        meet nothing read, which the evaluator and the hook check)"""
        r = self.normo.get(n)
        if r is not None:
            return r
        N = self.N
        d = N.defs[n]
        pos = node_pos(d)
        if not pos:
            r = n
        else:
            a = list(d)
            for i in pos:
                a[i] = self.norm(d[i])
            if a[0] == 'ld':
                a[4] = 0
            r = N(*a)
        self.normo[n] = r
        return r

    def header(self):
        st = self.state()
        term = self.E.run_block(st, self.L['head'])
        return st, term

    def run_group(self, st, g, m):
        """group g's blocks with contact set m (0: its check only) from st; returns the blocks run"""
        f, L = self.f, self.L
        GROUPS = L['groups']
        a = GROUPS[g]
        trail = []
        end = GROUPS[g + 1] if g < 3 else L['nextrec']
        while True:
            trail.append(a)
            if len(trail) > 200:
                raise S.Unknown('group %d set %d: no way to the next group from %#x' % (g, m, GROUPS[g]))
            self.E.run_block(st, a)
            succ = f.bsucc[a]
            last = f.blocks[a][-1]
            if a == GROUPS[g]:
                if m == 0:
                    if succ[1] != end:
                        raise S.Unknown('group %d: its check does not branch to %#x' % (g, end))
                    return trail
                a = succ[0]
                continue
            if last.mnemonic == 'b.hi':
                a = succ[0]
                continue
            if last.mnemonic == 'br':
                a = f.tables[last.address]['targets'][m - 1]
                continue
            if len(succ) == 1:
                if succ[0] == end:
                    return trail
                a = succ[0]
                continue
            raise S.Unknown('unexpected branch at %x' % a)

    def writes(self, st):
        """{location: node} of the locations st wrote since the write sets were cleared, their values now (in a fixed
        order: the node numbering, and so the made files, must not depend on the order a set gives)"""
        out = {}
        for r in sorted(st.wx, key=reg_key):
            if r != 'sp':
                out[r] = st.x[r]
        for r in sorted(st.wv):
            for k in range(4):
                out['v%d.%d' % (r, k)] = st.v[r][k]
        for o in sorted(st.wf):
            out['f%#x' % o] = st.frame[o]
        return out

    def group_table(self, g, m):
        """(writes, stores) of group g with set m, the groups before it taken without a contact"""
        st, term = self.header()
        for k in range(g):
            self.run_group(st, k, 0)
        st.wx, st.wv, st.wf = set(), set(), set()
        n0 = len(st.stores)
        self.run_group(st, g, m)
        return self.writes(st), st.stores[n0:]

    def full(self, ms):
        """the full record with contact sets ms (all zero: the header only): (writes, stores)"""
        st, term = self.header()
        if any(ms):
            for g in range(4):
                self.run_group(st, g, ms[g])
        return self.writes(st), list(st.stores)


def loc_sort(loc):
    if loc[0] == 'x':
        return (0, int(loc[1:]), 0)
    if loc[0] == 'v':
        r, k = loc[1:].split('.')
        return (1, int(r), int(k))
    return (2, int(loc[1:], 16), 0)


def compose(tables, ms):
    """the exit state by the tables: the header's, then each group's (set ms[g]) over it"""
    hw, _ = tables['header']
    w = dict(hw)
    stores = []
    if any(ms):
        for g in range(4):
            gw, gs = tables[(g, ms[g])]
            w.update(gw)
            stores += gs
    return w, stores


def build_tables(M):
    st, term = M.header()
    if not term or term[0] != 'cb':
        raise S.Unknown('the record header does not end in its cbz: %r' % (term,))
    tables = {'header': (M.writes(st), [])}
    for g in range(4):
        for m in range(16):
            tables[(g, m)] = M.group_table(g, m)
    return tables


def prove(M, tables, combos=2000, seed=10):
    """the composition against full paths: every set with at most two groups in contact, and `combos` random others.
    Returns (sets, different)"""
    sets = [(0, 0, 0, 0)]
    for g in range(4):
        for m in range(1, 16):
            ms = [0] * 4
            ms[g] = m
            sets.append(tuple(ms))
    for g1 in range(4):
        for g2 in range(g1 + 1, 4):
            for m1 in range(1, 16):
                for m2 in range(1, 16):
                    ms = [0] * 4
                    ms[g1], ms[g2] = m1, m2
                    sets.append(tuple(ms))
    rnd = random.Random(seed)
    for _ in range(combos):
        k = rnd.choice([3, 4])
        gs = rnd.sample(range(4), k)
        ms = [0] * 4
        for g in gs:
            ms[g] = rnd.randrange(1, 16)
        sets.append(tuple(ms))
    nw = lambda w: {k: M.norm(v) for k, v in w.items()}   # noqa: E731
    ns = lambda s: [(M.norm(a), size, [M.norm(x) for x in v] if isinstance(v, list) else M.norm(v), kind)   # noqa: E731
                    for a, size, v, kind in s]
    bad = 0
    for ms in sets:
        fw, fs = M.full(ms)
        cw, cs = compose(tables, ms)
        if nw(fw) != nw(cw) or ns(fs) != ns(cs):
            bad += 1
    return len(sets), bad


# ---- classification: per-particle forms (PF) and record-level nodes (RL) -------------------------------------------------
PF_OPS = {'fadd', 'fsub', 'fmul', 'fmax', 'fmin', 'frsqrts', 'frsqrte', 'fcmge', 'fcmlt0', 'bic', 'and', 'orr'}
PF_LEAVES = ('P', 'Q', 'R', 'F', 'EPS', 'ONE', 'SH', 'c')


class NotPF(Exception):
    pass


class Classify:
    """PF forms: a lane value of one particle, from PF_OPS over its inputs and shared ones. RL: the rest"""

    def __init__(self, M, forms):
        self.M = M
        self.N = M.N
        self.F = forms
        self.cn = S.Canon(M.N)
        self.pfm = {}
        self.rlm = {}
        self.pf_used = set()   # PF forms used (roots)

    def shared_key(self, n):
        """('frame', off) for an 'in' frame word, ('mem', reg, off) for a 32-bit word of memory at a shared register +
        offset ('abs': an address in the image), or None"""
        N = self.N
        d = N.defs[n]
        if d[0] == 'in' and d[1].startswith('sp+'):
            return ('frame', int(d[1][3:], 16))
        if d[0] == 'ld' and d[2] in (4, 16) and not self.cn.particles(n):
            a = N.defs[d[1]]
            base, off = None, 0
            if a[0] == 'in':
                base = a[1]
            elif a[0] == 'add' and N.defs[a[1]][0] == 'in' and N.defs[a[2]][0] == 'c':
                base, off = N.defs[a[1]][1], N.defs[a[2]][1]
            elif a[0] == 'c':
                base, off = 'abs', a[1]
            if base is not None:
                return ('mem', base, off + 4 * d[3])
        return None

    def pf(self, n, j):
        """the PF form of lane node n as a function of particle j, or NotPF"""
        key = (n, j)
        if key in self.pfm:
            r = self.pfm[key]
            if r is None:
                raise NotPF()
            return r
        try:
            r = self._pf(n, j)
        except NotPF:
            self.pfm[key] = None
            raise
        self.pfm[key] = r
        return r

    def _pf(self, n, j):
        N, F = self.N, self.F
        d = N.defs[n]
        lf = self.cn.leaf(n)
        if lf is not None and lf[0] != 'shared':
            if lf[1] != j:
                raise NotPF()
            if lf[0] in ('P', 'Q'):
                return F(lf[0], lf[2])
            if lf[0] in ('R', 'F'):
                return F(lf[0])
            if lf[0].startswith('ARR:'):   # (the record arrays through their cells: the radii, the frictions)
                for off, nm in self.M.L['arrays'].items():
                    if 'cat64(sp+%#x' % off in lf[0]:
                        return F(nm)
            raise NotPF()   # (IDX: integer)
        if d[0] == 'c':
            return F('c', d[1] & 0xffffffff)
        sk = self.shared_key(n)
        if sk is not None:
            if sk[0] == 'frame':
                for base, nm in self.M.L['lanes']:
                    if base <= sk[1] < base + 16:
                        if (sk[1] - base) // 4 != j % 4:
                            raise NotPF()   # (another lane's constant: not a function of the particle's place)
                        return F(nm)
            return F('SH', sk)
        if d[0] not in PF_OPS:
            raise NotPF()
        return F(d[0], *[self.pf(a, j) for a in d[1:]])

    def rl(self, n):
        """the RL form of node n: a DAG whose leaves are ('PF', form, particle), ('SH', key), ('IN', reg), ('IDX', j),
        constants"""
        r = self.rlm.get(n)
        if r is not None:
            return r
        N, F = self.N, self.F
        d = N.defs[n]
        ps = self.cn.particles(n)
        r = None
        if len(ps) == 1:
            j = next(iter(ps))
            try:
                f = self.pf(n, j)
                self.pf_used.add(f)
                r = F('PF', f, j)
            except NotPF:
                pass
        if r is None:
            lf = self.cn.leaf(n)
            sk = self.shared_key(n) if lf is None or lf[0] == 'shared' else None
            if lf is not None and lf[0] == 'IDX':
                r = F('IDX', lf[1])
            elif d[0] == 'c':
                r = F('c', d[1])
            elif sk is not None:
                r = F('SH', sk)
            elif d[0] == 'in':
                r = F('IN', d[1])
            else:
                pos = node_pos(d)
                if not pos:
                    raise S.Unknown('a leaf the record-level nodes do not know: %s' % (d,))
                a = list(d)
                for i in pos:
                    a[i] = ('#', self.rl(d[i]))
                r = F(*a)
        self.rlm[n] = r
        return r


def classify(M, tables, forms):
    K = Classify(M, forms)
    out = {}
    for key, (w, s) in tables.items():
        ww = {loc: K.rl(M.norm(n)) for loc, n in w.items()}
        ss = []
        for a, size, v, kind in s:
            ss.append((K.rl(M.norm(a)), size, [K.rl(M.norm(x)) for x in v] if isinstance(v, list) else K.rl(M.norm(v)),
                       kind))
        out[key] = (ww, ss)
    return K, out


def pf_closure(F, roots):
    seen = set()
    todo = list(roots)
    while todo:
        f = todo.pop()
        if f in seen:
            continue
        seen.add(f)
        d = F.defs[f]
        if d[0] not in PF_LEAVES:
            todo.extend(d[1:])
    return sorted(seen)


def rl_closure(F, roots):
    """RL nodes under roots (PF, SH, IN, IDX and constant leaves included)"""
    seen = set()
    todo = list(roots)
    while todo:
        f = todo.pop()
        if f in seen:
            continue
        seen.add(f)
        d = F.defs[f]
        if d[0] in ('PF', 'SH', 'IN', 'IDX', 'c'):
            continue
        todo.extend(a[1] for a in d[1:] if isinstance(a, tuple) and a and a[0] == '#')
    return sorted(seen)


def table_roots(w, s):
    return list(w.values()) + [x for a, size, v, kind in s for x in (v if isinstance(v, list) else [v])] + \
        [a for a, size, v, kind in s]


def control(M):
    """the nodes the record's branches test: the header's cbz (any contact), per group its check's cbz (the group has a
    contact) and its dispatch's br target (which set), each read with the groups before it taken without a contact; and
    the 15 targets of each group's table (with the table's base and address)"""
    f, E, L = M.f, M.E, M.L
    st, term = M.header()
    if not term or term[0] != 'cb' or term[1] != 'cbz':
        raise S.Unknown('the record header does not end in its cbz: %r' % (term,))
    hb = [i for i in f.blocks[L['head']] if i.mnemonic == 'cbz'][-1]
    ctrl = [(term[2], 32 if S.ops_of(hb)[0][0] == 'w' else 64)]
    targets = []
    for g in range(4):
        s2 = st.copy()
        for k in range(g):
            M.run_group(s2, k, 0)
        a = L['groups'][g]
        t = E.run_block(s2, a)
        cb = f.blocks[a][-1]
        if not t or t[0] != 'cb' or cb.mnemonic != 'cbz':
            raise S.Unknown('group %d: its check is not a cbz at %#x' % (g, a))
        ctrl.append((t[2], 32 if S.ops_of(cb)[0][0] == 'w' else 64))
        a = f.bsucc[a][0]
        for _ in range(64):
            t = E.run_block(s2, a)
            last = f.blocks[a][-1]
            if t is not None and t[0] == 'br':
                ctrl.append((t[1], 64))
                tb = f.tables[last.address]
                targets.append(list(tb['targets']) + [tb['base'], tb['table']])
                break
            if not (last.mnemonic == 'b.hi' or t is None):
                raise S.Unknown('group %d: an unexpected branch at %#x' % (g, a))
            a = f.bsucc[a][0]
        else:
            raise S.Unknown('group %d: no dispatch' % g)
    return ctrl, targets


PF_CODE = {'P': 0, 'Q': 1, 'R': 2, 'F': 3, 'EPS': 4, 'ONE': 5, 'SH': 6, 'c': 7, 'fadd': 8, 'fsub': 9, 'fmul': 10, 'fmax': 11,
           'fmin': 12, 'frsqrts': 13, 'frsqrte': 14, 'fcmge': 15, 'fcmlt0': 16, 'bic': 17, 'and': 18, 'orr': 19}
PF_FLOAT_OPS = ('fadd', 'fsub', 'fmul', 'fmax', 'fmin', 'frsqrts', 'frsqrte', 'bic')
RL_CODE = {'PF': 0, 'IDX': 1, 'IN': 2, 'SH': 3, 'c': 4, 'lsl': 5, 'add': 6, 'zx32': 7, 'w32': 7, 'zx16': 8, 'cat64': 9,
           'ld': 10, 'addv': 11, 'orr': 12, 'and': 13, 'fadd': 14, 'fsub': 15, 'fmul': 16, 'lo32': 17, 'hi32': 18}


def reg_no(r):
    return 31 if r == 'sp' else int(r[1:])


def dest_of(loc):
    if loc[0] == 'x':
        return int(loc[1:])
    if loc[0] == 'v':
        r, k = loc[1:].split('.')
        return 32 + 4 * int(r) + int(k)
    off = int(loc[1:], 16)
    if off % 4 or off >= 0x400:
        raise S.Unknown('a frame word the tables cannot place: %s' % loc)
    return 256 + off // 4


def check(cond, what):
    if not cond:
        raise S.Unknown(what)


class Emit:
    def __init__(self, M, tables, forms):
        self.M = M
        self.F = F = forms
        self.K, self.cl = classify(M, tables, forms)
        self.ctrl, self.targets = control(M)
        self.ctrl_rl = [(self.K.rl(M.norm(n)), bits) for n, bits in self.ctrl]
        cl = self.cl
        # PF: phase 0 = what the header's table, the checks' tables and the control use; phase 1 the rest
        roots0, roots1 = set(), set()
        for key, (w, s) in cl.items():
            tgt = roots0 if key == 'header' or key[1] == 0 else roots1
            for f in rl_closure(F, table_roots(w, s)):
                if F.defs[f][0] == 'PF':
                    tgt.add(F.defs[f][1])
        for f, _ in self.ctrl_rl:
            for x in rl_closure(F, [f]):
                if F.defs[x][0] == 'PF':
                    roots0.add(F.defs[x][1])
        c0 = pf_closure(F, roots0)
        c1 = [f for f in pf_closure(F, roots0 | roots1) if f not in set(c0)]
        self.pf = c0 + c1
        self.npf0 = len(c0)
        self.pfi = {f: i for i, f in enumerate(self.pf)}
        # types: a node a float operation reads (or makes) is checked as a float; the others are masks or integers
        self.flt = set()
        for f in self.pf:
            d = F.defs[f]
            if d[0] in PF_FLOAT_OPS:
                self.flt.add(f)
                self.flt.update(d[1:2] if d[0] == 'bic' else d[1:])
            elif d[0] in ('fcmge', 'fcmlt0'):
                self.flt.update(a for a in d[1:] if F.defs[a][0] != 'c')
        for f in self.pf:   # (a mask op on a float node, or a float op on a mask: not handled)
            d = F.defs[f]
            if d[0] in ('and', 'orr'):
                check(not any(a in self.flt for a in d[1:]), 'a mask operation on a float: %r' % (d,))
            if d[0] == 'bic':
                check(d[2] not in self.flt and F.defs[d[2]][0] in ('fcmge', 'fcmlt0', 'and', 'orr'), 'a bic of a float: %r' % (d,))
        for f in self.flt:
            d = F.defs[f]
            check(d[0] != 'c' or (d[1] & 0x7f800000) not in (0,) or d[1] & 0x7fffffff == 0,
                  'a subnormal constant a float operation reads (only FCMGE flushes it here): %r' % (d,))
        for f in self.pf:
            for a in (F.defs[f][1:] if F.defs[f][0] not in PF_LEAVES else ()):
                check(self.pfi[a] < self.pfi[f], 'PF order')
        self.sh, self.shi = [], {}
        for f in self.pf:
            d = F.defs[f]
            if d[0] == 'SH':
                self.sh_index(d[1])

    def sh_index(self, key):
        if key not in self.shi:
            self.shi[key] = len(self.sh)
            self.sh.append(key)
        return self.shi[key]

    def pf_rows(self):
        F = self.F
        rows = []
        for f in self.pf:
            d = F.defs[f]
            op = PF_CODE[d[0]]
            chk = 1 if f in self.flt else 0
            a = b = k = 0
            if d[0] in ('P', 'Q'):
                k = d[1]
            elif d[0] == 'SH':
                k = self.sh_index(d[1])
            elif d[0] == 'c':
                k = d[1] & 0xffffffff
            elif d[0] not in PF_LEAVES:
                a = self.pfi[d[1]]
                b = self.pfi[d[2]] if len(d) > 2 else 0
            rows.append((op, chk, a, b, k))
        return rows

    def rl_range(self, rl, roots):
        """the RL nodes under roots appended to rl: (index of each form, phase-1 groups read)"""
        F = self.F
        nodes = rl_closure(F, roots)
        lo = len(rl)
        idx = {f: lo + i for i, f in enumerate(nodes)}
        groups = 0
        for f in nodes:
            d = F.defs[f]
            if d[0] not in RL_CODE:
                raise S.Unknown('a record-level operation the evaluator does not have: %r' % (d[0],))
            row = [RL_CODE[d[0]], 0, 0, 0, 0, 0, 0]   # op, k, a, b, c, d, aux
            kids = [a[1] for a in d[1:] if isinstance(a, tuple) and a and a[0] == '#']
            for i, x in enumerate(kids):
                check(idx[x] < idx[f], 'RL order')
                row[2 + i] = idx[x]
            if d[0] == 'PF':
                row[2], row[1] = self.pfi[d[1]], d[2]
                if self.pfi[d[1]] >= self.npf0:
                    groups |= 1 << (d[2] // 4)
            elif d[0] == 'IDX':
                row[1] = d[1]
            elif d[0] == 'IN':
                row[1] = reg_no(d[1])
            elif d[0] == 'SH':
                row[6] = self.sh_index(d[1])
            elif d[0] == 'c':
                row[6] = d[1] & 0xffffffffffffffff
            elif d[0] == 'lsl':
                row[1] = d[2]
            elif d[0] == 'ld':
                row[1], row[6] = d[2], d[3]
                check(d[2] in (2, 4, 8, 16), 'a load of %r bytes' % (d[2],))
            rl.append(row)
        return idx, groups

    def rl_tables(self):
        """the RL nodes (one array), the locations and stores, per table its ranges and the groups whose phase-1 PF values
        it reads; the control's node indices and each group's dispatch range (its br target's nodes, evaluated only when
        its check finds a contact: with none, its index is -1 and the table load reads past the table)"""
        F = self.F
        rl, loc, st, tab = [], [], [], []
        keys = ['header'] + [(g, m) for g in range(4) for m in range(16)]
        ctrl = [None] * 9
        # (a location a case writes and the header does not keeps the value of the last record that wrote it, which need
        # not be the call's last record: every record writes those, flagged 2; frame words only (the sphere's case 15))
        hdr = set(self.cl['header'][0])
        self.sticky = sorted({lc for key, (w, s) in self.cl.items() if key != 'header' for lc in w if lc not in hdr},
                             key=loc_sort)
        check(all(lc[0] == 'f' for lc in self.sticky), 'a register only some records write: %s' % self.sticky)
        for key in keys:
            w, s = self.cl[key]
            extra = [self.ctrl_rl[k][0] for k in (0, 1, 3, 5, 7)] if key == 'header' else []
            lo = len(rl)
            idx, groups = self.rl_range(rl, table_roots(w, s) + extra)
            if key == 'header':
                for k in (0, 1, 3, 5, 7):
                    ctrl[k] = idx[self.ctrl_rl[k][0]]
            l0 = len(loc)
            for lc in sorted(w, key=loc_sort):
                f = w[lc]
                d = F.defs[f]
                sticky = 2 if lc not in hdr else 0
                if d[0] == 'PF':
                    loc.append((dest_of(lc), self.pfi[d[1]], 1 | sticky, d[2]))
                    if self.pfi[d[1]] >= self.npf0:
                        groups |= 1 << (d[2] // 4)
                else:
                    loc.append((dest_of(lc), idx[f], sticky, 0))
            s0 = len(st)
            for a, size, v, kind in s:
                check(size == 16 and isinstance(v, list) and len(v) == 4, 'a store of %r bytes' % (size,))
                st.append((idx[a],) + tuple(idx[x] for x in v))
            tab.append((lo, len(rl), l0, len(loc), s0, len(st), groups))
        disp = []
        for g in range(4):
            lo = len(rl)
            idx, groups = self.rl_range(rl, [self.ctrl_rl[2 + 2 * g][0]])
            check(not groups, 'a dispatch reading phase-1 values')
            ctrl[2 + 2 * g] = idx[self.ctrl_rl[2 + 2 * g][0]]
            disp.append((lo, len(rl)))
        self.ctrl_idx, self.disp = ctrl, disp
        return rl, loc, st, tab

    def header_text(self, sym):
        F = self.F
        rows = self.pf_rows()
        rl, loc, st, tab = self.rl_tables()
        ctrl = self.ctrl_idx
        check(len(rl) < 65536 and len(loc) < 65536, 'tables too large')
        p = 'LR_%s' % sym.upper()
        out = ['/* f_%s mode 0, one record of 16 particles: host/cloth_lastrec.h says what the tables are. */' % sym, '']
        out.append('static const ClothLrSh %s_SH[%d] = {' % (p, len(self.sh)))
        for key in self.sh:
            if key[0] == 'frame':
                check(key[1] + 4 <= self.M.L['frame'], 'a shared word past the frame')
                out.append('    {31, %#x},' % key[1])
            elif key[1] == 'abs':
                out.append('    {32, %#x},' % key[2])
            else:
                out.append('    {%d, %#x},' % (reg_no(key[1]), key[2]))
        out.append('};')
        out.append('static const ClothLrLoc %s_LOC[%d] = {' % (p, len(loc)))
        out += ['    {%d, %d, %d, %d},' % r for r in loc]
        out.append('};')
        out.append('static const ClothLrTab %s_TAB[65] = {   /* the header, then group g with set m at 1 + 16 g + m */' % p)
        out += ['    {%d, %d, %d, %d, %d, %d, %d},' % r for r in tab]
        out.append('};')
        out.append('static const ClothLrCtrl %s_CTRL = {' % p)
        out.append('    {%s},' % ', '.join('%d' % i for i in ctrl))
        out.append('    {%s},' % ', '.join('%d' % b for _, b in self.ctrl_rl))
        out.append('    {%s},' % ', '.join('{%s}' % ', '.join('%#xull' % t for t in ts[:15]) for ts in self.targets))
        out.append('    {%s},' % ', '.join('%#xull' % ts[15] for ts in self.targets))
        out.append('    {%s},' % ', '.join('%#xull' % ts[16] for ts in self.targets))
        out.append('    {%s},' % ', '.join('{%d, %d}' % d for d in self.disp))
        out.append('};')
        lanes = dict((nm, off) for off, nm in self.M.L['lanes'])
        for f in self.pf:
            d = F.defs[f]
            check(d[0] not in ('EPS', 'ONE') or d[0] in lanes, 'a vector constant the layout does not name')
        out.append('const ClothLrProg cloth_lr_%s = {NULL, %d, %d, %s_SH, %d, NULL, %s_LOC, NULL, %s_TAB, &%s_CTRL, '
                   '{%#x, %#x}, %#x, %d};' % (sym, len(rows), self.npf0, p, len(self.sh), p, p, p,
                                             lanes.get('EPS', 0), lanes.get('ONE', 0), self.M.L['frame'], len(rl)))
        self.stats = dict(pf=len(rows), pf0=self.npf0, sh=len(self.sh), rl=len(rl), loc=len(loc), st=len(st))
        self.data = (rows, rl, loc, st, tab)
        return '\n'.join(out) + '\n'

    def code_text(self, sym):
        """the same tables as straight-line C++ (a statement a node, no dispatch)"""
        rows, rl, loc, st, tab = self.data
        lanes = dict((nm, off) for off, nm in self.M.L['lanes'])
        PFN = {v: k for k, v in PF_CODE.items()}
        RLN = {}
        for k, v in RL_CODE.items():
            RLN.setdefault(v, k)
        o = ['/* f_%s */' % sym, 'template <class O> struct LrGen_%s {' % sym, '    using V = typename O::V;']
        for ph, (lo, hi) in enumerate(((0, self.npf0), (self.npf0, len(rows)))):
            o.append('    static void pf%d(O &oref, LrX &x, unsigned groups) {' % ph)
            o.append('        O o = oref;   /* (the checks in registers, not through the reference) */')
            o.append('        for (int g = 0; g < 4; g++) {')
            o.append('            if (!(groups >> g & 1)) continue;')
            used = set()
            for i in range(lo, hi):
                op, chk, a, b, k = rows[i]
                if PFN[op] not in PF_LEAVES:
                    used.update([a] if PFN[op] in ('frsqrte', 'fcmlt0') else [a, b])
            for i in sorted(u for u in used if u < lo):
                o.append('            const V n%d = O::load((const uint8_t *)x.tv[%d][g]);' % (i, i))
            for nm, base in (('P', 'x.pos'), ('Q', 'x.prev')):
                if any(PFN[rows[i][0]] == nm for i in range(lo, hi)):
                    o.append('            V %s0 = O::load(%s + 16 * (size_t)x.idx[4 * g]), %s1 = O::load(%s + 16 * (size_t)x.idx[4 * g + 1]),'
                             % (nm, base, nm, base))
                    o.append('              %s2 = O::load(%s + 16 * (size_t)x.idx[4 * g + 2]), %s3 = O::load(%s + 16 * (size_t)x.idx[4 * g + 3]);'
                             % (nm, base, nm, base))
                    o.append('            O::transpose(%s0, %s1, %s2, %s3);' % (nm, nm, nm, nm))
            for i in range(lo, hi):
                op, chk, a, b, k = rows[i]
                n = PFN[op]
                e = {'P': 'P%d' % k, 'Q': 'Q%d' % k, 'R': 'O::load(x.rad + 16 * g)', 'F': 'O::load(x.fric + 16 * g)',
                     'EPS': 'O::load(x.frame + %#x)' % lanes.get('EPS', 0), 'ONE': 'O::load(x.frame + %#x)' % lanes.get('ONE', 0),
                     'SH': 'O::set1(x.sh[%d])' % k, 'c': 'O::set1(%#xu)' % k,
                     'fadd': 'O::add(n%d, n%d)' % (a, b), 'fsub': 'O::sub(n%d, n%d)' % (a, b), 'fmul': 'O::mul(n%d, n%d)' % (a, b),
                     'fmax': 'O::fmax(n%d, n%d)' % (a, b), 'fmin': 'O::fmin(n%d, n%d)' % (a, b),
                     'frsqrts': 'o.rsqrts(n%d, n%d)' % (a, b), 'frsqrte': 'o.rsqrte(n%d)' % a,
                     'fcmge': 'O::cmpge(n%d, n%d, x.fz)' % (a, b), 'fcmlt0': 'O::cmplt0(n%d, x.fz)' % a,
                     'bic': 'O::bic(n%d, n%d)' % (a, b), 'and': 'O::band(n%d, n%d)' % (a, b), 'orr': 'O::bor(n%d, n%d)' % (a, b)}[n]
                o.append('            const V n%d = %s;' % (i, e))
                if chk:
                    o.append('            o.%s(n%d);' % ('read' if n in PF_LEAVES else 'check', i))
                o.append('            O::put(x.tv[%d][g], n%d);' % (i, i))
            o.append('        }')
            o.append('        oref = o;')
            o.append('    }')
        ranges = [(t_[0], t_[1]) for t_ in tab] + list(self.disp)
        o.append('    static bool rl(int t, LrX &x) {   /* the 65 tables, then the four dispatches at 65 + g */')
        o.append('        uint64_t *r = x.rl;')
        o.append('        switch (t) {')
        for ti, (lo, hi) in enumerate(ranges):
            o.append('        case %d:' % ti)
            for i in range(lo, hi):
                op, k, a, b, c, d, aux = rl[i]
                n = 'zx32' if op == 7 else RLN[op]
                if n == 'ld':
                    o.append('            if (!lr_ld(x, r[%d] + %d, %d, r[%d])) return false;' % (
                        a, 4 * aux if k == 16 else 0, 4 if k == 16 else k, i))
                    continue
                e = {'PF': 'x.tv[%d][%d][%d]' % (a, k >> 2, k & 3), 'IDX': 'x.idx[%d]' % k, 'IN': 'x.x[%d]' % k,
                     'SH': 'x.sh[%d]' % aux, 'c': '%#xull' % aux, 'lsl': 'r[%d] << %d' % (a, k), 'add': 'r[%d] + r[%d]' % (a, b),
                     'zx32': 'r[%d] & 0xffffffffu' % a, 'zx16': 'r[%d] & 0xffffu' % a, 'lo32': 'r[%d] & 0xffffffffu' % a,
                     'hi32': 'r[%d] >> 32' % a, 'cat64': '(r[%d] & 0xffffffffu) | r[%d] << 32' % (a, b),
                     'addv': '(r[%d] + r[%d] + r[%d] + r[%d]) & 0xffffffffu' % (a, b, c, d), 'orr': 'r[%d] | r[%d]' % (a, b),
                     'and': 'r[%d] & r[%d]' % (a, b), 'fadd': 'lr_f(0, r[%d], r[%d], x.smn)' % (a, b),
                     'fsub': 'lr_f(1, r[%d], r[%d], x.smn)' % (a, b), 'fmul': 'lr_f(2, r[%d], r[%d], x.smn)' % (a, b)}[n]
                o.append('            r[%d] = %s;' % (i, e))
            o.append('            return true;')
        o.append('        }')
        o.append('        return true;')
        o.append('    }')
        o.append('    static bool st(int t, LrX &x, LrStores &s) {')
        o.append('        const uint64_t *r = x.rl;')
        o.append('        switch (t) {')
        for ti, t_ in enumerate(tab):
            if t_[4] == t_[5]:
                continue
            o.append('        case %d:' % ti)
            for si in range(t_[4], t_[5]):
                o.append('            if (!s.add(x, r[%d], r[%d], r[%d], r[%d], r[%d])) return false;' % st[si])
            o.append('            return true;')
        o.append('        }')
        o.append('        return true;')
        o.append('    }')
        o.append('    static void loc(int t, LrX &x, ClothLr *rr, int regs) {')
        o.append('        const uint64_t *r = x.rl;')
        o.append('        (void)r;')
        o.append('        switch (t) {')
        for ti, t_ in enumerate(tab):
            o.append('        case %d:' % ti)
            for sticky in (1, 0):
                ents = [loc[li] for li in range(t_[2], t_[3]) if bool(loc[li][2] & 2) == bool(sticky)]
                lines = []
                for dest, src, pf, j in ents:
                    v = 'x.tv[%d][%d][%d]' % (src, j >> 2, j & 3) if pf & 1 else 'r[%d]' % src
                    if dest < 31:
                        lines.append('rr->xo[%d] = %s;' % (dest, v))
                    elif dest < 256:
                        q = dest - 32
                        lines.append('rr->vo[%d][%d] = (uint32_t)%s;' % (q >> 2, q & 3, v))
                    else:
                        lines.append('lr_put32(x.wframe + %#x, (uint32_t)%s);' % (4 * (dest - 256), v))
                xs = sorted({e[0] for e in ents if e[0] < 31})
                vs = sorted({(e[0] - 32) >> 2 for e in ents if 32 <= e[0] < 256})
                if xs:
                    lines.append('rr->xset |= %#xu;' % sum(1 << q for q in xs))
                if vs:
                    lines.append('rr->vset |= %#xu;' % sum(1 << q for q in vs))
                if not lines:
                    continue
                if sticky:
                    o += ['            ' + ln for ln in lines]
                else:
                    o.append('            if (regs) {')
                    o += ['                ' + ln for ln in lines]
                    o.append('            }')
            o.append('            return;')
        o.append('        }')
        o.append('    }')
        o.append('};')
        return '\n'.join(o) + '\n'


def lastrec(img):
    """the two routines' tables and code (header text, code text, stats), in one interning of forms (capsule, then sphere)"""
    forms = S.Nodes()
    texts, codes, stats = [], [], {}
    for nm in ('capsule', 'sphere'):
        M = Model(nm, img)
        em = Emit(M, build_tables(M), forms)
        sym = '%x' % S.FUNCS[nm][0]
        texts.append(em.header_text(sym))
        codes.append(em.code_text(sym))
        stats[nm] = em.stats
    return '\n'.join(texts), '\n'.join(codes), stats


def prove_one(img, name, combos=2000):
    M = Model(name, img)   # (a model of its own: the emitted files' numbering is that of a fresh one)
    return prove(M, build_tables(M), combos)


# ==== Prepare Matrices (f_81cdff40) ========================================================================================
PM_BLOCK = (0x81cdff80, 0x81ce18fc)   # the unrolled block of 16 entries (its b.ne excluded)
PM_REST = (0x81ce1920, 0x81ce1a04)    # the rest loop, an entry an iteration (its b.ne excluded)
PM_FRAME = 0xbe0


def pm_run(img, lo, hi, N, entry_of, rest):
    """execute [lo, hi) of f_81cdff40: (v registers at the end, the frame, the stores, the v registers written, the integer
    state). Knows only the instructions the two loops use; anything else stops it"""
    V = {9: N('M', 0)} if not rest else {}
    X = {'x0': ('x0', 0), 'x3': ('x3', 0), 'x5': ('x5', 0), 'x2': ('x2', 0), 'x9': ('x9', 0)}
    if not rest:
        X['x8'] = ('blk', 0)
    Sf, stores, written = {}, [], set()
    q = lambda s: int(s[1:])   # noqa: E731

    def mem(op):
        m = re.match(r'\[(\w+)(?:, #(-?0x[0-9a-f]+|-?\d+))?\](!)?$', op.strip())
        check(m, op)
        return m.group(1), int(m.group(2), 0) if m.group(2) else 0

    for i in img.disasm(lo, (hi - lo) // 4):
        mn, ops = i.mnemonic, [o.strip() for o in re.split(r',\s*(?![^\[]*\])', i.op_str)]
        if mn in ('prfm', 'nop'):
            continue
        if mn == 'fmul':
            m = re.match(r'v(\d+)\.s\[(\d)\]$', ops[2])
            check(ops[0].endswith('.4s') and ops[1].endswith('.4s') and m, str(i))
            d, a, b, lane = int(ops[0][1:-3]), int(ops[1][1:-3]), int(m.group(1)), int(m.group(2))
            V[d] = N('mul', V[a], V[b], lane)
            written.add(d)
            continue
        if mn == 'fadd':
            check(all(o.endswith('.4s') for o in ops), str(i))
            d, a, b = (int(o[1:-3]) for o in ops)
            V[d] = N('add', V[a], V[b])
            written.add(d)
            continue
        if mn == 'mov' and ops[0].endswith('.16b'):
            d, a = int(ops[0][1:-4]), int(ops[1][1:-4])
            V[d] = V[a]
            written.add(d)
            continue
        if mn == 'mov':
            X[ops[0]] = X[ops[1]]
            continue
        if mn == 'add':
            if len(ops) == 4:
                check(ops[3] == 'lsl #6' and ops[1] == 'x1', str(i))
                X[ops[0]] = ('bone', X[ops[2].replace('w', 'x')])
            elif ops[2].startswith('#'):
                b, o = X[ops[1]]
                X[ops[0]] = (b, o + int(ops[2][1:], 0))
            else:   # x10 = x5 + x8, x11 = x3 + x8 (the block's offset)
                check(X[ops[2]] == ('blk', 0) and X[ops[1]][1] == 0, str(i))
                X[ops[0]] = (X[ops[1]][0] + '+blk', 0)
            continue
        if mn == 'ldrh':
            base, off = mem(ops[1])
            if len(ops) == 3:   # ldrh w10, [x2], #2 (post-index)
                check(ops[2] == '#2' and X[base] == ('x2', 0), str(i))
                X[ops[0].replace('w', 'x')] = ('idx', 'r')
                continue
            check(X[base][0] == 'x2' and off % 2 == 0, str(i))
            X[ops[0].replace('w', 'x')] = ('idx', (X[base][1] + off) // 2)
            continue
        if mn in ('ldr', 'str', 'ldp', 'stp'):
            regs = [ops[0]] if mn in ('ldr', 'str') else ops[:2]
            base, off = mem(ops[-1])
            check(all(r.startswith('q') for r in regs), str(i))
            for k, r in enumerate(regs):
                o = off + 16 * k
                if base == 'sp':
                    if mn.startswith('st'):
                        Sf[o] = V[q(r)]
                    else:
                        V[q(r)] = Sf[o]
                        written.add(q(r))
                    continue
                b = X[base]
                if mn.startswith('st'):
                    check(b[0] in ('x5+blk', 'x5'), str(i))
                    stores.append((b[0], b[1] + o, V[q(r)]))
                    continue
                if b[0] == 'x0':
                    V[q(r)] = N('M', (b[1] + o) // 16)
                elif b[0] in ('x3+blk', 'x9'):
                    e, j = entry_of(b, o)
                    V[q(r)] = N('in', e, j)
                elif b[0] == 'bone':
                    V[q(r)] = N('B', b[1][1], o // 16)
                else:
                    raise S.Unknown('a load from %r at %#x' % (b, i.address))
                written.add(q(r))
            continue
        if mn in ('cmp', 'subs'):
            continue
        raise S.Unknown('%s %s at %#x' % (mn, i.op_str, i.address))
    return V, Sf, stores, written, X


def pm_canon(N, n):
    """a node's key with the add operands' order and the entry left out"""
    d = N.defs[n]
    if d[0] in ('in', 'B'):
        return (d[0], d[2])
    if d[0] == 'M':
        return d
    if d[0] == 'mul':
        return ('mul', pm_canon(N, d[1]), pm_canon(N, d[2]), d[3])
    return ('add',) + tuple(sorted((pm_canon(N, d[1]), pm_canon(N, d[2])), key=repr))


def pm_entries(N, n, acc):
    d = N.defs[n]
    if d[0] in ('in', 'B'):
        acc.add(d[1])
    elif d[0] in ('mul', 'add'):
        pm_entries(N, d[1], acc), pm_entries(N, d[2], acc)
    return acc


def kernel_pm_def(host):
    """host/cloth_matrices.cpp's PM_DEF (nodes 12..53: {0 mul / 1 add, a, b, lane}), OUT_NODE and SWAPPED: the graph its kernel
    computes, which the image's routine must compute"""
    t = open(os.path.join(host, "cloth_matrices.cpp"), encoding="utf-8").read()
    m = re.search(r'PM_DEF\[NODES\]\[4\] = \{(.*?)\n\};', t, re.S)
    rows = [tuple(int(x) for x in r.split(',')) if r.strip() else () for r in re.findall(r'\{([^{}]*)\}', m.group(1))]
    out = tuple(int(x) for x in re.search(r'OUT_NODE\[4\] = \{([^}]*)\}', t).group(1).split(','))
    sw = int(re.search(r'SWAPPED = (\d+)', t).group(1))
    return rows, out, sw


def pm(img, host):
    """f_81cdff40's exit tables (the text of cloth_pm_tables.h's body), after checking the routine against the kernel"""
    N = S.Nodes()
    Vr, Sr, st_r, wr, Xr = pm_run(img, PM_REST[0], PM_REST[1], N, lambda b, o: ('r', (b[1] + o + 0x40) // 16), True)
    check(not Sr and len(st_r) == 4, 'the rest loop: not four column stores')
    rest_out = {o // 16: n for _, o, n in st_r}
    check(sorted(rest_out) == [0, 1, 2, 3], 'the rest loop: its stores are not the four columns')
    keys, defs = [], []

    def add_key(k, d):
        if k not in keys:
            keys.append(k)
            defs.append(d)
    for kind in ('in', 'B', 'M'):
        for j in range(4):
            add_key((kind, j), (kind, j))
    rid = {}

    def walk_rest(n):
        d = N.defs[n]
        if d[0] in ('mul', 'add'):
            walk_rest(d[1]), walk_rest(d[2])
            kd = (d[0], keys.index(pm_canon(N, d[1])), keys.index(pm_canon(N, d[2]))) + ((d[3],) if d[0] == 'mul' else ())
            add_key(pm_canon(N, n), kd)
        rid[n] = keys.index(pm_canon(N, n))
    for j in range(4):
        walk_rest(rest_out[j])
    outs_id = [keys.index(pm_canon(N, rest_out[j])) for j in range(4)]
    # the kernel's graph: the rest loop's must be it, node for node (operand order and lanes included)
    kdef, kout, kswap = kernel_pm_def(host)
    mine = [()] * 12 + [(0 if d[0] == 'mul' else 1, d[1], d[2], d[3] if d[0] == 'mul' else 0) for d in defs[12:]]
    check([tuple(d) for d in defs[:12]] == [(k, j) for k in ('in', 'B', 'M') for j in range(4)], 'the inputs')
    check(len(mine) == len(kdef) and mine == [tuple(r) for r in kdef], 'the rest loop does not compute host/cloth_matrices.cpp\'s PM_DEF')
    check(tuple(outs_id) == kout, 'the outputs are not OUT_NODE')
    Vb, Sb, st_b, wb, Xb = pm_run(img, PM_BLOCK[0], PM_BLOCK[1], N, lambda b, o: ((b[1] + o) // 64, ((b[1] + o) % 64) // 16), False)
    outs = {}
    for b, o, n in st_b:
        outs[(o // 64, (o % 64) // 16)] = n
    check(sorted(outs) == [(e, j) for e in range(16) for j in range(4)], 'the block: not 16 entries of four columns')
    swaps, ent = {}, {}

    def walk_blk(n, e):
        d = N.defs[n]
        if d[0] == 'M':
            return
        check(pm_entries(N, n, set()) == {e}, 'the block: a value of two entries')
        k = pm_canon(N, n)
        check(k in keys, 'entry %d: a node the rest loop does not have' % e)
        i = keys.index(k)
        ent.setdefault(n, set()).add((e, i))
        if d[0] in ('mul', 'add'):
            walk_blk(d[1], e), walk_blk(d[2], e)
            a, b = keys.index(pm_canon(N, d[1])), keys.index(pm_canon(N, d[2]))
            if d[0] == 'add' and (a, b) != defs[i][1:3]:
                check((b, a) == defs[i][1:3], 'entry %d: an add of other operands' % e)
                swaps.setdefault(e, set()).add(i)
            elif d[0] == 'mul':
                check((a, b, d[3]) == defs[i][1:4], 'entry %d: a product of other operands' % e)
    for e in range(16):
        for j in range(4):
            check(keys.index(pm_canon(N, outs[(e, j)])) == outs_id[j], 'entry %d column %d: not the rest loop\'s value' % (e, j))
            walk_blk(outs[(e, j)], e)
    check(swaps == {e: {kswap} for e in range(15)}, 'the block\'s adds with their operands the other way round are not node '
          '%d of entries 0..14 (the kernel\'s SWAPPED): %r' % (kswap, swaps))
    check(9 not in wb, 'the block writes v9 (M0, read once before it)')

    def where(n):
        if N.defs[n][0] == 'M':
            return (16, N.defs[n][1])
        w = ent.get(n)
        return sorted(w)[0] if w and len(w) == 1 else None
    regs = {r: where(Vb[r]) for r in sorted(Vb) if r not in range(8, 16)}
    stack = {o: where(n) for o, n in sorted(Sb.items())}
    check(all(w is not None for w in list(regs.values()) + list(stack.values())), 'a value the block leaves that is no node of one entry')
    check(stack and min(stack) >= 0 and max(stack) + 16 <= PM_FRAME and all(o % 16 == 0 for o in stack), 'the block\'s frame')
    rregs = {r: ((16, N.defs[Vr[r]][1]) if N.defs[Vr[r]][0] == 'M' else (0, rid[Vr[r]])) for r in sorted(wr)}
    return pm_text(regs, stack, rregs)


def wrap(items, end, width=124, indent='    '):
    """items comma-separated in lines of at most `width` characters (the last item followed by `end`)"""
    lines, cur = [], indent
    for k, it in enumerate(items):
        piece = it + (',' if k + 1 < len(items) else end)
        if cur != indent and len(cur) + 1 + len(piece) > width:
            lines.append(cur.rstrip())
            cur = indent
        cur += ('' if cur == indent else ' ') + piece
    lines.append(cur)
    return lines


def pm_text(regs, stack, rregs):
    code = lambda w: '{%d, %d}' % w if w is not None else '{255, 255}'   # noqa: E731
    out = ['const uint8_t PM_BLOCK_REG[32][2] = {']
    out += wrap([code(regs.get(r)) for r in range(32)], '};')
    out.append('/* the block\'s frame: {offset from its sp, entry, node} */')
    out.append('const uint16_t PM_BLOCK_STACK[%d][3] = {' % len(stack))
    items = ['{%#x, %d, %d}' % ((o,) + w) for o, w in sorted(stack.items())]
    for k in range(0, len(items), 8):
        out.append('    ' + ', '.join(items[k:k + 8]) + ',')
    out.append('};')
    out.append('/* where the rest loop leaves each value: {0, node} of its last entry, {16, column} M\'s */')
    out.append('const uint8_t PM_REST_REG[32][2] = {')
    out += wrap([code(rregs.get(r)) for r in range(32)], '};')
    return '\n'.join(out) + '\n'


# ==== the files ============================================================================================================
HEAD = "/* (longshot) made at build time by nx2/cloth_gen.py from the game's image (%s): not in the source tree. %s */\n"
LASTREC_DESC = "The tables host/cloth_lastrec.h describes"
CODE_DESC = "The tables of cloth_lastrec_tables.h as straight-line code (a statement a node, no dispatch), included by cloth_lastrec.cpp"
PM_DESC = ("Where Prepare Matrices' block leaves each value: {entry 0..15, node}, entry 16: M's column; {255, 255}: the "
           "register not written (host/cloth_matrices.cpp)")


def body_digest(text):
    return hashlib.sha256(text.encode()).hexdigest()


def make(img, host, out, image_name, do_prove=True, say=print):
    """write the four files into out; returns (lastrec on, pm on, why)"""
    t0 = time.time()
    why = []
    lr = pmt = None
    try:
        tables, code, stats = lastrec(img)
        d = body_digest(tables + code)
        if d != PROVEN["lastrec"] and not ANY:
            raise S.Unknown('the made tables are not the ones proven exact (sha256 %s..., proven %s...)' % (d[:12], PROVEN["lastrec"][:12]))
        lr = (tables, code)
        say("cloth_gen: the batch kernels' last record: capsule %s, sphere %s (%.1fs)" % (
            ", ".join("%s %d" % kv for kv in stats['capsule'].items()), ", ".join("%s %d" % kv for kv in stats['sphere'].items()),
            time.time() - t0))
    except Exception as e:   # (whatever stops the reader: that piece is not made, the build goes on)
        why.append("the last records' tables (f_81b8c000, f_81c1a240): %s" % (e or type(e).__name__))
    if lr and do_prove:
        t1 = time.time()
        res = prove_both(img, out)
        bad = [nm for nm, (n, b) in res.items() if b]
        say("cloth_gen: the composition proof: %s (%.1fs)" % ("; ".join("%s %d sets, %s" % (nm, n, "%d DIFFERENT" % b if b else "all equal")
                                                                    for nm, (n, b) in res.items()), time.time() - t1))
        if bad:
            why.append("the last records' tables: the composition proof failed for %s" % ", ".join(bad))
            lr = None
    try:
        t1 = time.time()
        pmt = pm(img, host)
        d = body_digest(pmt)
        if d != PROVEN["pm"] and not ANY:
            raise S.Unknown('the made tables are not the ones proven exact (sha256 %s..., proven %s...)' % (d[:12], PROVEN["pm"][:12]))
        say("cloth_gen: Prepare Matrices: the routine computes the kernel's graph; its exit tables made (%.1fs)" % (time.time() - t1))
    except Exception as e:   # (whatever stops the reader: that piece is not made, the build goes on)
        why.append("Prepare Matrices' tables (f_81cdff40): %s" % (e or type(e).__name__))
        pmt = None
    write_files(out, image_name, lr, pmt, why)
    return bool(lr), bool(pmt), why


def write_files(out, image_name, lr, pmt, why):
    os.makedirs(out, exist_ok=True)
    w = "; ".join(why)
    files = {
        "cloth_gen.h": HEAD % (image_name, "What was made: a piece that is 0 runs lifted (its hooks decline).") +
        "#define CLOTH_GEN_LASTREC %d\n#define CLOTH_GEN_PM %d\n#define CLOTH_GEN_WHY \"%s\"\n" % (
            bool(lr), bool(pmt), w.replace("\\", "\\\\").replace('"', "'")),
        "cloth_lastrec_tables.h": HEAD % (image_name, LASTREC_DESC + ".") + (lr[0] if lr else "/* (not made: %s) */\n" % w),
        "cloth_lastrec_code.inc": HEAD % (image_name, CODE_DESC + ".") + (lr[1] if lr else "/* (not made) */\n"),
        "cloth_pm_tables.h": HEAD % (image_name, PM_DESC + ".") + (pmt if pmt else "/* (not made) */\n"),
    }
    for name, text in files.items():
        p = os.path.join(out, name)
        try:
            with open(p, encoding="utf-8", newline="") as f:
                if f.read() == text:
                    continue   # (unchanged: its time stays, nothing that includes it is compiled again)
        except OSError:
            pass
        with open(p + ".tmp", "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        os.replace(p + ".tmp", p)


def prove_both(img_or_path, out):
    """the composition proof for the capsule and the sphere, each in a process of its own (half the time)"""
    path = img_or_path if isinstance(img_or_path, str) else getattr(img_or_path, "path", None)
    if path:
        procs = {nm: subprocess.Popen([sys.executable, "-I", os.path.abspath(__file__), "--image", path, "--prove-one", nm],
                                      stdout=subprocess.PIPE, text=True) for nm in ('capsule', 'sphere')}
        res = {}
        for nm, p in procs.items():
            o, _ = p.communicate()
            m = re.search(r'proof (\d+) (\d+)', o or '')
            res[nm] = (int(m.group(1)), int(m.group(2))) if p.returncode == 0 and m else (0, 1)
        return res
    return {nm: prove_one(img_or_path, nm) for nm in ('capsule', 'sphere')}


def load_image(path):
    """the image and its base (image.json beside it, when there is one)"""
    base = BASE
    meta = os.path.join(os.path.dirname(path), "image.json")
    if os.path.exists(meta):
        with open(meta, encoding="utf-8") as f:
            head = f.read(200)
        m = re.search(r'"base":\s*(\d+)', head)
        if m:
            base = int(m.group(1))
    with open(path, "rb") as f:
        data = f.read()
    img = S.Image(data, base)
    img.path = path
    return img


def stamp_key(image_path, host):
    h = hashlib.sha256()
    for f in (os.path.abspath(__file__), os.path.join(HERE, "cloth_sym.py"), os.path.join(host, "cloth_matrices.cpp")):
        with open(f, "rb") as fh:
            h.update(fh.read())
    h.update(("capstone %s python %d.%d\n" % (getattr(S.capstone, "__version__", "none"), sys.version_info[0], sys.version_info[1])).encode())
    with open(image_path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 22), b""):
            h.update(chunk)
    return h.hexdigest()


def build_step(gen, image_path, host, say=print):
    """(nx2/build.py) the files into <gen>/cloth: made again when the image, this script or capstone changed, else kept"""
    out = os.path.join(gen, SUB)
    t0 = time.time()
    if not image_path or not os.path.exists(image_path):
        write_files(out, "none", None, None, ["no image (%s)" % (image_path or "none")])
        say("cloth_gen: no game image: HOS_NATIVE_CLOTH's last records and Prepare Matrices run lifted")
        return out
    key = stamp_key(image_path, host)
    st = os.path.join(out, STAMP)
    try:
        with open(st, encoding="utf-8") as f:
            old = json.load(f)
    except (OSError, ValueError):
        old = {}
    if old.get("key") == key and all(os.path.exists(os.path.join(out, f)) for f in FILES):
        say("cloth_gen: the tables as made before (%s; %.1fs)" % (old.get("what", "?"), time.time() - t0))
        return out
    with contextlib.suppress(OSError):
        os.remove(st)
    try:
        lr, pmt, why = make(load_image(image_path), host, out, os.path.basename(image_path), True, say)
    except Exception as e:   # (the image unreadable, a folder not writable ...: the pieces run lifted, the build goes on)
        lr, pmt, why = False, False, ["%s: %s" % (type(e).__name__, e)]
        write_files(out, os.path.basename(image_path), None, None, why)
    what = "last records %s, Prepare Matrices %s" % ("on" if lr else "OFF", "on" if pmt else "OFF")
    for w in why:
        say("cloth_gen: WARNING: %s: that piece runs lifted" % w)
    with open(st, "w", encoding="utf-8") as f:
        json.dump({"key": key, "what": what, "why": why}, f)
    say("cloth_gen: %s (%.1fs)" % (what, time.time() - t0))
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--image", required=True)
    p.add_argument("--out")
    p.add_argument("--host", default=os.path.join(HERE, "..", "host"))
    p.add_argument("--no-prove", action="store_true")
    p.add_argument("--prove-one", choices=("capsule", "sphere"), help=argparse.SUPPRESS)
    p.add_argument("--digests", action="store_true", help="print the made files' digests (for PROVEN)")
    p.add_argument("--any", action="store_true", help="write files that are not the proven ones too (offline, for a new proof)")
    a = p.parse_args()
    global ANY
    ANY = a.any
    img = load_image(a.image)
    if a.prove_one:
        n, bad = prove_one(img, a.prove_one)
        print("proof %d %d" % (n, bad))
        return 0
    if a.digests:
        tables, code, _ = lastrec(img)
        print("lastrec %s\npm %s" % (body_digest(tables + code), body_digest(pm(img, a.host))))
        return 0
    lr, pmt, why = make(img, a.host, a.out, os.path.basename(a.image), not a.no_prove)
    for w in why:
        print("cloth_gen: WARNING: %s" % w)
    return 0 if lr and pmt else 1


if __name__ == "__main__":
    sys.exit(main())
