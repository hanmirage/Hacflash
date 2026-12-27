"""Print the GUID constants the UFS driver references at given RVAs (helper for the hang analysis)."""
import sys
import uuid

path = sys.argv[1]
d = open(path, "rb").read()
for a in sys.argv[2:]:
    rva = int(a, 16)
    g = d[rva:rva + 16]
    print(hex(rva), uuid.UUID(bytes_le=g), g.hex())
