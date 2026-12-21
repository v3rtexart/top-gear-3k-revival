"""Prove that a package holds no ROM content: python tools/check_no_rom.py ROM FILE_OR_DIR_OR_ZIP...
Reports every run of 24 or more bytes that also occurs in the ROM (runs with fewer than 8 different
byte values, such as padding, and counting sequences such as 1 2 3 4 or ABCD are ignored). Exit code 1 when anything is found.
SPDX-License-Identifier: GPL-3.0-or-later"""
import os, sys, zipfile
N = 24
rom = open(sys.argv[1], 'rb').read()
if len(rom) % 1024 == 512: rom = rom[512:]
grams = {}
for i in range(len(rom) - N): grams.setdefault(rom[i:i + N], i)
def dull(b): return len(set(b)) < 8 or len({(b[k + 2] - b[k]) & 255 for k in range(len(b) - 2)}) <= 4
def scan(name, d):
    hits = []; i = 0
    while i <= len(d) - N:
        o = grams.get(d[i:i + N])
        if o is None or dull(d[i:i + N]): i += 1; continue
        n = N
        while i + n < len(d) and o + n < len(rom) and d[i + n] == rom[o + n]: n += 1
        hits.append((i, o, n)); i += n
    for i, o, n in hits[:10]: print('  %s +%06X = ROM +%06X, %d bytes: %s' % (name, i, o, n, d[i:i + 24].hex()))
    return sum(h[2] for h in hits)
total = files = size = 0
def one(name, d):
    global total, files, size
    files += 1; size += len(d); total += scan(name, d)
for a in sys.argv[2:]:
    if os.path.isdir(a):
        for r, _, fs in os.walk(a):
            for f in fs: one(os.path.relpath(os.path.join(r, f), a), open(os.path.join(r, f), 'rb').read())
    elif a.lower().endswith('.zip') and not zipfile.is_zipfile(a): sys.exit('%s is not a real zip file' % a)
    elif zipfile.is_zipfile(a):
        with zipfile.ZipFile(a) as z:
            for i in z.infolist():
                if not i.is_dir(): one(i.filename, z.read(i))
    else: one(a, open(a, 'rb').read())
print('%s: %d files, %d bytes checked, %d bytes shared with the ROM' % ('FOUND' if total else 'CLEAN', files, size, total))
sys.exit(1 if total else 0)
