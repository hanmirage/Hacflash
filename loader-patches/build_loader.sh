#!/bin/bash
# Build a Loader with the diagnostic commands and pack it with the UFS firmware. RAM-only.
set -e
K=/home/ubuntu/hakios/ios27/src/hakios-xnu-kernel-r8q-stm-fts
cd "$K"
restore() { cp arch/arm64/boot/src/commands.c.prebench arch/arm64/boot/src/commands.c; [ -f arch/arm64/boot/src/usb.c.prehook ] && cp arch/arm64/boot/src/usb.c.prehook arch/arm64/boot/src/usb.c; [ -f arch/arm64/boot/loader.c.predrvs ] && cp arch/arm64/boot/loader.c.predrvs arch/arm64/boot/loader.c; [ -f arch/arm64/boot/src/logstore.c.prelog ] && cp arch/arm64/boot/src/logstore.c.prelog arch/arm64/boot/src/logstore.c; [ -f arch/arm64/boot/src/ufs_service.c.prefallback ] && cp arch/arm64/boot/src/ufs_service.c.prefallback arch/arm64/boot/src/ufs_service.c; }
python3 /mnt/d/phone/ios27/patch_drvs.py
export IOS=~/hakios/ios27/darwin27
if ! bash arch/arm64/boot/build.sh > /tmp/drvs.log 2>&1; then grep -n -E "error:|Error" /tmp/drvs.log | head -20; restore; exit 1; fi
if grep -q "error:" /tmp/drvs.log; then grep -n "error:" /tmp/drvs.log | head -20; restore; exit 1; fi
restore
cp arch/arm64/boot/loader.efi /home/ubuntu/hakios/bootwork/loader-drvs.efi
python3 arch/arm64/boot/mkpayload.py -o ~/hakios/cas27/usb-boot27-drvs-payload.bin --usb loader.efi=arch/arm64/boot/loader.efi >/dev/null
ls -la arch/arm64/boot/loader.efi ~/hakios/cas27/usb-boot27-drvs-payload.bin
grep -c "oem drvs" arch/arm64/boot/loader.efi || true
