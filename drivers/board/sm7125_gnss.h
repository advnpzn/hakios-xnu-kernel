/* QMI location on SM7125's existing SMEM / GLINK port. All callbacks and
 * transmit completions run on the modem service thread. No assistance server. */
#include <sys/board/loc.h>
#include "sm7125_fix.h"
#include <sys/board/qrtr.h>

#define QMI_LOC_PORT 103
#define QMI_LOC_SERVICE 16
#define QMI_LOC_QUEUE 8
static struct {
	struct hakios_loc_client client;
	hakios_qrtr_receive_t receive;
	hakios_qrtr_server_t server;
	void *context;
	struct { uint8_t data[128]; uint32_t node, port, len; } tx[QMI_LOC_QUEUE];
	uint32_t put, sent, timeout, epoch, sky_while_up;
	uint64_t begin, stop;
	bool ready, requested, closed, hinted, offered_area, area_status, time_status;
} qmi_loc;

static bool
sm7125_loc_stage(uint32_t stage)
{
	return stage == 3 || stage == 9;
}

static struct hakios_qrtr_port *
qmi_loc_open(hakios_qrtr_receive_t rx, hakios_qrtr_server_t server, void *ctx)
{
	qmi_loc.receive = rx;
	qmi_loc.server = server;
	qmi_loc.context = ctx;
	return (struct hakios_qrtr_port *)&qmi_loc;
}

static int
qmi_loc_lookup(struct hakios_qrtr_port *opaque, uint32_t service, uint32_t version, uint32_t instance)
{
	(void)version;
	(void)instance;
	return opaque == (struct hakios_qrtr_port *)&qmi_loc && service == QMI_LOC_SERVICE ? 0 : EINVAL;
}

static int
qmi_loc_queue(struct hakios_qrtr_port *opaque, uint32_t node, uint32_t port, const void *data, size_t length)
{
	unsigned i = qmi_loc.put % QMI_LOC_QUEUE;
	if (opaque != (struct hakios_qrtr_port *)&qmi_loc || !data || length < 7 ||
	    length > sizeof(qmi_loc.tx[i].data) || qmi_loc.put - qmi_loc.sent >= QMI_LOC_QUEUE) return EINVAL;
	memcpy(qmi_loc.tx[i].data, data, length);
	qmi_loc.tx[i].node = node;
	qmi_loc.tx[i].port = port;
	qmi_loc.tx[i].len = (uint32_t)length;
	qmi_loc.put++;
	return 0;
}

static void
qmi_loc_close(struct hakios_qrtr_port *opaque)
{
	(void)opaque;
	qmi_loc.ready = false;
}

static const struct hakios_qrtr_ops qmi_loc_ops = {
	.open = qmi_loc_open, .send = qmi_loc_queue, .lookup = qmi_loc_lookup, .close = qmi_loc_close
};

static void
qmi_loc_changed(void *context, const struct hakios_loc_state *s)
{
	(void)context;
	static uint32_t sky, reports;
	static int32_t engine, last_error;
	if (qmi_loc.offered_area && !qmi_loc.area_status && s->position_status >= 0) {
		qmi_loc.area_status = true;
		hakios_say("sm7125-loc: rough area status %d\n", s->position_status);
	}
	if (qmi_loc.hinted && !qmi_loc.time_status && s->time_status >= 0) {
		qmi_loc.time_status = true;
		hakios_say("sm7125-loc: UTC status %d\n", s->time_status);
	}
	if (engine != s->engine || last_error != s->last_error) {
		engine = s->engine;
		sm7125_engine = engine;
		if (engine != 1) sm7125_solution = sm7125_tracking = sm7125_heard = sm7125_gps = 0;
		last_error = s->last_error;
		hakios_say("sm7125-loc: engine %d mode %d status %d\n", engine, s->mode_status, last_error);
	}
	if (sky != s->sky_reports) {
		sky = s->sky_reports;
		if (__atomic_load_n(&sm7125_en0_up, __ATOMIC_ACQUIRE)) qmi_loc.sky_while_up++;
		sm7125_heard = s->sky.heard;
		sm7125_tracking = s->sky.tracked;
		sm7125_gps = s->sky.by_system[1];
		hakios_say("sm7125-loc: sky %u listed %u heard %u tracked %u GPS %u Galileo %u GLONASS %u BeiDou %u best %#x bytes %u\n",
		    sky, s->sky.listed, s->sky.heard, s->sky.tracked, s->sky.by_system[1], s->sky.by_system[2],
		    s->sky.by_system[5], s->sky.by_system[6], s->sky.best_snr, s->sky_tlv_size);
	}
	if (reports != s->reports) {
		reports = s->reports;
		bool valid = sm7125_satellite_fix(s->fix.valid, s->technology, s->fix.satellites, s->fix.lat, s->fix.lon);
		sm7125_solution = valid;
		hakios_say("sm7125-loc: report %u status %u satellite_fix %d used %u hacc %#x technology %#x\n",
		    reports, s->fix.session_status, valid, s->fix.satellites, s->fix.hacc, s->technology);
	}
}

static void
qmi_loc_init(void)
{
	uint64_t interval;
	if (!sm7125_loc_stage(sm7125_radio) || !hakios_board_has(HAKIOS_HAS_GNSS_QMI_LOC) || !PE_parse_boot_argn("loader_return_after", &qmi_loc.timeout, sizeof(qmi_loc.timeout)) ||
	    qmi_loc.timeout < 20) return;
	/* gnss_epoch=N supplies host UTC in seconds for the receiver at startup. */
	PE_parse_boot_argn("gnss_epoch", &qmi_loc.epoch, sizeof(qmi_loc.epoch));
	/* Called about two seconds after kernel startup. Leave time for the stop acknowledgement. */
	qmi_loc.begin = mach_absolute_time();
	nanoseconds_to_absolutetime((uint64_t)(qmi_loc.timeout - 6) * NSEC_PER_SEC, &interval);
	qmi_loc.stop = qmi_loc.begin + interval;
	qmi_loc.ready = hakios_loc_client_open(&qmi_loc.client, &qmi_loc_ops, qmi_loc_changed, NULL) == 0;
}

static void
qmi_loc_area(void)
{
	/* Optional operator-provided area. The RAM file contains two little-endian
	 * doubles in degrees. Use 5 km uncertainty and never output the coordinates. */
	uint64_t point[2], size = 0;
	if (tftp_file("/hakios/area.bin", 0, point, sizeof(point), &size) || size != sizeof(point) ||
	    !sm7125_valid_angles(point[0], point[1])) return;
	struct hakios_gnss_hint hint = { .version = 1, .kind = HAKIOS_GNSS_HINT_POSITION,
	    .source = HAKIOS_GNSS_HINT_FROM_OTHER, .lat = point[0], .lon = point[1], .hacc = 0x459c4000u };
	qmi_loc.offered_area = hakios_loc_client_hint(&qmi_loc.client, &hint) == 0;
}

static void
qmi_loc_pump(void)
{
	if (!qmi_loc.ready || !qmi_loc.client.connected || g_modem_crashed) return;
	uint64_t now = mach_absolute_time();
	if (now >= qmi_loc.stop && !qmi_loc.closed) {
		qmi_loc.closed = true;
		int result = qmi_loc.client.running ? hakios_loc_client_stop(&qmi_loc.client) : 0;
		if (sm7125_radio == 9) {
			hakios_say("sm7125-loc: sky reports while en0 up %u\n", qmi_loc.sky_while_up);
		}
		hakios_say("sm7125-loc: ending session result %d responses %u sky %u reports %u\n", result,
		    qmi_loc.client.answers, qmi_loc.client.state.sky_reports, qmi_loc.client.state.reports);
	}
	if (!qmi_loc.requested && !qmi_loc.closed) {
		qmi_loc.requested = true;
		qmi_loc_area();
		int rc = hakios_loc_client_start(&qmi_loc.client);
		hakios_say("sm7125-loc: standalone session requested result %d\n", rc);
	}
	if (qmi_loc.client.running && !qmi_loc.hinted && qmi_loc.epoch > 1700000000u &&
	    qmi_loc.client.answers >= (qmi_loc.offered_area ? 4u : 3u)) {
		uint64_t elapsed;
		absolutetime_to_nanoseconds(now - qmi_loc.begin, &elapsed);
		/* Host UTC accompanying the kernel payload, with transport and boot uncertainty. */
		struct hakios_gnss_hint hint = { .version = 1, .kind = HAKIOS_GNSS_HINT_TIME,
			.utc_ms = (int64_t)qmi_loc.epoch * 1000 + (int64_t)(elapsed / 1000000) + 3200, .unc_ms = 4000 };
		qmi_loc.hinted = hakios_loc_client_hint(&qmi_loc.client, &hint) == 0;
	}
	if (qmi_loc.sent != qmi_loc.put) {
		unsigned i = qmi_loc.sent % QMI_LOC_QUEUE;
		if (tftp_send_to(qmi_loc.tx[i].node, qmi_loc.tx[i].port, QMI_LOC_PORT, qmi_loc.tx[i].data, qmi_loc.tx[i].len)) {
			hakios_say("sm7125-loc: sent %#x\n", qmi_loc.tx[i].data[3]);
			qmi_loc.sent++;
		}
	}
}
