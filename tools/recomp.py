"""65816 -> C static translator for Top Gear 3000.

Generates C that is cycle-exact with the project's interpreter (emu/cpu.c):
every instruction becomes
    gen_pre(addr);                       // hardware events + interrupts, like machine_step
    C.cycles += fetch + io; S.mdr = ...; // same costs and open-bus value as the interpreter
    <operation>                          // same semantics, via cpu.c's exported x_* helpers
so a run with generated code in charge stays bit-identical to the interpreter.
Anything unusual (RTI, BRK, XCE, unknown flag state, indirect jumps to unknown
targets, stack tricks) hands control back to the interpreter at that exact point.

usage: python3 tools/recomp.py ROM out/entries.json out/stats.json port/gen/tg3k_gen.c
"""
import sys, json

IMP, IMM_M, IMM_X, IMM8, DP, DPX, DPY, DPI, DPIL, DPIX, DPIY, DPILY, ABS, ABSX, ABSY, \
ABSL, ABSLX, ABSI, ABSIX, ABSIL, REL, RELL, SR, SRIY, BLK, ACC = range(26)
SIZE = {IMP:1, ACC:1, IMM8:2, DP:2, DPX:2, DPY:2, DPI:2, DPIL:2, DPIX:2, DPIY:2, DPILY:2,
        ABS:3, ABSX:3, ABSY:3, ABSL:4, ABSLX:4, ABSI:3, ABSIX:3, ABSIL:3, REL:2, RELL:3,
        SR:2, SRIY:2, BLK:3}

# ---- operand-size and EA helpers ----
ALU = {0x00: 'x_ora', 0x20: 'x_and', 0x40: 'x_eor', 0x60: 'x_adc', 0xA0: 'x_lda', 0xC0: 'x_cmpa', 0xE0: 'x_sbc'}
ALU_MODES = {0x01: DPIX, 0x03: SR, 0x05: DP, 0x07: DPIL, 0x09: IMM_M, 0x0D: ABS, 0x0F: ABSL, 0x11: DPIY,
             0x12: DPI, 0x13: SRIY, 0x15: DPX, 0x17: DPILY, 0x19: ABSY, 0x1D: ABSX, 0x1F: ABSLX}

def ea(mode, v):
    return {DP: f'xa_dp(0x{v:02X})', DPX: f'xa_dpx(0x{v:02X})', DPY: f'xa_dpy(0x{v:02X})',
            DPI: f'xa_dpi(0x{v:02X})', DPIL: f'xa_dpil(0x{v:02X})', DPIX: f'xa_dpix(0x{v:02X})',
            DPIY: f'xa_dpiy(0x{v:02X})', DPILY: f'xa_dpily(0x{v:02X})', ABS: f'xa_abs(0x{v:04X})',
            ABSX: f'xa_absx(0x{v:04X})', ABSY: f'xa_absy(0x{v:04X})', ABSL: f'xa_long(0x{v:06X})',
            ABSLX: f'xa_longx(0x{v:06X})', SR: f'xa_sr(0x{v:02X})', SRIY: f'xa_sriy(0x{v:02X})'}[mode]

# (name, mode) for every opcode, matching the interpreter's decoding
T = {}
for base, fn in ALU.items():
    for lo, mode in ALU_MODES.items():
        T[base + lo] = (fn, mode)
for lo, mode in ALU_MODES.items():
    if lo != 0x09: T[0x80 + lo] = ('STA', mode)
T[0x89] = ('BITI', IMM_M)
misc = {
 0x00:('BRK',IMM8),0x02:('COP',IMM8),0x04:('TSB',DP),0x06:('ASL',DP),0x08:('PHP',IMP),0x0A:('ASLA',ACC),
 0x0B:('PHD',IMP),0x0C:('TSB',ABS),0x0E:('ASL',ABS),0x10:('BPL',REL),0x14:('TRB',DP),0x16:('ASL',DPX),
 0x18:('CLC',IMP),0x1A:('INCA',ACC),0x1B:('TCS',IMP),0x1C:('TRB',ABS),0x1E:('ASL',ABSX),
 0x20:('JSR',ABS),0x22:('JSL',ABSL),0x24:('BIT',DP),0x26:('ROL',DP),0x28:('PLP',IMP),0x2A:('ROLA',ACC),
 0x2B:('PLD',IMP),0x2C:('BIT',ABS),0x2E:('ROL',ABS),0x30:('BMI',REL),0x34:('BIT',DPX),0x36:('ROL',DPX),
 0x38:('SEC',IMP),0x3A:('DECA',ACC),0x3B:('TSC',IMP),0x3C:('BIT',ABSX),0x3E:('ROL',ABSX),
 0x40:('RTI',IMP),0x42:('WDM',IMM8),0x44:('MVP',BLK),0x46:('LSR',DP),0x48:('PHA',IMP),0x4A:('LSRA',ACC),
 0x4B:('PHK',IMP),0x4C:('JMP',ABS),0x4E:('LSR',ABS),0x50:('BVC',REL),0x54:('MVN',BLK),0x56:('LSR',DPX),
 0x58:('CLI',IMP),0x5A:('PHY',IMP),0x5B:('TCD',IMP),0x5C:('JML',ABSL),0x5E:('LSR',ABSX),
 0x60:('RTS',IMP),0x62:('PER',RELL),0x64:('STZ',DP),0x66:('ROR',DP),0x68:('PLA',IMP),0x6A:('RORA',ACC),
 0x6B:('RTL',IMP),0x6C:('JMPI',ABSI),0x6E:('ROR',ABS),0x70:('BVS',REL),0x74:('STZ',DPX),0x76:('ROR',DPX),
 0x78:('SEI',IMP),0x7A:('PLY',IMP),0x7B:('TDC',IMP),0x7C:('JMPIX',ABSIX),0x7E:('ROR',ABSX),
 0x80:('BRA',REL),0x82:('BRL',RELL),0x84:('STY',DP),0x86:('STX',DP),0x88:('DEY',IMP),0x8A:('TXA',IMP),
 0x8B:('PHB',IMP),0x8C:('STY',ABS),0x8E:('STX',ABS),0x90:('BCC',REL),0x94:('STY',DPX),0x96:('STX',DPY),
 0x98:('TYA',IMP),0x9A:('TXS',IMP),0x9B:('TXY',IMP),0x9C:('STZ',ABS),0x9E:('STZ',ABSX),
 0xA0:('LDY',IMM_X),0xA2:('LDX',IMM_X),0xA4:('LDY',DP),0xA6:('LDX',DP),0xA8:('TAY',IMP),0xAA:('TAX',IMP),
 0xAB:('PLB',IMP),0xAC:('LDY',ABS),0xAE:('LDX',ABS),0xB0:('BCS',REL),0xB4:('LDY',DPX),0xB6:('LDX',DPY),
 0xB8:('CLV',IMP),0xBA:('TSX',IMP),0xBB:('TYX',IMP),0xBC:('LDY',ABSX),0xBE:('LDX',ABSY),
 0xC0:('CPY',IMM_X),0xC2:('REP',IMM8),0xC4:('CPY',DP),0xC6:('DEC',DP),0xC8:('INY',IMP),0xCA:('DEX',IMP),
 0xCB:('WAI',IMP),0xCC:('CPY',ABS),0xCE:('DEC',ABS),0xD0:('BNE',REL),0xD4:('PEI',DP),0xD6:('DEC',DPX),
 0xD8:('CLD',IMP),0xDA:('PHX',IMP),0xDB:('STP',IMP),0xDC:('JMLI',ABSIL),0xDE:('DEC',ABSX),
 0xE0:('CPX',IMM_X),0xE2:('SEP',IMM8),0xE4:('CPX',DP),0xE6:('INC',DP),0xE8:('INX',IMP),0xEA:('NOP',IMP),
 0xEB:('XBA',IMP),0xEC:('CPX',ABS),0xEE:('INC',ABS),0xF0:('BEQ',REL),0xF4:('PEA',ABS),0xF6:('INC',DPX),
 0xF8:('SED',IMP),0xFA:('PLX',IMP),0xFB:('XCE',IMP),0xFC:('JSRIX',ABSIX),0xFE:('INC',ABSX),
}
T.update(misc)
assert len(T) == 256

BRANCH_COND = {'BPL': '!(C.p & 0x80)', 'BMI': '(C.p & 0x80)', 'BVC': '!(C.p & 0x40)', 'BVS': '(C.p & 0x40)',
               'BCC': '!(C.p & 0x01)', 'BCS': '(C.p & 0x01)', 'BNE': '!(C.p & 0x02)', 'BEQ': '(C.p & 0x02)', 'BRA': '1'}
RMW = {'ASL': 'x_asl', 'LSR': 'x_lsr', 'ROL': 'x_rol', 'ROR': 'x_ror', 'INC': 'x_inc', 'DEC': 'x_dec'}
RMWA = {'ASLA': 'x_asla()', 'LSRA': 'x_lsra()', 'ROLA': 'x_rola()', 'RORA': 'x_rora()', 'INCA': 'x_inca()', 'DECA': 'x_deca()'}

def rom_off(addr):
    b, a = (addr >> 16) & 0x7F, addr & 0xFFFF
    if b >= 0x40 or a < 0x8000 or b >= 0x20: return None
    return b * 0x8000 + (a - 0x8000)


class Gen:
    def __init__(self, rom, tables):
        self.rom = rom
        self.tables = tables                 # jump-table instruction pc -> list of targets
        self.entries = set()                 # all routines we generate (address)
        self.dyn = {}                        # indirect jump pc -> observed targets (runtime profile)

    def decode(self, pc, m, x):
        o = rom_off(pc)
        if o is None: return None
        op = self.rom[o]
        name, mode = T[op]
        size = (2 if m else 3) if mode == IMM_M else (2 if x else 3) if mode == IMM_X else SIZE[mode]
        raw = self.rom[o:o + size]
        v = int.from_bytes(raw[1:], 'little') if size > 1 else 0
        return op, name, mode, size, v, raw

    def function(self, entry, m, x):
        """Collect reachable instructions: key (pc, m, x, phpstack)"""
        insns = {}           # (pc,m,x) -> dict
        work = [(entry, m, x, ())]
        while work:
            pc, m_, x_, php = work.pop()
            key = (pc, m_, x_)
            if key in insns: continue
            d = self.decode(pc, m_, x_)
            if d is None:
                insns[key] = {'bail': True, 'pc': pc, 'm': m_, 'x': x_}
                continue
            op, name, mode, size, v, raw = d
            ins = {'pc': pc, 'm': m_, 'x': x_, 'op': op, 'name': name, 'mode': mode, 'size': size, 'v': v,
                   'raw': raw, 'php': php, 'succ': []}
            insns[key] = ins
            bank = pc & 0xFF0000
            nxt = bank | ((pc + size) & 0xFFFF)
            nm, nx, nphp = m_, x_, php
            if name == 'REP':
                if v & 0x20: nm = 0
                if v & 0x10: nx = 0
            elif name == 'SEP':
                if v & 0x20: nm = 1
                if v & 0x10: nx = 1
            elif name == 'PHP':
                nphp = php + ((m_, x_),)
            elif name == 'PLP':
                if php: nm, nx = php[-1]; nphp = php[:-1]; ins['plp_expect'] = (nm, nx)
                else: ins['plp_unknown'] = True
            ins['next'] = (nxt, nm, nx)
            def go(t, mm=nm, xx=nx):
                ins['succ'].append((t, mm, xx)); work.append((t, mm, xx, nphp))
            if name in BRANCH_COND or name == 'BRL':
                if name == 'BRL': disp = v - 0x10000 if v >= 0x8000 else v
                else: disp = v - 0x100 if v >= 0x80 else v
                tgt = bank | ((pc + size + disp) & 0xFFFF)
                ins['target'] = tgt
                go(tgt)
                if name not in ('BRA', 'BRL'): go(nxt)
            elif name == 'JMP':
                ins['target'] = bank | v; go(bank | v)
            elif name == 'JML':
                ins['target'] = v; go(v)
            elif name in ('JMPI', 'JMLI'):
                for t in self.dyn.get(pc, []): go(t)
            elif name == 'JMPIX':
                tg = sorted(set(self.tables.get(pc, []) + self.dyn.get(pc, [])))
                ins['targets'] = tg
                for t in tg: go(t)
            elif name in ('RTS', 'RTL'):
                for t in self.dyn.get(pc, []): go(t)
            elif name in ('RTI', 'BRK', 'COP', 'STP', 'XCE'):
                pass
            elif name == 'PLP' and ins.get('plp_unknown'):
                pass
            else:
                go(nxt)
        return insns

    def emit_function(self, entry, mxs, out):
        insns = {}
        for k in mxs:
            insns.update(self.function(entry, (k >> 1) & 1, k & 1))
        f = f'G_{entry:06X}'
        L = lambda pc, mm, xx: f'L_{pc:06X}_{mm}{xx}'
        out.append(f'void {f}(void) {{')
        out.append(f'    u16 s_entry = C.s;')
        out.append(f'    if (C.e) {{ gen_bail(s_entry); return; }}')
        out.append(f'    switch ((C.p >> 4) & 3) {{')
        for k in mxs:
            out.append(f'    case {k}: goto {L(entry, (k >> 1) & 1, k & 1)};')
        out.append(f'    default: gen_bail(s_entry); return; }}')
        order = sorted(insns.keys())
        for i, key in enumerate(order):
            ins = insns[key]
            pc, mm, xx = key
            out.append(f'{L(pc, mm, xx)}:')
            if ins.get('bail'):
                out.append(f'    gen_pre(0x{pc:06X}); gen_bail(s_entry); return;')
                continue
            name, mode, v, size, op = ins['name'], ins['mode'], ins['v'], ins['size'], ins['op']
            bank = pc & 0xFF0000
            nxt = bank | ((pc + size) & 0xFFFF)
            pre = f'    gen_pre(0x{pc:06X});'
            if name in ('BRK', 'COP', 'STP', 'XCE'):
                out.append(pre + ' gen_bail(s_entry); return;')
                continue
            lastbyte = ins['raw'][-1]
            cyc = f'    C.cycles += gen_fetch_cycles(0x{pc:06X}, {size}) + {6 * IO[op]}; S.mdr = 0x{lastbyte:02X}; cpu_last_op = 0x{op:02X};'
            out.append(pre)
            out.append(cyc)
            body, flow = self.semantics(ins, L, nxt)
            for b in body: out.append('    ' + b)
            # control flow
            if flow is None:
                nm, nx = ins['next'][1], ins['next'][2]
                if name == 'PLP':
                    if ins.get('plp_unknown'):
                        out.append(f'    C.pc = 0x{nxt & 0xFFFF:04X}; gen_bail(s_entry); return;')
                        continue
                    em, ex = ins['plp_expect']
                    out.append(f'    if ((C.p & 0x30) != 0x{(em << 5) | (ex << 4):02X}) {{ C.pc = 0x{nxt & 0xFFFF:04X}; gen_bail(s_entry); return; }}')
                nkey = (nxt, nm, nx)
                if i + 1 >= len(order) or order[i + 1] != nkey:
                    out.append(f'    goto {L(nxt, nm, nx)};')
            else:
                for fl in flow: out.append('    ' + fl)
        out.append('}')
        out.append('')
        return len(insns)

    def semantics(self, ins, L, nxt):
        """returns (body lines, flow lines or None for fallthrough)"""
        name, mode, v, op, pc = ins['name'], ins['mode'], ins['v'], ins['op'], ins['pc']
        m, x = ins['m'], ins['x']
        nm, nx = ins['next'][1], ins['next'][2]
        bank = pc & 0xFF0000
        cont = (pc + ins['size']) & 0xFFFF
        if name in ALU.values():
            arg = f'0x{v:X}' if mode == IMM_M else f'x_ldm({ea(mode, v)})'
            return [f'{name}({arg});'], None
        if name == 'STA': return [f'x_stm({ea(mode, v)}, C.a);'], None
        if name == 'STZ': return [f'x_stm({ea(mode, v)}, 0);'], None
        if name == 'STX': return [f'x_stx({ea(mode, v)}, C.x);'], None
        if name == 'STY': return [f'x_stx({ea(mode, v)}, C.y);'], None
        if name == 'BITI': return [f'x_bit(0x{v:X}, 1);'], None
        if name == 'BIT': return [f'x_bit(x_ldm({ea(mode, v)}), 0);'], None
        if name in RMW: return [f'{RMW[name]}({ea(mode, v)});'], None
        if name in RMWA: return [RMWA[name] + ';'], None
        if name == 'TSB': return [f'x_tsb({ea(mode, v)});'], None
        if name == 'TRB': return [f'x_trb({ea(mode, v)});'], None
        if name in ('LDX', 'LDY'):
            setter = 'x_ldx_x' if name == 'LDX' else 'x_ldx_y'
            arg = f'0x{v:X}' if mode == IMM_X else f'x_ldx({ea(mode, v)})'
            return [f'{setter}({arg});'], None
        if name in ('CPX', 'CPY'):
            reg = 'C.x' if name == 'CPX' else 'C.y'
            arg = f'0x{v:X}' if mode == IMM_X else f'x_ldx({ea(mode, v)})'
            return [f'x_cmp({reg}, {arg}, C.p & 0x10);'], None
        simple = {
            'INX': 'x_ldx_x((C.p & 0x10) ? ((C.x + 1) & 0xFF) : (u16)(C.x + 1));',
            'INY': 'x_ldx_y((C.p & 0x10) ? ((C.y + 1) & 0xFF) : (u16)(C.y + 1));',
            'DEX': 'x_ldx_x((C.p & 0x10) ? ((C.x - 1) & 0xFF) : (u16)(C.x - 1));',
            'DEY': 'x_ldx_y((C.p & 0x10) ? ((C.y - 1) & 0xFF) : (u16)(C.y - 1));',
            'TAX': 'x_ldx_x((C.p & 0x10) ? (C.a & 0xFF) : C.a);',
            'TAY': 'x_ldx_y((C.p & 0x10) ? (C.a & 0xFF) : C.a);',
            'TXA': 'x_lda((C.p & 0x20) ? (C.x & 0xFF) : C.x);',
            'TYA': 'x_lda((C.p & 0x20) ? (C.y & 0xFF) : C.y);',
            'TXY': 'x_ldx_y(C.x);', 'TYX': 'x_ldx_x(C.y);',
            'TSX': 'x_ldx_x((C.p & 0x10) ? (C.s & 0xFF) : C.s);',
            'TXS': 'C.s = C.e ? (0x100 | (C.x & 0xFF)) : C.x;',
            'TCD': 'C.d = C.a; x_setnz16(C.d);', 'TDC': 'C.a = C.d; x_setnz16(C.a);',
            'TCS': 'C.s = C.e ? (0x100 | (C.a & 0xFF)) : C.a;', 'TSC': 'C.a = C.s; x_setnz16(C.a);',
            'XBA': 'C.a = (C.a >> 8) | (C.a << 8); x_setnz8(C.a & 0xFF);',
            'CLC': 'C.p &= ~0x01;', 'SEC': 'C.p |= 0x01;', 'CLI': 'C.p &= ~0x04;', 'SEI': 'C.p |= 0x04;',
            'CLD': 'C.p &= ~0x08;', 'SED': 'C.p |= 0x08;', 'CLV': 'C.p &= ~0x40;',
            'REP': f'C.p &= ~0x{v:02X}; x_fix_x();', 'SEP': f'C.p |= 0x{v:02X}; x_fix_x();',
            'PHA': 'if (C.p & 0x20) x_push8(C.a); else x_push16(C.a);',
            'PLA': 'if (C.p & 0x20) x_lda(x_pull8()); else x_lda(x_pull16());',
            'PHX': 'if (C.p & 0x10) x_push8(C.x); else x_push16(C.x);',
            'PLX': 'x_ldx_x((C.p & 0x10) ? x_pull8() : x_pull16());',
            'PHY': 'if (C.p & 0x10) x_push8(C.y); else x_push16(C.y);',
            'PLY': 'x_ldx_y((C.p & 0x10) ? x_pull8() : x_pull16());',
            'PHP': 'x_push8(C.p);', 'PLP': 'C.p = x_pull8(); x_fix_x();',
            'PHB': 'x_push8(C.db);', 'PLB': 'C.db = x_pull8(); x_setnz8(C.db);',
            'PHK': 'x_push8(C.pb);', 'PHD': 'x_push16(C.d);', 'PLD': 'C.d = x_pull16(); x_setnz16(C.d);',
            'PEA': f'x_push16(0x{v:04X});', 'PEI': f'x_push16(x_rd16b0((u16)(C.d + 0x{v:02X})));',
            'PER': f'x_push16((u16)(0x{cont:04X} + 0x{v:04X}));',
            'NOP': '', 'WDM': '', 'WAI': 'C.wai = 1;',
        }
        if name in simple: return ([simple[name]] if simple[name] else []), None
        if name in BRANCH_COND:
            t = ins['target']
            if name == 'BRA': return [], [f'C.cycles += 6; goto {L(t, nm, nx)};']
            return [], [f'if ({BRANCH_COND[name]}) {{ C.cycles += 6; goto {L(t, nm, nx)}; }}', f'goto {L(bank | cont, nm, nx)};']
        if name == 'BRL': return [], [f'goto {L(ins["target"], nm, nx)};']
        if name == 'JMP': return [], [f'goto {L(ins["target"], nm, nx)};']
        if name == 'JML': return [], [f'goto {L(ins["target"], nm, nx)};']
        if name in ('JMPI', 'JMLI'):
            lines = [f'C.pc = x_rd16b0(0x{v:04X});'] if name == 'JMPI' else [f'{{ u32 t = x_rd24b0(0x{v:04X}); C.pc = t; C.pb = t >> 16; }}']
            fl = ['switch (((u32)C.pb << 16) | C.pc) {']
            for tg in sorted(set(self.dyn.get(pc, []))):
                fl.append(f'  case 0x{tg:06X}: goto {L(tg, nm, nx)};')
            fl.append('  default: gen_bail(s_entry); return; }')
            return lines, fl
        if name == 'JMPIX':
            lines = [f'{{ u16 t = x_rd16(((u32)C.pb << 16) | (u16)(0x{v:04X} + C.x));', '  switch (t) {']
            seen = set()
            for tg in ins.get('targets', []):
                if tg & 0xFFFF in seen: continue
                seen.add(tg & 0xFFFF)
                lines.append(f'  case 0x{tg & 0xFFFF:04X}: goto {L(tg, nm, nx)};')
            lines += ['  default: C.pc = t; gen_bail(s_entry); return; } }']
            return [], lines
        if name == 'JSR':
            tgt = bank | v
            return [f'x_push16(0x{(pc + 2) & 0xFFFF:04X});'], [
                f'{{ u16 sb = C.s + 2; C.pc = 0x{v:04X}; gen_call(0x{tgt:06X}, sb);',
                f'  if (C.s < sb) gen_run_until_s(sb); if (C.pc != 0x{cont:04X} || C.pb != 0x{bank >> 16:02X} || C.s != sb) {{ gen_bail(s_entry); return; }} }}',
                f'goto {L(bank | cont, nm, nx)};']
        if name == 'JSRIX':
            return [f'x_push16(0x{(pc + 2) & 0xFFFF:04X});'], [
                f'{{ u16 sb = C.s + 2; u16 t = x_rd16(((u32)C.pb << 16) | (u16)(0x{v:04X} + C.x)); C.pc = t;',
                f'  gen_call(((u32)C.pb << 16) | t, sb);',
                f'  if (C.s < sb) gen_run_until_s(sb); if (C.pc != 0x{cont:04X} || C.pb != 0x{bank >> 16:02X} || C.s != sb) {{ gen_bail(s_entry); return; }} }}',
                f'goto {L(bank | cont, nm, nx)};']
        if name == 'JSL':
            return [f'x_push8(C.pb); x_push16(0x{(pc + 3) & 0xFFFF:04X});'], [
                f'{{ u16 sb = C.s + 3; C.pc = 0x{v & 0xFFFF:04X}; C.pb = 0x{v >> 16:02X}; gen_call(0x{v:06X}, sb);',
                f'  if (C.s < sb) gen_run_until_s(sb); if (C.pc != 0x{cont:04X} || C.pb != 0x{bank >> 16:02X} || C.s != sb) {{ gen_bail(s_entry); return; }} }}',
                f'goto {L(bank | cont, nm, nx)};']
        if name in ('RTS', 'RTL'):
            body = ['C.pc = x_pull16() + 1;'] if name == 'RTS' else ['C.pc = x_pull16() + 1; C.pb = x_pull8();']
            fl = ['if (C.s <= s_entry) {  /* used as a computed jump, still inside this routine */', '  switch (((u32)C.pb << 16) | C.pc) {']
            for tg in sorted(set(self.dyn.get(pc, []))):
                fl.append(f'  case 0x{tg:06X}: goto {L(tg, nm, nx)};')
            fl += ['  default: gen_bail(s_entry); return; } }', 'return;']
            return body, fl
        if name == 'RTI': return ['C.p = x_pull8(); x_fix_x(); C.pc = x_pull16(); if (!C.e) C.pb = x_pull8();'], ['if (C.s <= s_entry) { gen_bail(s_entry); return; }', 'return;']
        if name in ('MVN', 'MVP'):
            dst, src = v & 0xFF, v >> 8
            step = '++' if name == 'MVN' else '--'
            return [f'C.db = 0x{dst:02X}; x_wr((0x{dst:02X} << 16) | C.y, x_rd((0x{src:02X} << 16) | C.x));',
                    f'C.x{step}; C.y{step}; if (C.p & 0x10) {{ C.x &= 0xFF; C.y &= 0xFF; }}',
                    'C.a--;'], [f'if (C.a != 0xFFFF) goto {L(pc, nm, nx)};', f'goto {L(bank | cont, nm, nx)};']
        raise ValueError(f'unhandled {name} at {pc:06X}')


# interpreter's internal-cycle table (must match emu/cpu.c)
IO = [0]*256
def load_io(path):
    src = open(path).read()
    a = src.index('io_cycles[256] = {') + len('io_cycles[256] = {')
    b = src.index('};', a)
    vals = [int(t) for t in src[a:b].replace('\n', ' ').split(',') if t.strip()]
    assert len(vals) == 256
    IO[:] = vals


def main():
    rom = open(sys.argv[1], 'rb').read()
    entries = json.load(open(sys.argv[2]))
    stats = json.load(open(sys.argv[3]))
    load_io(sys.argv[5] if len(sys.argv) > 5 else 'emu/cpu.c')
    # jump tables: recompute targets from the ROM using the disassembler's table addresses/counts
    tables = {}
    for pcs, (tbl, n) in stats.get('jump_tables', {}).items():
        pc = int(pcs, 16); t = int(tbl, 16); o = rom_off(t)
        if o is None: continue
        tables[pc] = [(pc & 0xFF0000) | int.from_bytes(rom[o + 2 * i:o + 2 * i + 2], 'little') for i in range(n)]
    g = Gen(rom, tables)
    handlers = set()
    for path in [a for a in sys.argv[7:]]:
        for line in open(path):
            p = line.split()
            if p[0] == 'I': g.dyn.setdefault(int(p[1], 16), []).append(int(p[2], 16))
            elif p[0] == 'H': handlers.add(int(p[1], 16))
    for h in handlers:
        entries['%06X' % h] = 0xF
    out = ['/* GENERATED by tools/recomp.py -- do not edit; see port/tg3k_port.c for hand translations */',
           '#include "gen_rt.h"', '']
    funcs = []
    total = 0
    skip = set(sys.argv[6].split(',')) if len(sys.argv) > 6 and sys.argv[6] else set()
    for a_s, flags in sorted(entries.items()):
        a = int(a_s, 16)
        if a_s in skip or rom_off(a) is None: continue
        mx = [k for k in range(4) if flags & (1 << k)]
        if not mx: continue
        try:
            body = []
            total += g.emit_function(a, mx, body)
        except ValueError as e:
            print('skip', a_s, e); continue
        out += body
        funcs.append(a)
    out.append('void gen_register_all(void) {')
    for a in funcs:
        if a in handlers: out.append(f'    gen_register_handler(0x{a:06X}, G_{a:06X});')
        else: out.append(f'    gen_register(0x{a:06X}, G_{a:06X});')
    out.append('}')
    hdr = ['/* GENERATED */', '#pragma once'] + [f'void G_{a:06X}(void);' for a in funcs]
    open(sys.argv[4], 'w').write('\n'.join(out) + '\n')
    open(sys.argv[4].replace('.c', '.h'), 'w').write('\n'.join(hdr) + '\n')
    print(f'{len(funcs)} functions, {total} instruction blocks')

if __name__ == '__main__':
    main()
