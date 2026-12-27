#!/usr/bin/env bash
# Patch a Loader source tree and build loader.efi using the tree's own build.sh.
# A backup of every modified file is saved with the suffix .hacflash-bak next to the original.
# usage: HACFLASH_KERNEL_TREE=/path/to/kernel-tree ./build_loader.sh
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
K=${HACFLASH_KERNEL_TREE:?"set HACFLASH_KERNEL_TREE to the kernel source tree root"}

for rel in loader.c src/commands.c src/usb.c src/logstore.c; do
  f="$K/arch/arm64/boot/$rel"
  [ -f "$f.hacflash-bak" ] || cp -p "$f" "$f.hacflash-bak"
done

HACFLASH_KERNEL_TREE="$K" python3 "$HERE/patch_loader.py"
cd "$K/arch/arm64/boot"
bash build.sh
echo "Built loader.efi (backups of original sources saved as *.hacflash-bak)."
