/* Part of the loader (included by loader.c, not compiled alone): upload the staged bytes after the DATA reply. */
#ifndef HAKIOS_LOADER_UPLOAD_H
#define HAKIOS_LOADER_UPLOAD_H

static int
fb_upload_chunks(const uint8_t *data, uint64_t len, int busy)
{
	uint64_t sent = 0;

	while (sent < len) {
		uint64_t chunk = len - sent > USB_CHUNK ? USB_CHUNK : len - sent;
		if (usb_tx(data + sent, chunk) < 0) {
			return 0;
		}
		sent += chunk;
		host_last_cmd = READ_SYSREG(CNTVCT_EL0);
#ifdef RAM_STORAGE_DATA
		/* A live framebuffer spans many transfers. Give one pending
		 * storage request a turn between completed transfers, outside
		 * the USB driver and never while uploading its UFS buffer. */
		if (busy && block_enabled && sent < len && data != block_buffer) {
			block_poll();
		}
#else
		(void)busy;
#endif
	}
	return 1;
}

#endif
