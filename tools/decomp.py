"""65816 -> readable C decompiler for Top Gear 3000.

Unlike tools/recomp.py (cycle-exact, one block of bookkeeping per instruction),
this produces C meant to be read and edited:
  * registers are C variables (A, AL, X, Y), flags are only computed when some
    later instruction actually reads them, and compare+branch pairs become
    ordinary conditions (`if (X != 0)`);
  * register shuffling is folded into expressions (`ram16(0x0010) <<= 1;`);
  * WRAM, ROM tables and hardware registers are accessed by address or name
    (port/names.txt adds names for routines and variables);
  * branches are rebuilt into if / if-else / do-while / for(;;) where the
    control flow allows it; the rest stays as goto.
Timing is approximate: each basic block charges a static cycle estimate
(`cyc(n)`), and interrupts are taken between blocks. Correctness is checked
per call by the verifier (HOOKS=verify RD=1): every call runs the original
65816 code and this C from the same machine state and compares the results.

usage: python3 tools/decomp.py ROM out/entries.json out/stats.json out/entry_dd.txt port/names.txt port/src out/dyn*.txt
"""
import sys, os, json, collections
sys.path.insert(0, os.path.dirname(__file__))
from recomp import T, SIZE, rom_off, Gen, load_io, IO, BRANCH_COND, \
    IMP, IMM_M, IMM_X, IMM8, DP, DPX, DPY, DPI, DPIL, DPIX, DPIY, DPILY, ABS, ABSX, ABSY, \
    ABSL, ABSLX, ABSI, ABSIX, ABSIL, REL, RELL, SR, SRIY, BLK, ACC

# ------------------------------------------------------------------ hardware register names
IOREG = {
 0x2100:'INIDISP',0x2101:'OBSEL',0x2102:'OAMADDL',0x2103:'OAMADDH',0x2104:'OAMDATA',0x2105:'BGMODE',0x2106:'MOSAIC',
 0x2107:'BG1SC',0x2108:'BG2SC',0x2109:'BG3SC',0x210A:'BG4SC',0x210B:'BG12NBA',0x210C:'BG34NBA',0x210D:'BG1HOFS',
 0x210E:'BG1VOFS',0x210F:'BG2HOFS',0x2110:'BG2VOFS',0x2111:'BG3HOFS',0x2112:'BG3VOFS',0x2113:'BG4HOFS',0x2114:'BG4VOFS',
 0x2115:'VMAIN',0x2116:'VMADDL',0x2117:'VMADDH',0x2118:'VMDATAL',0x2119:'VMDATAH',0x211A:'M7SEL',0x211B:'M7A',
 0x211C:'M7B',0x211D:'M7C',0x211E:'M7D',0x211F:'M7X',0x2120:'M7Y',0x2121:'CGADD',0x2122:'CGDATA',0x2123:'W12SEL',
 0x2124:'W34SEL',0x2125:'WOBJSEL',0x2126:'WH0',0x2127:'WH1',0x2128:'WH2',0x2129:'WH3',0x212A:'WBGLOG',0x212B:'WOBJLOG',
 0x212C:'TM',0x212D:'TS',0x212E:'TMW',0x212F:'TSW',0x2130:'CGWSEL',0x2131:'CGADSUB',0x2132:'COLDATA',0x2133:'SETINI',
 0x2134:'MPYL',0x2135:'MPYM',0x2136:'MPYH',0x2137:'SLHV',0x2138:'RDOAM',0x2139:'RDVRAML',0x213A:'RDVRAMH',
 0x213B:'RDCGRAM',0x213C:'OPHCT',0x213D:'OPVCT',0x213E:'STAT77',0x213F:'STAT78',0x2140:'APUIO0',0x2141:'APUIO1',
 0x2142:'APUIO2',0x2143:'APUIO3',0x2180:'WMDATA',0x2181:'WMADDL',0x2182:'WMADDM',0x2183:'WMADDH',
 0x4016:'JOYSER0',0x4017:'JOYSER1',0x4200:'NMITIMEN',0x4201:'WRIO',0x4202:'WRMPYA',0x4203:'WRMPYB',0x4204:'WRDIVL',
 0x4205:'WRDIVH',0x4206:'WRDIVB',0x4207:'HTIMEL',0x4208:'HTIMEH',0x4209:'VTIMEL',0x420A:'VTIMEH',0x420B:'MDMAEN',
 0x420C:'HDMAEN',0x420D:'MEMSEL',0x4210:'RDNMI',0x4211:'TIMEUP',0x4212:'HVBJOY',0x4213:'RDIO',0x4214:'RDDIVL',
 0x4215:'RDDIVH',0x4216:'RDMPYL',0x4217:'RDMPYH',0x4218:'JOY1L',0x4219:'JOY1H',0x421A:'JOY2L',0x421B:'JOY2H',
 0x421C:'JOY3L',0x421D:'JOY3H',0x421E:'JOY4L',0x421F:'JOY4H'}
for ch in range(8):
    for k, n in enumerate(['DMAP', 'BBAD', 'A1TL', 'A1TH', 'A1B', 'DASL', 'DASH', 'DASB', 'A2AL', 'A2AH', 'NLTR']):
        IOREG[0x4300 + ch * 16 + k] = f'{n}{ch}'

def io_name(off):
    if off in IOREG: return IOREG[off]
    return f'0x{off:04X}'

# ------------------------------------------------------------------ expressions
class E:
    """k: c const | r register | m memory read | b binary | u unary | x raw call
       w: 8, 16, 24 or 1 (boolean)"""
    __slots__ = ('k', 'a', 'w')
    def __init__(s, k, a, w): s.k, s.a, s.w = k, a, w
    def __repr__(s): return f'E({s.k},{s.a},{s.w})'

def C_(v, w=16): return E('c', (v & ((1 << w) - 1) if w > 1 else (1 if v else 0),), w)
def R(n, w=None):
    if w is None: w = {'A': 16, 'AL': 8, 'AH': 8, 'X': 16, 'Y': 16, 'D': 16, 'DB': 8, 'S': 16}.get(n, 1)
    return E('r', (n,), w)

# memory reference: space ram (index expr into 128K WRAM), dp (offset expr, relative to C.d),
# stk (offset relative to S), rom (24-bit addr expr, read only), bus (24-bit addr expr, side effects)
def MEM(space, addr, w): return E('m', (space, addr), w)
def B(op, x, y, w=None):
    if w is None: w = 1 if op in ('==', '!=', '<', '>=', '<=', '>', '&&', '||') else max(x.w, y.w)
    # constant folding / simplification
    if x.k == 'c' and y.k == 'c' and op in ('+', '-', '&', '|', '^', '<<', '>>'):
        v = {'+': x.a[0] + y.a[0], '-': x.a[0] - y.a[0], '&': x.a[0] & y.a[0], '|': x.a[0] | y.a[0],
             '^': x.a[0] ^ y.a[0], '<<': x.a[0] << y.a[0], '>>': x.a[0] >> y.a[0]}[op]
        return C_(v, w)
    if x.k == 'c' and y.k == 'c' and op in ('==', '!=', '<', '>=', '<=', '>'):
        a_, b_ = x.a[0], y.a[0]
        return C_({'==': a_ == b_, '!=': a_ != b_, '<': a_ < b_, '>=': a_ >= b_, '<=': a_ <= b_, '>': a_ > b_}[op], 1)
    if y.k == 'c' and y.a[0] == 0 and op in ('+', '-', '|', '^', '<<', '>>'): return x
    if op in ('+', '-') and y.k == 'c' and x.k == 'b' and x.a[0] in ('+', '-') and x.a[2].k == 'c' and x.w == w:
        v = (x.a[2].a[0] if x.a[0] == '+' else -x.a[2].a[0]) + (y.a[0] if op == '+' else -y.a[0])
        if v == 0: return x.a[1]
        return B('+' if v > 0 else '-', x.a[1], C_(abs(v), max(x.a[2].w, 8)), w)
    if x.k == 'c' and x.a[0] == 0 and op in ('+', '|', '^'): return y
    if op == '&&':
        if x.k == 'c': return y if x.a[0] else C_(0, 1)
        if y.k == 'c': return x if y.a[0] else C_(0, 1)
    if op == '||':
        if x.k == 'c': return C_(1, 1) if x.a[0] else y
        if y.k == 'c': return C_(1, 1) if y.a[0] else x
    return E('b', (op, x, y), w)
def U(op, x, w=None):
    if w is None: w = 1 if op in ('!', 'neg?') else x.w
    if op == '!':
        if x.k == 'c': return C_(0 if x.a[0] else 1, 1)
        if x.k == 'u' and x.a[0] == '!': return x.a[1]
        if x.k == 'b' and x.a[0] in NEG: return E('b', (NEG[x.a[0]], x.a[1], x.a[2]), 1)
        if x.k == 'b' and x.a[0] == '&&': return B('||', U('!', x.a[1]), U('!', x.a[2]))
        if x.k == 'b' and x.a[0] == '||': return B('&&', U('!', x.a[1]), U('!', x.a[2]))
        if x.k == 'u' and x.a[0] == 'neg?': return E('u', ('pos?', x.a[1]), 1)
        if x.k == 'u' and x.a[0] == 'pos?': return E('u', ('neg?', x.a[1]), 1)
    if x.k == 'c':
        v = x.a[0]
        if op == '~': return C_(~v, w)
        if op == 'lo8': return C_(v & 0xFF, 8)
        if op == 'hi8': return C_(v >> 8, 8)
        if op == 'neg?': return C_(1 if v & (1 << (x.w - 1)) else 0, 1)
        if op == 'pos?': return C_(0 if v & (1 << (x.w - 1)) else 1, 1)
        if op == 'bool': return C_(1 if v else 0, 1)
        if op == 'trunc': return C_(v, w)
    if op == 'lo8' and x.w == 8: return x
    if op == 'bool' and x.w == 1: return x
    return E('u', (op, x), w)
NEG = {'==': '!=', '!=': '==', '<': '>=', '>=': '<', '<=': '>', '>': '<='}

def raw(text, w=16, regs=(), mem=False, vol=False):
    """opaque C expression; regs = registers it reads"""
    return E('x', (text, frozenset(regs), mem, vol), w)

def walk(e):
    yield e
    if e.k in ('b',):
        yield from walk(e.a[1]); yield from walk(e.a[2])
    elif e.k == 'u': yield from walk(e.a[1])
    elif e.k == 'm': yield from walk(e.a[1])

REGUNITS = {'A': ('AL', 'AH'), 'AL': ('AL',), 'AH': ('AH',), 'X': ('X',), 'Y': ('Y',),
            'fN': ('fN',), 'fZ': ('fZ',), 'fC': ('fC',), 'fV': ('fV',), 'D': ('D',), 'DB': ('DB',), 'S': ('S',)}

def e_regs(e):
    s = set()
    for n in walk(e):
        if n.k == 'r': s.update(REGUNITS[n.a[0]])
        elif n.k == 'm' and n.a[0] == 'dp': s.add('D')
        elif n.k == 'm' and n.a[0] == 'stk': s.add('S')
        elif n.k == 'x': s.update(u for r in n.a[1] for u in REGUNITS[r])
    return s

def e_mem(e):
    """list of (space, const_index_or_None, width); and volatile flag"""
    ms, vol = [], False
    for n in walk(e):
        if n.k == 'm':
            sp, ad = n.a
            if sp == 'bus': vol = True
            ms.append((sp, ad.a[0] if ad.k == 'c' else None, n.w // 8))
        elif n.k == 'x':
            if n.a[2]: ms.append(('?', None, 2))
            if n.a[3]: vol = True
    return ms, vol

def e_size(e): return sum(1 for _ in walk(e))

def subst(e, reg, val, avail=None):
    """replace register reg (A/AL/AH/X/Y/flag) in e by val; returns (new, count).
       avail: units of reg still holding the value (others were overwritten since)"""
    if avail is None: avail = set(REGUNITS[reg])
    cnt = [0]
    def go(n):
        if n.k == 'r':
            nm = n.a[0]
            if nm == reg and set(REGUNITS[nm]) <= avail:
                cnt[0] += 1
                if val.w > n.w and n.w in (8, 16) and not (val.k == 'c'): return U('trunc', val, n.w)
                if val.k == 'c' and val.w > n.w and n.w in (8, 16): return C_(val.a[0], n.w)
                return val
            if reg == 'A' and nm == 'AL' and 'AL' in avail: cnt[0] += 1; return U('lo8', val, 8)
            if reg == 'A' and nm == 'AH' and 'AH' in avail: cnt[0] += 1; return U('hi8', val, 8)
            return n
        if n.k == 'b':
            x, y = go(n.a[1]), go(n.a[2])
            return B(n.a[0], x, y, n.w)
        if n.k == 'u': return U(n.a[0], go(n.a[1]), n.w)
        if n.k == 'm': return E('m', (n.a[0], go(n.a[1])), n.w)
        return n
    r = go(e)
    return r, cnt[0]

def count_uses(e, reg, units=None):
    c = 0
    if units is None: units = set(REGUNITS[reg])
    for n in walk(e):
        if n.k == 'r' and set(REGUNITS[n.a[0]]) & units: c += 1
        elif n.k == 'x' and any(set(REGUNITS[r]) & units for r in n.a[1]): c += 100   # opaque use
        elif n.k == 'm' and n.a[0] == 'dp' and reg == 'D': c += 100
    return c

# ------------------------------------------------------------------ printing expressions
BOUNDED_OPS = ('&', '|', '^', '>>')
def bounded(e):
    if e.k in ('c', 'r', 'm', 'x'): return True
    if e.k == 'b': return e.a[0] in BOUNDED_OPS and bounded(e.a[1]) and bounded(e.a[2]) or e.w == 1
    if e.k == 'u': return e.a[0] in ('lo8', 'hi8', 'bool', '!', 'neg?', 'pos?', 'trunc')
    return False

class Names:
    def __init__(self): self.ram, self.func, self.ram_w = {}, {}, {}
    def load(self, path):
        if not os.path.exists(path): return
        for line in open(path):
            p = line.split('#')[0].split()
            if len(p) < 3: continue
            if p[0] == 'func': self.func[int(p[1], 16)] = p[2]
            elif p[0] == 'ram':
                self.ram[int(p[1], 16)] = p[2]; self.ram_w[int(p[1], 16)] = int(p[3]) if len(p) > 3 else 0

NAMES = Names()

def hx(v, w):
    if w <= 8: return f'0x{v:02X}'
    if w <= 16: return f'0x{v:04X}'
    return f'0x{v:06X}'

def P(e, ctx=''):
    """print expression; ctx: 'cmp' if result must be truncated to its width"""
    k = e.k
    if k == 'c':
        v = e.a[0]
        if e.w == 1: return '1' if v else '0'
        return str(v) if v < 10 else hx(v, e.w)
    if k == 'r':
        n = e.a[0]
        return {'fN': 'N_FLAG', 'fZ': 'Z_FLAG', 'fC': 'C_FLAG', 'fV': 'V_FLAG', 'T': 't', 'U': 'u', 'S': 'SP'}.get(n, n)
    if k == 'x': return e.a[0]
    if k == 'm':
        sp, ad = e.a
        sz = e.w
        if sp == 'ram':
            if ad.k == 'c' and ad.a[0] in NAMES.ram and NAMES.ram_w.get(ad.a[0], sz) in (0, sz):
                return NAMES.ram[ad.a[0]]
            return f'ram{sz}({P_addr(ad, 16 if ad.k != "c" or ad.a[0] < 0x10000 else 24)})'
        if sp == 'dp': return f'dp{sz}({P_addr(ad, 8)})'
        if sp == 'stk': return f'stk{sz}({P_addr(ad, 8)})'
        if sp == 'rom': return f'rom{sz}({P_addr(ad, 24)})'
        if sp == 'bus':
            if ad.k == 'c' and (ad.a[0] & 0xFFFF) in IOREG and not (ad.a[0] >> 16) & 0x40:
                return f'rd{sz}({io_name(ad.a[0] & 0xFFFF)})'
            return f'rd{sz}({P_addr(ad, 24)})'
    if k == 'u':
        op, x = e.a
        if op == '~':
            s = f'~{Pa(x)}'
            return f'(u{e.w})({s})' if ctx == 'cmp' and e.w in (8, 16) else s
        if op == '!': return f'!{Pa(x, "cmp")}'
        if op == 'lo8': return f'(u8){Pa(x)}'
        if op == 'hi8': return f'(u8)({P(x, "cmp")} >> 8)' if not bounded(x) else f'({P(x)} >> 8)'
        if op == 'bool': return P(x)
        if op == 'trunc': return f'(u{e.w})({P(x)})' if not bounded(x) or x.w > e.w else P(x)
        if op in ('neg?', 'pos?'):
            inner = x.a[1] if x.k == 'u' and x.a[0] == 'trunc' else x
            return f'(s{x.w}){Pa(inner)} {"<" if op == "neg?" else ">="} 0'
        raise ValueError(op)
    if k == 'b':
        op, x, y = e.a
        if op in ('==', '!=', '<', '>=', '<=', '>'):
            return f'{Pa(x, "cmp")} {op} {Pa(y, "cmp")}'
        if op in ('&&', '||'):
            return f'{Pa(x)} {op} {Pa(y)}'
        if op == '>>':
            return f'{Pa(x, "cmp")} >> {Pa(y)}'
        def opnd(c):
            # a narrow result that may have overflowed its width must be truncated before
            # it takes part in a wider calculation (C would keep the carried-out bits)
            if c.w in (8, 16) and e.w > c.w and not bounded(c): return f'(u{c.w})({P(c)})'
            return Pa(c)
        s = f'{opnd(x)} {op} {opnd(y)}'
        if ctx == 'cmp' and not bounded(e) and e.w in (8, 16): return f'(u{e.w})({s})'
        return s
    raise ValueError(k)

def Pa(e, ctx=''):
    if e.k == 'u' and e.a[0] == 'bool': return Pa(e.a[1], ctx)
    s = P(e, ctx)
    if e.k in ('b',) or (e.k == 'u' and e.a[0] in ('neg?', 'pos?', '~') and not s.startswith('(u')) or (e.k == 'u' and e.a[0] == 'trunc' and not s.startswith('(u')):
        if not (s.startswith('(') and s.endswith(')') and balanced(s[1:-1])): return f'({s})'
    return s

def balanced(s):
    d = 0
    for ch in s:
        if ch == '(': d += 1
        elif ch == ')':
            d -= 1
            if d < 0: return False
    return d == 0

def P_addr(ad, w):
    if ad.k == 'c': return hx(ad.a[0], w if ad.a[0] < (1 << w) else 24)
    return P(ad)

# ------------------------------------------------------------------ statements
class St:
    """kind: set (dst, e) | store (mem E, e) | op (text, uses, kills, clob, barrier, writes_mem)
             | expr (e)  -- evaluate for side effects
       terminators: br (cond, t, f) | goto (t) | switch (e, cases[(val,t)], default_text) | ret (text) | bail (pc) | tail (text)"""
    __slots__ = ('kind', 'a', 'pc', 'cy')
    def __init__(s, kind, *a, pc=None): s.kind, s.a, s.pc, s.cy = kind, list(a), pc, 0

ALL_REGS = {'AL', 'AH', 'X', 'Y', 'fN', 'fZ', 'fC', 'fV'}
FLAGS = ('fN', 'fZ', 'fC', 'fV')

def st_uses(s):
    k = s.kind
    if k == 'set': return e_regs(s.a[1])
    if k == 'store': return e_regs(s.a[0]) | e_regs(s.a[1])
    if k == 'expr': return e_regs(s.a[0])
    if k == 'op': return set(s.a[1])
    if k == 'br': return e_regs(s.a[0])
    if k == 'switch': return e_regs(s.a[0])
    if k in ('ret', 'bail', 'tail'): return set(ALL_REGS)
    return set()

def st_kills(s):
    if s.kind == 'set': return set(REGUNITS[s.a[0]])
    if s.kind == 'op': return set(s.a[2])
    return set()

def st_clobbers(s):
    """registers that may change"""
    if s.kind == 'op' and s.a[3]: return set(ALL_REGS) | {'D', 'DB', 'S'}
    if s.kind == 'op': return set(s.a[2]) | set(s.a[6] if len(s.a) > 6 else ())
    if s.kind == 'set': return set(REGUNITS[s.a[0]])
    return set()

def st_writes_mem(s):
    """None (no), 'any', or list of (space, idx, size)"""
    if s.kind == 'store':
        m = s.a[0]; sp, ad = m.a
        return [(sp, ad.a[0] if ad.k == 'c' else None, m.w // 8)]
    if s.kind == 'op' and (s.a[3] or s.a[5]): return 'any'
    if s.kind == 'expr':
        _, vol = e_mem(s.a[0])
        return 'any' if vol else None
    return None

def may_alias(w, rds):
    if w is None: return False
    if w == 'any': return bool(rds)
    for (sp, i, n) in w:
        for (sp2, i2, n2) in rds:
            if sp == 'ram' and sp2 == 'ram' and i is not None and i2 is not None:
                if i + n <= i2 or i2 + n2 <= i: continue
                return True
            if sp2 == 'rom': continue
            return True
    return False

def st_exprs(s):
    k = s.kind
    if k in ('set',): return [s.a[1]]
    if k == 'store': return [s.a[0], s.a[1]]
    if k in ('expr', 'br', 'switch'): return [s.a[0]]
    return []

def st_replace(s, reg, val):
    """substitute reg in s's expressions; returns count"""
    n = 0
    k = s.kind
    if k == 'set': s.a[1], c = subst(s.a[1], reg, val); n += c
    elif k == 'store':
        m = s.a[0]
        ad, c1 = subst(m.a[1], reg, val); s.a[0] = E('m', (m.a[0], ad), m.w)
        s.a[1], c2 = subst(s.a[1], reg, val); n += c1 + c2
    elif k in ('expr', 'br', 'switch'): s.a[0], c = subst(s.a[0], reg, val); n += c
    return n

def st_count(s, reg):
    if s.kind == 'op': return 100 if set(REGUNITS[reg]) & set(s.a[1]) else 0
    if s.kind in ('ret', 'bail', 'tail'): return 100
    return sum(count_uses(e, reg) for e in st_exprs(s))

# push/pull statements: ('push', e, w) and ('pull', dst, w)
_old_uses, _old_kills, _old_clob, _old_wm, _old_exprs, _old_replace, _old_count = st_uses, st_kills, st_clobbers, st_writes_mem, st_exprs, st_replace, st_count
def st_uses(s):
    if s.kind == 'push': return e_regs(s.a[0]) | {'S'}
    if s.kind == 'pull': return {'S'}
    return _old_uses(s)
def st_kills(s):
    if s.kind == 'pull': return set(REGUNITS.get(s.a[0], ()))
    return _old_kills(s)
def st_clobbers(s):
    if s.kind == 'push': return {'S'}
    if s.kind == 'pull': return set(REGUNITS.get(s.a[0], ())) | {'S'}
    return _old_clob(s)
def st_writes_mem(s):
    if s.kind == 'push': return [('stack', None, s.a[1] // 8)]
    return _old_wm(s)
def st_exprs(s):
    if s.kind == 'push': return [s.a[0]]
    return _old_exprs(s)
def st_replace(s, reg, val):
    if s.kind == 'push': s.a[0], c = subst(s.a[0], reg, val); return c
    return _old_replace(s, reg, val)
def st_count(s, reg):
    if s.kind == 'push': return count_uses(s.a[0], reg)
    if s.kind == 'pull': return 0
    return _old_count(s, reg)
REGUNITS['T'] = ('T',)
REGUNITS['U'] = ('U',)
REGUNITS['PB'] = ('PB',)

def may_alias2(w, rds):
    if w is None: return False
    if w == 'any': return bool(rds)
    for (sp, i, n) in w:
        for (sp2, i2, n2) in rds:
            if sp2 == 'rom': continue
            if sp == 'stack':
                if sp2 == 'stk' or sp2 == '?' or sp2 == 'dp': return True
                if sp2 == 'ram' and (i2 is None or i2 + n2 > 0x1E00) and (i2 is None or i2 < 0x2000): return True
                continue
            if sp == 'ram' and sp2 == 'ram' and i is not None and i2 is not None:
                if i + n <= i2 or i2 + n2 <= i: continue
                return True
            return True
    return False

# ------------------------------------------------------------------ addresses
def is_sys(bank): return not (bank & 0x40)            # banks 00-3F / 80-BF
def bankcls(b):
    if b is None: return None
    if b in (0x7E, 0x7F): return 'wram'
    if is_sys(b): return 'sys'
    return 'rom'

def classify24(a, w):
    """constant 24-bit address -> memory E"""
    bank, off = a >> 16, a & 0xFFFF
    if bank in (0x7E, 0x7F): return MEM('ram', C_(a - 0x7E0000, 24), w)
    if is_sys(bank):
        if off + w // 8 - 1 < 0x2000: return MEM('ram', C_(off, 16), w)
        if off < 0x8000: return MEM('bus', C_(off, 24), w)          # I/O: bank does not matter
        if 0x30 <= (bank & 0x7F) < 0x40: return MEM('bus', C_(a, 24), w)   # DSP-4
        return MEM('rom', C_(a, 24), w)
    if off >= 0x8000: return MEM('rom', C_(a, 24), w)
    return MEM('bus', C_(a, 24), w)

EA_PROF = None
def ea_ram_only(pc):
    """did every observed data access of the instruction at pc hit WRAM? (from the EA profile)"""
    if EA_PROF is None: return False
    b, o = (pc >> 16) & 0x7F, pc & 0xFFFF
    if b >= 0x20 or o < 0x8000: return False
    v = EA_PROF[b * 0x8000 + (o - 0x8000)]
    return v == 1

def classify24x(base, idx, w, long_=False, ram_ok=None):
    """base constant + index expression. A small base in a ROM bank with a long address
    ($860002,X) indexes ROM with a large X, so only DB-relative arrays are assumed to be WRAM."""
    bank, off = base >> 16, base & 0xFFFF
    if bank in (0x7E, 0x7F): return MEM('ram', B('+', C_(base - 0x7E0000, 24 if base - 0x7E0000 > 0xFFFF else 16), idx, 24), w)
    if is_sys(bank):
        # base 0: the index register holds a full address (often into ROM): go through the bus
        if off < 0x2000 and (ram_ok if ram_ok is not None else (0x10 <= off and not long_)):
            return MEM('ram', B('+', C_(off, 16), idx, 16), w)
        if off < 0x8000: return MEM('bus', B('+', C_(base, 24), idx, 24), w)
        if 0x30 <= (bank & 0x7F) < 0x40: return MEM('bus', B('+', C_(base, 24), idx, 24), w)
        return MEM('rom', B('+', C_(base, 24), idx, 24), w)
    if off >= 0x8000: return MEM('rom', B('+', C_(base, 24), idx, 24), w)
    return MEM('bus', B('+', C_(base, 24), idx, 24), w)

# ------------------------------------------------------------------ analysis state
class State:
    __slots__ = ('d', 'db', 'dbc', 'al', 'ah', 'stk')
    def __init__(s, d, db, dbc, al, ah, stk): s.d, s.db, s.dbc, s.al, s.ah, s.stk = d, db, dbc, al, ah, stk
    def key(s): return (s.d, s.db, s.dbc, s.al, s.ah, s.stk)
    def copy(s): return State(s.d, s.db, s.dbc, s.al, s.ah, s.stk)
def meet(a, b):
    def m(x, y): return x if x == y else None
    dbc = a.dbc if a.dbc == b.dbc else None
    if a.stk == b.stk: stk = a.stk
    elif a.stk is None or b.stk is None or len(a.stk) != len(b.stk): stk = None
    else: stk = tuple(x if x == y else None for x, y in zip(a.stk, b.stk))
    return State(m(a.d, b.d), m(a.db, b.db), dbc, m(a.al, b.al), m(a.ah, b.ah), stk)

class Fail(Exception): pass

# ------------------------------------------------------------------ one routine
class Func:
    def __init__(self, dc, entry, m, x, d_in, db_in, dbc_in):
        self.dc, self.entry, self.m0, self.x0 = dc, entry, m, x
        self.d_in, self.db_in, self.dbc_in = d_in, db_in, dbc_in
        self.name = dc.fname(entry)
        self.has_sed = False
        self.calls = set()          # call targets
        self.tails = set()
        self.need_s_entry = False
        self.uses_t = False
        self.uses_u = False

    # ---------------- discovery with state propagation
    def discover(self):
        dc = self.dc
        init = State('E' if self.d_in is None else self.d_in, 'E' if self.db_in is None else self.db_in, self.dbc_in, None, None, ())
        states = {}
        insns = {}
        work = [((self.entry, self.m0, self.x0), init)]
        n = 0
        while work:
            key, st = work.pop()
            n += 1
            if n > 200000: raise Fail('state explosion')
            old = states.get(key)
            if old is not None:
                nst = meet(old, st)
                if nst.key() == old.key(): continue
                st = nst
            states[key] = st
            pc, m, x = key
            d = dc.g.decode(pc, m, x)
            if d is None:
                insns[key] = {'pc': pc, 'm': m, 'x': x, 'bad': True, 'succ': []}
                continue
            op, name, mode, size, v, raw_ = d
            ins = {'pc': pc, 'm': m, 'x': x, 'op': op, 'name': name, 'mode': mode, 'size': size, 'v': v, 'succ': []}
            insns[key] = ins
            if name == 'SED': self.has_sed = True
            for (k2, s2) in self.transfer(ins, st):
                ins['succ'].append(k2)
                work.append((k2, s2))
        self.insns, self.states = insns, states

    def transfer(self, ins, st):
        """returns list of (succ key, state)"""
        dc = self.dc
        pc, m, x, name, mode, v, size = ins['pc'], ins['m'], ins['x'], ins['name'], ins['mode'], ins['v'], ins['size']
        bank = pc & 0xFF0000
        nxt = bank | ((pc + size) & 0xFFFF)
        s = st.copy()
        nm, nx = m, x
        stk = s.stk
        def push(sz, val):
            nonlocal stk
            if stk is None: return
            if sz == 1: stk = stk + (val,); return
            if isinstance(val, int): hi, lo = val >> 8, val & 0xFF
            elif isinstance(val, tuple) and len(val) == 2 and val[0] == 'D': hi, lo = ('Dh', val[1]), ('Dl', val[1])
            elif isinstance(val, tuple) and len(val) == 2: lo, hi = val          # (al, ah) from PHA
            else: hi = lo = None
            stk = stk + (hi, lo)
        def pull(sz):
            nonlocal stk
            if stk is None: return None
            if len(stk) < sz:
                stk = None; return None        # pulling the return address
            if sz == 1:
                t = stk[-1]; stk = stk[:-1]; return t
            lo, hi = stk[-1], stk[-2]; stk = stk[:-2]
            if isinstance(lo, int) and isinstance(hi, int): return (hi << 8) | lo
            if isinstance(lo, tuple) and isinstance(hi, tuple) and lo[0] == 'Dl' and hi[0] == 'Dh' and lo[1] == hi[1]: return ('D', lo[1])
            return ('bytes', lo, hi)
        A_changed = False
        ins['kind'] = 'normal'
        if name == 'REP':
            if v & 0x20: nm = 0
            if v & 0x10: nx = 0
        elif name == 'SEP':
            if v & 0x20: nm = 1
            if v & 0x10: nx = 1
        elif name == 'PHP': push(1, ('P', m, x))
        elif name == 'PLP':
            t = pull(1)
            if isinstance(t, tuple) and t[0] == 'P': nm, nx = t[1], t[2]; ins['plp'] = (nm, nx)
            else: ins['kind'] = 'bail'; return []
        elif name == 'PHA': push(1 if m else 2, (s.al, s.ah) if not m else s.al)
        elif name == 'PHX' or name == 'PHY': push(1 if x else 2, None)
        elif name == 'PHB': push(1, ('DB', s.db, s.dbc))
        elif name == 'PHD': push(2, ('D', s.d))
        elif name == 'PHK': push(1, bank >> 16)
        elif name == 'PEA': push(2, v)
        elif name in ('PEI', 'PER'): push(2, None)
        elif name == 'PLA':
            t = pull(1 if m else 2)
            if m: s.al = t if isinstance(t, int) else None
            else:
                if isinstance(t, int): s.al, s.ah = t & 0xFF, t >> 8
                elif isinstance(t, tuple) and t[0] == 'bytes':
                    s.al = t[1] if isinstance(t[1], int) else None
                    s.ah = t[2] if isinstance(t[2], int) else None
                else: s.al = s.ah = None
            A_changed = None
        elif name in ('PLX', 'PLY'): pull(1 if x else 2)
        elif name == 'PLB':
            t = pull(1)
            if isinstance(t, int): s.db, s.dbc = t, bankcls(t)
            elif isinstance(t, tuple) and t[0] == 'DB': s.db, s.dbc = t[1], t[2]
            else: s.db, s.dbc = None, None
        elif name == 'PLD':
            t = pull(2)
            if isinstance(t, tuple) and t[0] == 'D': s.d = t[1]
            elif isinstance(t, int): s.d = t
            else: s.d = None
        elif name == 'TCD':
            s.d = (s.al | (s.ah << 8)) if s.al is not None and s.ah is not None else None
        elif name == 'TDC':
            if isinstance(s.d, int): s.al, s.ah = s.d & 0xFF, s.d >> 8
            else: s.al = s.ah = None
            A_changed = None
        elif name in ('TCS', 'TXS'): stk = None
        elif name == 'LDA' or (name == 'x_lda' and mode == IMM_M):
            pass
        if name == 'x_lda' and mode == IMM_M:
            if m: s.al = v & 0xFF
            else: s.al, s.ah = v & 0xFF, v >> 8
        elif name == 'XBA': s.al, s.ah = s.ah, s.al
        elif A_changed is not None and writes_a(name, mode):
            if m and name not in ('TCD',): s.al = None
            else: s.al = s.ah = None
        s.stk = stk
        ins['next_mx'] = (nm, nx)
        out = []
        def go(t, mm=nm, xx=nx, ss=s): out.append(((t, mm, xx), ss))
        if name in BRANCH_COND or name == 'BRL':
            disp = (v - 0x10000 if v >= 0x8000 else v) if name == 'BRL' else (v - 0x100 if v >= 0x80 else v)
            tgt = bank | ((pc + size + disp) & 0xFFFF)
            ins['target'] = tgt
            if name in ('BRA', 'BRL') and self.is_tail(tgt, nm, nx, s): ins['kind'] = 'tail'; ins['tail'] = tgt; return []
            go(tgt)
            if name not in ('BRA', 'BRL'): go(nxt)
        elif name in ('JMP', 'JML'):
            tgt = (bank | v) if name == 'JMP' else v
            ins['target'] = tgt
            if self.is_tail(tgt, nm, nx, s): ins['kind'] = 'tail'; ins['tail'] = tgt; return []
            go(tgt)
        elif name in ('JMPI', 'JMLI'):
            ins['targets'] = sorted(set(dc.g.dyn.get(pc, [])))
            for t in ins['targets']: go(t)
        elif name == 'JMPIX':
            tg = dc.table_targets(pc, v)
            ins['table'] = tg
            for t in sorted(set(t for t in tg if t is not None)): go(t)
        elif name in ('JSR', 'JSL', 'JSRIX'):
            if name == 'JSRIX':
                tg = dc.table_targets(pc, v); ins['table'] = tg
                tl = [t for t in tg if t is not None]
            else:
                tl = [(bank | v) if name == 'JSR' else v]
            for t in tl: self.calls.add(t)
            s2 = s.copy(); s2.al = s2.ah = None
            for t in tl:
                sm = dc.summary.get(t)
                if not sm or not sm[0]: s2.d = None
                if not sm or not sm[1]: s2.db, s2.dbc = None, (s2.dbc if sm and sm[2] else None)
            go(nxt, ss=s2)
        elif name in ('RTS', 'RTL'):
            n = 2 if name == 'RTS' else 3
            if s.stk == ():
                ins['kind'] = 'ret'
                return []
            # computed jump through the stack
            if s.stk and len(s.stk) >= 2 and isinstance(s.stk[-1], int) and isinstance(s.stk[-2], int) and name == 'RTS':
                tgt = bank | ((((s.stk[-2] << 8) | s.stk[-1]) + 1) & 0xFFFF)
                ins['kind'] = 'pushjump'; ins['target'] = tgt
                s2 = s.copy(); s2.stk = s.stk[:-2]
                go(tgt, ss=s2)
                return out
            dyn = sorted(set(dc.g.dyn.get(pc, [])))
            if dyn and (s.stk is None or len(s.stk) >= 1):    # profiled: this RTS jumps within the code
                ins['kind'] = 'dynret'; ins['targets'] = dyn
                s2 = s.copy(); s2.stk = None
                for t in dyn: go(t, ss=s2)
                return out
            # stack contents unknown here (paths with different depths merge, or the routine
            # rewrote its return address): an ordinary return still does exactly what the CPU
            # does - pop and jump - and the caller's return check catches an unexpected target
            ins['kind'] = 'ret'; ins['unk_stack'] = True
            return []
        elif name == 'RTI':
            ins['kind'] = 'rti'; return []
        elif name == 'XCE':                 # only the boot code: CLC/XCE to native mode (M and X stay 8-bit)
            ins['kind'] = 'normal'; go(nxt); return out
        elif name in ('BRK', 'COP', 'STP', 'WDM'):
            ins['kind'] = 'bail'; return []
        elif name in ('MVN', 'MVP'):
            s.db, s.dbc = v & 0xFF, bankcls(v & 0xFF)
            go(nxt)
        else:
            go(nxt)
        return out

    def is_tail(self, tgt, m, x, st):
        dc = self.dc
        if tgt == self.entry: return False
        if tgt not in dc.entries: return False
        if dc.entries[tgt] != (m, x): return False
        if st.stk != (): return False
        dc.tail_states.setdefault(tgt, set()).add((st.d, st.db, st.dbc))   # entry states reached by tail jumps
        return True

A_WRITERS = {'x_lda', 'x_ora', 'x_and', 'x_eor', 'x_adc', 'x_sbc', 'ASLA', 'LSRA', 'ROLA', 'RORA', 'INCA', 'DECA',
             'TXA', 'TYA', 'TDC', 'TSC', 'PLA', 'XBA', 'MVN', 'MVP'}
def writes_a(name, mode): return name in A_WRITERS

# ------------------------------------------------------------------ lowering to statements
def SET(dst, e, pc=None): return St('set', dst, e, pc=pc)
def STORE(m, e, pc=None): return St('store', m, e, pc=pc)
def OP(text, uses=(), kills=(), clob=False, barrier=True, wmem=False, clobs=()):
    return St('op', text, set(uses), set(kills), clob, barrier, wmem, set(clobs))

def nz(reg, w):
    r = R(reg, w)
    return [SET('fN', U('neg?', r)), SET('fZ', B('==', r, C_(0, w)))]

def sp_units(w): return ('AL',) if w == 8 else ('AL', 'AH')

class Lower:
    def __init__(self, f): self.f = f; self.dc = f.dc

    def mref(self, ins, st, mode, v, w):
        m = self._mref(ins, st, mode, v, w)
        if 'mem_space' not in ins:
            ad = m.a[1]
            ins['mem_space'] = (m.a[0], ad.a[0] if ad.k == 'c' else None)
        return m

    def _mref(self, ins, st, mode, v, w):
        """memory operand -> E('m') of width w"""
        d = st.d if isinstance(st.d, int) else None
        db = st.db if isinstance(st.db, int) else None
        dbc = st.dbc if db is None else bankcls(db)
        xw = 8 if ins['x'] else 16
        X, Y = R('X', xw), R('Y', xw)
        if mode == DP:
            if d is not None:
                a = (d + v) & 0xFFFF
                if a + w // 8 - 1 < 0x2000: return MEM('ram', C_(a, 16), w)
                return MEM('bus', C_(a, 24), w)
            return MEM('dp', C_(v, 8), w)
        if mode in (DPX, DPY):
            idx = X if mode == DPX else Y
            if d is not None:
                if ea_ram_only(ins['pc']) or not EA_PROF: return MEM('ram', B('+', C_((d + v) & 0xFFFF, 16), idx, 16), w)
                return MEM('bus', B('&', B('+', C_((d + v) & 0xFFFF, 16), idx, 32), C_(0xFFFF, 32), 16), w)
            return MEM('dp', B('+', C_(v, 8), idx, 16), w)
        if mode in (ABS, ABSX, ABSY):
            idx = None if mode == ABS else (X if mode == ABSX else Y)
            ro = ea_ram_only(ins['pc'])
            if db is not None:
                base = (db << 16) | v
                return classify24(base, w) if idx is None else classify24x(base, idx, w, ram_ok=ro)
            if dbc == 'sys' and v < 0x8000:
                if idx is None: return classify24(v, w)
                return classify24x(v, idx, w, ram_ok=ro)
            if dbc == 'wram' and idx is None and False: pass
            if idx is None and v + w // 8 - 1 < 0x2000 and ea_ram_only(ins['pc']):
                return MEM('ram', C_(v, 16), w)       # same WRAM byte in $7E and every system bank
            ad = raw(f'DBA({hx(v, 16)})', 24, regs=('DB',))
            return MEM('bus', ad if idx is None else B('+', ad, idx, 24), w)
        if mode in (ABSL, ABSLX):
            return classify24(v, w) if mode == ABSL else classify24x(v, X, w, long_=True, ram_ok=ea_ram_only(ins['pc']))
        if mode in (DPI, DPIY, DPIX):
            if mode == DPIX:
                ptr = MEM('ram', B('+', C_((d + v) & 0xFFFF, 16), X, 16), 16) if d is not None else MEM('dp', B('+', C_(v, 8), X, 16), 16)
            else:
                ptr = self._mref(ins, st, DP, v, 16)
            if mode == DPIY: ptr_e = B('+', ptr, Y, 24)
            else: ptr_e = ptr
            if db in (0x7E, 0x7F):
                return MEM('ram', B('+', C_((db - 0x7E) << 16, 24), ptr_e, 24) if db == 0x7F else ptr_e, w)
            if db is not None:
                return MEM('bus', B('+', C_(db << 16, 24), ptr_e, 24), w)
            return MEM('bus', B('+', raw('DBA(0)', 24, regs=('DB',)), ptr_e, 24), w)
        if mode in (DPIL, DPILY):
            if d is not None: p = MEM('ram', C_((d + v) & 0xFFFF, 16), 24)
            else: p = MEM('dp', C_(v, 8), 24)
            return MEM('bus', p if mode == DPIL else B('+', p, Y, 24), w)
        if mode == SR: return MEM('stk', C_(v, 8), w)
        if mode == SRIY:
            ptr = B('+', MEM('stk', C_(v, 8), 16), Y, 24)
            if db is not None: return MEM('bus', B('+', C_(db << 16, 24), ptr, 24), w)
            return MEM('bus', B('+', raw('DBA(0)', 24, regs=('DB',)), ptr, 24), w)
        raise Fail(f'mode {mode}')

    def lower(self, ins, st):
        """-> (stmts, term) term: None (fall through) or St terminator"""
        f, dc = self.f, self.dc
        name, mode, v, pc, m, x = ins['name'], ins['mode'], ins['v'], ins['pc'], ins['m'], ins['x']
        bank = pc & 0xFF0000
        size = ins['size']
        nxt = bank | ((pc + size) & 0xFFFF)
        w = 8 if m else 16
        xw = 8 if x else 16
        Ar = 'AL' if m else 'A'
        A = R(Ar, w)
        X, Y = R('X', xw), R('Y', xw)
        out = []
        key_next = (nxt,) + tuple(ins.get('next_mx', (m, x)))
        def opnd():
            if mode == IMM_M: return C_(v, w)
            return self.mref(ins, st, mode, v, w)
        def xopnd():
            if mode == IMM_X: return C_(v, xw)
            return self.mref(ins, st, mode, v, xw)
        def tmp_if_vol(e):
            _, vol = e_mem(e)
            if vol:
                out.append(SET('U', e)); f.uses_u = True
                return R('U', e.w)
            return e
        k = ins.get('kind')
        if k == 'bail' or ins.get('bad'):
            f.need_s_entry = True
            return out, St('bail', pc)
        if name == 'x_lda':
            out += [SET(Ar, opnd())] + nz(Ar, w)
        elif name in ('x_ora', 'x_and', 'x_eor'):
            op = {'x_ora': '|', 'x_and': '&', 'x_eor': '^'}[name]
            out += [SET(Ar, B(op, A, opnd(), w))] + nz(Ar, w)
        elif name == 'x_cmpa' or name in ('CPX', 'CPY'):
            if name == 'x_cmpa': a, o, ww = A, tmp_if_vol(opnd()), w
            else: a, o, ww = (X if name == 'CPX' else Y), tmp_if_vol(xopnd()), xw
            out += [SET('fC', B('>=', a, o)), SET('fZ', B('==', a, o)), SET('fN', U('neg?', B('-', a, o, ww)))]
        elif name in ('x_adc', 'x_sbc'):
            o = opnd()
            if f.has_sed:
                out.append(OP(f'{"ADC" if name == "x_adc" else "SBC"}{w}({P(o)});', uses=sp_units(w) + ('fC',) + tuple(e_regs(o)),
                              kills=sp_units(w) + FLAGS, wmem=False))
            else:
                o = tmp_if_vol(o)
                f.uses_t = True
                mx = 0xFF if w == 8 else 0xFFFF
                sb = 0x80 if w == 8 else 0x8000
                if name == 'x_adc':
                    t = B('+', B('+', A, o, 32), R('fC'), 32)
                    out.append(SET('T', t))
                    T_ = R('T', 32)
                    out.append(SET('fC', B('>', T_, C_(mx, 32))))
                    out.append(SET('fV', U('bool', B('&', B('&', U('~', B('^', A, o, w), w), B('^', A, T_, 32), 32), C_(sb, 32), 32))))
                else:
                    t = B('-', B('-', A, o, 32), U('!', R('fC')), 32)
                    out.append(SET('T', t))
                    T_ = R('T', 32)
                    out.append(SET('fC', B('>=', T_, C_(0, 32))))
                    out.append(SET('fV', U('bool', B('&', B('&', B('^', A, o, w), B('^', A, T_, 32), 32), C_(sb, 32), 32))))
                out.append(SET(Ar, R('T', 32)))
                out += nz(Ar, w)
        elif name == 'BITI':
            out.append(SET('fZ', B('==', B('&', A, C_(v, w), w), C_(0, w))))
        elif name == 'BIT':
            o = tmp_if_vol(opnd())
            sb = 0x80 if w == 8 else 0x8000
            out += [SET('fZ', B('==', B('&', A, o, w), C_(0, w))), SET('fN', U('neg?', o)),
                    SET('fV', U('bool', B('&', o, C_(sb >> 1, w), w)))]
        elif name in ('STA', 'STZ'):
            out.append(STORE(opnd(), A if name == 'STA' else C_(0, w)))
        elif name in ('STX', 'STY'):
            out.append(STORE(self.mref(ins, st, mode, v, xw), X if name == 'STX' else Y))
        elif name in ('LDX', 'LDY'):
            r = 'X' if name == 'LDX' else 'Y'
            out += [SET(r, xopnd())] + nz(r, xw)
        elif name in ('ASL', 'LSR', 'ROL', 'ROR', 'INC', 'DEC', 'TSB', 'TRB'):
            M = opnd()
            _, vol = e_mem(M)
            old = M
            vrot = vol and name in ('ROL', 'ROR')
            if vrot:
                # rotate on a hardware register: read it once into u (the old value, kept for the
                # carry), build the new value in t, write it back once
                out.append(SET('U', M)); f.uses_u = True; old = R('U', w)
            elif vol or name in ('ROL', 'ROR'):
                out.append(SET('T', M)); f.uses_t = True; old = R('T', w)
            new = {'ASL': lambda: B('<<', old, C_(1), w), 'LSR': lambda: B('>>', old, C_(1), w),
                   'ROL': lambda: B('|', B('<<', old, C_(1), w), U('bool', R('fC')), w),
                   'ROR': lambda: B('|', B('>>', old, C_(1), w), B('<<', U('bool', R('fC')), C_(w - 1), w), w),
                   'INC': lambda: B('+', old, C_(1, w), w), 'DEC': lambda: B('-', old, C_(1, w), w),
                   'TSB': lambda: B('|', old, A, w), 'TRB': lambda: B('&', old, U('~', A, w), w)}[name]()
            pre, post = [], []
            if name in ('ASL', 'ROL'): post.append(SET('fC', U('neg?', old)))
            if name in ('LSR', 'ROR'): post.append(SET('fC', U('bool', B('&', old, C_(1, w), w))))
            if name in ('TSB', 'TRB'): pre.append(SET('fZ', B('==', B('&', A, old, w), C_(0, w))))
            if name in ('ASL', 'LSR'):    # carry from the old value must be taken before the store
                pre, post = pre + post, []
            out += pre
            if vol:
                out.append(SET('T', new)); new_e = R('T', w); f.uses_t = True
                # T now holds the new value; but ROL/ROR/ASL/LSR carry used old T: computed above (pre) or below from old
                out.append(STORE(M, new_e))
            else:
                out.append(STORE(M, new))
            out += post if (not vol or vrot) else []
            if name not in ('TSB', 'TRB'):
                val = R('T', w) if vol else M
                out += [SET('fN', U('neg?', val)), SET('fZ', B('==', val, C_(0, w)))]
        elif name in ('ASLA', 'LSRA', 'ROLA', 'RORA', 'INCA', 'DECA'):
            if name == 'ASLA': out += [SET('fC', U('neg?', A)), SET(Ar, B('<<', A, C_(1), w))]
            elif name == 'LSRA': out += [SET('fC', U('bool', B('&', A, C_(1, w), w))), SET(Ar, B('>>', A, C_(1), w))]
            elif name == 'ROLA':
                f.uses_t = True
                out += [SET('T', A), SET(Ar, B('|', B('<<', R('T', w), C_(1), w), R('fC'), w)), SET('fC', U('neg?', R('T', w)))]
            elif name == 'RORA':
                f.uses_t = True
                out += [SET('T', A), SET(Ar, B('|', B('>>', R('T', w), C_(1), w), B('<<', R('fC'), C_(w - 1), w), w)),
                        SET('fC', U('bool', B('&', R('T', w), C_(1, w), w)))]
            elif name == 'INCA': out.append(SET(Ar, B('+', A, C_(1, w), w)))
            elif name == 'DECA': out.append(SET(Ar, B('-', A, C_(1, w), w)))
            out += nz(Ar, w)
        elif name in ('INX', 'INY', 'DEX', 'DEY'):
            r = 'X' if name in ('INX', 'DEX') else 'Y'
            out += [SET(r, B('+' if name[0] == 'I' else '-', R(r, xw), C_(1, xw), xw))] + nz(r, xw)
        elif name in ('TAX', 'TAY'):
            r = name[2]
            out += [SET(r, R('AL', 8) if x else R('A', 16))] + nz(r, xw)
        elif name in ('TXA', 'TYA'):
            r = name[1]
            out += [SET(Ar, U('lo8', R(r, 16), 8) if m else R(r, 16))] + nz(Ar, w)
        elif name in ('TXY', 'TYX'):
            r, s_ = ('Y', 'X') if name == 'TXY' else ('X', 'Y')
            out += [SET(r, R(s_, xw))] + nz(r, xw)
        elif name == 'TSX':
            out += [SET('X', U('lo8', R('S'), 8) if x else R('S'))] + nz('X', xw)
        elif name == 'TXS': out.append(OP('SP = X;', uses=('X',), clobs=('S',)))
        elif name == 'TCS': out.append(OP('SP = A;', uses=('AL', 'AH'), clobs=('S',)))
        elif name == 'TSC': out += [SET('A', R('S'))] + nz('A', 16)
        elif name == 'TCD': out += [OP('D = A;', uses=('AL', 'AH'), clobs=('D',))] + nz('A', 16)
        elif name == 'TDC': out += [SET('A', R('D'))] + nz('A', 16)
        elif name == 'XBA':
            out += [SET('A', B('|', B('>>', R('A'), C_(8), 16), B('<<', R('A'), C_(8), 16), 16))] + nz('AL', 8)
        elif name in ('CLC', 'SEC'): out.append(SET('fC', C_(1 if name == 'SEC' else 0, 1)))
        elif name == 'CLV': out.append(SET('fV', C_(0, 1)))
        elif name in ('CLI', 'SEI', 'CLD', 'SED'):
            out.append(OP({'CLI': 'CLI();', 'SEI': 'SEI();', 'CLD': 'CLD();', 'SED': 'SED();'}[name]))
        elif name in ('REP', 'SEP'):
            on = name == 'SEP'
            for bit, fl in ((0x80, 'fN'), (0x40, 'fV'), (0x02, 'fZ'), (0x01, 'fC')):
                if v & bit: out.append(SET(fl, C_(1 if on else 0, 1)))
            rest = v & 0x3C
            if rest: out.append(OP(f'{name}({hx(rest, 8)});', uses=(), kills=(), barrier=False))
        elif name == 'PHA': out.append(St('push', A, w))
        elif name in ('PHX', 'PHY'): out.append(St('push', R(name[2], xw), xw))
        elif name == 'PHB': out.append(St('push', R('DB'), 8))
        elif name == 'PHD': out.append(St('push', R('D'), 16))
        elif name == 'PHK': out.append(St('push', C_(bank >> 16, 8), 8))
        elif name == 'PEA': out.append(St('push', C_(v, 16), 16))
        elif name == 'PER': out.append(St('push', C_((pc + size + v) & 0xFFFF, 16), 16))
        elif name == 'PEI': out.append(St('push', self.mref(ins, st, DP, v, 16), 16))
        elif name == 'PHP': out.append(OP('PHP();', uses=FLAGS, wmem=True, clobs=('S',)))
        elif name == 'PLA': out += [St('pull', Ar, w)] + nz(Ar, w)
        elif name in ('PLX', 'PLY'): out += [St('pull', name[2], xw)] + nz(name[2], xw)
        elif name == 'PLB': out += [St('pull', 'DB', 8)] + nz('DB', 8)
        elif name == 'PLD': out += [St('pull', 'D', 16)] + nz('D', 16)
        elif name == 'PLP':
            out.append(OP('PLP();', kills=FLAGS, clobs=('S',)))
        elif name == 'WAI': out.append(OP('wai();', uses=(), clob=True))
        elif name == 'XCE': out.append(OP('XCE();', uses=('fC',), clob=True))
        elif name in ('NOP', 'WDM'): pass
        elif name in ('MVN', 'MVP'):
            dst, src = v & 0xFF, v >> 8
            out.append(OP(f'{name.lower()}({hx(dst, 8)}, {hx(src, 8)});', uses=('AL', 'AH', 'X', 'Y'), kills=('AL', 'AH', 'X', 'Y'),
                          wmem=True, clobs=('DB',)))
        elif name in BRANCH_COND or name in ('BRL', 'JMP', 'JML', 'JMPI', 'JMLI', 'JMPIX', 'RTS', 'RTL', 'RTI'):
            return out, self.flow(ins, st)
        elif name in ('JSR', 'JSL', 'JSRIX'):
            out.append(self.call(ins, st))
        else:
            raise Fail(f'unhandled {name}')
        return out, None

    def key(self, t, ins):
        nm, nx = ins.get('next_mx', (ins['m'], ins['x']))
        return (t, nm, nx)

    def call(self, ins, st):
        name, pc, v = ins['name'], ins['pc'], ins['v']
        bank = pc & 0xFF0000
        if name == 'JSRIX':
            tg = ins['table']
            return St('callsw', ins['v'], tg, bank, pc)
        t = (bank | v) if name == 'JSR' else v
        return St('call', t, name == 'JSL', pc, st.d if isinstance(st.d, int) else None, st.db if isinstance(st.db, int) else None)

    def flow(self, ins, st):
        name, pc, v, size = ins['name'], ins['pc'], ins['v'], ins['size']
        bank = pc & 0xFF0000
        nxt = bank | ((pc + size) & 0xFFFF)
        k = ins['kind']
        K = lambda t: self.key(t, ins)
        if k == 'tail': return St('tail', ins['tail'], name)
        if k == 'rti': return St('ret', 'RTI')
        if k == 'ret': return St('ret', 'RTS' if name == 'RTS' else 'RTL')
        if k == 'pushjump':
            return St('pushjump', K(ins['target']))
        if k == 'dynret':
            self.f.need_s_entry = True
            return St('dynret', name, [(t, K(t)) for t in ins['targets']], pc)
        if name in BRANCH_COND:
            if name == 'BRA': return St('goto', K(ins['target']), 'taken')
            fl = {'BPL': U('!', R('fN')), 'BMI': R('fN'), 'BVC': U('!', R('fV')), 'BVS': R('fV'),
                  'BCC': U('!', R('fC')), 'BCS': R('fC'), 'BNE': U('!', R('fZ')), 'BEQ': R('fZ')}[name]
            return St('br', fl, K(ins['target']), K(nxt))
        if name in ('BRL', 'JMP', 'JML'): return St('goto', K(ins['target']))
        if name in ('JMPI', 'JMLI'):
            self.f.need_s_entry = True
            e = raw(f'rd16({hx(v, 24)})', 16, mem=True, vol=True) if name == 'JMPI' else raw(f'rd24({hx(v, 24)})', 24, mem=True, vol=True)
            return St('switch', e, [(t if name == 'JMLI' else t & 0xFFFF, K(t)) for t in ins['targets']], pc, 'target')
        if name == 'JMPIX':
            self.f.need_s_entry = True
            tg = ins['table']
            cases = [(2 * i, K(t)) for i, t in enumerate(tg) if t is not None]
            xw = 8 if ins['x'] else 16
            return St('switch', R('X', xw), cases, pc, 'index')
        raise Fail(f'flow {name}')

# ------------------------------------------------------------------ final statement model (overrides the above)
def st_uses(s):
    k = s.kind
    if k == 'set': return e_regs(s.a[1])
    if k == 'store': return e_regs(s.a[0]) | e_regs(s.a[1])
    if k == 'expr': return e_regs(s.a[0])
    if k == 'op': return set(s.a[1])
    if k == 'push': return e_regs(s.a[0]) | {'S'}
    if k == 'pull': return {'S'}
    if k == 'call': return set(CTX.entry_live.get(s.a[0], ALL_REGS)) | {'D', 'DB', 'S'}
    if k == 'callsw': return set(ALL_REGS) | {'D', 'DB', 'S'}
    if k == 'br': return e_regs(s.a[0])
    if k == 'switch': return e_regs(s.a[0]) | set(ALL_REGS)
    if k == 'ret': return set(CTX.ret_live.get(CTX.cur, ALL_REGS)) if s.a[0] != 'RTI' else set(ALL_REGS)
    if k == 'tail': return set(CTX.entry_live.get(s.a[0], ALL_REGS))
    if k in ('bail', 'dynret', 'pushjump'): return set(ALL_REGS)
    if k == 'goto': return set()
    return set(ALL_REGS)

class _Ctx:
    def __init__(self): self.entry_live, self.ret_live, self.cur = {}, {}, None
CTX = _Ctx()

def st_kills(s):
    k = s.kind
    if k == 'set': return set(REGUNITS[s.a[0]])
    if k == 'op': return set(s.a[2])
    if k == 'pull': return set(REGUNITS[s.a[0]])
    return set()

def st_clobbers(s):
    k = s.kind
    if k == 'set': return set(REGUNITS[s.a[0]])
    if k == 'op':
        c = set(s.a[2]) | set(s.a[6])
        if s.a[3]: c |= ALL_REGS | {'D', 'DB', 'S', 'T', 'U'}
        return c
    if k == 'push': return {'S'}
    if k == 'pull': return set(REGUNITS[s.a[0]]) | {'S'}
    if k in ('call', 'callsw'): return ALL_REGS | {'D', 'DB', 'S', 'T', 'U'}
    return set()

def st_writes_mem(s):
    k = s.kind
    if k == 'store':
        m = s.a[0]; sp, ad = m.a
        return [(sp, ad.a[0] if ad.k == 'c' else None, max(1, m.w // 8))]
    if k == 'op': return 'any' if (s.a[3] or s.a[5]) else None
    if k == 'push': return [('stack', None, s.a[1] // 8)]
    if k in ('call', 'callsw'): return 'any'
    if k == 'expr':
        _, vol = e_mem(s.a[0])
        return 'any' if vol else None
    return None

def st_is_barrier(s):
    """for volatile expressions: anything with memory side effects or reads"""
    if s.kind in ('call', 'callsw', 'op', 'push', 'pull'): return True
    for e in st_exprs(s):
        ms, vol = e_mem(e)
        if ms: return True
    return s.kind == 'store'

def st_exprs(s):
    k = s.kind
    if k == 'set': return [s.a[1]]
    if k == 'store': return [s.a[0], s.a[1]]
    if k in ('expr', 'br', 'switch', 'push'): return [s.a[0]]
    return []

def st_replace(s, reg, val, avail=None):
    k = s.kind; n = 0
    if k == 'set': s.a[1], n = subst(s.a[1], reg, val, avail)
    elif k == 'store':
        m = s.a[0]
        ad, c1 = subst(m.a[1], reg, val, avail); s.a[0] = E('m', (m.a[0], ad), m.w)
        s.a[1], c2 = subst(s.a[1], reg, val, avail); n = c1 + c2
    elif k in ('expr', 'br', 'switch', 'push'): s.a[0], n = subst(s.a[0], reg, val, avail)
    return n

def st_count(s, reg, units=None):
    if units is None: units = set(REGUNITS[reg])
    if s.kind in ('op',): return 100 if units & set(s.a[1]) else 0
    if s.kind in ('call', 'callsw', 'ret', 'bail', 'tail', 'dynret', 'pushjump', 'switch'): return 100 if units & (st_uses(s) | {'D', 'DB'}) else 0
    if s.kind == 'pull': return 0
    return sum(count_uses(e, reg, units) for e in st_exprs(s))

def ekey(e):
    if e.k == 'c': return ('c', e.a[0], e.w)
    if e.k == 'r': return ('r', e.a[0], e.w)
    if e.k == 'x': return ('x', e.a[0])
    if e.k == 'm': return ('m', e.a[0], ekey(e.a[1]), e.w)
    if e.k == 'u': return ('u', e.a[0], ekey(e.a[1]), e.w)
    return ('b', e.a[0], ekey(e.a[1]), ekey(e.a[2]), e.w)

# ------------------------------------------------------------------ blocks, liveness, optimisation
class Block:
    __slots__ = ('key', 'keys', 'stmts', 'term', 'cyc', 'succ', 'preds', 'live_out', 'idx', 'tail_cy')
    def __init__(s, key): s.key, s.keys, s.stmts, s.term, s.cyc, s.succ, s.preds, s.live_out, s.idx, s.tail_cy = key, [], [], None, 0, [], [], set(), 0, 0

def term_targets(t):
    k = t.kind
    if k == 'br': return [t.a[1], t.a[2]]
    if k in ('goto', 'pushjump'): return [t.a[0]]
    if k == 'switch': return [c[1] for c in t.a[1]]
    if k == 'dynret': return [c[1] for c in t.a[1]]
    return []

def liveness(blocks):
    order = list(reversed(blocks))
    for b in blocks: b.live_out = set()
    gen_kill = {}
    for b in blocks:
        live_need = set(); killed = set()
        seq = b.stmts + [b.term]
        g = set(); k = set()
        for s in reversed(seq):
            u, kl = st_uses(s), st_kills(s)
            g = (g - kl) | u
            k |= kl
        # careful: g computed backwards is uses-before-kill; kill set is union of kills
        gen_kill[id(b)] = (g, k)
    changed = True
    bymap = {b.key: b for b in blocks}
    while changed:
        changed = False
        for b in order:
            out = set()
            for t in b.succ:
                tb = bymap[t]
                g, k = gen_kill[id(tb)]
                out |= g | (tb.live_out - k)
            if out != b.live_out: b.live_out = out; changed = True

def optimise(blocks, maxsize=28):
    for _ in range(40):
        liveness(blocks)
        changed = False
        for b in blocks:
            # dead code
            live = set(b.live_out) | st_uses(b.term)
            keep = []
            for s in reversed(b.stmts):
                if s.kind == 'set' and s.a[0] not in ('D', 'DB'):
                    units = set(REGUNITS[s.a[0]])
                    if not (units & live):
                        _, vol = e_mem(s.a[1])
                        changed = True
                        if vol: cy_ = s.cy; s = St('expr', s.a[1], pc=s.pc); s.cy = cy_
                        else:
                            if keep: keep[-1].cy += s.cy
                            else: b.tail_cy += s.cy
                            continue
                live = (live - st_kills(s)) | st_uses(s)
                keep.append(s)
            b.stmts = list(reversed(keep))
            # copy propagation
            if copyprop(b, maxsize): changed = True
        if not changed: break

def copyprop(b, maxsize):
    stmts = b.stmts
    seq = stmts + [b.term]
    changed = False
    i = 0
    while i < len(stmts):
        s = stmts[i]
        if s.kind != 'set' or s.a[0] in ('D', 'DB'):
            i += 1; continue
        r, e = s.a[0], s.a[1]
        units = set(REGUNITS[r])
        isconst = e.k == 'c'
        uses = []           # (index, count, units still holding the value)
        killed_at = None
        avail = set(units)
        clobbered = False
        for j in range(i + 1, len(seq)):
            c = st_count(seq[j], r, avail)
            if c: uses.append((j, c, set(avail)))
            if j < len(stmts):
                kl = st_kills(seq[j])
                avail -= kl
                if avail & (st_clobbers(seq[j]) - kl):
                    # a call (or similar) may change the register: later uses see a different value
                    clobbered = True; killed_at = j; break
            if not avail:
                killed_at = j; break
        units_left = avail   # after a possible clobber the old value may still be what is live
        live_after = (killed_at is None and bool(units_left & b.live_out)) or clobbered
        if not uses:
            i += 1; continue
        if isconst:
            did = False
            for (j, c, av) in uses:
                if c >= 100: continue
                t = seq[j]
                if t.kind == 'pull': continue
                n = st_replace(t, r, e, av)
                if n: did = True
            if did: changed = True
            i += 1; continue
        total = sum(c for _, c, _ in uses)
        if total != 1 or live_after:
            i += 1; continue
        j, _, av = uses[0]
        tgt = seq[j]
        if tgt.kind in ('op', 'call', 'callsw', 'pull', 'ret', 'bail', 'tail', 'dynret', 'pushjump', 'goto'):
            i += 1; continue
        deps = e_regs(e)
        mrd, vol = e_mem(e)
        ok = True
        for k_ in range(i + 1, j):
            t = seq[k_]
            if st_clobbers(t) & deps: ok = False; break
            if mrd and may_alias2(st_writes_mem(t), mrd): ok = False; break
            if vol and st_is_barrier(t): ok = False; break
        if ok and vol:
            if j != i + 1: ok = False
            else:
                for ex in st_exprs(tgt):
                    ms, v2 = e_mem(ex)
                    if v2 or (tgt.kind == 'store' and tgt.a[0].a[0] == 'bus'): ok = False
        if ok and tgt.kind != 'store':
            # size limit
            if sum(e_size(x) for x in st_exprs(tgt)) + e_size(e) > maxsize: ok = False
        elif ok and e_size(e) + e_size(tgt.a[1]) > maxsize: ok = False
        if ok:
            # try on a copy
            import copy
            t2 = St(tgt.kind, *list(tgt.a), pc=tgt.pc)
            n = st_replace(t2, r, e, av)
            if n == 1:
                seq[j].a = t2.a
                if i + 1 < len(stmts): stmts[i + 1].cy += s.cy
                else: b.tail_cy += s.cy
                del stmts[i]
                seq = stmts + [b.term]
                changed = True
                continue
        i += 1
    return changed

# ------------------------------------------------------------------ printing statements
def lv(m):
    """lvalue text for a memory E, or None if it must be written through wrN()"""
    sp = m.a[0]
    if sp in ('ram', 'dp', 'stk'): return P(m)
    return None

def p_set(dst, e):
    name = {'T': 't', 'U': 'u', 'fN': None, 'fZ': None, 'fC': None, 'fV': None}.get(dst, dst)
    if name is None:
        return f'set{dst[1]}({P(e)});'
    if dst in ('X', 'Y') and e.w == 8 and not bounded(e): val = f'(u8)({P(e)})'
    elif dst == 'T': val = P(e)
    else: val = P(e)
    # compound assignment
    if e.k == 'b' and e.a[0] in ('+', '-', '|', '&', '^', '<<', '>>') and e.a[1].k == 'r' and e.a[1].a[0] == dst and not (dst in ('X', 'Y') and e.w == 8):
        op, y = e.a[0], e.a[2]
        if op in ('+', '-') and y.k == 'c' and y.a[0] == 1: return f'{name}{op}{op};'
        return f'{name} {op}= {P(y)};'
    return f'{name} = {val};'

def p_store(m, e):
    t = lv(m)
    if t is not None:
        if e.k == 'b' and e.a[0] in ('+', '-', '|', '&', '^', '<<', '>>') and ekey(e.a[1]) == ekey(m):
            op, y = e.a[0], e.a[2]
            if op in ('+', '-') and y.k == 'c' and y.a[0] == 1: return f'{t}{op}{op};'
            return f'{t} {op}= {P(y)};'
        return f'{t} = {P(e)};'
    ad = m.a[1]
    if ad.k == 'c' and (ad.a[0] & 0xFFFF) in IOREG and not (ad.a[0] >> 16) & 0x40 and (ad.a[0] & 0xFFFF) < 0x8000:
        a = io_name(ad.a[0] & 0xFFFF)
    else: a = P_addr(ad, 24)
    return f'wr{m.w}({a}, {P(e)});'

class Printer:
    def __init__(self, f, blocks, dc):
        self.f, self.blocks, self.dc = f, blocks, dc
        self.lines = []
        self.labels_used = set()
        self.bykey = {b.key: b for b in blocks}
        self.index = {b.key: i for i, b in enumerate(blocks)}

    def label(self, key):
        pc, m, x = key
        dup = sum(1 for b in self.blocks if b.key[0] == pc) > 1
        return f'L_{pc & 0xFFFF:04X}' + (f'_{m}{x}' if dup else '')

    def stmt(self, s):
        k = s.kind
        if k == 'set': return p_set(s.a[0], s.a[1])
        if k == 'store': return p_store(s.a[0], s.a[1])
        if k == 'expr': return f'{P(s.a[0])};'
        if k == 'op': return s.a[0]
        if k == 'push': return f'push{s.a[1]}({P(s.a[0])});'
        if k == 'pull':
            d = s.a[0]
            return f'{ {"AL": "AL", "A": "A", "X": "X", "Y": "Y", "DB": "DB", "D": "D"}[d]} = pull{s.a[1]}();'
        if k == 'call': return self.p_call(s.a[0], s.a[1], s.a[2])
        if k == 'callsw':
            base, tg, bank, pc = s.a
            out = ['switch (X) {']
            seen = {}
            for i, t in enumerate(tg):
                if t is None: continue
                out.append(f'case {hx(2 * i, 16) if 2 * i >= 10 else 2 * i}: {self.p_call(t, False, pc)} break;')
            # the pointer table is read from the program bank: low addresses there are the WRAM mirror
            tab = f'ram16({hx(base, 16)} + X)' if base < 0x2000 else (f'rd16({hx(bank | base, 24)} + X)' if base < 0x8000 else f'rom16({hx(bank | base, 24)} + X)')
            out.append(f'default: call16({tab} | {hx(bank, 24)}, {hx((pc + 2) & 0xFFFF, 16)}); break;')
            out.append('}')
            return out
        raise ValueError(k)

    def p_call(self, t, long_, pc):
        dc = self.dc
        ret = (pc + (3 if long_ else 2)) & 0xFFFF
        if t in dc.readable:
            if long_: return f'JSL({dc.fname(t)}, {hx((pc & 0xFF0000) | ret, 24)});'
            return f'JSR({dc.fname(t)}, {hx(ret, 16)});'
        if long_: return f'call24({hx(t, 24)}, {hx((pc & 0xFF0000) | ret, 24)});'
        return f'call16({hx(t, 24)}, {hx(ret, 16)});'

    def jump(self, tgt, ctx):
        """text to transfer control to block key tgt from context"""
        for kind, head, exit_ in reversed(ctx['loops']):
            if tgt == exit_: return 'break;' if not ctx['in_switch'] else None
            if tgt == head and kind == 'for': return 'continue;'
            break
        self.labels_used.add(tgt)
        return f'goto {self.label(tgt)};'

    def term(self, b, ctx, follow, ind):
        """print terminator of block b; follow = key that comes next in emission (fallthrough)"""
        t = b.term
        k = t.kind
        out = []
        def J(tgt):
            if tgt == follow: return None
            j = self.jump(tgt, ctx)
            if j is None: self.labels_used.add(tgt); j = f'goto {self.label(tgt)};'
            return j
        if k == 'goto':
            j = J(t.a[0])
            if j: out.append(j)
        elif k == 'pushjump':
            out.append('SP += 2;  /* RTS into a pushed address */')
            j = J(t.a[0])
            if j: out.append(j)
        elif k == 'br':
            cond, tt, ff = t.a
            if ff == follow:
                j = J(tt)
                if j: out.append(f'if ({P(cond)}) {j}')
            elif tt == follow:
                out.append(f'if ({P(U("!", cond))}) {J(ff)}')
            else:
                out.append(f'if ({P(cond)}) {J(tt)}')
                out.append(J(ff))
        elif k == 'ret':
            out.append({'RTS': 'RTS();', 'RTL': 'RTL();', 'RTI': 'RTI();'}[t.a[0]])
        elif k == 'bail':
            out.append(f'BAIL({hx(t.a[0], 24)});')
        elif k == 'tail':
            tgt, how = t.a
            if tgt in self.dc.readable: out.append(f'{self.dc.fname(tgt)}(); return;  /* tail jump */')
            else: out.append(f'TAILJUMP({hx(tgt, 24)});')
        elif k == 'switch':
            e, cases, pc, mode = t.a
            out.append(f'switch ({P(e)}) {{')
            groups = collections.OrderedDict()
            for v, key in cases: groups.setdefault(key, []).append(v)
            ctx2 = dict(ctx); ctx2['in_switch'] = True
            for key, vals in groups.items():
                lbls = ' '.join(f'case {hx(v, 24 if mode == "target" and v > 0xFFFF else 16) if v >= 10 else v}:' for v in vals)
                self.labels_used.add(key)
                out.append(f'{lbls} goto {self.label(key)};')
            out.append(f'default: BAIL({hx(pc, 24)});')
            out.append('}')
        elif k == 'dynret':
            name, cases, pc = t.a
            bank = pc >> 16
            out.append(f'switch ({"rts_target(" + hx(bank, 8) + ")" if name == "RTS" else "rtl_target()"}) {{  /* {name} used as a computed jump */')
            for v, key in cases:
                self.labels_used.add(key)
                out.append(f'case {hx(v, 24)}: {"SP += 2;" if name == "RTS" else "SP += 3;"} goto {self.label(key)};')
            out.append(f'default: BAIL({hx(pc, 24)});')
            out.append('}')
        else:
            raise ValueError(k)
        return [x for x in out if x]

    def body(self, b, ind, chunk=200):
        """block body with cycle charges; long blocks are split so interrupts are not delayed much"""
        items = [(s, s.cy) for s in b.stmts]
        groups, cur, tot = [], [], 0
        for s, c in items:
            if cur and tot >= chunk: groups.append((cur, tot)); cur, tot = [], 0
            cur.append(s); tot += c
        tot += b.tail_cy
        groups.append((cur, tot))
        out = []
        for gi, (g, c) in enumerate(groups):
            # block start: the original's state is exact here, so interrupts are taken here (at this address)
            out.append(f'blk({hx(b.key[0], 24)}, {c});' if gi == 0 else f'cyc({c});')
            for s in g:
                r = self.stmt(s)
                if isinstance(r, list): out += r
                else: out.append(r)
        return out

# ------------------------------------------------------------------ control-flow structuring
def emit_function(pr, ind0='    '):
    blocks = pr.blocks
    n = len(blocks)
    idx = pr.index
    preds = [set() for _ in blocks]
    for i, b in enumerate(blocks):
        for t in b.succ: preds[idx[t]].add(i)
    out = []

    def single_entry(a, b_, entry):
        for j in range(a, b_):
            for p in preds[j]:
                if j == entry and p == entry - 1 and False: continue
                if j == entry: continue
                if not (a <= p < b_): return False
        return True

    def key_at(i): return blocks[i].key if i < n else None

    def emit_range(lo, hi, follow, ctx, ind):
        i = lo
        while i < hi:
            b = blocks[i]
            # ---- loop?
            back = [p for p in preds[i] if p >= i and p < hi]
            if back and not ctx.get('noloop_at') == i:
                t = max(back)
                region_ok = all(all(i <= p <= t for p in preds[j]) for j in range(i + 1, t + 1))
                if region_ok:
                    tb = blocks[t]
                    exit_key = key_at(t + 1) if t + 1 < hi else follow
                    term = tb.term
                    if term.kind == 'br' and (term.a[1] == b.key or term.a[2] == b.key) and (term.a[1] == exit_key or term.a[2] == exit_key):
                        cond = term.a[0] if term.a[1] == b.key else U('!', term.a[0])
                        out.append(f'{ind}do {{')
                        ctx2 = dict(ctx); ctx2['loops'] = ctx['loops'] + [('do', b.key, exit_key)]; ctx2['noloop_at'] = i
                        if t > i: emit_range(i, t, tb.key, ctx2, ind + '    ')
                        out.append(f'{ind}    @@{t}@@')
                        for line in pr.body(tb, ind): out.append(ind + '    ' + line)
                        out.append(f'{ind}}} while ({P(cond)});')
                    else:
                        out.append(f'{ind}for (;;) {{')
                        ctx2 = dict(ctx); ctx2['loops'] = ctx['loops'] + [('for', b.key, exit_key)]; ctx2['noloop_at'] = i
                        emit_range(i, t + 1, b.key, ctx2, ind + '    ')
                        out.append(f'{ind}}}')
                    i = t + 1
                    continue
            # ---- plain block
            out.append(f'{ind}@@{i}@@')
            for line in pr.body(b, ind): out.append(ind + line)
            nxt = key_at(i + 1) if i + 1 < hi else follow
            if i in ctx.get('skip_term', set()):
                i += 1; continue
            term = b.term
            if term.kind == 'br':
                cond, tt, ff = term.a
                # if-then (taken branch skips forward over a single-entry region)
                for (c_, skip, into) in ((cond, tt, ff), (U('!', cond), ff, tt)):
                    if into != key_at(i + 1) or i + 1 >= hi: continue
                    if skip == follow: k = hi
                    elif skip in idx and i + 1 < idx[skip] < hi: k = idx[skip]
                    else: continue
                    if k == i + 1: continue
                    if not single_entry(i + 1, k, i + 1) or preds[i + 1] - {i} - set(range(i + 1, k)): continue
                    # else-part?
                    j = k - 1
                    tj = blocks[j].term
                    k2 = None
                    if k < hi and tj.kind == 'goto' and preds[k] == {i}:
                        tgt = tj.a[0]
                        if tgt == follow: k2 = hi
                        elif tgt in idx and k < idx[tgt] < hi: k2 = idx[tgt]
                        if k2 is not None and not single_entry(k, k2, k): k2 = None
                    fol = key_at(k) if k < hi else follow
                    if k2 is not None:
                        fol2 = key_at(k2) if k2 < hi else follow
                        out.append(f'{ind}if ({P(U("!", c_))}) {{')
                        emit_range(i + 1, k, fol2, ctx, ind + '    ')
                        out.append(f'{ind}}} else {{')
                        emit_range(k, k2, fol2, ctx, ind + '    ')
                        out.append(f'{ind}}}')
                        i = k2
                    else:
                        out.append(f'{ind}if ({P(U("!", c_))}) {{')
                        emit_range(i + 1, k, fol, ctx, ind + '    ')
                        out.append(f'{ind}}}')
                        i = k
                    break
                else:
                    for line in pr.term(b, ctx, nxt, ind): out.append(ind + line)
                    i += 1
                continue
            for line in pr.term(b, ctx, nxt, ind): out.append(ind + line)
            i += 1

    ctx = {'loops': [], 'in_switch': False}
    emit_range(0, n, None, ctx, ind0)
    # labels
    res = []
    for line in out:
        s = line.strip()
        if s.startswith('@@') and s.endswith('@@'):
            i = int(s[2:-2])
            key = blocks[i].key
            if key in pr.labels_used:
                res.append(f'{pr.label(key)}:')
            continue
        res.append(line)
    return res

# ------------------------------------------------------------------ building a routine
def bus_speed(a):
    """master cycles per byte for a fixed address (same table as the bus)"""
    bank, off = (a >> 16) & 0xFF, a & 0xFFFF
    if bank in (0x7E, 0x7F): return 8
    if not bank & 0x40:
        if off < 0x2000: return 8
        if off < 0x4000: return 6
        if off < 0x4200: return 12
        if off < 0x6000: return 6
        if off < 0x8000: return 8
    return 6 if bank & 0x80 else 8

STACK_BYTES = {'PHB': 1, 'PHK': 1, 'PHP': 1, 'PLB': 1, 'PLP': 1, 'PHD': 2, 'PLD': 2, 'PEA': 2, 'PEI': 2, 'PER': 2,
               'JSR': 2, 'JSRIX': 2, 'JSL': 3, 'RTS': 2, 'RTL': 3, 'RTI': 4}
def ins_cycles(ins):
    """master cycles, matching the interpreter (fetch + internal + data accesses that the C code
    does directly; accesses through the bus (I/O, pointers) are charged by the bus at run time)"""
    pc, size, op, mode, name = ins['pc'], ins['size'], ins.get('op', 0), ins.get('mode', IMP), ins.get('name')
    sp = 6 if (pc >> 16) & 0x80 else 8
    c = size * sp + IO[op] * 6
    w = 1 if ins['m'] else 2
    if name in ('LDX', 'LDY', 'STX', 'STY', 'CPX', 'CPY'): w = 1 if ins['x'] else 2
    if name in ('ASL', 'LSR', 'ROL', 'ROR', 'INC', 'DEC', 'TSB', 'TRB'): w *= 2
    ms = ins.get('mem_space')
    if ms and mode not in (IMP, ACC, IMM_M, IMM_X, IMM8, REL, RELL, BLK):
        space, addr = ms
        if space in ('ram', 'dp', 'stk'): c += 8 * w
        elif space == 'rom': c += (6 if addr is None or (addr >> 16) & 0x80 else 8) * w
        elif space == 'bus': c += (bus_speed(addr) if addr is not None else 8) * w
    if mode in (DPI, DPIX, DPIY, SRIY): c += 16       # pointer read from WRAM
    if mode in (DPIL, DPILY): c += 24
    if name in ('PHA', 'PLA'): c += 8 * (1 if ins['m'] else 2)
    elif name in ('PHX', 'PHY', 'PLX', 'PLY'): c += 8 * (1 if ins['x'] else 2)
    elif name in STACK_BYTES: c += 8 * STACK_BYTES[name]
    if name == 'PEI': c += 16
    return c

BLOCK_CYCLES = 200

def build(f):
    f.discover()
    lw = Lower(f)
    keys = sorted(f.insns)
    entry_key = (f.entry, f.m0, f.x0)
    low = {}
    for key in keys:
        ins = f.insns[key]
        low[key] = lw.lower(ins, f.states[key])
    preds = collections.defaultdict(set)
    for key in keys:
        for s in f.insns[key]['succ']: preds[s].add(key)
    leaders = {entry_key}
    for key in keys:
        if f.insns[key].get('name') in ('MVN', 'MVP'): leaders.add(key)   # block moves can be interrupted
    for key in keys:
        ins = f.insns[key]
        stmts, term = low[key]
        succ = ins['succ']
        if term is not None or len(succ) != 1 or ins.get('name') == 'WAI':
            for s in succ: leaders.add(s)
        for s in succ:
            if len(preds[s]) != 1: leaders.add(s)
    blocks = []
    for key in keys:
        if key not in leaders: continue
        b = Block(key)
        k = key
        pending = 0
        while True:
            ins = f.insns[k]
            stmts, term = low[k]
            c_ = ins_cycles(ins) if not ins.get('bad') else 0
            pending += c_
            if stmts: stmts[0].cy += pending; pending = 0
            b.keys.append(k); b.stmts += stmts; b.cyc += c_
            if term is not None: b.term = term; break
            succ = ins['succ']
            if len(succ) != 1: raise Fail('fallthrough with %d successors at %06X' % (len(succ), k[0]))
            if succ[0] in leaders or ins.get('name') == 'WAI': b.term = St('goto', succ[0]); break
            if b.cyc >= BLOCK_CYCLES and succ[0][0] > k[0]:
                # long straight-line code: start a new block so interrupts are not delayed much
                leaders.add(succ[0]); b.term = St('goto', succ[0]); break
            k = succ[0]
        b.tail_cy = pending
        b.succ = term_targets(b.term)
        blocks.append(b)
    # fold blocks that hold no statements into their only successor (when it has no other way in)
    npred = collections.Counter(t for b in blocks for t in term_targets(b.term))
    bykey = {b.key: b for b in blocks}
    changed = True
    while changed:
        changed = False
        for b in list(blocks):
            t = b.term
            if b.stmts or t.kind != 'goto' or len(t.a) > 1: continue
            if b.key == entry_key: continue
            # an empty block whose only job is to fall into its successor: give its predecessors the successor
            tgt = t.a[0]
            preds = [p for p in blocks if b.key in term_targets(p.term)]
            if not preds: continue
            if sum(1 for p in blocks if tgt in term_targets(p.term)) != 1 or tgt == entry_key: continue
            tb = bykey[tgt]
            for p in preds:
                pt = p.term
                if pt.kind == 'br': pt.a[1:3] = [tgt if x == b.key else x for x in pt.a[1:3]]
                elif pt.kind == 'goto': pt.a[0] = tgt
                elif pt.kind in ('switch', 'dynret'): pt.a[1] = [(v, tgt if k == b.key else k) for v, k in pt.a[1]]
                elif pt.kind == 'pushjump': pt.a[0] = tgt
                p.succ = term_targets(pt)
            tb.cyc += b.cyc
            if tb.stmts: tb.stmts[0].cy += b.tail_cy
            else: tb.tail_cy += b.tail_cy
            blocks.remove(b); del bykey[b.key]
            changed = True
            break
    # taken branches cost 6 cycles: charge them to blocks entered mostly by taken branches
    taken = collections.Counter(); total = collections.Counter()
    for b in blocks:
        t = b.term
        for x in term_targets(t): total[x] += 1
        if t.kind == 'br': taken[t.a[1]] += 1
        elif t.kind == 'goto' and len(t.a) > 1 and t.a[1] == 'taken': taken[t.a[0]] += 1
    for b in blocks:
        if total[b.key] and taken[b.key] * 2 >= total[b.key]: b.tail_cy += 6; b.cyc += 6
    # entry first, then address order
    blocks.sort(key=lambda b: (b.key != entry_key, b.key))
    # peephole: push X; pull Y -> Y = X
    for b in blocks:
        out = []
        for s in b.stmts:
            if s.kind == 'pull' and out and out[-1].kind == 'push' and out[-1].a[1] == s.a[1] and s.a[0] not in ('D', 'DB'):
                p = out.pop(); n_ = SET(s.a[0], p.a[0]); n_.cy = p.cy + s.cy; out.append(n_); continue
            if s.kind == 'pull' and out and out[-1].kind == 'push' and out[-1].a[1] == s.a[1] and s.a[0] == 'DB':
                p = out.pop(); n_ = OP(f'DB = {P(p.a[0])};', uses=e_regs(p.a[0]), clobs=('DB',), barrier=False); n_.cy = p.cy + s.cy; out.append(n_); continue
            out.append(s)
        b.stmts = out
    return blocks

def summary_of(f):
    pd = pdb = True
    for key, ins in f.insns.items():
        if ins.get('kind') == 'ret':
            st = f.states[key]
            init_d = 'E' if f.d_in is None else f.d_in
            init_db = 'E' if f.db_in is None else f.db_in
            if st.d != init_d: pd = False
            if st.db != init_db: pdb = False
        if ins.get('kind') in ('bail',) or ins.get('bad'): pd = pdb = False
    return (pd, pdb, False)

# ------------------------------------------------------------------ driver
class Decomp:
    def __init__(self, rom, entries, tables, dyn, prof):
        self.rom = rom
        self.g = Gen(rom, tables)
        self.g.dyn = dyn
        self.tables = tables
        self.entries = entries          # addr -> (m, x)
        self.prof = prof                # addr -> (d, db, dbc)
        self.summary = {}
        self.readable = set()

    def fname(self, a): return NAMES.func.get(a, f'sub_{a:06X}')

    def table_targets(self, pc, v):
        bank = pc & 0xFF0000
        if pc in self.tables: return list(self.tables[pc])
        dyn = set(self.g.dyn.get(pc, []))
        o = rom_off(bank | v)
        out = []
        if o is None: return []
        last = -1
        for i in range(128):
            t = bank | int.from_bytes(self.rom[o + 2 * i:o + 2 * i + 2], 'little')
            out.append(t if t in dyn else None)
            if t in dyn: last = i
        return out[:last + 1]

    def func(self, a):
        m, x = self.entries[a]
        d, db, dbc = self.prof.get(a, (None, None, None))
        return Func(self, a, m, x, d, db, dbc)

def load_profile(path):
    prof = {}
    if not os.path.exists(path): return prof
    sets = collections.defaultdict(set)
    for line in open(path):
        p = line.split()
        if len(p) < 3: continue
        sets[int(p[0], 16)].add((int(p[1], 16), int(p[2], 16)))
    for a, s in sets.items():
        ds = {d for d, _ in s}; dbs = {b for _, b in s}
        d = ds.pop() if len(ds) == 1 else None
        db = next(iter(dbs)) if len(dbs) == 1 else None
        cls = {bankcls(b) for b in dbs}
        dbc = cls.pop() if len(cls) == 1 else None
        prof[a] = (d, db, dbc)
    return prof

HANDLERS = set()
def require_line(f):
    conds = [f'M{8 if f.m0 else 16}', f'X{8 if f.x0 else 16}']
    if f.entry in HANDLERS:
        # an interrupt handler starts in whatever mode the interrupted code had; its first
        # instructions (REP/SEP) set the widths, so only the bits they leave alone matter
        o = rom_off(f.entry); b = ROM[o:o + 4]
        fixed = 0
        if b[0] == 0xC2: fixed |= b[1] & 0x30
        if b[0] == 0xC2 and b[2] == 0xE2: fixed |= b[3] & 0x30
        conds = ([] if fixed & 0x20 else [f'M{8 if f.m0 else 16}']) + ([] if fixed & 0x10 else [f'X{8 if f.x0 else 16}'])
        if not conds: conds = ['1']
    if f.d_in is not None: conds.append(f'D == {hx(f.d_in, 16)}')
    if f.db_in is not None: conds.append(f'DB == {hx(f.db_in, 8)}')
    elif f.dbc_in == 'sys': conds.append('DB_SYSTEM')
    elif f.dbc_in == 'wram': conds.append('DB_WRAM')
    return f'REQUIRE({hx(f.entry, 24)}, {" && ".join(conds)});'

def main():
    global ROM
    rom = open(sys.argv[1], 'rb').read(); ROM = rom
    entries_raw = json.load(open(sys.argv[2]))
    stats = json.load(open(sys.argv[3]))
    prof = load_profile(sys.argv[4])
    global EA_PROF
    eap = os.path.join(os.path.dirname(sys.argv[4]), 'ea_prof.bin')
    if os.path.exists(eap): EA_PROF = open(eap, 'rb').read()
    NAMES.load(sys.argv[5])
    outdir = sys.argv[6]
    load_io(os.path.join(os.path.dirname(__file__), '..', 'emu', 'cpu.c'))
    tables = {}
    for pcs, (tbl, n) in stats.get('jump_tables', {}).items():
        pc = int(pcs, 16); t = int(tbl, 16); o = rom_off(t)
        if o is None: continue
        tables[pc] = [(pc & 0xFF0000) | int.from_bytes(rom[o + 2 * i:o + 2 * i + 2], 'little') for i in range(n)]
    dyn = {}
    handlers = set()
    for path in sys.argv[7:]:
        for line in open(path):
            p = line.split()
            if p[0] == 'I': dyn.setdefault(int(p[1], 16), []).append(int(p[2], 16))
            elif p[0] == 'H': handlers.add(int(p[1], 16))
    entries = {}
    for a_s, flags in entries_raw.items():
        a = int(a_s, 16)
        if rom_off(a) is None or a in handlers: continue
        ks = [k for k in range(4) if flags & (1 << k)]
        if len(ks) != 1: continue
        entries[a] = ((ks[0] >> 1) & 1, ks[0] & 1)
    # interrupt handlers (they set M/X themselves; see require_line) and the entry points of
    # game threads created by forking (out/thread_entries.txt: "ADDR m x", found by the runtime)
    handlers.add(0x8089B2)
    global HANDLERS; HANDLERS = set(handlers)
    for a in handlers: entries[a] = (0, 0)
    entries[0x008002] = (1, 1)          # RESET (the vector points here; $8000 is BRA *-0)
    te = os.path.join(os.path.dirname(sys.argv[2]), 'thread_entries.txt')
    if os.path.exists(te):
        for line in open(te):
            p = line.split()
            if len(p) >= 3 and not line.startswith('#'): entries[int(p[0], 16)] = (int(p[1]), int(p[2]))
    dc = Decomp(rom, entries, tables, dyn, prof)
    dc.tail_states = {}
    # every routine reached by a direct JSR/JSL becomes an entry too (with the caller's M/X)
    for it in range(6):
        added = 0
        for a in sorted(entries):
            try:
                f = dc.func(a); f.discover()
            except Fail: continue
            for key, ins in f.insns.items():
                nm_ = ins.get('name')
                if nm_ not in ('JSR', 'JSL'): continue
                t = ((ins['pc'] & 0xFF0000) | ins['v']) if nm_ == 'JSR' else ins['v']
                if t in entries or t in handlers or rom_off(t) is None: continue
                entries[t] = (ins['m'], ins['x']); added += 1
        if not added: break
    # D/DB preservation summaries (pessimistic start, iterate)
    for it in range(4):
        new = {}
        for a in sorted(entries):
            try:
                f = dc.func(a); f.discover(); new[a] = summary_of(f)
            except Fail: new[a] = (False, False, False)
        if new == dc.summary: break
        dc.summary = new
    # a routine also entered by tail jumps must accept the D/DB those jumps arrive with
    for t, sts in dc.tail_states.items():
        d, db, dbc = prof.get(t, (None, None, None))
        for (sd, sdb, sdbc) in sts:
            if sd != d: d = None
            if sdb != db: db = None
            if sdbc != dbc: dbc = None
        prof[t] = (d, db, dbc)
    funcs = {}
    fails = collections.Counter()
    for a in sorted(entries):
        f = dc.func(a)
        try:
            blocks = build(f)
        except Fail as e:
            fails[str(e).split(' at ')[0]] += 1
            continue
        funcs[a] = (f, blocks)
    dc.readable = set(funcs)
    # ---- callers outside the readable code: their callees must return every register/flag
    ext = set()
    others = [a for a in entries if a not in funcs] + sorted(handlers) + [0x008000]
    for a in others:
        try: ins = dc.g.function(a, 0, 0) if a not in entries else dc.g.function(a, *entries[a])
        except Exception: continue
        for k_, i_ in ins.items():
            if i_.get('bail'): continue
            nm_, v_, pc_ = i_['name'], i_['v'], i_['pc']
            if nm_ == 'JSR' or nm_ == 'JMP': ext.add((pc_ & 0xFF0000) | v_)
            elif nm_ in ('JSL', 'JML'): ext.add(v_)
            elif nm_ in ('JSRIX',): ext.update(t for t in dc.table_targets(pc_, v_) if t)
    for lst in dyn.values(): ext.update(lst)
    for a, (f, blocks) in funcs.items():
        for b in blocks:
            for st_ in b.stmts:
                if st_.kind == 'callsw': ext.update(t for t in st_.a[1] if t)
    # ---- least fixpoint: registers live at each routine's entry / after its return
    ALL = set(ALL_REGS)
    CTX.entry_live = {a: set() for a in funcs}
    CTX.ret_live = {a: (set(ALL) if a in ext else set()) for a in funcs}
    for it in range(60):
        new_entry, new_ret = {}, {a: set(CTX.ret_live[a]) for a in funcs}
        for a, (f, blocks) in funcs.items():
            CTX.cur = a
            liveness(blocks)
            # live-in of the entry block
            b0 = blocks[0]
            live = set(b0.live_out) | st_uses(b0.term)
            for st_ in reversed(b0.stmts): live = (live - st_kills(st_)) | st_uses(st_)
            new_entry[a] = live & ALL
            for b in blocks:
                live = set(b.live_out) | st_uses(b.term)
                if b.term.kind == 'tail' and b.term.a[0] in new_ret: new_ret[b.term.a[0]] |= CTX.ret_live[a]
                for st_ in reversed(b.stmts):
                    if st_.kind == 'call' and st_.a[0] in new_ret: new_ret[st_.a[0]] |= live & ALL
                    live = (live - st_kills(st_)) | st_uses(st_)
        if new_entry == CTX.entry_live and new_ret == CTX.ret_live: break
        CTX.entry_live, CTX.ret_live = new_entry, new_ret
    for a, (f, blocks) in funcs.items():
        CTX.cur = a
        optimise(blocks)
    # print
    os.makedirs(outdir, exist_ok=True)
    bybank = collections.defaultdict(list)
    for a, (f, blocks) in sorted(funcs.items()):
        pr = Printer(f, blocks, dc)
        body = emit_function(pr)
        rl = CTX.ret_live[a]; el = CTX.entry_live[a]
        def regdesc(sset):
            r = []
            if 'AL' in sset and 'AH' in sset: r.append('A')
            elif 'AL' in sset: r.append('AL')
            elif 'AH' in sset: r.append('AH')
            r += [n for n in ('X', 'Y') if n in sset]
            r += [n[1] for n in ('fN', 'fV', 'fZ', 'fC') if n in sset]
            return ' '.join(r) if r else '-'
        lines = [f'/* ${a >> 16:02X}:{a & 0xFFFF:04X}   in: {regdesc(el)}   out: {regdesc(rl)} */', f'void {f.name}(void) {{', '    ' + require_line(f)]
        if f.uses_t: lines.append('    int t;')
        if f.uses_u: lines.append('    int u;')
        if pr.blocks[0].key != (f.entry, f.m0, f.x0): raise Fail('entry not first')
        lines += body
        lines.append('}')
        lines.append('')
        bybank[a >> 16].append('\n'.join(lines))
    nm = ['/* GENERATED from port/names.txt: named WRAM variables */', '#pragma once']
    for a in sorted(NAMES.ram):
        w = NAMES.ram_w.get(a) or 16
        nm.append(f'#define {NAMES.ram[a]} ram{w}({hx(a, 16 if a < 0x10000 else 24)})')
    open(os.path.join(outdir, 'names.h'), 'w').write('\n'.join(nm) + '\n')
    hdr = ['/* GENERATED by tools/decomp.py: readable translations of the original routines */', '#pragma once']
    for a in sorted(funcs): hdr.append(f'void {dc.fname(a)}(void);')
    open(os.path.join(outdir, 'tg3k_rd.h'), 'w').write('\n'.join(hdr) + '\n')
    for bank, fs in sorted(bybank.items()):
        src = [f'/* Top Gear 3000, bank ${bank:02X}: readable C generated by tools/decomp.py from the original 65816 code.',
               ' * Each routine keeps the original\'s effects on memory and registers; see port/src/rd.h for the helpers. */',
               '#include "rd.h"', '#include "names.h"', '#include "tg3k_rd.h"', '']
        open(os.path.join(outdir, f'bank_{bank:02X}.c'), 'w').write('\n'.join(src + fs))
    reg = ['/* GENERATED: registration of the readable routines */', '#include "rd.h"', '#include "tg3k_rd.h"', '',
           'void rd_register_all(void) {']
    for a in sorted(funcs):
        f, blocks = funcs[a]
        rl = CTX.ret_live[a]
        pmask = 0x3C | sum(bit for fl, bit in (('fN', 0x80), ('fV', 0x40), ('fZ', 0x02), ('fC', 0x01)) if fl in rl)
        rmask = sum(bit for r, bit in (('AL', 1), ('AH', 2), ('X', 4), ('Y', 8)) if r in rl)
        returns = any(b.term.kind in ('ret', 'tail', 'dynret', 'bail') for b in blocks)
        reg.append(f'    rd_register({hx(a, 24)}, {dc.fname(a)}, "{dc.fname(a)}", 0x{pmask:02X}, 0x{rmask:X}, {1 if returns else 0});')
    reg.append('}')
    open(os.path.join(outdir, 'rd_register.c'), 'w').write('\n'.join(reg) + '\n')
    total_lines = sum(len(x.split('\n')) for fs in bybank.values() for x in fs)
    print(f'{len(funcs)} of {len(entries)} routines translated ({total_lines} lines); failures: {dict(fails)}')

if __name__ == '__main__':
    main()
