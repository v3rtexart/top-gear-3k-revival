#!/usr/bin/env python3
"""Merge profiling runs (tests/suite.txt, made with tools/profile_suite.sh) into the decompiler inputs:
out/entries.json (entry M/X flags), out/entry_dd.txt (D/DB per entry), out/ea_prof.bin (effective-address
classes) and out/dyn_suite.txt (indirect jump targets and interrupt handlers). Existing data is kept."""
import json, glob, os
ent = json.load(open('out/entries.json'))
for d in glob.glob('out/prof/run_*'):
    ef = open(d + '/entryflags.bin', 'rb').read()
    for k, f in enumerate(ef):
        if f:
            a = '%06X' % (((k >> 16) | 0x80) << 16 | (k & 0xFFFF))
            ent[a] = ent.get(a, 0) | f
json.dump(ent, open('out/entries.json', 'w'))
lines = set(open('out/entry_dd.txt').read().split('\n'))
for f in glob.glob('out/prof/entry_*.txt'): lines |= set(open(f).read().split('\n'))
open('out/entry_dd.txt', 'w').write('\n'.join(sorted(l for l in lines if l.strip())) + '\n')
ea = bytearray(open('out/ea_prof.bin', 'rb').read())
for f in glob.glob('out/prof/ea_*.bin'):
    b = open(f, 'rb').read()
    for i in range(len(ea)):
        if b[i]: ea[i] |= b[i]
open('out/ea_prof.bin', 'wb').write(ea)
dyn = set()
for f in glob.glob('out/prof/dyn_*.txt'): dyn |= set(l.strip() for l in open(f) if l.strip())
open('out/dyn_suite.txt', 'w').write('\n'.join(sorted(dyn)) + '\n')
print(len(ent), 'entries;', len(lines), 'D/DB lines;', len(dyn), 'dyn lines')
