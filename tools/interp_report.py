#!/usr/bin/env python3
"""Group an INTERP_PROF profile (interp_prof.bin) by routine: which code still runs in the interpreter.
usage: interp_report.py RUN_DIR [N]"""
import sys, struct, bisect, json, re, glob
d = sys.argv[1]; N = int(sys.argv[2]) if len(sys.argv) > 2 else 40
raw = open(d + '/interp_prof.bin', 'rb').read()
cnt = struct.unpack('<%dI' % (len(raw) // 4), raw)
starts = {}
for fn in glob.glob('port/src/bank_*.c'):
    for m in re.finditer(r'/\* \$(\w\w):(\w{4})[^\n]*\*/\nvoid (\w+)', open(fn).read()):
        starts[int(m.group(1) + m.group(2), 16)] = m.group(3)
try:
    for e in json.load(open('out/entries.json')):
        a = int(e['addr'], 16) if isinstance(e, dict) else int(str(e).split(':')[0], 16)
        starts.setdefault(a, 'nontranslated_%06X' % a)
except Exception as ex: print('entries.json:', ex)
keys = sorted(starts)
agg = {}
tot = 0
for i in range(0x100000):
    c = cnt[i]
    if not c: continue
    tot += c
    pc = ((i >> 15) | 0x80) << 16 | 0x8000 | (i & 0x7FFF)
    j = bisect.bisect_right(keys, pc) - 1
    k = keys[j] if j >= 0 else 0
    agg.setdefault(k, [0, pc, pc]); agg[k][0] += c; agg[k][2] = max(agg[k][2], pc)
print('total interpreted (ROM) %d, outside ROM %d' % (tot, cnt[0x100000]))
for k, (c, lo, hi) in sorted(agg.items(), key=lambda x: -x[1][0])[:N]:
    print('%10d  %06X %-28s pcs %06X-%06X' % (c, k, starts.get(k, '?'), lo, hi))
