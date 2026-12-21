"""Recursive-descent 65816 disassembler for LoROM SNES images.

Tracks M/X flag state through REP/SEP so immediate operand sizes are right.
Usage: python3 -I dis65816.py ROM OUTDIR
"""
import sys, os, json
from collections import deque, defaultdict

# mode codes
IMP, IMM_M, IMM_X, IMM8, DP, DPX, DPY, DPI, DPIL, DPIX, DPIY, DPILY, ABS, ABSX, ABSY, \
ABSL, ABSLX, ABSI, ABSIX, ABSIL, REL, RELL, SR, SRIY, BLK, ACC = range(26)
SIZE = {IMP:1, ACC:1, IMM8:2, DP:2, DPX:2, DPY:2, DPI:2, DPIL:2, DPIX:2, DPIY:2, DPILY:2,
        ABS:3, ABSX:3, ABSY:3, ABSL:4, ABSLX:4, ABSI:3, ABSIX:3, ABSIL:3, REL:2, RELL:3,
        SR:2, SRIY:2, BLK:3}

T = {}
def op(code, name, mode): T[code] = (name, mode)
# ALU ops: ORA AND EOR ADC STA LDA CMP SBC  (base 0x01,0x21,...)
for i, n in enumerate(["ORA","AND","EOR","ADC","STA","LDA","CMP","SBC"]):
    b = i * 0x20
    op(b+0x01, n, DPIX); op(b+0x03, n, SR); op(b+0x05, n, DP); op(b+0x07, n, DPIL)
    if n != "STA": op(b+0x09, n, IMM_M)
    op(b+0x0D, n, ABS); op(b+0x0F, n, ABSL); op(b+0x11, n, DPIY); op(b+0x12, n, DPI)
    op(b+0x13, n, SRIY); op(b+0x15, n, DPX); op(b+0x17, n, DPILY); op(b+0x19, n, ABSY)
    op(b+0x1D, n, ABSX); op(b+0x1F, n, ABSLX)
op(0x89,"BIT",IMM_M)
misc = {
0x00:("BRK",IMM8),0x02:("COP",IMM8),0x04:("TSB",DP),0x06:("ASL",DP),0x08:("PHP",IMP),0x0A:("ASL",ACC),
0x0B:("PHD",IMP),0x0C:("TSB",ABS),0x0E:("ASL",ABS),0x10:("BPL",REL),0x14:("TRB",DP),0x16:("ASL",DPX),
0x18:("CLC",IMP),0x1A:("INC",ACC),0x1B:("TCS",IMP),0x1C:("TRB",ABS),0x1E:("ASL",ABSX),
0x20:("JSR",ABS),0x22:("JSL",ABSL),0x24:("BIT",DP),0x26:("ROL",DP),0x28:("PLP",IMP),0x2A:("ROL",ACC),
0x2B:("PLD",IMP),0x2C:("BIT",ABS),0x2E:("ROL",ABS),0x30:("BMI",REL),0x34:("BIT",DPX),0x36:("ROL",DPX),
0x38:("SEC",IMP),0x3A:("DEC",ACC),0x3B:("TSC",IMP),0x3C:("BIT",ABSX),0x3E:("ROL",ABSX),
0x40:("RTI",IMP),0x42:("WDM",IMM8),0x44:("MVP",BLK),0x46:("LSR",DP),0x48:("PHA",IMP),0x4A:("LSR",ACC),
0x4B:("PHK",IMP),0x4C:("JMP",ABS),0x4E:("LSR",ABS),0x50:("BVC",REL),0x54:("MVN",BLK),0x56:("LSR",DPX),
0x58:("CLI",IMP),0x5A:("PHY",IMP),0x5B:("TCD",IMP),0x5C:("JML",ABSL),0x5E:("LSR",ABSX),
0x60:("RTS",IMP),0x62:("PER",RELL),0x64:("STZ",DP),0x66:("ROR",DP),0x68:("PLA",IMP),0x6A:("ROR",ACC),
0x6B:("RTL",IMP),0x6C:("JMP",ABSI),0x6E:("ROR",ABS),0x70:("BVS",REL),0x74:("STZ",DPX),0x76:("ROR",DPX),
0x78:("SEI",IMP),0x7A:("PLY",IMP),0x7B:("TDC",IMP),0x7C:("JMP",ABSIX),0x7E:("ROR",ABSX),
0x80:("BRA",REL),0x82:("BRL",RELL),0x84:("STY",DP),0x86:("STX",DP),0x88:("DEY",IMP),0x8A:("TXA",IMP),
0x8B:("PHB",IMP),0x8C:("STY",ABS),0x8E:("STX",ABS),0x90:("BCC",REL),0x94:("STY",DPX),0x96:("STX",DPY),
0x98:("TYA",IMP),0x9A:("TXS",IMP),0x9B:("TXY",IMP),0x9C:("STZ",ABS),0x9E:("STZ",ABSX),
0xA0:("LDY",IMM_X),0xA2:("LDX",IMM_X),0xA4:("LDY",DP),0xA6:("LDX",DP),0xA8:("TAY",IMP),0xAA:("TAX",IMP),
0xAB:("PLB",IMP),0xAC:("LDY",ABS),0xAE:("LDX",ABS),0xB0:("BCS",REL),0xB4:("LDY",DPX),0xB6:("LDX",DPY),
0xB8:("CLV",IMP),0xBA:("TSX",IMP),0xBB:("TYX",IMP),0xBC:("LDY",ABSX),0xBE:("LDX",ABSY),
0xC0:("CPY",IMM_X),0xC2:("REP",IMM8),0xC4:("CPY",DP),0xC6:("DEC",DP),0xC8:("INY",IMP),0xCA:("DEX",IMP),
0xCB:("WAI",IMP),0xCC:("CPY",ABS),0xCE:("DEC",ABS),0xD0:("BNE",REL),0xD4:("PEI",DP),0xD6:("DEC",DPX),
0xD8:("CLD",IMP),0xDA:("PHX",IMP),0xDB:("STP",IMP),0xDC:("JML",ABSIL),0xDE:("DEC",ABSX),
0xE0:("CPX",IMM_X),0xE2:("SEP",IMM8),0xE4:("CPX",DP),0xE6:("INC",DP),0xE8:("INX",IMP),0xEA:("NOP",IMP),
0xEB:("XBA",IMP),0xEC:("CPX",ABS),0xEE:("INC",ABS),0xF0:("BEQ",REL),0xF4:("PEA",ABS),0xF6:("INC",DPX),
0xF8:("SED",IMP),0xFA:("PLX",IMP),0xFB:("XCE",IMP),0xFC:("JSR",ABSIX),0xFE:("INC",ABSX),
}
for k, v in misc.items(): T[k] = v
assert len(T) == 256, len(T)

FMT = {IMP:"{n}", ACC:"{n} A", IMM8:"{n} #${v:02X}", DP:"{n} ${v:02X}", DPX:"{n} ${v:02X},X",
       DPY:"{n} ${v:02X},Y", DPI:"{n} (${v:02X})", DPIL:"{n} [${v:02X}]", DPIX:"{n} (${v:02X},X)",
       DPIY:"{n} (${v:02X}),Y", DPILY:"{n} [${v:02X}],Y", ABS:"{n} ${v:04X}", ABSX:"{n} ${v:04X},X",
       ABSY:"{n} ${v:04X},Y", ABSL:"{n} ${v:06X}", ABSLX:"{n} ${v:06X},X", ABSI:"{n} (${v:04X})",
       ABSIX:"{n} (${v:04X},X)", ABSIL:"{n} [${v:04X}]", SR:"{n} ${v:02X},S", SRIY:"{n} (${v:02X},S),Y"}

def rom_off(addr):
    b, a = addr >> 16, addr & 0xFFFF
    b &= 0x7F
    if b >= 0x7E: return None
    if a >= 0x8000: return ((b & 0x3F) * 0x8000 + (a - 0x8000)) if (b & 0x3F) < 0x20 else None
    if b >= 0x40 and b < 0x60: return ((b & 0x1F) * 0x8000 + a) if False else None
    return None

class Dis:
    def __init__(self, rom):
        self.rom = rom
        self.ins = {}          # pc -> (bytes, text, m, x)
        self.labels = defaultdict(set)   # pc -> {"sub","jmp","br"}
        self.calls = defaultdict(set)    # callee -> callers
        self.hw = defaultdict(set)       # hw reg -> pcs accessing it
        self.unresolved = []             # indirect jumps
        self.seen_state = set()
        self.tables = {}
        self.tblstarts = set()

    def run(self, entries):
        q = deque((e, m, x) for e, m, x in entries)
        while q:
            pc, m, x = q.popleft()
            while True:
                if (pc, m, x) in self.seen_state: break
                self.seen_state.add((pc, m, x))
                off = rom_off(pc)
                if off is None or off >= len(self.rom): break
                opc = self.rom[off]
                name, mode = T[opc]
                if mode == IMM_M: size = 2 if m else 3
                elif mode == IMM_X: size = 2 if x else 3
                else: size = SIZE[mode]
                raw = self.rom[off:off+size]
                v = int.from_bytes(raw[1:], 'little') if size > 1 else 0
                bank = pc & 0xFF0000
                nxt = bank | ((pc + size) & 0xFFFF)
                if mode in (REL, RELL):
                    disp = v - (0x100 if size == 2 and v >= 0x80 else 0) if size == 2 else (v - 0x10000 if v >= 0x8000 else v)
                    tgt = bank | ((pc + size + disp) & 0xFFFF)
                    text = f"{name} ${tgt & 0xFFFF:04X}"
                elif mode == BLK:
                    text = f"{name} ${raw[2]:02X},${raw[1]:02X}"
                elif mode in (IMM_M, IMM_X):
                    text = f"{name} #${v:0{(size-1)*2}X}"
                else:
                    text = FMT[mode].format(n=name, v=v)
                self.ins[pc] = (raw.hex(), text, m, x)
                # hardware register refs
                if mode in (ABS, ABSX, ABSY) and (0x2100 <= v < 0x2200 or 0x4200 <= v < 0x4400) and name not in ("JSR","JMP","PEA"):
                    self.hw[v].add(pc)
                if mode in (ABSL, ABSLX) and name not in ("JSL","JML"):
                    b = (v >> 16) & 0x7F
                    if 0x30 <= b <= 0x3F and (v & 0xFFFF) >= 0x8000:
                        self.hw[("DSP4", v & 0xFFFF)].add(pc)
                    elif b < 0x40 and (0x2100 <= (v & 0xFFFF) < 0x2200 or 0x4200 <= (v & 0xFFFF) < 0x4400):
                        self.hw[v & 0xFFFF].add(pc)
                # flags
                if name == "REP":
                    if v & 0x20: m = 0
                    if v & 0x10: x = 0
                elif name == "SEP":
                    if v & 0x20: m = 1
                    if v & 0x10: x = 1
                # flow
                if name in ("RTS","RTL","RTI","STP","BRK","COP"): break
                if mode == REL or mode == RELL:
                    if name == "PER": pc = nxt; continue
                    self.labels[tgt].add("br"); q.append((tgt, m, x))
                    if name in ("BRA","BRL"): break
                    pc = nxt; continue
                if name == "JSR" and mode == ABS:
                    t = bank | v; self.labels[t].add("sub"); self.calls[t].add(pc); q.append((t, m, x))
                elif name == "JSL":
                    t = v
                    if (t >> 16) & 0x7F < 0x7E: self.labels[t].add("sub"); self.calls[t].add(pc); q.append((t, m, x))
                elif name == "JMP" and mode == ABS:
                    t = bank | v; self.labels[t].add("jmp"); q.append((t, m, x)); break
                elif name == "JML" and mode == ABSL:
                    self.labels[v].add("jmp"); q.append((v, m, x)); break
                elif mode == ABSIX:
                    # jump table: read 16-bit entries in same bank
                    tbl = bank | v; n = 0; tgts = []
                    while n < 128:
                        o = rom_off(tbl + 2*n)
                        if o is None or (tbl + 2*n) in self.ins or (tbl+2*n) in self.tblstarts: break
                        e = int.from_bytes(self.rom[o:o+2], 'little')
                        if e < 0x8000: break
                        t = bank | e
                        if t > tbl and t < tbl + 2*n + 2: break
                        tgts.append(t); n += 1
                    self.tables[pc] = (tbl, tgts)
                    self.tblstarts.add(tbl)
                    for t in tgts:
                        self.labels[t].add("sub" if name == "JSR" else "jmp"); q.append((t, m, x))
                    if name != "JSR": break
                elif name in ("JMP","JML"):
                    self.unresolved.append(pc)
                    break
                pc = nxt

def main():
    rom = open(sys.argv[1], 'rb').read()
    out = sys.argv[2]; os.makedirs(out, exist_ok=True)
    d = Dis(rom)
    entries = [(0x008002, 1, 1)]
    for e in sys.argv[3:]:
        d_, m_, x_ = e.split(':'); entries.append((int(d_, 16), int(m_), int(x_)))
    d.run(entries)
    with open(os.path.join(out, "disasm.asm"), "w") as f:
        prev = None
        for pc in sorted(d.ins):
            raw, text, m, x = d.ins[pc]
            if prev is not None and pc != prev: f.write("\n")
            if pc in d.labels:
                kind = "sub" if "sub" in d.labels[pc] else ("loc" if "jmp" in d.labels[pc] else "br")
                if kind != "br" or prev != pc:
                    f.write(f"\n{kind}_{pc:06X}:" + (f"   ; called from {len(d.calls[pc])} site(s)" if d.calls[pc] else "") + "\n")
                else:
                    f.write(f".{pc:06X}:\n")
            f.write(f"  {pc:02X}:{pc & 0xFFFF:04X}  {raw:<10} {text:<22} ; m{m}x{x}\n" if False else
                    f"  ${pc>>16:02X}:{pc & 0xFFFF:04X}  {raw:<10} {text:<22}; m{m} x{x}\n")
            prev = (pc & 0xFF0000) | ((pc + len(raw)//2) & 0xFFFF)
    covered = bytearray(len(rom))
    for pc, (raw, *_r) in d.ins.items():
        o = rom_off(pc)
        for i in range(len(raw)//2):
            if o + i < len(rom): covered[o+i] = 1
    stats = {
        "instructions": len(d.ins), "subroutines": sum(1 for l in d.labels.values() if "sub" in l),
        "code_bytes": sum(covered), "unresolved_indirect": [f"{p:06X}" for p in d.unresolved],
        "per_bank_code_bytes": {f"{b:02X}": sum(covered[b*0x8000:(b+1)*0x8000]) for b in range(len(rom)//0x8000)},
        "jump_tables": {f"{p:06X}": [f"{t[0]:06X}", len(t[1])] for p, t in d.tables.items()},
        "hw_regs": {(f"DSP4:{k[1]:04X}" if isinstance(k, tuple) else f"{k:04X}"): sorted(f"{p:06X}" for p in v) for k, v in d.hw.items()},
    }
    json.dump(stats, open(os.path.join(out, "stats.json"), "w"), indent=1)
    open(os.path.join(out, "coverage.bin"), "wb").write(covered)
    print(json.dumps({k: v for k, v in stats.items() if k != "hw_regs"}, indent=1))
    print("DSP4 refs:", {k: len(v) for k, v in stats["hw_regs"].items() if k.startswith("DSP4")})

if __name__ == "__main__":
    main()
