"""Apply the Hacflash UFS bring-up patches to a clean upstream Loader source tree (in place).

What this adds (tested in RAM-only boots on Xiaomi Mi 10 Ultra 'cas'):
  1. 16-byte PlatformInfo wrapper around UFSDxe (works around the 24-byte write from cas's PlatformInfoDxe).
  2. Automatic start of the UFS driver at Loader boot (the injected driver uses a 'defer' depex).
  3. Serial-port library console hook ('oem sio hook') and storage commands ('oem ufs start', 'oem ufs read',
     'oem drvs', 'oem proto', 'oem piinfo') for diagnostics. Log persistence to 'logdump' is disabled so
     diagnostics never touch the phone's flash.

Usage:
    HACFLASH_KERNEL_TREE=/path/to/xnu-kernel python3 patch_loader.py
Run from a checkout of this repository's loader-patches/ directory (where the .c snippets live).
Safe to run on a pristine source tree; also idempotent on commands/loader.c.
"""
import os
from pathlib import Path

K = Path(os.environ.get("HACFLASH_KERNEL_TREE", ".")).resolve()
HERE = Path(__file__).resolve().parent
SRC = K / "arch" / "arm64" / "boot" / "src"
BOOT = K / "arch" / "arm64" / "boot"

USB_GUARD = "usb_wait_depth"


def prepare_helpers():
    hh = (HERE / "hook_helpers.c").read_text()
    # Make entry points visible to loader.c (which is included before commands.c in a unity build? Check: loader.c
    # includes commands.c AFTER watchdog/exception etc. So declare a forward prototype instead of non-static symbol issues.)
    # In loader.c, ufs_driver_start is called AFTER all #includes of src/*.c? It is in efi_main which sits at the bottom of
    # loader.c (after the src/*.c includes). To be robust regardless of include order, make it extern and forward-declare.
    hh = hh.replace("static int\nufs_driver_load(void)", "int\nufs_driver_load(void)")
    hh = hh.replace("static int\nufs_driver_start(void)", "int\nufs_driver_start(void)")
    return hh


def patch_usb():
    p = SRC / "usb.c"
    t = p.read_text()
    if USB_GUARD in t:
        return False
    old = "static int64_t\nusb_wait(uint8_t endpoint)\n{"
    assert t.count(old) == 1, "usb_wait definition anchor not found"
    new = (
        "uint32_t usb_wait_depth;   /* waits in progress; the console capture hook never sends from inside one */\n"
        "static int64_t usb_wait_inner(uint8_t endpoint);\n\n"
        "static int64_t\nusb_wait(uint8_t endpoint)\n{\n"
        "\tint64_t r;\n\tusb_wait_depth++;\n\tr = usb_wait_inner(endpoint);\n\tusb_wait_depth--;\n\treturn r;\n}\n\n"
        "static int64_t\nusb_wait_inner(uint8_t endpoint)\n{"
    )
    p.write_text(t.replace(old, new, 1))
    return True


def patch_logstore():
    p = SRC / "logstore.c"
    t = p.read_text()
    old = "\tstatic const char16 want[] = LOG_PARTITION;\n"
    if old in t:
        t = t.replace(old, '\tstatic const char16 want[] = u"hacflash-no-flash-log";   /* diagnostic builds never write logs to flash */\n')
        p.write_text(t)
        return True
    return False


def patch_loader_c():
    p = BOOT / "loader.c"
    t = p.read_text()
    if "ufs_driver_start();" in t:
        return False
    old = "\tinstall_exception_hook();\n\twdt_arm();\n"
    assert t.count(old) == 1, "loader.c startup anchor not found"
    t = t.replace(old, old + "\tufs_driver_start();        /* Hacflash: start the UFS driver with the 16-byte PI wrapper */\n", 1)
    p.write_text(t)
    return True


def patch_commands():
    p = SRC / "commands.c"
    t = p.read_text()
    if "oem sio hook" in t:
        return False
    anchor = '\t\t} else if (starts_with(cmd, "oem ufs") && !busy) {'
    assert anchor in t, "oem ufs command anchor not found"
    cmds = (HERE / "sio_hook_cmd.c").read_text() + (HERE / "drvs_cmd.c").read_text()
    t = t.replace(anchor, cmds, 1)
    fn = "static void\nfb_command(char *cmd)\n{"
    assert fn in t
    t = t.replace(fn, prepare_helpers() + fn, 1)
    p.write_text(t)
    return True


if __name__ == "__main__":
    r1, r2, r3, r4 = patch_usb(), patch_logstore(), patch_loader_c(), patch_commands()
    print(f"Hacflash loader patches applied: usb={r1}, logstore={r2}, loader={r3}, commands={r4}")
