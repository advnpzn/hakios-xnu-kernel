/* Optional output-only console for signed radio and graphics RAM stages. */
#include "init.h"

#if defined(CONSOLE_RADIO_STAGE) || defined(CONSOLE_A618)
void board_status(void);

static int32_t
reading(const char *name)
{
	uint64_t number = 0;
	return sysctl_number(name, &number) ? (int32_t)number : 0;
}
#endif

#if CONSOLE_RADIO_STAGE == 8 || CONSOLE_RADIO_STAGE == 9
#define SYS_socket 97
#define SYS_recvfrom 29
#define SYS_sendto 133
/* User-space, nonblocking checks of the regular XNU en0 path. No external
 * endpoint is contacted. Query DNS only when the gateway is the resolver. */
struct station_in {
	uint8_t len, family, port[2], addr[4], zero[8];
};
static struct {
	struct station_in target;
	long socket;
	int64_t sent, due;
	int probed, sent_count, replies, dns, id, kind;
	uint8_t request[64];
	int length;
} station = {.socket = -1};

static int
station_lease(void)
{
	const char *name = "kern.wcn3990_lease";
	uint8_t lease[16];
	size_t size = sizeof(lease);
	struct station_in gw = {.len = 16, .family = 2};
	if (syscall6(SYS_sysctlbyname, (long)name, (long)length(name), (long)lease, (long)&size, 0, 0) < 0 ||
	    size != sizeof(lease))
		return 0;
	const uint8_t *ip = lease, *mask = lease + 4, *dns = lease + 12;
	for (unsigned i = 0; i < 4; i++)
		gw.addr[i] = lease[i + 8];
	if (gw.addr[0] == 0 || gw.addr[0] == 127 || gw.addr[0] >= 224 || !mask[0] || bytes_same(ip, gw.addr, 4))
		return 0;
	int host = 0, broadcast = 0;
	for (int i = 0; i < 4; i++) {
		if ((ip[i] ^ gw.addr[i]) & mask[i])
			return 0;
		host |= gw.addr[i] & ~mask[i];
		broadcast |= (uint8_t)(~gw.addr[i] & ~mask[i]);
	}
	if (!host || !broadcast)
		return 0;
	station.target = gw;
	station.dns = bytes_same(gw.addr, dns, 4) ? 0 : -1;
	return 1;
}

static void
station_close(void)
{
	if (station.socket >= 0)
		syscall6(SYS_close, station.socket, 0, 0, 0, 0, 0);
	station.socket = -1;
}

static void
station_send(int64_t now, int dns)
{
	uint8_t *p = station.request;
	station.kind = dns;
	station.id = (int)((now ^ (now >> 17)) & 65535);
	station.sent = now;
	station.due = now + (station.probed < 3 ? 1200000 : 30000000);
	station.socket = syscall6(SYS_socket, 2, 2, dns ? 17 : 1, 0, 0, 0); /* socket(AF_INET, SOCK_DGRAM, UDP/ICMP) */
	if (station.socket < 0) {
		say("WCN3990 en0 socket unavailable\n");
		station.due = now + 10000000;
		return;
	}
	station.target.port[1] = dns ? 53 : 0;
	if (dns) {
		static const uint8_t query[] = {0,   0,   1,   0,   0,   1, 0,   0,   0,   0, 0, 0, 7, 'e', 'x',
		                                'a', 'm', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0, 0, 1, 0, 1};
		for (unsigned i = 0; i < sizeof(query); i++)
			p[i] = query[i];
		p[0] = (uint8_t)(station.id >> 8);
		p[1] = (uint8_t)station.id;
		station.length = sizeof(query);
		station.dns = 1;
	} else {
		station.probed++;
		p[0] = 8;
		p[1] = p[2] = p[3] = 0;
		p[4] = 0x47;
		p[5] = 0x52;
		p[6] = 0;
		p[7] = (uint8_t)station.probed;
		for (int i = 8; i < 56; i++)
			p[i] = (uint8_t)(i + (station.id >> ((i & 1) * 8)));
		uint32_t sum = 0;
		for (int i = 0; i < 56; i += 2)
			sum += ((uint32_t)p[i] << 8) | p[i + 1];
		while (sum >> 16)
			sum = (sum & 65535) + (sum >> 16);
		p[2] = (uint8_t)(~sum >> 8);
		p[3] = (uint8_t)~sum;
		station.length = 56;
	}
	long n = syscall6(SYS_sendto, station.socket, (long)p, station.length, 0x80, (long)&station.target, 16);
	if (n != station.length) {
		say("WCN3990 en0 send failed\n");
		if (dns)
			station.dns = -2;
		station_close();
		return;
	}
	if (!dns)
		station.sent_count++;
}

static void
station_poll(int64_t now, int ready)
{
	if (!ready) {
		station_close();
		return;
	}
	if (station.socket < 0) {
		if (station.probed >= 3 || now < station.due)
			return;
		if (!station.target.len && !station_lease()) {
			station.due = now + 5000000;
			say("WCN3990 en0 waiting for on-link gateway\n");
			return;
		}
		station_send(now, station.probed >= 2 && station.dns == 0);
		return;
	}
	uint8_t data[1024];
	struct station_in from = {0};
	uint32_t size = sizeof(from);
	long got = syscall6(SYS_recvfrom, station.socket, (long)data, sizeof(data), 0x80, (long)&from, (long)&size);
	int good = 0;
	if (got >= 8 && size >= 8 && from.family == 2 && bytes_same(from.addr, station.target.addr, 4)) {
		if (station.kind) {
			/* Validate the response, transaction, complete question and nonempty answer section. */
			good = got >= station.length + 12 && from.port[0] == 0 && from.port[1] == 53 &&
			       bytes_same(data, station.request, 2) && (data[2] & 0xfa) == 0x80 && !(data[3] & 15) &&
			       data[4] == 0 && data[5] == 1 && (data[6] || data[7]) &&
			       bytes_same(data + 12, station.request + 12, station.length - 12);
		} else {
			int ip = (data[0] >> 4) == 4 ? (data[0] & 15) * 4 : 0;
			good = got == ip + station.length && !data[ip] && !data[ip + 1] &&
			       bytes_same(data + ip + 6, station.request + 6, station.length - 6);
		}
	}
	if (!good && now - station.sent < 1600000)
		return;
	station_close();
	if (station.kind) {
		station.dns = good ? 2 : -2;
		say(good ? "WCN3990 en0 DNS response verified\n" : "WCN3990 en0 no verified DNS answer\n");
	} else {
		station.replies += good;
		say("WCN3990 en0 gateway sent ");
		say_number(station.sent_count);
		say(" replies ");
		say_number(station.replies);
		say("\n");
	}
}

#endif

#ifdef CONSOLE_RADIO_STAGE
void
board_status(void)
{
	int last_link = 0;
	for (unsigned tick = 0; tick < 3000; tick++) {
		int link = reading("kern.sm7125_link");
		if (link != last_link) {
			say("WCN3990 ");
			if (link < 0) {
				say("link failed\n");
				break;
			}
			say("link stage ");
			say_number((unsigned)link);
			say(", access points ");
			say_number((unsigned)reading("kern.sm7125_scanned"));
			say("\n");
			last_link = link;
		}
#if CONSOLE_RADIO_STAGE == 8 || CONSOLE_RADIO_STAGE == 9
		station_poll(now_us(), link == 6);
#endif
		if (link == 7)
			break;
#if CONSOLE_RADIO_STAGE == 3 || CONSOLE_RADIO_STAGE == 9
		if (!(tick % 50)) {
			say("GNSS heard ");
			say_number((unsigned)reading("kern.sm7125_heard"));
			say(", tracked ");
			say_number((unsigned)reading("kern.sm7125_tracking"));
			uint64_t age;
			if (sysctl_number("kern.sm7125_report_age_ms", &age) && (int32_t)age >= 0) {
				say(", report age ");
				say_number((unsigned)age);
				say(" ms, used ");
				say_number((unsigned)reading("kern.sm7125_used"));
			}
			say(reading("kern.sm7125_solution") == 1 ? ", satellite fix\n" : ", no satellite fix\n");
		}
#endif
		sleep_us(100000);
	}
#if CONSOLE_RADIO_STAGE == 8 || CONSOLE_RADIO_STAGE == 9
	station_close();
#endif
}
#endif

#ifdef CONSOLE_A618
#include "../../drivers/board/a618_gpu_report.h"
void
board_status(void)
{
	static struct a618_gpu_report report;
	const char *name = "kern.a618_gpu";
	for (unsigned i = 0; i < 450; i++) {
		int status = reading("kern.a618_gpu_ready");
		if (status < 0)
			break;
		if (status == 1) {
			size_t size = sizeof(report);
			if (syscall6(SYS_sysctlbyname, (long)name, (long)length(name), (long)&report, (long)&size, 0, 0) <
			        0 ||
			    size != sizeof(report) || report.version != A618_GPU_ABI || report.request_mhz != 267)
				break;
			say("A618 tile verified. Full frames ");
			say_number(report.frames);
			say(", pixels checked ");
			say_number(report.checked_pixels);
			say(", median us ");
			say_number(report.p50_us);
			say(", p95 us ");
			say_number(report.p95_us);
			say(", render mode ");
			say_number(report.render_mode);
			say("\n");
			return;
		}
		sleep_us(100000);
	}
	say("A618 draw result unavailable\n");
}
#endif
