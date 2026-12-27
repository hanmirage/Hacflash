import sys
sys.path.insert(0, 'arch/arm64/boot')
import mkboot
from pathlib import Path
fd = sys.argv[1] if len(sys.argv) > 1 else '/home/ubuntu/hakios/bootwork/cas-fd-ufs5-defer-kebab.fd'
out_name = sys.argv[2] if len(sys.argv) > 2 else 'cas-ios27-drvs.img'
out = mkboot.pack(Path('/home/ubuntu/hakios/bootwork/shim-fixed.bin').read_bytes(),
                  Path(fd).read_bytes(),
                  Path('/home/ubuntu/hakios/bootwork/cas.dtb').read_bytes(),
                  Path('/home/ubuntu/hakios/cas27/usb-boot27-drvs-payload.bin').read_bytes(),
                  {'fd_size': 0x300000, 'fd_base': 0x9fc00000, 'header_version': 1})
Path('./out_' + out_name).write_bytes(out)
print('PACKED', out_name, len(out), 'from', Path(fd).name)
