#!/usr/bin/env python3
"""Summarise every readable routine in port/src: calls, callers, hardware registers, RAM use, DSP-4 traffic,
and (optionally) how often it ran in up to three profiling runs (callcount.bin from emu/tg3kemu).
usage: funcinfo.py [label=run_dir ...] > out/funcinfo.txt"""
import re, sys, glob, struct, collections
src = {}
for fn in sorted(glob.glob('port/src/bank_*.c')):
    text = open(fn).read()
    for m in re.finditer(r'/\* \$(\w\w):(\w{4})([^\n]*)\*/\nvoid (\w+)\(void\) \{(.*?)\n\}\n', text, re.S):
        src[int(m.group(1) + m.group(2), 16)] = (m.group(4), m.group(3).strip(), m.group(5))
regs = set(re.findall(r'\b([A-Z][A-Z0-9]+)\b', open('port/src/rd.h').read().split('enum {', 1)[1].split('};', 1)[0]))
name2addr = {v[0]: k for k, v in src.items()}
runs = []
for a in sys.argv[1:]:
    lab, d = a.split('=')          # label=dir, or label=dir-basedir to subtract a shorter run's counts
    d, _, base = d.partition('-/')
    raw = open(d + '/callcount.bin', 'rb').read()
    if base:
        import array
        x = array.array('I', raw); y = array.array('I', open('/' + base + '/callcount.bin', 'rb').read())
        raw = array.array('I', (p - q for p, q in zip(x, y))).tobytes()
    runs.append((lab, raw))
def count(raw, addr):
    k = ((addr >> 16) & 0x1F) * 0x10000 + (addr & 0xFFFF)
    return struct.unpack_from('<I', raw, k * 4)[0]
callers = collections.defaultdict(set)
info = {}
for addr, (name, hdr, body) in src.items():
    calls = re.findall(r'\bJS[RL]\((\w+)', body) + re.findall(r'TAILJUMP\((\w+)', body)
    for c in calls: callers[c].add(name)
    hw = sorted(set(re.findall(r'\b([A-Z][A-Z0-9]+)\b', body)) & regs)
    rd = re.findall(r'ram(?:8|16)\(0x([0-9A-F]{4})\)', body)
    named = sorted(set(re.findall(r'\b([a-z][a-z0-9_]*[a-z0-9])\b', body)) - {'int','void','if','else','do','while','for','return','goto','t','u','u8','u16','s8','s16','u32','break','switch','case','default'})
    named = [n for n in named if not n.startswith(('ram','rd','wr','dp','stk','rom','push','pull','set','blk','mvn','mvp','sub_','call','pull8','push8'))]
    info[addr] = dict(name=name, hdr=hdr, calls=sorted(set(calls)), hw=hw, ram=collections.Counter(rd), named=named,
                      dsp=body.count('0x308000'), lines=body.count('\n'))
for addr in sorted(info):
    i = info[addr]
    cnt = ' '.join(f'{lab}={count(raw, addr)}' for lab, raw in runs)
    print(f"{addr:06X} {i['name']:<22} lines={i['lines']:<4} {cnt}  [{i['hdr']}]")
    if i['calls']: print('   calls:', ' '.join(i['calls']))
    if callers[i['name']]: print('   callers:', ' '.join(sorted(callers[i['name']])))
    if i['hw']: print('   hw:', ' '.join(i['hw']))
    if i['dsp']: print('   dsp4 accesses:', i['dsp'])
    if i['ram']: print('   ram:', ' '.join(f'{a}x{n}' if n > 1 else a for a, n in sorted(i['ram'].items())[:40]))
    if i['named']: print('   names:', ' '.join(i['named']))
