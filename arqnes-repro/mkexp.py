#!/usr/bin/env python3
"""Minimal expansion-audio test carts, written for this review (public domain / CC0).
  vrc6:   mapper 24, VRC6 pulse 1 held high (mode bit) at volume 15 plus the sawtooth: a DC level and a tone
  mmc5:   mapper 5, MMC5 pulse 1, volume 15, 50% duty, ~440 Hz: a tone
  mmc5dc: mapper 5, MMC5 PCM held at $C0: a DC level (the worst case for a filter step)
The CPU writes the registers once and spins; NMI off, no picture.
usage: mkexp.py vrc6|mmc5|mmc5dc out.nes"""
import sys
def ines(mapper, prg16, chr8, prg):
    return bytes([0x4E, 0x45, 0x53, 0x1A, prg16, chr8, (mapper & 0x0F) << 4, mapper & 0xF0]) + bytes(8) + prg + bytes(8192 * chr8)
def sta(a): return bytes([0x8D, a & 0xFF, a >> 8])
def lda(v): return bytes([0xA9, v])
def build(kind):
    base = 0xE000
    code = bytes([0x78, 0xD8, 0xA2, 0xFF, 0x9A]) + lda(0) + sta(0x2000) + sta(0x2001)   # SEI CLD LDX #$FF TXS; PPU off
    if kind == 'vrc6':
        code += sta(0x9003)
        code += lda(0x8F) + sta(0x9000) + lda(0x00) + sta(0x9001) + lda(0x81) + sta(0x9002)
        code += lda(0x20) + sta(0xB000) + lda(0x00) + sta(0xB001) + lda(0x82) + sta(0xB002)
    elif kind == 'mmc5':
        code += lda(0x01) + sta(0x5015) + lda(0xBF) + sta(0x5000) + lda(0xFD) + sta(0x5002) + lda(0x00) + sta(0x5003)
    elif kind == 'mmc5dc':
        code += lda(0x01) + sta(0x5015) + lda(0xBF) + sta(0x5000) + lda(0x00) + sta(0x5002) + sta(0x5003)
        code += lda(0x00) + sta(0x5010) + lda(0xC0) + sta(0x5011)
    else:
        sys.exit(__doc__)
    spin = base + len(code); code += bytes([0x4C, spin & 0xFF, spin >> 8])
    rti = base + len(code); code += bytes([0x40])
    last = bytearray(b'\xEA' * 8192); last[:len(code)] = code
    last[0x1FFA:0x2000] = bytes([rti & 0xFF, rti >> 8, base & 0xFF, base >> 8, rti & 0xFF, rti >> 8])
    if kind == 'vrc6':
        return ines(24, 2, 1, bytes(0x6000) + bytes(last))     # 32 KB; $E000 is the fixed last 8 KB
    return ines(5, 8, 1, bytes(0x1E000) + bytes(last))         # 128 KB; MMC5 powers on with the last bank at $E000
open(sys.argv[2], 'wb').write(build(sys.argv[1]))
