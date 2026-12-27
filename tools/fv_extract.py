"""Extract one FFS file of the firmware volume by its GUID (its PE32 section as <out>.efi, else the whole file).
usage: fv_extract.py <fd> <guid> <out>"""
import lzma
import struct
import sys
import uuid
from pathlib import Path

data = Path(sys.argv[1]).read_bytes()
dec = None
for j in range(0xe000, 0xe100):
    try:
        d = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(data[j:j + 3 * 1024 * 1024])
        if len(d) > 1000000:
            dec = bytes(d)
            break
    except Exception:
        pass
want = uuid.UUID(sys.argv[2]).bytes_le
base = dec.find(b'_FVH') - 40
fvlen = struct.unpack_from('<Q', dec, base + 32)[0]
hlen = struct.unpack_from('<H', dec, base + 48)[0]
ext = struct.unpack_from('<H', dec, base + 52)[0]
extsz = struct.unpack_from('<I', dec, base + ext + 16)[0]
foff = (base + max(hlen, ext + extsz) + 7) & ~7
while foff + 24 <= base + fvlen:
    if all(dec[foff + k] == 0xff for k in range(16)):
        break
    ftype = dec[foff + 18]
    fsz = dec[foff + 20] | (dec[foff + 21] << 8) | (dec[foff + 22] << 16)
    fh = 24
    if fsz == 0xffffff:
        fsz = struct.unpack_from('<I', dec, foff + 24)[0]
        fh = 28
    g = dec[foff:foff + 16]
    if g == want:
        name = ''
        so = foff + fh
        pe = None
        while so + 4 <= foff + fsz:
            ssz = dec[so] | (dec[so + 1] << 8) | (dec[so + 2] << 16)
            st = dec[so + 3]
            if ssz < 4:
                break
            if st == 0x15:
                name = dec[so + 4:so + ssz].decode('utf-16-le', errors='replace').rstrip('\0')
            if st == 0x10:
                pe = dec[so + 4:so + ssz]
            so += (ssz + 3) & ~3
        print("file %s type %#04x size %d name %r" % (uuid.UUID(bytes_le=g), ftype, fsz, name))
        out = pe if pe is not None else dec[foff:foff + fsz]
        Path(sys.argv[3]).write_bytes(out)
        print("wrote", sys.argv[3], len(out), "bytes", "(PE32)" if pe is not None else "(whole file)")
        sys.exit(0)
    foff = (foff + fsz + 7) & ~7
print("not found")
sys.exit(1)
