#!/usr/bin/env python3
"""Expansion-audio test carts and NSFs, second pass (written for this review, public domain / CC0).
Companion to mkexp.py (vrc6, mmc5, mmc5dc). The CPU writes the chip's registers once and spins; NMI off, no picture.
  vrc7     mapper 85, VRC7 channel 1: a sustained FM tone (custom instrument)
  n163     mapper 19, N163 channel 1: a square wavetable, ~466 Hz
  n163dc   mapper 19, N163 channel 1: a wavetable of all-15 samples: a DC level (the worst case for a filter step)
  5b       mapper 69, Sunsoft 5B tone A, volume 15: a square wave
  5bdc     mapper 69, Sunsoft 5B, tone and noise both off at volume 15: a DC level (the YM2149's constant output)
  nsf-apu | nsf-vrc6 | nsf-vrc7 | nsf-n163 | nsf-n163dc | nsf-5b | nsf-5bdc | nsf-mmc5
           the same registers written by an NSF's INIT (the chip flag set in the header); PLAY is an RTS
usage: mkexp2.py <kind> out.(nes|nsf)"""
import sys

def ines(mapper, sub, prg16, chr8, prg):
    return bytes([0x4E, 0x45, 0x53, 0x1A, prg16, chr8, (mapper & 0x0F) << 4, mapper & 0xF0,
                  0, 0, 0, 0, 0, 0, 0, 0]) + prg + bytes(8192 * chr8)

def sta(a): return bytes([0x8D, a & 0xFF, a >> 8])
def lda(v): return bytes([0xA9, v])
def w(a, v): return lda(v) + sta(a)

def vrc7_writes():
    regs = [(0x00, 0x21), (0x01, 0x21), (0x02, 0x10), (0x03, 0x00), (0x04, 0xF0), (0x05, 0xF0),
            (0x06, 0x0F), (0x07, 0x0F), (0x30, 0x00), (0x10, 0x80), (0x20, 0x18)]
    out = b''
    for r, v in regs:
        out += w(0x9010, r) + bytes([0xEA] * 4) + w(0x9030, v) + bytes([0xEA] * 20)
    return out

def n163_writes(dc):
    out = w(0xF800, 0x80)                      # RAM address 0, auto-increment
    for i in range(16):                        # 32 four-bit samples: 16 high then 16 low (all high for dc)
        out += w(0x4800, 0xFF if (dc or i < 8) else 0x00)
    out += w(0xF800, 0x80 | 0x78)              # channel 1's registers
    for v in (0x00, 0x00, 0x20, 0x00, 0xE0, 0x00, 0x00, 0x0F):   # freq lo, phase, freq mid, phase, length (32 samples), phase, offset, volume 15 + one channel
        out += w(0x4800, v)
    return out

def s5b_writes(dc):
    regs = [(7, 0x3F if dc else 0x38), (8, 0x0F)]
    if not dc:
        regs = [(0, 0x80), (1, 0x00)] + regs
    out = b''
    for r, v in regs:
        out += w(0xC000, r) + w(0xE000, v)
    return out

def apu_writes():
    return w(0x4015, 0x01) + w(0x4000, 0xBF) + w(0x4002, 0xFD) + w(0x4003, 0x00)

def vrc6_writes():
    return (w(0x9003, 0) + w(0x9000, 0x8F) + w(0x9001, 0x00) + w(0x9002, 0x81)
            + w(0xB000, 0x20) + w(0xB001, 0x00) + w(0xB002, 0x82))

def mmc5_writes():
    return w(0x5015, 0x01) + w(0x5000, 0xBF) + w(0x5002, 0xFD) + w(0x5003, 0x00)

CHIPS = {  # kind: (writes, NSF chip flag, mapper, submapper)
    'apu': (apu_writes, 0, None, 0), 'vrc6': (vrc6_writes, 1, 24, 0), 'vrc7': (vrc7_writes, 2, 85, 0),
    'mmc5': (mmc5_writes, 8, 5, 0),
    'n163': (lambda: n163_writes(False), 16, 19, 0), 'n163dc': (lambda: n163_writes(True), 16, 19, 0),
    '5b': (lambda: s5b_writes(False), 32, 69, 0), '5bdc': (lambda: s5b_writes(True), 32, 69, 0),
}

def build_cart(kind):
    writes, _, mapper, sub = CHIPS[kind]
    base = 0xE000
    code = bytes([0x78, 0xD8, 0xA2, 0xFF, 0x9A]) + w(0x2000, 0) + sta(0x2001) + writes()
    spin = base + len(code); code += bytes([0x4C, spin & 0xFF, spin >> 8])
    rti = base + len(code); code += bytes([0x40])
    last = bytearray(b'\xEA' * 8192); last[:len(code)] = code
    last[0x1FFA:0x2000] = bytes([rti & 0xFF, rti >> 8, base & 0xFF, base >> 8, rti & 0xFF, rti >> 8])
    return ines(mapper, sub, 2, 1, bytes(0x6000) + bytes(last))   # 32 KB, $E000 is the last 8 KB

def build_nsf(kind):
    writes, flag, _, _ = CHIPS[kind]
    init = writes() + bytes([0x60])            # INIT: the chip's registers, RTS
    play = 0x8000 + len(init)
    data = init + bytes([0x60])                # PLAY: RTS
    hdr = bytearray(0x80)
    hdr[0:5] = b'NESM\x1a'; hdr[5] = 1; hdr[6] = 1; hdr[7] = 1
    hdr[8:10] = (0x8000).to_bytes(2, 'little'); hdr[0x0A:0x0C] = (0x8000).to_bytes(2, 'little'); hdr[0x0C:0x0E] = play.to_bytes(2, 'little')
    hdr[0x0E:0x0E + len(kind) + 4] = ('exp-' + kind).encode()
    hdr[0x6E:0x70] = (16639).to_bytes(2, 'little'); hdr[0x78:0x7A] = (19997).to_bytes(2, 'little')
    hdr[0x7B] = flag
    return bytes(hdr) + data

if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    kind = sys.argv[1]
    if kind.startswith('nsf-') and kind[4:] in CHIPS:
        open(sys.argv[2], 'wb').write(build_nsf(kind[4:]))
    elif kind in CHIPS and CHIPS[kind][2]:
        open(sys.argv[2], 'wb').write(build_cart(kind))
    else:
        sys.exit(__doc__)
