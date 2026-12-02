"""Check what moves in NFS World's texture packs (read-only): scrolls and texture animations, as nfsw.exe reads them.

  scroll   header +0x35 u8 type (0 none, 1 smooth, 2 in steps), +0x3C i16 step (1/256 s), +0x3E / +0x40 i16 speeds
           s, t (1/4096 per second): 0x62BBD0 / 0x62BC20 -> 0x7493F0
  frames   0xB3312000 in the pack's info block, one 0xB3312004 per animation: 0x33312001 (name @+8, hash @+0x18,
           u8 count @+0x1C, u8 fps @+0x1D) and 0x33312002 (12 bytes a frame, texture hash first); the frames must be
           textures of the same pack (0x74A150, 0x74A240, 0x74A330)
Prints the counts. Exit 1 when no shipped texture scrolls or no shipped animation is found: the reader broke.
Usage: tex_motion.py <TRACKS folder>[;<folder written over it>...] [--list]"""
import glob
import os
import struct
import sys


def packs(b):
    """Yield (headers [(hash, name, header bytes)], animations [(name, fps, frames)]) per texture pack."""
    def walk(p, end):
        while p + 8 <= end:
            k, n = struct.unpack_from("<II", b, p)
            if p + 8 + n > end:
                return
            if k == 0xB3310000:
                yield info(p + 8, p + 8 + n)
            elif k & 0x80000000 and k != 0xB3320000:
                yield from walk(p + 8, p + 8 + n)
            p += 8 + n

    def info(p, end):
        headers, animations = [], []
        while p + 8 <= end:
            k, n = struct.unpack_from("<II", b, p)
            if k == 0x33310004:
                q, e = p + 8, p + 8 + n
                while q + 0x91 <= e:
                    ln = b[q + 0x90]
                    hdr = b[q:q + 0x91 + ln]
                    headers.append((struct.unpack_from("<I", hdr, 0x0C)[0],
                                    hdr[0x91:].split(b"\0")[0].decode(errors="replace"), hdr))
                    q += 0x91 + ln
            elif k == 0xB3312000:
                q, e = p + 8, p + 8 + n
                while q + 8 <= e:
                    rk, rn = struct.unpack_from("<II", b, q)
                    meta, frames = None, []
                    r = q + 8
                    while r + 8 <= q + 8 + rn:
                        ck, cn = struct.unpack_from("<II", b, r)
                        if ck == 0x33312001:
                            meta = b[r + 8:r + 8 + cn]
                        elif ck == 0x33312002:
                            frames = [struct.unpack_from("<I", b, r + 8 + 12 * i)[0] for i in range(cn // 12)]
                        r += 8 + cn
                    if rk == 0xB3312004 and meta:
                        animations.append((meta[8:24].split(b"\0")[0].decode(errors="replace"), meta[0x1D],
                                           frames[:meta[0x1C]]))
                    q += 8 + rn
            p += 8 + n
        return headers, animations

    yield from walk(0, len(b))


def scroll_of(hdr):
    return hdr[0x35], struct.unpack_from("<hhh", hdr, 0x3C)


def main():
    tracks = sys.argv[1]
    textures, all_anims = {}, set()   # hash -> (name, header); every animation's name
    files = {}   # later folders override earlier ones file by file (a scratch save over the game's TRACKS)
    for folder in tracks.split(";"):
        for path in glob.glob(os.path.join(folder, "STREAML5RA_*.BUN")):
            files[os.path.basename(path)] = path
    for path in sorted(files.values()):
        b = open(path, "rb").read()
        if b.find(b"\x04\x00\x31\x33") < 0:
            continue
        for headers, animations in packs(b):
            all_anims.update(a[0] for a in animations)
            for h, name, hdr in headers:
                textures.setdefault(h, (name, hdr))
    shipped = {h: v for h, v in textures.items() if not v[0].startswith("FRS_")}
    moving = [v[0] for v in shipped.values() if scroll_of(v[1])[0] and any(scroll_of(v[1])[1][1:])]
    shipped_anims = {a for a in all_anims if not a.startswith("U2_")}
    print("%d textures (%d shipped): %d shipped ones scroll; %d shipped texture animations" %
          (len(textures), len(shipped), len(moving), len(shipped_anims)))
    if "--list" in sys.argv:
        print("  scroll:", ", ".join(sorted(moving)))
        print("  frames:", ", ".join(sorted(shipped_anims)))
    failures = []
    if not moving or not shipped_anims:
        failures.append("no shipped scroll or animation found: the reader no longer matches the files")

    for f in failures[:40]:
        print("FAIL", f)
    if len(failures) > 40:
        print("FAIL ... %d more" % (len(failures) - 40))
    print("check:", "OK" if not failures else "FAILED (%d)" % len(failures))
    sys.exit(1 if failures else 0)


main()
