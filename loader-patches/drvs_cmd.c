		} else if (starts_with(cmd, "oem piinfo") && !busy) {
			/* read only: what the firmware's platform information protocol writes into its callers' buffers -- the
			 * UFS driver gives it 16 bytes, and is not again what it was if more is written */
			log_len = 0;
			static const efi_guid pi_guid = { 0x157a5c45, 0x21b2, 0x43c5, { 0xba, 0x7c, 0x82, 0x2f, 0xee, 0x5f, 0xe5, 0x99 } };
			typedef efi_status (EFIAPI * pi_get_fn)(void *, void *);
			typedef efi_status (EFIAPI * pi_get2_fn)(void *, uint32_t, void *);
			void *iface = NULL;
			static uint8_t buf[0x600];
			efi_status st = BS->locate_protocol(&pi_guid, NULL, &iface);
			print("platform info protocol: status %x interface %x\n", st, (uint64_t)iface);
			if (!EFI_ERROR(st) && iface != NULL) {
				void **fns = iface;
				uint64_t last = 0;
				memset(buf, 0xaa, 0x600);
				st = ((pi_get_fn)fns[1])(iface, buf);
				print("get info: status %x\n", st);
				for (uint64_t i = 0; i < 0x600; i++) {
					if (buf[i] != 0xaa) last = i + 1;
				}
				print("bytes written (over a 0xaa fill, to the last changed): %d\n", last);
				for (uint64_t i = 0; i + 4 <= last + 4 && i < 0x200; i += 4) {
					print("%s%x", i % 32 ? " " : "\n  %x:", (uint64_t)*(const uint32_t *)(buf + i));
				}
				print("\n");
				for (uint32_t t = 0; t <= 8; t++) {
					memset(buf, 0, 0x600);
					st = ((pi_get2_fn)fns[2])(iface, t, buf);
					last = 0;
					for (uint64_t i = 0; i < 0x600; i++) {
						if (buf[i]) last = i + 1;
					}
					print("get by type %d: status %x, %d bytes:", (uint64_t)t, st, last);
					for (uint64_t i = 0; i + 4 <= last + 4 && i < 0x40; i += 4) {
						print(" %x", (uint64_t)*(const uint32_t *)(buf + i));
					}
					print("\n");
				}
			}
			compose_logs(NULL, 0);
			fb_reply("OKAY", "done");
		} else if (starts_with(cmd, "oem unitread") && !busy) {
			/* read only: "oem unitread UNIT LBA BLOCKS" (the two in hex; BLOCKS at most 512): that many blocks of a
			 * unit's device, from LBA, staged for "upload" */
			log_len = 0;
			const char *arg = cmd + 12;
			uint64_t unit = 0, lba = 0, blocks = 0, have = 0;
			efi_block_io *bio;
			while (*arg == ' ') {
				arg++;
			}
			if (!number_given(&arg, 10, &unit) || !number_given(&arg, 16, &lba) || !number_given(&arg, 16, &blocks) || *arg != 0) {
				fb_reply("FAIL", "oem unitread UNIT LBA BLOCKS (hex, hex)");
				return;
			}
			block_start();
			bio = unit_bio(unit, &have);
			if (bio == NULL || bio->media == NULL) {
				print("unitread: no such unit\n");
				compose_logs(NULL, 0);
				fb_reply("OKAY", "done");
				return;
			}
			if (blocks == 0 || blocks > 512 || bio->media->block_size != 4096 || lba > have || blocks > have - lba ||
			    EFI_ERROR(bio->read_blocks(bio, bio->media->media_id, lba, blocks * 4096, block_buffer))) {
				fb_reply("FAIL", "out of the unit, or not read");
				return;
			}
			print("unitread: %d blocks of unit %d from %x staged\n", blocks, unit, lba);
			compose_logs(NULL, 0);
			/* (into the block buffer: out_buf holds the last run's kernel log, which "oem log" puts after the loader's) */
			staged_data = (const char *)block_buffer;
			staged_len = blocks * 4096;
			fb_reply("OKAY", "");
		} else if (starts_with(cmd, "oem unitwrite") && !busy) {
			/* "oem unitwrite UNIT LBA BLOCKS" (the two in hex; BLOCKS at most 512): the next download, just that many
			 * blocks of 4096, is written at LBA of that unit -- flushed, read back and compared. The storage is changed
			 * by this and by nothing else here. */
			log_len = 0;
			const char *arg = cmd + 13;
			uint64_t unit = 0, lba = 0, blocks = 0, have = 0;
			efi_block_io *bio;
			while (*arg == ' ') {
				arg++;
			}
			if (!number_given(&arg, 10, &unit) || !number_given(&arg, 16, &lba) || !number_given(&arg, 16, &blocks) || *arg != 0) {
				fb_reply("FAIL", "oem unitwrite UNIT LBA BLOCKS (hex, hex)");
				return;
			}
			block_start();
			bio = unit_bio(unit, &have);
			if (bio == NULL || bio->media == NULL || blocks == 0 || blocks > 512 || bio->media->block_size != 4096 ||
			    bio->media->read_only || lba > have || blocks > have - lba) {
				fb_reply("FAIL", "no such unit, or out of it");
				return;
			}
			part_write_bio = bio;
			part_write_lba = lba;
			part_write_bytes = blocks * 4096;
			compose_logs(NULL, 0);
			fb_reply("OKAY", "");
		} else if (starts_with(cmd, "oem darwinwrite") && !busy) {
			/* "oem darwinwrite BLOCK" (hex): the next download is written into the partition darwin from its block BLOCK
			 * -- whole blocks, inside the partition --, each piece flushed, read back and compared */
			log_len = 0;
			const char *arg = cmd + 15;
			uint64_t block = 0, first = 0, have = 0;
			efi_block_io *bio;
			while (*arg == ' ') {
				arg++;
			}
			if (!number_given(&arg, 16, &block) || *arg != 0) {
				fb_reply("FAIL", "oem darwinwrite BLOCK (hex)");
				return;
			}
			block_start();
			bio = named_part("darwin", &first, &have);
			if (bio == NULL || bio->media == NULL || bio->media->block_size != 4096 || bio->media->read_only || block > have) {
				print("darwinwrite: no partition darwin that can be written\n");
				compose_logs(NULL, 0);
				fb_reply("FAIL", "no partition darwin");
				return;
			}
			part_write_bio = bio;
			part_write_lba = first + block;
			part_write_bytes = 0;
			print("darwinwrite: the next download goes to darwin's block %x (the unit's %x), at most %d blocks\n", block, first + block,
			    have - block);
			compose_logs(NULL, 0);
			fb_reply("OKAY", "");
		} else if (starts_with(cmd, "oem gptdump") && !busy) {
			/* read only: a unit's partition table as it lies on the storage. usage: oem gptdump UNIT */
			log_len = 0;
			const char *arg = cmd + 11;
			uint64_t unit = 0;
			while (*arg == ' ') {
				arg++;
			}
			if (*arg && (!number_given(&arg, 10, &unit) || *arg != 0 || unit > 15)) {
				fb_reply("FAIL", "oem gptdump UNIT, 0 to 15");
			} else {
				block_start();
				gpt_dump(unit);
				compose_logs(NULL, 0);
				fb_reply("OKAY", "done");
			}
		} else if (starts_with(cmd, "oem partheader") && !busy) {
			/* read only: the first block of a partition -- an Android boot image's header said, else the bytes */
			log_len = 0;
			char name[40];
			unsigned k = 0;
			const char *c = cmd + 14;
			efi_block_io *bio;
			uint64_t at = 0;
			while (*c == ' ') {
				c++;
			}
			while (*c != 0 && *c != ' ' && k + 1 < sizeof(name)) {
				name[k++] = *c++;
			}
			name[k] = 0;
			bio = NULL;
			block_start();
			for (uint32_t i = 0; i < block_shared.parts && bio == NULL; i++) {
				if (!(block_shared.part[i].flags & BLOCK_PART_UNIT) && str_eq(block_shared.part[i].name, name)) {
					bio = block_bios[i];    /* its unit's device: the partition's first block is start_lba into it */
					at = block_shared.part[i].start_lba;
				}
			}
			if (bio == NULL) {
				print("partheader: no partition named %s\n", name);
			} else if (EFI_ERROR(bio->read_blocks(bio, bio->media->media_id, at, 4096, block_buffer))) {
				print("partheader: read failed\n");
			} else {
				const uint8_t *b = block_buffer;
				print("partheader: %s, at block %x of its unit\n", name, at);
				if (memcmp(b, "ANDROID!", 8) == 0) {
					print("  Android boot image: kernel %d bytes at %x, ramdisk %d at %x, second %d, page %d, header version %d, os version %x, name %s\n",
					    *(const uint32_t *)(b + 8), *(const uint32_t *)(b + 12), *(const uint32_t *)(b + 16), *(const uint32_t *)(b + 20),
					    *(const uint32_t *)(b + 24), *(const uint32_t *)(b + 36), *(const uint32_t *)(b + 40), *(const uint32_t *)(b + 44),
					    (const char *)b + 48);
				}
				for (int row = 0; row < 8; row++) {
					print("  %x:", (uint64_t)(row * 16));
					for (int j = 0; j < 16; j++) {
						print(" %x%x", (uint64_t)(b[row * 16 + j] >> 4), (uint64_t)(b[row * 16 + j] & 15));
					}
					print("\n");
				}
			}
			compose_logs(NULL, 0);
			fb_reply("OKAY", "done");
		} else if (starts_with(cmd, "oem benchread") && !busy) {
			/* read only: how fast the storage reads through the firmware's driver -- 4 MB, 64 KB and 4 KB pieces, one
			 * request at a time, and 4 KB pieces at random places. usage: oem benchread [MB]  (after "oem ufs start") */
			log_len = 0;
			const char *arg = cmd + 13;
			uint64_t mb = 256;
			efi_block_io *bio = NULL;
			uint64_t bs, freq = READ_SYSREG(CNTFRQ_EL0), start, t0, t, done, seed = 0x9e3779b97f4a7c15ULL;
			uint32_t p = 0;
			while (*arg == ' ') {
				arg++;
			}
			if (*arg && (!number_given(&arg, 10, &mb) || *arg != 0 || mb == 0 || mb > 4096)) {
				fb_reply("FAIL", "oem benchread [MB], up to 4096");
				return;
			}
			for (uint32_t i = 0; i < block_shared.parts; i++) {
				if ((block_shared.part[i].flags & BLOCK_PART_UNIT) == 0 && str_eq(block_shared.part[i].name, "userdata")) {
					p = i;
					break;
				}
			}
			if (block_shared.parts != 0) {
				bio = block_bios[p];
			}
			if (bio == NULL || bio->media == NULL) {
				print("benchread: no storage yet (oem ufs start first)\n");
			} else {
				bs = bio->media->block_size;
				start = (1024ULL << 20) / bs;           /* past the first gigabyte: nothing of the system's is there */
				print("benchread: %s (%d, %d MB, block %d), %d MB each way\n", block_shared.part[p].name, (uint64_t)p,
				    (uint64_t)(block_shared.part[p].blocks * bs >> 20), bs, mb);
				for (int way = 0; way < 3; way++) {
					uint64_t chunk = way == 0 ? (4ULL << 20) : way == 1 ? (64ULL << 10) : (4ULL << 12);
					uint64_t n = mb * (1ULL << 20) / chunk, ok = 0;
					efi_status s2 = 0;
					t0 = READ_SYSREG(CNTVCT_EL0);
					for (uint64_t i = 0; i < n; i++) {
						s2 = bio->read_blocks(bio, bio->media->media_id, start + i * chunk / bs, chunk, block_buffer);
						if (EFI_ERROR(s2)) {
							break;
						}
						ok++;
					}
					t = READ_SYSREG(CNTVCT_EL0) - t0;
					done = ok * chunk;
					print("benchread: %d KB pieces: %d of %d, %d ms, %d MB/s%s\n", chunk >> 10, ok, n, t * 1000 / freq,
					    t ? done * freq / t / (1ULL << 20) : 0, ok < n ? " (a read failed)" : "");
					if (ok < n) {
						print("benchread: status %x\n", s2);
					}
				}
				{
					uint64_t n = 2000, ok = 0, span = mb * (1ULL << 20) / bs;
					efi_status s2 = 0;
					t0 = READ_SYSREG(CNTVCT_EL0);
					for (uint64_t i = 0; i < n; i++) {
						seed ^= seed << 13;
						seed ^= seed >> 7;
						seed ^= seed << 17;
						s2 = bio->read_blocks(bio, bio->media->media_id, start + seed % span, 4096, block_buffer);
						if (EFI_ERROR(s2)) {
							break;
						}
						ok++;
					}
					t = READ_SYSREG(CNTVCT_EL0) - t0;
					print("benchread: 4 KB at random places: %d of %d, %d us each, %d a second%s\n", ok, n, ok ? t / ok * 1000000 / freq : 0,
					    t ? ok * freq / t : 0, ok < n ? " (a read failed)" : "");
				}
			}
			compose_logs(NULL, 0);
			fb_reply("OKAY", "done");
		} else if (starts_with(cmd, "oem proto") && !busy) {
			/* read only: a protocol's interface -- where its functions are, which image owns each, the image's
			 * volume file, and the second function's first instructions. usage: oem proto <guid> */
			log_len = 0;
			static const efi_guid li_guid = { 0x5b1b31a1, 0x9562, 0x11d2, { 0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
			struct li { uint32_t rev, pad0; efi_handle parent; void *st; efi_handle device; void *path; void *resv; uint32_t optsize, pad1; void *opt; void *base; uint64_t size; uint32_t ctype, dtype; void *unload; };
			efi_guid g;
			void *iface = NULL;
			const char *s = cmd + 10;
			efi_status st;
			while (*s == ' ') {
				s++;
			}
			if (!parse_guid(s, &g)) {
				print("usage: oem proto <guid>\n");
			} else {
				st = BS->locate_protocol(&g, NULL, &iface);
				print("protocol: status %x interface %x\n", st, (uint64_t)iface);
				if (!EFI_ERROR(st) && iface != NULL) {
					void **fns = iface;
					void *owner_code = NULL;
					print("interface bytes:");
					for (int i = 0; i < 0x40; i++) print("%s%x%x", i % 16 ? " " : "\n  ", ((const uint8_t *)iface)[i] >> 4, ((const uint8_t *)iface)[i] & 15);
					print("\n");
					for (int i = 0; i < 8; i++) {
						uint64_t f = (uint64_t)fns[i];
						efi_handle *hs = NULL;
						uint64_t n = 0;
						print("  [%d] %x", (uint64_t)i, f);
						if (!EFI_ERROR(BS->locate_handle_buffer(ByProtocol, &li_guid, NULL, &n, &hs))) {
							for (uint64_t j = 0; j < n; j++) {
								struct li *li;
								if (EFI_ERROR(BS->handle_protocol(hs[j], &li_guid, (void **)&li)) || li == NULL || li->base == NULL) continue;
								if ((uint64_t)li->base <= f && f < (uint64_t)li->base + li->size) {
									const uint8_t *p = li->path;
									uint64_t o = 0;
									print("  image %d base %x size %x (+%x), file", j, (uint64_t)li->base, li->size, f - (uint64_t)li->base);
									if (p != NULL) {
										while (o + 24 < 128 && p[o] != 0x7f) {
											uint64_t len = p[o + 2] | (uint64_t)p[o + 3] << 8;
											if (len < 4) break;
											if (p[o] == 4 && p[o + 1] == 6) {
												print(" ");
												for (int q = 0; q < 16; q++) print("%x%x%s", p[o + 4 + q] >> 4, p[o + 4 + q] & 15, q == 3 || q == 5 || q == 7 || q == 9 ? "-" : "");
											}
											o += len;
										}
									}
									if (i == 1) owner_code = fns[i];
								}
							}
							BS->free_pool(hs);
						}
						print("\n");
					}
					if (owner_code != NULL) {
						const uint8_t *code = owner_code;
						print("code at [1], 0x300 bytes:");
						for (int i = 0; i < 0x300; i++) print("%s%x%x", i % 32 ? " " : "\n  ", code[i] >> 4, code[i] & 15);
						print("\n");
					}
				}
			}
			compose_logs(NULL, 0);
			fb_reply("OKAY", "done");
		} else if (starts_with(cmd, "oem ufs start") && !busy) {
			/*
			 * The storage driver started by hand: taken from the volume through the firmware's own volume protocol,
			 * loaded from a FvFile device path and started; then the storage listed as the block service sees it.
			 * The driver is kept out of the dispatcher's way (its dependency nothing provides), so this is the only
			 * way it runs. The watchdog is fed only while the loader waits for commands: a driver that never
			 * returns costs a reset, not a hand on the power key. What is said here goes to the host as it happens,
			 * the driver's own console with it; a timer takes samples of where the driver is, and a fault in it is
			 * said over USB before the reset.
			 */
			log_len = 0;
			static const efi_guid fv2_guid = { 0x220e73b6, 0x6bdb, 0x4413, { 0x84, 0x05, 0xb9, 0x74, 0xb1, 0x08, 0x61, 0x9a } };
			static const efi_guid dp_guid = EFI_DEVICE_PATH_GUID;
			static const efi_guid blk_guid = EFI_BLOCK_IO_GUID;
			static const efi_guid li_guid = { 0x5b1b31a1, 0x9562, 0x11d2, { 0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
			static const efi_guid cpu_guid = EFI_CPU_ARCH_GUID;
			static const efi_guid ufs_guid = { 0x0d35cd8e, 0x97ea, 0x4f9a, { 0x96, 0xaf, 0x0f, 0x0d, 0x89, 0xf7, 0x65, 0x67 } };
			struct fv2 { void *getattrs, *setattrs, *readfile, *readsection, *writefile, *getnext; uint32_t keysize, pad; efi_handle parent; void *getinfo, *setinfo; };
			struct li { uint32_t rev, pad0; efi_handle parent; void *st; efi_handle device; void *path; void *resv; uint32_t optsize, pad1; void *opt; void *base; uint64_t size; uint32_t ctype, dtype; void *unload; };
			typedef efi_status (EFIAPI * rs_fn)(struct fv2 *, const efi_guid *, uint8_t, uint64_t, void **, uint64_t *, uint32_t *);
			typedef efi_status (EFIAPI * load_fn)(int, efi_handle, void *, void *, uint64_t, efi_handle *);
			typedef efi_status (EFIAPI * start_fn)(efi_handle, uint64_t *, char16 **);
			typedef efi_status (EFIAPI * create_event_fn)(uint32_t, uint64_t, void (EFIAPI *)(void *, void *), void *, void **);
			typedef efi_status (EFIAPI * set_timer_fn)(void *, int64_t, uint64_t);
			typedef uint64_t (EFIAPI * drv_swrite_fn)(uint8_t *, uint64_t);
			typedef void (* drv_dprint_fn)(uint32_t, const char *, ...);
			static const uint8_t entry_mark[4] = { 0x1f, 0x00, 0x00, 0xf1 };      /* its entry (cmp x0, #0) */
			static const uint8_t swrite_mark[4] = { 0xf5, 0x0f, 0x1d, 0xf8 };    /* its SerialPortWrite */
			efi_handle *hs = NULL;
			uint64_t n = 0;
			static const efi_guid shim_hob_guid2 = { 0xbedaeabc, 0x5e70, 0x4d66, { 0x97, 0x33, 0x21, 0x3d, 0x07, 0x2b, 0x9d, 0x04 } };
			int hooked_cpu = 0, kebab_binary = 0;
			efi_status st = 0;
			if (!EFI_ERROR(BS->locate_handle_buffer(ByProtocol, &blk_guid, NULL, &n, &hs))) {
				livef("block io handles before: %d\n", n);
			} else {
				livef("block io handles before: none\n");
			}
			if (ufs_image == NULL && !EFI_ERROR(BS->locate_handle_buffer(ByProtocol, &fv2_guid, NULL, &n, &hs))) {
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
					livef("loading the UFS driver from volume %d (path %d bytes)\n", i, dl);
					st = ((load_fn)BS->load_image)(0, IMAGE, path, NULL, 0, &ufs_image);
					livef("load_image: status %x handle %x\n", st, (uint64_t)ufs_image);
					if (EFI_ERROR(st)) ufs_image = NULL;
				}
			}
			if (ufs_image == NULL) {
				livef("UFS driver not loaded\n");
			} else {
				struct li *li = NULL;
				if (!EFI_ERROR(BS->handle_protocol(ufs_image, &li_guid, (void **)&li)) && li != NULL) {
					ufs_base = li->base;
					ufs_size = li->size;
					livef("image %x size %x, entry +%x\n", (uint64_t)li->base, li->size,
					    (uint64_t)*(const uint32_t *)(ufs_base + *(const uint32_t *)(ufs_base + 0x3c) + 28));
					if (ufs_size > 0x119b8 && memcmp(ufs_base + 0x1000, entry_mark, 4) == 0 && memcmp(ufs_base + 0x119b4, swrite_mark, 4) == 0) {
						kebab_binary = 1;
						livef("the kebab binary: its console is called once its constructors have run\n");
					} else {
						livef("not the kebab binary: its console not called\n");
					}
				} else {
					livef("loaded image protocol: status %x\n", st);
				}
				/* the library the driver asks for (version 0): the one whose write is hooked, or another? */
				{
					const uint8_t *data = hob_guid_extension(&shim_hob_guid2, NULL);
					struct shim_loader *shim = data ? *(struct shim_loader *const *)data : NULL;
					struct sio_lib *sio0 = NULL;
					efi_status s0 = 0xffffffff;
					if (shim != NULL && shim->load_lib != NULL) {
						s0 = shim->load_lib("SerialPort Lib", 0, (void **)&sio0);
					}
					livef("library asked with version 0: status %x at %x, write %x (the hook: %d)\n", s0, (uint64_t)sio0,
					    sio0 ? (uint64_t)sio0->write : 0, (uint64_t)(sio0 && sio0->write == sio_write_hook));
				}
				livef("platform information for the driver: %s\n", pi_wrap_install() ? "16 bytes, as its own firmware gives it" : "protocol not found, as it comes");
				sample_ticks = sample_count = sample_stop = 0;
				sample_event = NULL;
				if (!EFI_ERROR(((create_event_fn)BS->create_event)(0x80000000u /* EVT_TIMER */ | 0x200u /* EVT_NOTIFY_SIGNAL */, 8 /* TPL_CALLBACK */,
				    sample_notify, NULL, &sample_event)) && !EFI_ERROR(((set_timer_fn)BS->set_timer)(sample_event, 1 /* TimerPeriodic */, 100000 /* 10 ms */))) {
					livef("sampler: every 50 ms\n");
				} else {
					livef("sampler: not started\n");
					sample_event = NULL;
				}
				efi_cpu_arch *cpu;
				if (!EFI_ERROR(BS->locate_protocol(&cpu_guid, NULL, (void **)&cpu))) {
					/* a fault while the driver runs: said over USB first (exception.c's handler is put back after).
					 * The firmware takes one handler per exception type: the loader's is let go for the while */
					for (int64_t type = 0; type <= 3; type += 3) {
						cpu->register_interrupt_handler(cpu, type, NULL);
						if (!EFI_ERROR(cpu->register_interrupt_handler(cpu, type, ufs_exception))) hooked_cpu = 1;
					}
				}
				livef("faults while it runs: %s\n", hooked_cpu ? "said over USB" : "the loader's handler only");
				if (ufs_driver_started) {
					st = 0;                  /* the loader started it at boot: not twice */
					sample_stop = 1;
				} else {
					livef("starting the UFS driver\n");
					sio_live = sio_hooked;    /* whatever it says goes to the host as it is said */
					st = ((start_fn)BS->start_image)(ufs_image, NULL, NULL);
					sio_live = 0;
					ufs_driver_started = !EFI_ERROR(st);
				}
				sample_stop = 1;
				if (hooked_cpu) {
					for (int64_t type = 0; type <= 3; type += 3) {
						cpu->register_interrupt_handler(cpu, type, exception_handler);
					}
				}
				if (sample_event != NULL) {
					((set_timer_fn)BS->set_timer)(sample_event, 0 /* TimerCancel */, 0);
					BS->close_event(sample_event);
					sample_event = NULL;
				}
				livef("start_image: status %x (%d samples)\n", st, (uint64_t)sample_count);
				if (kebab_binary && ufs_base != NULL) {
					/* its constructors having run, its own console path and its error-level print, called where it stands */
					livef("the driver's console, through its own code: ");
					((drv_swrite_fn)(ufs_base + 0x119b4))((uint8_t *)"driver serial path OK\n", 23);
					((drv_dprint_fn)(ufs_base + 0x4c64))(0x80000000, "driver error-level print %x\n", (uint64_t)0x1234);
					livef("(said)\n");
				}
				if (!EFI_ERROR(BS->locate_handle_buffer(ByProtocol, &blk_guid, NULL, &n, &hs))) {
					livef("block io handles after: %d\n", n);
				} else {
					livef("block io handles after: none\n");
				}
				block_start();
				livef("block service: parts %d\n", (uint64_t)block_shared.parts);
				for (uint32_t p = 0; p < block_shared.parts && p < 128; p++) {
					livef("  part %d: %s bs %d blocks %x start %x unit %d flags %x\n", (uint64_t)p, block_shared.part[p].name,
					    (uint64_t)block_shared.part[p].block_size, (uint64_t)block_shared.part[p].blocks,
					    (uint64_t)block_shared.part[p].start_lba, (uint64_t)block_shared.part[p].unit, (uint64_t)block_shared.part[p].flags);
				}
			}
			compose_logs(NULL, 0);
			fb_reply("OKAY", "done");
		} else if (starts_with(cmd, "oem ufs read") && !busy) {
			/* read only: one block (the GPT header's place) from every whole-device Block I/O, the signatures shown */
			log_len = 0;
			static const efi_guid blk_guid2 = EFI_BLOCK_IO_GUID;
			efi_handle *hs = NULL;
			uint64_t n = 0;
			if (!EFI_ERROR(BS->locate_handle_buffer(ByProtocol, &blk_guid2, NULL, &n, &hs))) {
				for (uint64_t i = 0; i < n; i++) {
					efi_block_io *bio;
					efi_status st;
					if (EFI_ERROR(BS->handle_protocol(hs[i], &blk_guid2, (void **)&bio)) || bio == NULL || bio->media == NULL ||
					    bio->media->logical || bio->media->block_size == 0 || bio->media->block_size > BLOCK_BUFFER_SIZE) continue;
					memset(block_buffer, 0, 64);
					st = bio->read_blocks(bio, bio->media->media_id, 1, bio->media->block_size, block_buffer);
					livef("unit %d: media %x bs %d last block %x present %d: read lba 1 -> %x, %s\n", i, (uint64_t)bio->media->media_id,
					    (uint64_t)bio->media->block_size, bio->media->last_block, (uint64_t)bio->media->present, st,
					    memcmp(block_buffer, "EFI PART", 8) == 0 ? "EFI PART" : "no GPT signature");
				}
				livef("block io handles: %d\n", n);
			} else {
				livef("block io handles: none\n");
			}
			compose_logs(NULL, 0);
			fb_reply("OKAY", "done");
		} else if (starts_with(cmd, "oem drvs") && !busy) {
			/* read only: what the firmware offers -- the storage's protocols, the device paths, the loaded images */
			log_len = 0;
			static const efi_guid hob_list_guid = { 0x7739f24c, 0x93d7, 0x11d4, { 0x9a, 0x3a, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
			static const efi_guid li_guid2 = { 0x5b1b31a1, 0x9562, 0x11d2, { 0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
			static const efi_guid db_guid = { 0x18a031ab, 0xb443, 0x4d1a, { 0xa5, 0xc0, 0x0c, 0x09, 0x26, 0x1e, 0x9f, 0x71 } };
			static const efi_guid dp_guid2 = EFI_DEVICE_PATH_GUID;
			static const efi_guid blk_guid3 = EFI_BLOCK_IO_GUID;
			static const efi_guid part_guid = EFI_PARTITION_INFO_GUID;
			static const efi_guid smem_guid = { 0xf4e5c7d0, 0xd239, 0x47cb, { 0xaa, 0xcd, 0x7f, 0x66, 0xef, 0x76, 0x32, 0x38 } };
			struct li2 { uint32_t rev, pad0; efi_handle parent; void *st; efi_handle device; void *path; void *resv; uint32_t optsize, pad1; void *opt; void *base; uint64_t size; uint32_t ctype, dtype; void *unload; };
			efi_handle *hs = NULL;
			uint64_t n = 0;
			const uint8_t *hob = NULL;
			for (uint64_t i = 0; i < ST->nr_tables; i++) {
				if (memcmp(&ST->tables[i].guid, &hob_list_guid, 16) == 0) {
					hob = ST->tables[i].table;
				}
			}
			print("hob list: %x\n", (uint64_t)hob);
			if (hob != NULL) {
				print("hob head:");
				for (int q = 0; q < 72; q++) print("%s%x", (uint64_t)hob[q] < 16 ? "0" : "", (uint64_t)hob[q]);
				print("\n");
				const uint8_t *h = hob;
				print("hobs:");
				for (int k = 0; k < 60; k++) {
					uint16_t type = *(const uint16_t *)h;
					uint16_t hlen = *(const uint16_t *)(h + 2);
					if (hlen < 8 || type == 0xffff) break;
					if (type == 0x0004) {
						const uint8_t *g = h + 8;
						print(" %x/%d[%x%x%x%x]", (uint64_t)type, (uint64_t)hlen, (uint64_t)g[0], (uint64_t)g[1], (uint64_t)g[2], (uint64_t)g[3]);
					} else {
						print(" %x/%d", (uint64_t)type, (uint64_t)hlen);
					}
					h += hlen;
				}
				print("\n");
			}
			const char *names[5] = { "block io", "partition info", "driver binding", "smem", "device path" };
			const efi_guid *gs[5] = { &blk_guid3, &part_guid, &db_guid, &smem_guid, &dp_guid2 };
			for (int i = 0; i < 5; i++) {
				if (!EFI_ERROR(BS->locate_handle_buffer(ByProtocol, gs[i], NULL, &n, &hs))) {
					print("%s: %d handles\n", names[i], n);
					if (i == 4) {
						for (uint64_t j = 0; j < n && j < 40; j++) {
							const efi_device_path *dp = NULL;
							const uint8_t *p;
							uint64_t o = 0;
							if (EFI_ERROR(BS->handle_protocol(hs[j], &dp_guid2, (void **)&dp)) || dp == NULL) continue;
							p = (const uint8_t *)dp;
							print("  dev %d: %x", j, (uint64_t)hs[j]);
							while (o + 4 < 256 && p[o] != 0x7f) {
								uint64_t len = p[o + 2] | (uint64_t)p[o + 3] << 8;
								if (len < 4) break;
								print(" %x.%x[", (uint64_t)p[o], (uint64_t)p[o + 1]);
								for (uint64_t q = 4; q < len && q < 24; q++) print("%s%x", (uint64_t)p[o + q] < 16 ? "0" : "", (uint64_t)p[o + q]);
								print("]");
								o += len;
							}
							print("\n");
						}
					}
				} else {
					print("%s: none\n", names[i]);
				}
			}
			if (!EFI_ERROR(BS->locate_handle_buffer(ByProtocol, &li_guid2, NULL, &n, &hs))) {
				for (uint64_t i = 0; i < n; i++) {
					struct li2 *li;
					const uint8_t *b;
					uint32_t pe, o;
					if (EFI_ERROR(BS->handle_protocol(hs[i], &li_guid2, (void **)&li)) || li == NULL || li->base == NULL) continue;
					b = li->base;
					if (b[0] != 'M' || b[1] != 'Z') continue;
					pe = *(const uint32_t *)(b + 0x3c);
					if (pe + 200 >= li->size || *(const uint32_t *)(b + pe) != 0x00004550u) continue;
					o = pe + 24;
					print("img %d: base %x size %x entry +%x image %x\n", i, (uint64_t)li->base, li->size,
					    (uint64_t)*(const uint32_t *)(b + o + 4), (uint64_t)*(const uint32_t *)(b + o + 16));
				}
				print("images: %d\n", n);
			}
			compose_logs(NULL, 0);
			fb_reply("OKAY", "done");
		} else if (starts_with(cmd, "oem ufs") && !busy) {
