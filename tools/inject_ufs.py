"""Put Qualcomm UFSDxe (+ PartitionDxe) into the DXE FV of the cas Mu-Silicium firmware.

usage: inject_ufs.py --out cas-fd-XXX.fd [--ufs PATH/UFSDxe.efi] [--depex smem|defer] [--no-partition]

  * LZMA header carries the real uncompressed size (edk2 PrePi allocates from that field)
  * the drivers live inside the compressed DXE FV, in the APRIORI order upstream uses
  * FFS header checksums follow the PI rule; sections end at their natural size (the firmware's
    IsValidSectionStream rejects a file whose declared size runs past its last section)
  * depex defer: a dependency nothing in the firmware provides, so the dispatcher never runs the UFS
    driver by itself; the loader starts it on request ("oem ufs start"), under the watchdog
"""
import argparse, lzma, struct, uuid
from pathlib import Path

FD_SIZE = 0x300000
APRIORI_GUID = uuid.UUID('fc510ee7-ffdc-11d4-bd41-0080c73c8881')
ENGLISH_GUID = uuid.UUID('cd3bafb6-50fb-4fe8-8e4e-ab74d2c1a600')
PARTITION_GUID = uuid.UUID('1fa1f39e-feff-4aae-bd7b-38a070a3b609')
UFS_GUID = uuid.UUID('0d35cd8e-97ea-4f9a-96af-0f0d89f76567')
SMEM_GUID = uuid.UUID('f4e5c7d0-d239-47cb-aacd-7f66ef763238')
DEFER_GUID = uuid.UUID('6a7f1c2e-9b3d-4e5f-8a1b-0c2d3e4f5a6b')
LZMA_GUID = uuid.UUID('ee4e5898-3914-4259-9d6e-dc7bd79403cf')
DEFAULT_DRV = Path('./uefi-drivers')


def align(n, a):
    return (n + a - 1) & ~(a - 1)


def rd24(b, o):
    return b[o] | (b[o + 1] << 8) | (b[o + 2] << 16)


def wr24(b, o, v):
    b[o] = v & 0xff
    b[o + 1] = (v >> 8) & 0xff
    b[o + 2] = (v >> 16) & 0xff


def header_checksum_okay(h):
    return ((sum(h[:24]) - h[17] - h[23]) & 0xff) == 0


def fix_header_checksum(h):
    h[16] = 0
    h[16] = (-(sum(h[:24]) - h[17] - h[23])) & 0xff
    assert header_checksum_okay(h)


def sum16(b):
    return sum(struct.unpack_from('<%dH' % (len(b) // 2), bytes(b), 0)) & 0xffff


def fv_header_checksum_okay(buf, base):
    hlen = struct.unpack_from('<H', buf, base + 48)[0]
    return sum16(buf[base:base + hlen]) == 0


def fix_fv_header_checksum(buf, base):
    hlen = struct.unpack_from('<H', buf, base + 48)[0]
    struct.pack_into('<H', buf, base + 50, 0)
    struct.pack_into('<H', buf, base + 50, (-sum16(buf[base:base + hlen])) & 0xffff)
    assert fv_header_checksum_okay(buf, base)


def section(stype, payload):
    n = 4 + len(payload)
    return bytes([n & 0xff, (n >> 8) & 0xff, (n >> 16) & 0xff, stype]) + payload


def ffs_file(guid, ftype, sections, attrs, state):
    data = b''
    for s in sections:
        data += b'\x00' * (align(len(data), 4) - len(data))
        data += s
    h = bytearray(24)
    h[0:16] = guid.bytes_le
    h[17] = 0xAA
    h[18] = ftype
    h[19] = attrs
    wr24(h, 20, 24 + len(data))
    h[23] = state
    fix_header_checksum(h)
    f = bytes(h) + data
    return f + b'\xff' * (align(len(f), 8) - len(f))


def section_stream_valid(data):
    total, off = 0, 0
    while total < len(data):
        if off + 4 > len(data):
            return False
        n = rd24(data, off)
        if n < 4:
            return False
        total += n
        if total == len(data):
            return True
        off = (off + n + 3) & ~3
        total = off
    return False


def walk_fv(dec, base):
    fv_len = struct.unpack_from('<Q', dec, base + 32)[0]
    hlen = struct.unpack_from('<H', dec, base + 48)[0]
    ext = struct.unpack_from('<H', dec, base + 52)[0]
    extsz = struct.unpack_from('<I', dec, base + ext + 16)[0]
    foff = (base + max(hlen, ext + extsz) + 7) & ~7
    out = []
    while foff + 24 <= base + fv_len:
        if all(dec[foff + k] == 0xff for k in range(16)):
            break
        ft = dec[foff + 18]
        fsz = rd24(dec, foff + 20)
        fh = 24
        if fsz == 0xffffff:
            fsz = struct.unpack_from('<I', dec, foff + 24)[0]
            fh = 28
        assert header_checksum_okay(dec[foff:foff + 24]), f"FFS header checksum mismatch at {foff:#x}"
        name = ''
        so = foff + fh
        while so + 4 <= foff + fsz:
            ssz = rd24(dec, so)
            st = dec[so + 3]
            if ssz < 4:
                break
            if st == 0x15:
                name = bytes(dec[so + 4:so + ssz]).decode('utf-16-le', errors='replace').rstrip('\x00')
            so += align(ssz, 4)
        out.append(dict(off=foff, size=fsz, fh=fh, type=ft, guid=uuid.UUID(bytes_le=bytes(dec[foff:foff + 16])),
                        name=name, attrs=dec[foff + 19], state=dec[foff + 23]))
        foff = (foff + fsz + 7) & ~7
    return out, foff, fv_len, hlen, ext


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--src', default='cas-fd-fixed.fd', help='original 3MB Mu-Silicium FD from your own device')
    ap.add_argument('--out', required=True, help='output FD path')
    ap.add_argument('--drv', default=str(DEFAULT_DRV), help='directory holding UFSDxe.efi / PartitionDxe.efi')
    ap.add_argument('--ufs', default=None, help='path of the UFSDxe.efi to use (default: --drv/UFSDxe.efi)')
    ap.add_argument('--depex', choices=['smem', 'defer', 'none'], default='smem')
    ap.add_argument('--no-partition', action='store_true')
    a = ap.parse_args()

    data = bytearray(Path(a.src).read_bytes())
    assert len(data) == FD_SIZE and data.find(b'_FVH') == 40

    lzma_start = off2 = fh2 = sec_abs = stream_len = None
    foff = struct.unpack_from('<H', data, 48)[0]
    while foff + 24 <= len(data):
        if all(data[foff + k] == 0xff for k in range(16)):
            break
        fsz = rd24(data, foff + 20)
        fh = 24
        if fsz == 0xffffff:
            fsz = struct.unpack_from('<I', data, foff + 24)[0]
            fh = 28
        so = foff + fh
        if data[so + 3] == 0x02:
            assert uuid.UUID(bytes_le=bytes(data[so + 4:so + 20])) == LZMA_GUID
            doff = struct.unpack_from('<H', data, so + 20)[0]
            cand = so + doff
            obj = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE)
            dec = obj.decompress(bytes(data[cand:cand + 4 * 1024 * 1024]))
            if len(dec) > 1000000:
                lzma_start, off2, fh2, sec_abs = cand, foff, fh, so
                stream_len = 4 * 1024 * 1024 - len(obj.unused_data)
                break
        foff = (foff + fsz + 7) & ~7
    assert lzma_start is not None
    dec = bytearray(dec)
    base = 8
    assert bytes(dec[:4]) == bytes([4, 0, 0, 0x19]) and dec[7] == 0x17 and dec.find(b'_FVH') - 40 == base
    assert fv_header_checksum_okay(dec, base)
    files, last_end, fv_len, hlen, ext = walk_fv(dec, base)
    assert rd24(dec, 4) == 4 + fv_len and len(dec) == 8 + fv_len and hlen == 0x48
    assert struct.unpack_from('<II', dec, base + 56) == (fv_len >> 12, 0x1000)
    assert UFS_GUID.bytes_le not in dec and PARTITION_GUID.bytes_le not in dec and DEFER_GUID.bytes_le not in dec
    drv_attrs, drv_state = next(((f['attrs'], f['state']) for f in files if f['name'] == 'ClockDxe'), (0, 0xF8))

    # APRIORI
    apf = next(f for f in files if f['guid'] == APRIORI_GUID)
    ap_off, ap_fsz = apf['off'], apf['size']
    so = ap_off + 24
    ssz = rd24(dec, so)
    assert dec[so + 3] == 0x19
    payload = bytes(dec[so + 4:so + ssz])
    guids = [uuid.UUID(bytes_le=payload[i:i + 16]) for i in range(0, len(payload), 16)]
    ei = guids.index(ENGLISH_GUID)
    if not a.no_partition:
        guids.insert(ei, PARTITION_GUID)
        ei += 1
    if a.depex != 'defer':
        guids.insert(ei + 1, UFS_GUID)
    body = section(0x19, b''.join(g.bytes_le for g in guids))
    new_ap = bytearray(dec[ap_off:ap_off + 24]) + body
    wr24(new_ap, 20, 24 + len(body))
    fix_header_checksum(new_ap)
    new_ap += b'\xff' * (align(len(new_ap), 8) - len(new_ap))
    old_padded = align(ap_fsz, 8)
    assert (len(new_ap) - old_padded) % 16 == 0

    # driver files
    drv = Path(a.drv)
    ufs_pe = Path(a.ufs).read_bytes() if a.ufs else (drv / 'UFSDxe.efi').read_bytes()
    for pe in (ufs_pe,):
        assert pe[:2] == b'MZ' and struct.unpack_from('<H', pe, struct.unpack_from('<I', pe, 0x3c)[0] + 24)[0] == 0x20b
    secs = []
    if a.depex == 'smem':
        secs.append(section(0x13, bytes([0x02]) + SMEM_GUID.bytes_le + bytes([0x08])))
    elif a.depex == 'defer':
        secs.append(section(0x13, bytes([0x02]) + DEFER_GUID.bytes_le + bytes([0x08])))
    secs += [section(0x10, ufs_pe), section(0x15, 'UFSDxe'.encode('utf-16-le') + b'\x00\x00')]
    ufs_file = ffs_file(UFS_GUID, 0x07, secs, drv_attrs, drv_state)
    part_file = b''
    if not a.no_partition:
        part_pe = (drv / 'PartitionDxe.efi').read_bytes()
        part_file = ffs_file(PARTITION_GUID, 0x07, [section(0x10, part_pe),
                                                    section(0x15, 'PartitionDxe'.encode('utf-16-le') + b'\x00\x00')], drv_attrs, drv_state)
    for name, f in (('UFSDxe', ufs_file), ('PartitionDxe', part_file)):
        if f:
            assert section_stream_valid(f[24:rd24(f, 20)]), name

    # assemble
    new_dec = bytearray(dec[:ap_off]) + new_ap + dec[ap_off + old_padded:last_end] + ufs_file + part_file
    new_fv_len = align(len(new_dec) - base, 0x1000)
    new_dec += b'\xff' * (base + new_fv_len - len(new_dec))
    wr24(new_dec, 4, 4 + new_fv_len)
    struct.pack_into('<Q', new_dec, base + 32, new_fv_len)
    struct.pack_into('<I', new_dec, base + 56, new_fv_len >> 12)
    fix_fv_header_checksum(new_dec, base)

    filters = [{"id": lzma.FILTER_LZMA1, "preset": 9, "dict_size": 1 << 24}]
    comp = bytearray(lzma.compress(bytes(new_dec), format=lzma.FORMAT_ALONE, filters=filters))
    assert comp[0] == 0x5d and struct.unpack_from('<I', comp, 1)[0] == 1 << 24
    struct.pack_into('<Q', comp, 5, len(new_dec))
    back = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(bytes(comp), max_length=len(new_dec) + 1)
    assert back[:len(new_dec)] == bytes(new_dec)

    new_sec = bytearray(data[sec_abs:sec_abs + 24]) + comp
    new_sec += b'\x00' * (align(len(new_sec), 4) - len(new_sec))
    wr24(new_sec, 0, len(new_sec))
    new_file = bytearray(data[off2:off2 + fh2]) + new_sec
    wr24(new_file, 20, len(new_file))
    fix_header_checksum(new_file)
    new_file += b'\xff' * (align(len(new_file), 8) - len(new_file))
    assert off2 + len(new_file) <= FD_SIZE, "does not fit in the 3MB FD"
    final = bytes(data[:off2]) + bytes(new_file)
    final += b'\xff' * (FD_SIZE - len(final))
    Path(a.out).write_bytes(final)

    # verify
    fd = bytearray(final)
    foff = struct.unpack_from('<H', fd, 48)[0]
    while foff + 24 <= len(fd):
        if all(fd[foff + k] == 0xff for k in range(16)):
            break
        fsz = rd24(fd, foff + 20)
        fh = 24
        if fsz == 0xffffff:
            fsz = struct.unpack_from('<I', fd, foff + 24)[0]
            fh = 28
        so = foff + fh
        if fd[so + 3] == 0x02:
            doff = struct.unpack_from('<H', fd, so + 20)[0]
            assert header_checksum_okay(fd[foff:foff + 24])
            d2 = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(bytes(fd[so + doff:so + rd24(fd, so)]))
            assert d2 == bytes(new_dec)
            f2, last2, fvl2, _, _ = walk_fv(bytearray(d2), 8)
        foff = (foff + fsz + 7) & ~7
    names = [f['name'] for f in f2[-2:]]
    print(f"wrote {a.out}: inner {new_fv_len:#x}, compressed {len(comp):#x}, ends {off2 + len(new_file):#x}; "
          f"files {len(f2)}, last {names}; ufs depex={a.depex}, ufs binary {a.ufs or str(drv / 'UFSDxe.efi')} ({len(ufs_pe)} bytes)")
    print("ALL CHECKS PASSED")


if __name__ == '__main__':
    main()
