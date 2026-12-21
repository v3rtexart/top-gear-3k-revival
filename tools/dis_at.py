"""quick disassembly from an address: python3 tools/dis_at.py ADDR [m x] [count]"""
import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from recomp import Gen, T
rom = open(os.path.join(os.path.dirname(__file__), '..', 'rom', 'Top Gear 3000 (U) [!].smc'), 'rb').read()
g = Gen(rom, {})
pc = int(sys.argv[1], 16); m = int(sys.argv[2]) if len(sys.argv) > 2 else 0; x = int(sys.argv[3]) if len(sys.argv) > 3 else 0
n = int(sys.argv[4]) if len(sys.argv) > 4 else 30
for _ in range(n):
    d = g.decode(pc, m, x)
    if d is None: break
    op, name, mode, size, v, raw = d
    print(f'{pc:06X}  {raw.hex():8s}  {name:6s} {v:0{(size-1)*2}X}' if size > 1 else f'{pc:06X}  {raw.hex():8s}  {name}')
    if name == 'REP':
        if v & 0x20: m = 0
        if v & 0x10: x = 0
    if name == 'SEP':
        if v & 0x20: m = 1
        if v & 0x10: x = 1
    pc = (pc & 0xFF0000) | ((pc + size) & 0xFFFF)
