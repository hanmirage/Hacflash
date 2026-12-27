"""Find which files of the firmware volume contain a GUID (bytes_le), to see who installs/uses a protocol.
usage: fv_find_guid.py <fd> <guid> [<guid>...]"""
import lzma
import struct
import sys
import uuid

fd = open(sys.argv[1], "rb").read()
comp = fd[0xe030:]
dec = lzma.decompress(comp, format=lzma.FORMAT_ALONE)
print("decompressed", hex(len(dec)))
inner = 8
fvlen = struct.unpack_from("<Q", dec, inner)[0]
off = inner + 0x78
files = []
while off + 24 <= inner + fvlen:
    hdr = dec[off:off + 24]
    if hdr == bytes(24) or hdr == b"\xff" * 24:
        break
    g = uuid.UUID(bytes_le=hdr[:16])
    size = hdr[20] | hdr[21] << 8 | hdr[22] << 16
    ftype = hdr[18]
    files.append((g, ftype, off, size))
    off = (off + size + 7) & ~7
print(len(files), "files")
for a in sys.argv[2:]:
    g = uuid.UUID(a)
    needle = g.bytes_le
    print("==", g)
    start = 0
    while True:
        i = dec.find(needle, start)
        if i < 0:
            break
        hit = None
        for (fg, ftype, fo, fs) in files:
            if fo <= i < fo + fs:
                hit = (fg, ftype, i - fo - 24)
                break
        print("  at %x:" % i, "file %s type %02x offset +%x" % hit if hit else "(not in a file)")
        start = i + 1
