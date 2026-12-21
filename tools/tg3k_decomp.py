"""Top Gear 3000 data decompressor — Python port of $82:FB70.

Call convention in the game: A = (dest_bank << 8) | src_bank, X = src addr,
Y = dest addr. Returns decompressed length.

Command byte c:
  00          end of stream
  01-3F       copy c literal bytes
  40-4F       byte arithmetic run: continue out[-2]->out[-1] progression, (c&F)+3 bytes
  50-5F       word arithmetic run: same with 16-bit words, (c&F)+2 words
  60-6F       repeat out[-1], (c&F)+3 bytes
  70-7F       repeat last word, (c&F)+2 words
  80-BF       back-ref: dist (c&3F)+3, len 3
  C0-DF b1    back-ref: dist ((c&3)<<8|b1)+3, len ((c>>2)&7)+4
  E0-FF b1 b2 back-ref: dist ((c&1F)<<8|b1)+3, len b2+5
"""
import sys


def lorom_off(addr):
    b, a = (addr >> 16) & 0x7F, addr & 0xFFFF
    assert a >= 0x8000, hex(addr)
    return b * 0x8000 + (a - 0x8000)


def decompress(rom, src, prefix=b""):
    """src: 24-bit SNES address. prefix: bytes already in dest buffer before
    the write pointer (the progression/repeat commands can look backwards)."""
    p = lorom_off(src)
    out = bytearray(prefix)
    start = len(out)
    while True:
        c = rom[p]; p += 1
        if c == 0:
            break
        if c < 0x40:
            out += rom[p:p + c]; p += c
        elif c < 0x50:
            d = (out[-1] - out[-2]) & 0xFF
            for _ in range((c & 0xF) + 3):
                out.append((out[-1] + d) & 0xFF)
        elif c < 0x60:
            w = lambda i: out[i] | (out[i + 1] << 8)
            last = w(len(out) - 2); d = (last - w(len(out) - 4)) & 0xFFFF
            for _ in range((c & 0xF) + 2):
                last = (last + d) & 0xFFFF; out += bytes((last & 0xFF, last >> 8))
        elif c < 0x70:
            out += bytes([out[-1]]) * ((c & 0xF) + 3)
        elif c < 0x80:
            out += bytes(out[-2:]) * ((c & 0xF) + 2)
        else:
            if c < 0xC0:
                dist, n = (c & 0x3F) + 3, 3
            elif c < 0xE0:
                dist = (((c & 3) << 8) | rom[p]) + 3; n = ((c >> 2) & 7) + 4; p += 1
            else:
                dist = (((c & 0x1F) << 8) | rom[p]) + 3; n = rom[p + 1] + 5; p += 2
            s = len(out) - dist
            if s < 0:
                raise ValueError(f"back-ref before buffer start at src ${src:06X}")
            for i in range(n):
                out.append(out[s + i])
    return bytes(out[start:]), p - lorom_off(src)


if __name__ == "__main__":
    rom = open(sys.argv[1], "rb").read()
    src = int(sys.argv[2], 16)
    data, used = decompress(rom, src)
    print(f"${src:06X}: {used} bytes compressed -> {len(data)} bytes")
    if len(sys.argv) > 3:
        open(sys.argv[3], "wb").write(data)
