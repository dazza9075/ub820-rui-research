#!/usr/bin/env python3
"""mobjdump.py MovieObject.bdmv [--psr20]: disassemble Blu-ray HDMV movie objects (navigation commands).
Each command is 12 bytes: opcode word, dst, src. Register operands: bit 31 set = PSR (player status register),
else GPR. --psr20 prints only the objects that read PSR20 (the player region code: A=1, B=2, C=4)."""
import struct, sys
CMPS = {1: 'BC', 2: 'EQ', 3: 'NE', 4: 'GE', 5: 'GT', 6: 'LE', 7: 'LT'}
SETS = {1: 'Move', 2: 'Swap', 3: 'Add', 4: 'Sub', 5: 'Mul', 6: 'Div', 7: 'Mod', 8: 'Rnd', 9: 'And', 10: 'Or', 11: 'Xor',
        12: 'BitSet', 13: 'BitClr', 14: 'ShiftL', 15: 'ShiftR'}
def opnd(v, imm):
    if imm: return str(v)
    return f'PSR{v & 0x7f}' if v & 0x80000000 else f'GPR{v & 0xfff}'
def cmd(c):
    op, dst, src = struct.unpack('>III', c)
    cnt = op >> 29; grp = (op >> 27) & 3; sub = (op >> 24) & 7
    i1 = (op >> 23) & 1; i2 = (op >> 22) & 1; br = (op >> 16) & 15; cmpo = (op >> 8) & 15; seto = op & 31
    a, b = opnd(dst, i1), opnd(src, i2)
    if grp == 1: return f'if {a} {CMPS.get(cmpo, "?%d" % cmpo)} {b}:', (dst, src, i1, i2)
    if grp == 2 and sub == 0: return f'{SETS.get(seto, "set?%d" % seto)} {a}, {b}', (dst, src, i1, i2)
    if grp == 0:
        names = {0: {0: 'Nop', 1: 'GoTo', 2: 'Break'}, 1: {0: 'JumpObject', 1: 'JumpTitle', 2: 'CallObject', 3: 'CallTitle', 4: 'Resume'},
                 2: {0: 'PlayPL', 1: 'PlayPLatPI', 2: 'PlayPLatMK', 3: 'TerminatePL', 4: 'LinkPI', 5: 'LinkMK'}}
        n = names.get(sub, {}).get(br, f'branch{sub}.{br}')
        return f'{n} {a if cnt else ""} {b if cnt > 1 else ""}'.rstrip(), (dst, src, i1, i2)
    return f'grp{grp}.{sub} op={op:08x} {a} {b}', (dst, src, i1, i2)
def parse(path):
    d = open(path, 'rb').read(); assert d[:4] == b'MOBJ', 'not a MovieObject.bdmv'
    p = 40; ln, = struct.unpack('>I', d[p:p + 4]); p += 8; n, = struct.unpack('>H', d[p:p + 2]); p += 2
    objs = []
    for i in range(n):
        p += 2; nc, = struct.unpack('>H', d[p:p + 2]); p += 2
        objs.append([cmd(d[p + 12 * j:p + 12 * j + 12]) for j in range(nc)]); p += 12 * nc
    return objs
if __name__ == '__main__':
    objs = parse(sys.argv[1]); only = '--psr20' in sys.argv
    for i, o in enumerate(objs):
        if only and not any('PSR20' in t for t, _ in o): continue
        print(f'--- object {i} ({len(o)} commands)')
        for j, (t, _) in enumerate(o): print(f'  {j:3d}  {t}')
