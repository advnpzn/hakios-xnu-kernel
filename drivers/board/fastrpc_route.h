/* The sensor PD's FastRPC context bank is separate from the LPASS audio stream. */
#ifndef HAKIOS_FASTRPC_ROUTE_H
#define HAKIOS_FASTRPC_ROUTE_H

#include <libkern/libkern.h>
#include "board.h"

struct fastrpc_route {
	uint32_t apps, stream;
	uint64_t context;
};

static inline bool
fastrpc_sensor_route(const struct hakios_board *b, struct fastrpc_route *route)
{
	if (!b || !b->smmu.apps || b->smmu.fastrpc_stream[1]) {
		return false;
	}
	uint32_t sid = b->smmu.fastrpc_stream[0];
	/* Existing SM7325 packages predate fastrpc-stream. Preserve their original CB10. */
	if (!sid && b->ipc.ipcc && !b->apcs.mailbox && b->soc && strcmp(b->soc, "sm7325") == 0) {
		sid = 0x1803;
	}
	if (!sid || sid > 0x7fff) {
		return false;
	}
	*route = (struct fastrpc_route){ b->smmu.apps, sid, (uint64_t)(sid & 15) << 32 };
	return true;
}

#endif
