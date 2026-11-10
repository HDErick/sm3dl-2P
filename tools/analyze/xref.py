#!/usr/bin/env python3
"""xref.py <extract dir> <addr hex> [range bytes]: code that refers to an address (ARM): literal
pool words, adr (add/sub rd, pc, #k) and `ldr rX, =k` + `add rd, pc, rX`. With a range, any
target in [addr, addr + range)."""
import struct, sys
code = open(sys.argv[1] + '/code.bin', 'rb').read()
T = 0x100000
lo = int(sys.argv[2], 16); hi = lo + (int(sys.argv[3]) if len(sys.argv) > 3 else 1)
text = len(code)
def imm(w):
    rot = 2 * ((w >> 8) & 0xF); v = w & 0xFF
    return ((v >> rot) | (v << (32 - rot))) & 0xFFFFFFFF if rot else v
for o in range(0, text - 3, 4):
    w = struct.unpack_from('<I', code, o)[0]; a = T + o
    if lo <= (w & ~1) < hi: print('%08X literal %08X' % (a, w))
    if (w & 0x0FFF0000) == 0x028F0000 and lo <= a + 8 + imm(w) < hi: print('%08X adr +' % a)
    if (w & 0x0FFF0000) == 0x024F0000 and lo <= a + 8 - imm(w) < hi: print('%08X adr -' % a)
    if (w & 0x0FFF0FF0) == 0x008F0000:
        rm = w & 15
        for back in range(4, 64, 4):
            if o - back < 0: break
            v = struct.unpack_from('<I', code, o - back)[0]
            if (v & 0x0FFFF000) == (0x059F0000 | (rm << 12)):
                la = o - back + 8 + (v & 0xFFF)
                if la + 4 <= len(code):
                    k = struct.unpack_from('<I', code, la)[0]
                    if lo <= (a + 8 + k) & 0xFFFFFFFF < hi: print('%08X ldr+add pc (ldr at %08X)' % (a, T + o - back))
                break
