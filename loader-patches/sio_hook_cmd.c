		} else if (starts_with(cmd, "oem sio hook") && !busy) {
			/* hook the shim's serial-port library (see the console capture above); "oem sio hook live" also sends
			   every line to the host as it is written. This firmware's shim names it "SerialPort Lib". The test line
			   is written with the sending off: a line of its own before the reply would be taken for the reply */
			log_len = 0;
			static const efi_guid shim_hob_guid = { 0xbedaeabc, 0x5e70, 0x4d66, { 0x97, 0x33, 0x21, 0x3d, 0x07, 0x2b, 0x9d, 0x04 } };
			const uint8_t *data = hob_guid_extension(&shim_hob_guid, NULL);
			struct shim_loader *loader = data ? *(struct shim_loader *const *)data : NULL;
			struct sio_lib *sio = NULL;
			efi_status st;
			print("shim library HOB: %x, loader %x\n", (uint64_t)data, (uint64_t)loader);
			if (loader != NULL && loader->load_lib != NULL) {
				print("loader version %x\n", (uint64_t)loader->version);
				if (sio_hooked) {
					print("already hooked\n");
				} else {
					st = loader->load_lib("SerialPort Lib", 0x10001, (void **)&sio);
					if (EFI_ERROR(st)) {
						st = loader->load_lib("Serial Port Lib", 0x10001, (void **)&sio);
					}
					print("serial port lib: status %x at %x\n", st, (uint64_t)sio);
					if (!EFI_ERROR(st) && sio != NULL && sio->write != NULL) {
						sio_write_orig = sio->write;
						sio->write = sio_write_hook;
						sio_hooked = 1;
						print("serial port write hooked (was %x, now %x); ", (uint64_t)sio_write_orig, (uint64_t)sio->write);
						((sio_write_fn)sio->write)((uint8_t *)"console captured\n", 17);
					}
				}
			}
			compose_logs(NULL, 0);
			fb_reply("OKAY", "done");
