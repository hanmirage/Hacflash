import os
K = os.environ.get("HACFLASH_KERNEL_TREE", ".")  # path to the XNU loader source tree (arch/arm64/boot/loader.c)
# 1) the diagnostic commands + console capture hook, into commands.c (from the pristine copy)
s = open(f"{K}/arch/arm64/boot/src/commands.c.prebench").read()
anchor = '\t\t} else if (starts_with(cmd, "oem ufs") && !busy) {'
assert anchor in s
cmd = open("./sio_hook_cmd.c").read() + open("./drvs_cmd.c").read()
s = s.replace(anchor, cmd, 1)
fn = "static void\nfb_command(char *cmd)\n{"
assert fn in s
helpers = open("./hook_helpers.c").read()
s = s.replace(fn, helpers + fn, 1)
open(f"{K}/arch/arm64/boot/src/commands.c", "w").write(s)

# 2) usb.c: count the waits, so that the hook never sends from inside one (from the pristine copy)
import os, shutil
u = f"{K}/arch/arm64/boot/src/usb.c"
b = u + ".prehook"
if not os.path.exists(b):
    shutil.copyfile(u, b)
t = open(b).read()
old = "static int64_t\nusb_wait(uint8_t endpoint)\n{"
assert t.count(old) == 1
new = ("static uint32_t usb_wait_depth;   /* diagnostic: the waits in progress; the console capture sends nothing inside one */\n"
       "static int64_t usb_wait_inner(uint8_t endpoint);\n\n"
       "static int64_t\nusb_wait(uint8_t endpoint)\n{\n\tint64_t r;\n\tusb_wait_depth++;\n\tr = usb_wait_inner(endpoint);\n\tusb_wait_depth--;\n\treturn r;\n}\n\n"
       "static int64_t\nusb_wait_inner(uint8_t endpoint)\n{")
t = t.replace(old, new)
open(u, "w").write(t)
# 3) loader.c: the storage driver started at boot (from the pristine copy)
l = f"{K}/arch/arm64/boot/loader.c"
b = l + ".predrvs"
if not os.path.exists(b):
    shutil.copyfile(l, b)
t = open(b).read()
old = "\tinstall_exception_hook();\n\twdt_arm();\n"
assert t.count(old) == 1
t = t.replace(old, old + "\tufs_driver_start();        /* the diagnostic build: Qualcomm's driver, from the volume (see the storage driver's start) */\n")
open(l, "w").write(t)

# 4) logstore.c: nothing written to the phone's storage in this build (the log partition is left as it is)
g = f"{K}/arch/arm64/boot/src/logstore.c"
c = g + ".prelog"
if not os.path.exists(c):
    shutil.copyfile(g, c)
t = open(c).read()
old = "\tstatic const char16 want[] = LOG_PARTITION;\n"
assert t.count(old) == 1
t = t.replace(old, "\tstatic const char16 want[] = u\"no-log-partition-in-this-build\";   /* diagnostic build: the log stays in RAM */\n")
open(g, "w").write(t)
print("loader+logstore patched")
# 5) ufs_service.c: the GPT fallback counted every partition twice against the table's room (block_shared.parts has them
#    already), which cut a unit's list short on a phone with many partitions (10 were missing here, "boot" among them)
sf = f"{K}/arch/arm64/boot/src/ufs_service.c"
sb = sf + ".prefallback"
if not os.path.exists(sb):
    shutil.copyfile(sf, sb)
t = open(sb).read()
old = "for (uint64_t i = 0; i < count && block_shared.parts + parts + 1 + BLOCK_MAX_UNITS < BLOCK_MAX_PARTS; i++) {"
assert t.count(old) == 1
t = t.replace(old, "for (uint64_t i = 0; i < count && block_shared.parts + 1 + BLOCK_MAX_UNITS < BLOCK_MAX_PARTS; i++) {")
open(sf, "w").write(t)
print("ufs_service patched")
# 6) commands.c: the download's third destination (see the storage write helpers): hooked after the diagnostic text is in
s = open(f"{K}/arch/arm64/boot/src/commands.c").read()
old = "\t\t\tefi_block_io *patch_data = to_ramdisk ? NULL : dsu_patch_data;\n"
assert s.count(old) == 1
s = s.replace(old, old + "\t\t\tefi_block_io *part_data = to_ramdisk ? NULL : part_write_bio;   /* (oem unitwrite, oem darwinwrite) */\n"
              "\t\t\tuint64_t part_lba = part_write_lba, part_bytes = part_write_bytes;\n")
old = "\t\t\tdsu_patch_data = NULL;\n\t\t\tif (no_room != NULL) {\n"
assert s.count(old) == 1
s = s.replace(old, "\t\t\tdsu_patch_data = NULL;\n\t\t\tpart_write_bio = NULL;      /* (whatever comes of the download, it is for that one only) */\n\t\t\tif (no_room != NULL) {\n")
old = "\t\t\tif (!to_ramdisk && (got != total || patch_data != NULL)) {\n"
assert s.count(old) == 1
s = s.replace(old, "\t\t\tif (!to_ramdisk && (got != total || patch_data != NULL || part_data != NULL && got != total)) {\n")
old = "\t\t\tif (got == total && patch_data != NULL) {\n"
assert s.count(old) == 1
s = s.replace(old, ("\t\t\tif (got == total && part_data != NULL) {\n"
                    "\t\t\t\tif ((part_bytes != 0 && total != part_bytes) || total % part_data->media->block_size != 0 ||\n"
                    "\t\t\t\t    !part_write_go(part_data, part_lba, dest, total)) {\n"
                    "\t\t\t\t\tfb_reply(\"FAIL\", \"not written (oem log)\");\n"
                    "\t\t\t\t\treturn;\n"
                    "\t\t\t\t}\n"
                    "\t\t\t\tfb_reply(\"OKAY\", \"\");\n"
                    "\t\t\t\treturn;\n"
                    "\t\t\t}\n") + old)
open(f"{K}/arch/arm64/boot/src/commands.c", "w").write(s)
print("download sink patched")
print("drvs+sio+usb+loader+logstore+gpt+sink patched OK")
