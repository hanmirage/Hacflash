/* ---- the Qualcomm drivers' console, captured: the shim's libraries hooked ----------------------------------- */
/* The firmware's Qualcomm drivers log and look up their platform data through two libraries the boot shim hands
 * them (a HOB leads to a loader that hands out "SerialPort Lib" and "UEFI Config Lib"). In a release build the
 * serial port writes go nowhere. Hooked here, every line a driver writes is logged, and -- live -- sent to the
 * host at once, so that a driver which hangs still shows how far it got. */
typedef uint64_t (EFIAPI * sio_write_fn)(uint8_t *, uint64_t);
typedef efi_status (EFIAPI * cfg_byname_fn)(char *, void *);
typedef efi_status (EFIAPI * cfg_val_fn)(char *, uint32_t *);
typedef efi_status (EFIAPI * cfg_val64_fn)(char *, uint64_t *);
typedef efi_status (EFIAPI * shim_loadlib_fn)(const char *, uint32_t, void **);
struct shim_loader { uint32_t version, pad; void *install_lib; shim_loadlib_fn load_lib; };
struct sio_lib { uint32_t version, pad; void *read; sio_write_fn write; void *poll, *drain, *flush, *control, *setattrs; };
struct cfg_lib { uint32_t version, pad; cfg_byname_fn byname; void *cfgstr; cfg_val_fn val; cfg_val64_fn val64; void *byaddr; };

static sio_write_fn sio_write_orig;
static int sio_live, sio_hooked, sio_sending;

static uint64_t
text_len(const char *s)
{
	uint64_t n = 0;

	for (; s[n]; n++) {
	}
	return n;
}

/* said to the screen and the log like print(), and -- when nothing is being waited for on USB -- to the host at once */
static void
livef(const char *fmt, ...)
{
	char text[320];
	struct text_room room = { text, sizeof(text) };
	__builtin_va_list ap;
	uint64_t n;

	__builtin_va_start(ap, fmt);
	format_with(text_put, &room, fmt, ap);
	__builtin_va_end(ap);
	*room.at = 0;
	n = text_len(text);
	for (uint64_t i = 0; i < n; i++) {
		put_char(text[i]);
	}
	if (n && usb_wait_depth == 0 && !sio_sending) {
		sio_sending = 1;
		usb_tx((const uint8_t *)text, (size_t)n);
		sio_sending = 0;
	}
}

static uint64_t EFIAPI
sio_write_hook(uint8_t *buf, uint64_t n)
{
	static uint8_t line[256];
	static uint32_t fill;

	for (uint64_t i = 0; i < n; i++) {
		uint8_t c = buf[i];
		if (c == '\r') {
			continue;
		}
		put_char((char)c);
		if (c == '\n') {
			/* Sent to the host at once, but never while a transfer is being waited for (usb_wait_depth counts the
			 * waits, this send's own included): the USB stack's event handling may come through here with a print
			 * of its own, and answering that with a send -- an event, a print, a send -- is a loop that never
			 * ends and still feeds the watchdog. */
			if (sio_live && fill && usb_wait_depth == 0 && !sio_sending) {
				line[fill++] = '\n';
				sio_sending = 1;
				usb_tx(line, fill);
				sio_sending = 0;
			}
			fill = 0;
		} else if (fill < sizeof(line) - 1) {
			line[fill++] = c;
		}
	}
	return n;
}

/* the HOB list (a configuration table), walked for one GUID extension HOB: its data, or NULL */
static const uint8_t *
hob_guid_extension(const efi_guid *want, uint64_t *len)
{
	static const efi_guid hob_list_guid = { 0x7739f24c, 0x93d7, 0x11d4, { 0x9a, 0x3a, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
	const uint8_t *h = NULL;

	for (uint64_t i = 0; i < ST->nr_tables; i++) {
		if (memcmp(&ST->tables[i].guid, &hob_list_guid, 16) == 0) {
			h = ST->tables[i].table;
		}
	}
	if (h == NULL) {
		return NULL;
	}
	for (int k = 0; k < 400; k++) {
		uint16_t type = *(const uint16_t *)h;
		uint16_t hlen = *(const uint16_t *)(h + 2);
		if (hlen < 8 || type == 0xffff) {
			return NULL;
		}
		if (type == 0x0004 && hlen >= 24 && memcmp(h + 8, want, 16) == 0) {
			if (len) {
				*len = hlen - 24;
			}
			return h + 24;
		}
		h += hlen;
	}
	return NULL;
}

/* "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" into a GUID; 0 if not one */
static int
hex_nibble(char c, uint32_t *v)
{
	if (c >= '0' && c <= '9') {
		*v = (uint32_t)(c - '0');
	} else if (c >= 'a' && c <= 'f') {
		*v = (uint32_t)(c - 'a' + 10);
	} else if (c >= 'A' && c <= 'F') {
		*v = (uint32_t)(c - 'A' + 10);
	} else {
		return 0;
	}
	return 1;
}

static int
hex_run(const char **s, int digits, uint32_t *out)
{
	uint32_t v = 0;

	for (int i = 0; i < digits; i++) {
		uint32_t d;
		if (!hex_nibble(*(*s)++, &d)) {
			return 0;
		}
		v = v << 4 | d;
	}
	*out = v;
	return 1;
}

static int
parse_guid(const char *s, efi_guid *g)
{
	uint32_t v;

	if (!hex_run(&s, 8, &g->a) || *s++ != '-' || !hex_run(&s, 4, &v)) {
		return 0;
	}
	g->b = (uint16_t)v;
	if (*s++ != '-' || !hex_run(&s, 4, &v)) {
		return 0;
	}
	g->c = (uint16_t)v;
	if (*s++ != '-') {
		return 0;
	}
	for (int i = 0; i < 8; i++) {
		if (!hex_run(&s, 2, &v)) {
			return 0;
		}
		g->d[i] = (uint8_t)v;
		if (i == 1 && *s++ != '-') {
			return 0;
		}
	}
	return 1;
}

/* ---- the platform information protocol, given to the UFS driver the way its own firmware gives it -------------------- */
/* The firmware's protocol writes more into its caller's buffer than the UFS driver (built for another phone's firmware,
 * whose protocol writes 16 bytes) has room for below its saved registers: what it writes past those is the saved frame
/* pointer, and the driver faults. The driver gets the first 16 bytes through this, the rest of the firmware the original. */
#define PI_GUID { 0x157a5c45, 0x21b2, 0x43c5, { 0xba, 0x7c, 0x82, 0x2f, 0xee, 0x5f, 0xe5, 0x99 } }
typedef efi_status (EFIAPI * pi_get_fn)(void *, void *);
static pi_get_fn pi_orig;
static void **pi_iface;

static efi_status EFIAPI
pi_get_wrapped(void *self, void *out)
{
	uint8_t room[0x80];
	efi_status st;

	memset(room, 0, sizeof(room));
	st = pi_orig(self, room);
	if (out != NULL) {
		memcpy(out, room, 16);
	}
	return st;
}

static int
pi_wrap_install(void)
{
	static const efi_guid pi_guid = PI_GUID;

	pi_iface = NULL;
	if (EFI_ERROR(BS->locate_protocol(&pi_guid, NULL, (void **)&pi_iface)) || pi_iface == NULL) {
		return 0;
	}
	pi_orig = (pi_get_fn)pi_iface[1];
	pi_iface[1] = (void *)pi_get_wrapped;
	return 1;
}

static void
pi_wrap_remove(void)
{
	if (pi_iface != NULL) {
		pi_iface[1] = (void *)pi_orig;
	}
	pi_iface = NULL;
}

/* ---- the firmware's storage driver, started by the loader ------------------------------------------------ */
/* The volume carries Qualcomm's UFS driver with a dependency nothing provides, so the dispatcher leaves it alone: it is
 * loaded from its volume file and started here, before anything asks for the storage. (Dispatched, it runs before
 * this loader -- and takes the platform information as it comes, 24 bytes into a frame with room for 16.) */
static efi_handle ufs_image;
static int ufs_driver_started;

static int
ufs_driver_load(void)
{
	static const efi_guid fv2_guid = { 0x220e73b6, 0x6bdb, 0x4413, { 0x84, 0x05, 0xb9, 0x74, 0xb1, 0x08, 0x61, 0x9a } };
	static const efi_guid dp_guid = EFI_DEVICE_PATH_GUID;
	static const efi_guid ufs_guid = { 0x0d35cd8e, 0x97ea, 0x4f9a, { 0x96, 0xaf, 0x0f, 0x0d, 0x89, 0xf7, 0x65, 0x67 } };
	struct fv2 { void *getattrs, *setattrs, *readfile, *readsection, *writefile, *getnext; uint32_t keysize, pad; efi_handle parent; void *getinfo, *setinfo; };
	typedef efi_status (EFIAPI * rs_fn)(struct fv2 *, const efi_guid *, uint8_t, uint64_t, void **, uint64_t *, uint32_t *);
	typedef efi_status (EFIAPI * load_fn)(int, efi_handle, void *, void *, uint64_t, efi_handle *);
	efi_handle *hs = NULL;
	uint64_t n = 0;
	efi_status st;

	if (ufs_image != NULL) {
		return 1;
	}
	if (EFI_ERROR(BS->locate_handle_buffer(ByProtocol, &fv2_guid, NULL, &n, &hs))) {
		return 0;
	}
	for (uint64_t i = 0; i < n && ufs_image == NULL; i++) {
		struct fv2 *fv;
		const efi_device_path *dp;
		void *buf = NULL;
		uint64_t sz = 0, dl;
		uint32_t auth = 0;
		uint8_t path[128];
		if (EFI_ERROR(BS->handle_protocol(hs[i], &fv2_guid, (void **)&fv)) || fv == NULL) continue;
		st = ((rs_fn)fv->readsection)(fv, &ufs_guid, 0x10, 0, &buf, &sz, &auth);
		if (buf) BS->free_pool(buf);
		if (EFI_ERROR(st)) continue;
		if (EFI_ERROR(BS->handle_protocol(hs[i], &dp_guid, (void **)&dp)) || dp == NULL) continue;
		dl = device_path_bytes(dp);
		if (dl > 100) continue;
		memcpy(path, dp, (size_t)dl);
		path[dl] = 4; path[dl + 1] = 6; path[dl + 2] = 20; path[dl + 3] = 0;
		memcpy(path + dl + 4, &ufs_guid, 16);
		path[dl + 20] = 0x7f; path[dl + 21] = 0xff; path[dl + 22] = 4; path[dl + 23] = 0;
		st = ((load_fn)BS->load_image)(0, IMAGE, path, NULL, 0, &ufs_image);
		if (EFI_ERROR(st)) ufs_image = NULL;
	}
	BS->free_pool(hs);
	return ufs_image != NULL;
}

static int
ufs_driver_start(void)
{
	typedef efi_status (EFIAPI * start_fn)(efi_handle, uint64_t *, char16 **);
	efi_status st;

	if (ufs_driver_started) {
		return 1;
	}
	if (!ufs_driver_load()) {
		print("ufs: the storage driver is in no volume of this firmware\n");
		return 0;
	}
	pi_wrap_install();
	st = ((start_fn)BS->start_image)(ufs_image, NULL, NULL);
	ufs_driver_started = !EFI_ERROR(st);
	print("ufs: the storage driver started: status %x\n", st);
	return ufs_driver_started;
}

/* ---- read-only looks at the storage: a unit's partition table as it lies there, a partition's first blocks ------- */
/* a number in hex, as many digits as asked (the log's formatter pads nothing) */
static void
print_hex(uint64_t v, int digits)
{
	for (int i = digits - 1; i >= 0; i--) {
		uint64_t d = (v >> (i * 4)) & 15;
		put_char((char)(d < 10 ? '0' + d : 'a' + d - 10));
	}
}

static void
print_guid(const efi_guid *g)
{
	print_hex(g->a, 8);
	print("-");
	print_hex(g->b, 4);
	print("-");
	print_hex(g->c, 4);
	print("-");
	print_hex((uint64_t)(g->d[0] << 8 | g->d[1]), 4);
	print("-");
	for (int i = 2; i < 8; i++) {
		print_hex(g->d[i], 2);
	}
}

/* the partition table of one unit, as it lies on the storage */
static void
gpt_dump(uint64_t unit)
{
	efi_block_io *bio = NULL;
	uint64_t bs, count, entry_size, entries_lba, bytes, read;
	const uint8_t *hdr;
	uint32_t idx = 0;

	for (uint32_t i = 0; i < block_shared.parts; i++) {
		if ((block_shared.part[i].flags & BLOCK_PART_UNIT) && block_shared.part[i].unit == unit) {
			bio = block_bios[i];
		}
	}
	if (bio == NULL || bio->media == NULL) {
		print("gptdump: no such unit\n");
		return;
	}
	bs = bio->media->block_size;
	if (EFI_ERROR(bio->read_blocks(bio, bio->media->media_id, 0, 8 * bs, block_buffer)) || memcmp(block_buffer + bs, "EFI PART", 8) != 0) {
		print("gptdump: no GPT at block 1\n");
		return;
	}
	hdr = block_buffer + bs;
	count = *(const uint32_t *)(hdr + 80);
	entry_size = *(const uint32_t *)(hdr + 84);
	entries_lba = *(const uint64_t *)(hdr + 72);
	print("gptdump: unit %d, %d blocks of %d; header: %d entries of %d bytes at block %d, first usable %d, last usable %d, disk guid ",
	    unit, bio->media->last_block + 1, bs, count, entry_size, entries_lba, *(const uint64_t *)(hdr + 40), *(const uint64_t *)(hdr + 48));
	print_guid((const efi_guid *)(hdr + 56));
	print("; backup header at %d, backup table at %d\n", *(const uint64_t *)(hdr + 24), *(const uint64_t *)(hdr + 32));
	bytes = (uint64_t)count * entry_size;
	read = (bytes + bs - 1) / bs * bs;
	if (read > BLOCK_BUFFER_SIZE) {
		print("gptdump: table too large\n");
		return;
	}
	if (EFI_ERROR(bio->read_blocks(bio, bio->media->media_id, entries_lba, read, block_buffer))) {
		print("gptdump: table read failed\n");
		return;
	}
	for (uint64_t i = 0; i < count; i++) {
		const uint8_t *e = block_buffer + i * entry_size;
		uint8_t any = 0;
		uint64_t first = *(const uint64_t *)(e + 32), last = *(const uint64_t *)(e + 40);
		for (int j = 0; j < 16; j++) {
			any |= e[j];
		}
		if (!any) {
			continue;
		}
		print("  %d: blocks %x..%x (%d blocks, %d MB), type ", (uint64_t)idx, first, last, last - first + 1, (last - first + 1) * bs >> 20);
		print_guid((const efi_guid *)e);
		print(", unique ");
		print_guid((const efi_guid *)(e + 16));
		print(", attrs %x, name ", *(const uint64_t *)(e + 48));
		for (int j = 0; j < 72 && (e[56 + 2 * j] | e[57 + 2 * j]); j++) {
			put_char((char)e[56 + 2 * j]);
		}
		print("\n");
		idx++;
	}
	print("gptdump: %d partitions\n", (uint64_t)idx);
}

/* ---- writes to the storage, each one asked for by its name and place before the download comes -------------------- */
/* The download itself goes where every download goes; when it is whole, it is written from there to the storage, in
 * pieces through an aligned buffer, each piece flushed and read back and compared. Only the UEFI's own transfer list
 * (see hc_take_back): with a kernel's still in the controller a write would be the kernel's to answer. */
static efi_block_io *part_write_bio;     /* the device the next download is written to */
static uint64_t part_write_lba, part_write_bytes;   /* where, and how many bytes it must be (0: any whole blocks) */

static int
part_write_go(efi_block_io *bio, uint64_t lba, const uint8_t *src, uint64_t n)
{
	uint64_t bs = bio->media->block_size;

	if (!hc_list_is_uefis()) {
		hc_print_state("write not made");
		print("write: NOT WRITTEN: UEFI's transfer list is not the one in the controller\n");
		return 0;
	}
	if (bs == 0 || bio->media->read_only || n == 0 || n % bs || lba + n / bs > bio->media->last_block + 1) {
		print("write: NOT WRITTEN: %d bytes at block %x of a %d-block device of %d (read only %d)\n", n, lba,
		    bio->media->last_block + 1, bs, (uint64_t)bio->media->read_only);
		return 0;
	}
	for (uint64_t off = 0; off < n; off += sizeof(dsu_check)) {
		uint64_t piece = n - off < sizeof(dsu_check) ? n - off : sizeof(dsu_check);
		efi_status ws, fs, rs;

		memcpy(dsu_check, src + off, (size_t)piece);
		flush_dcache((uint64_t)(uintptr_t)dsu_check, (uint64_t)(uintptr_t)dsu_check + piece);
		ws = bio->write_blocks(bio, bio->media->media_id, lba + off / bs, piece, dsu_check);
		fs = EFI_ERROR(ws) ? ws : bio->flush_blocks(bio);
		rs = EFI_ERROR(fs) ? fs : bio->read_blocks(bio, bio->media->media_id, lba + off / bs, piece, dsu_check);
		if (!EFI_ERROR(rs)) {
			flush_dcache((uint64_t)(uintptr_t)dsu_check, (uint64_t)(uintptr_t)dsu_check + piece);
		}
		if (EFI_ERROR(ws) || EFI_ERROR(fs) || EFI_ERROR(rs) || memcmp(dsu_check, src + off, (size_t)piece) != 0) {
			print("write: %d bytes at block %x: written %x, flushed %x, read back %x, %s\n", piece, lba + off / bs, ws, fs, rs,
			    EFI_ERROR(rs) ? "not compared" : memcmp(dsu_check, src + off, (size_t)piece) ? "DIFFERENT" : "the same");
			return 0;
		}
	}
	print("write: %d bytes at block %x written, flushed, read back the same\n", n, lba);
	return 1;
}

/* the device of a unit, as the block service lists it */
static efi_block_io *
unit_bio(uint64_t unit, uint64_t *blocks)
{
	for (uint32_t i = 0; i < block_shared.parts; i++) {
		if ((block_shared.part[i].flags & BLOCK_PART_UNIT) && block_shared.part[i].unit == unit && block_bios[i] != NULL) {
			*blocks = block_shared.part[i].blocks;
			return block_bios[i];
		}
	}
	return NULL;
}

/* a partition's device and its first block on it, as the block service lists it */
static efi_block_io *
named_part(const char *name, uint64_t *first, uint64_t *blocks)
{
	for (uint32_t i = 0; i < block_shared.parts; i++) {
		if (!(block_shared.part[i].flags & BLOCK_PART_UNIT) && str_eq(block_shared.part[i].name, name) && block_bios[i] != NULL) {
			*first = block_shared.part[i].start_lba;
			*blocks = block_shared.part[i].blocks;
			return block_bios[i];
		}
	}
	return NULL;
}

/* ---- where a driver that does not return is: samples taken from a timer ------------------------------------- */
/* A timer's notify runs from the firmware's interrupt, on the stack of the code it interrupted, below the
 * interrupt's saved context: there the interrupted PC stands right before the saved processor state, and the saved
 * frame pointer leads back through the driver's frame records. A PC inside the driver's image is a sample of where
 * the driver is. It works while the driver leaves interrupts and the task priority alone. */
static const uint8_t *ufs_base;
static uint64_t ufs_size;
static uint32_t sample_ticks, sample_count, sample_stop;
static void *sample_event;

static int
in_ufs_image(uint64_t a)
{
	return ufs_base != NULL && (uint64_t)(uintptr_t)ufs_base <= a && a < (uint64_t)(uintptr_t)ufs_base + ufs_size;
}

static void EFIAPI
sample_notify(void *event, void *ctx)
{
	uint64_t marker;
	const uint64_t *p = &marker;
	uint64_t elr = 0, lr = 0, fp = 0, f;
	uint32_t found = 0, k;

	(void)event;
	(void)ctx;
	if (sample_stop || ufs_base == NULL) {
		return;
	}
	sample_ticks++;
	if (sample_ticks < 5 || (sample_ticks % 5) != 0) {    /* the first after 50 ms, then one every 50 ms */
		return;
	}
	if (sample_ticks > 800 || sample_count >= 100) {      /* 8 seconds or 100 said: then the watchdog has its way */
		sample_stop = 1;
		return;
	}
	if (usb_wait_depth != 0) {
		return;                                             /* the driver's own console is being sent: not now */
	}
	/* the saved context: the PC before the processor state, or -- the PC being in the firmware (a stall, say) --
	 * the driver's return address 66 words below the processor state */
	for (uint64_t i = 66; i < 1024 && !found; i++) {
		if ((p[i + 1] & 0xf) != 5) {
			continue;
		}
		if (in_ufs_image(p[i]) || in_ufs_image(p[i - 66])) {
			found = 1;
		}
		if (found) {
			elr = p[i];
			lr = p[i - 66];
			fp = p[i - 67];
		}
	}
	sample_count++;
	if (in_ufs_image(elr)) {
		livef("[sample %d] pc +%x", (uint64_t)sample_count, elr - (uint64_t)(uintptr_t)ufs_base);
	} else {
		livef("[sample %d] pc %x (outside the driver)", (uint64_t)sample_count, elr);
	}
	if (found && in_ufs_image(lr) && lr != elr) {
		livef(" ret +%x", lr - (uint64_t)(uintptr_t)ufs_base);
	}
	/* the way back: frame records above this one, each its caller's record and its return address */
	f = fp;
	for (k = 0; k < 12 && found; k++) {
		const uint64_t *rec;
		uint64_t next, ra;
		if (f < (uint64_t)(uintptr_t)&marker || (f & 0xf) != 0) {
			break;
		}
		rec = (const uint64_t *)(uintptr_t)f;
		next = rec[0];
		ra = rec[1];
		if (next <= f || next - f > 0x4000) {
			break;
		}
		if (!in_ufs_image(ra)) {
			break;
		}
		livef(" +%x", ra - (uint64_t)(uintptr_t)ufs_base);
		f = next;
	}
	livef("\n");
}

/* ---- a fault in the driver, said over USB before the reset the loader's handler would make anyway --------------- */
static void EFIAPI
ufs_exception(int64_t type, uint64_t *ctx)
{
	uint64_t elr = ctx[EXC_CTX_ELR];

	print("\nUEFI EXCEPTION (driver running) type=%d elr=%x (+%x in the driver) esr=%x far=%x lr=%x sp=%x spsr=%x\n", (uint64_t)type, elr,
	    in_ufs_image(elr) ? elr - (uint64_t)(uintptr_t)ufs_base : 0, ctx[EXC_CTX_ESR], ctx[EXC_CTX_FAR], ctx[EXC_CTX_LR],
	    ctx[EXC_CTX_SP], ctx[EXC_CTX_SPSR]);
	compose_logs(NULL, 0);
	if (usb_wait_depth == 0) {
		sio_live = 0;
		sio_sending = 1;
		for (uint64_t o = 0; o < staged_len && o < 16384; o += 256) {
			uint64_t n = staged_len - o < 256 ? staged_len - o : 256;
			usb_tx((const uint8_t *)out_buf + o, (size_t)n);
		}
	}
	ST->rt->reset_system(0 /* EfiResetCold */, 0, 0, NULL);
	for (;;) {
	}
}


