#pragma once

#include <dlfcn.h>
#include <stdint.h>
#include <stddef.h>

/*
 * libEDR's server, which tells CoreAnimation how far over SDR white the display can go (its headroom) and when that
 * changes. On an iPhone CoreBrightness starts it inside the window server (DisplayCreateWithCapabilitiesAndID:
 * CBEDRServerStartServer, CBEDRServerAddMainDisplay) once it has a display of its own; here it has none, so nothing
 * served com.apple.libEDR.Notification. Its absence was not quiet: each frame with EDR content CoreAnimation
 * (IOMFBServer::set_edr_enabled -> register_libedr_callbacks -> CA::EDRClient::client) asks libEDR for a client with a
 * timeout of 0, which libEDR answers at once only from a server in the same process; otherwise the client is 0 and the
 * next frame asks again -- 44 times a second in the wallpaper gallery ("cannot register libEDR callback"), a thread of
 * CoreAnimation's queue in libEDR's XPC a third of the time. (A server in a process of its own answers, but after a
 * timeout of 0 has run out.) Started here, before CoreAnimation's first question, with the server's own state for the
 * display: headroom 1, as this panel has (the same calls CoreBrightness makes, without its brightness, which the
 * kernel's backlight driver keeps). The job keeps the service's name (root26-ios.sh), or the listener would have no
 * port to check in.
 */
static const char *
edr_start_main_display(void)
{
	void *edr = dlopen("/System/Library/PrivateFrameworks/libEDR.framework/libEDR", RTLD_NOW);
	void (*start)(void) = edr != NULL ? (void (*)(void))dlsym(edr, "EDRServerStartService") : NULL;
	void (*add_main)(uint32_t) = edr != NULL ? (void (*)(uint32_t))dlsym(edr, "EDRServerAddMainDisplay") : NULL;

	if (start == NULL || add_main == NULL) {
		return edr == NULL ? "libEDR unavailable" : "libEDR server functions unavailable";
	}
	start();
	add_main(1);            /* (CoreAnimation's client asks for display 1: "EDRCreateClientForDisplayWithTimeout: cid=0 did=1") */
	return NULL;
}
