/*
 * hi3861-ubia: Wi-Fi and power-MCU daemon for UBIA (UBox) battery cameras.
 *
 * The Hi3861L in these cameras is driven through the same hichannel netlink
 * (protocol 28) as other Hi3861L cameras, but its firmware speaks UBIA's own
 * messages, not the 0x55 frames of hi3861d. Layout, little endian, as sent by
 * the stock application:
 *
 *   byte 0 type, byte 1 total length, bytes 2-3 zero, then fixed fields
 *
 * The chip associates and runs DHCP itself. This daemon hands it the
 * credentials from wpa_supplicant.conf and writes what it reports to the
 * status file that hi3861-net applies to wlan0.
 *
 * It also answers the power MCU on UART2 (9600 8E1). The MCU asks every 31 s
 * whether the SoC is alive and cuts the power after about 300 s without an
 * answer. MCU frame: 7B, total length, opcode, data, checksum (the XOR of
 * the whole frame is FF).
 *
 * With -r it asks the MCU to switch the power off and on again, which is how
 * the stock application reboots. After a plain reboot(2) the Hi3861L no longer
 * enumerates or no longer answers, and there is no Wi-Fi until the next power
 * cycle. Several places call reboot -f directly, so the daemon also repairs
 * this itself: when the chip stays silent after boot it asks for one power
 * cycle. The marker file keeps a dead chip from causing a reboot loop.
 *
 * Left out on purpose:
 *  - the cloud: the device ID is a made-up one, and the chip only gets to know
 *    a server (ALIVE request, type 7) right before it sleeps, see below. From
 *    then until its next reset the chip keeps all packets from that address
 *    for itself, also after a wake-up: the server cannot open a connection to
 *    the camera, everybody else can. So it needs an address of its own.
 *  - firmware update messages: never send those from here.
 *
 * SIGUSR1 puts the camera to sleep: the MCU cuts the power of the SoC, the
 * chip stays up and watches the motion sensor (PIR). Motion switches the SoC
 * on again, which is a normal boot; the status file then says WOKE=1 and why.
 * The daemon has to talk to the chip within about 10 s then (S10hi3861-ubia),
 * or it restarts itself and the camera once more.
 * The caller has to stop writing to the card and unmount it first.
 *
 * Asleep, the chip wants a server. It connects to TCP port 443 of the address
 * in /etc/ubia-eco.conf (SERVER=a.b.c.d), sends "uid=<ID>" and then every
 * REPORT seconds (30 to 60, same file) "iotalive=<ID>[bb+rr]", battery and
 * RSSI in hex. Any answer will do. Without one it restarts itself and the
 * camera.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#ifndef UBIA_TEST
#include <sys/socket.h>
#include <linux/netlink.h>
#endif

#define NL_PROTO_HICHANNEL 28
#define NL_PID             1100	/* what the stock application binds to */
#define NL_HDR             16

#define MSG_MODE_REQ     0x01	/* from the chip: IP information */
#define MSG_CONNECT_REQ  0x03
#define MSG_CONNECT_RSP  0x04
#define MSG_STATUS_REQ   0x05
#define MSG_STATUS_RSP   0x06
#define MSG_ALIVE_REQ    0x07
#define MSG_ADC          0x0c	/* once a second: RSSI, battery ADC, power */
#define MSG_MOTION       0x11	/* the motion sensor, while awake */
#define MSG_TIME         0x14
#define MSG_KEY_WRONG    0x19
#define MSG_REBOOT_REQ   0x1b
#define MSG_SENSOR_HOURS 0x1f
#define MSG_DHCP         0x2a

/* what MODE_REQ asks for */
#define MODE_SLEEP       2
#define MODE_MOTION      4	/* plus the sensitivity, 0 (off) to 3 */
#define MODE_AWAKE       10

#define LEN_MODE_REQ     0x28
#define LEN_ALIVE_REQ    0x1c
#define LEN_SENSOR_HOURS 0x58
#define LEN_CONNECT_REQ  0xa0
#define LEN_STATUS_REQ   0xa4

#define DEVICE_ID        "HOMEASSISTANT0000000"	/* 20 characters */
#define FIELD_LEN        64	/* SSID and passphrase fields */

#define MCU_HEAD         0x7b
#define MCU_ASK_ALIVE    0xe3
#define MCU_SLEEP        0x9a
#define MCU_SENSOR_POWER 0x94	/* of the motion sensor; stays as it is until a power cut */

#define MOTION_LEVEL     3
#define LOGIN_S          8	/* for the chip to find the server */
#define SLEEP_RETRY_S    4	/* like the stock application */
#define SLEEP_TRIES      8
#define CLOCK_OK         1767225600	/* 2026: earlier than that is not set */

#define STATUS_RETRY_S   3
#define CONNECT_RETRY_S  30
#define NO_ANSWER_S      30	/* after start, then power cycle once */
#define NO_SERVER_S      60	/* uptime; later only the daemon has restarted */
#define SILENCE_S        20	/* the chip reports about once a second */

static const char *conf_path = "/etc/wpa_supplicant.conf";
static const char *status_path = "/tmp/hi3861_status";
static const char *mcu_path = "/dev/ttyS2";
static const char *marker_path = "/etc/hi3861-ubia.cycled";

static const char *clock_path = "/run/ubia-clock";
static const char *eco_path = "/etc/ubia-eco.conf";

static volatile sig_atomic_t stop, want_sleep;

enum phase { PH_PROBE, PH_CONNECT, PH_WAIT, PH_UP };

static struct {
	enum phase phase;
	int have_mac, have_ip;
	int32_t rssi;
	uint16_t adc;
	int power;		/* 1: external power, 0: on battery, -1: not known */
	uint8_t mac[6], ip[4], mask[4], gw[4], dns[4], dns2[4];
	unsigned mcu_asked;
	int answered;
	int woke, reason;	/* out of sleep, and what for (1, 8: motion) */
	int warm;		/* just taken over from the sleeping chip */
	int no_server;		/* the chip woke the camera, but nobody asked it to */
	int cycled;		/* this start comes from claim_power_cycle() */
	int level;		/* sensitivity of the motion sensor */
	int32_t chip_time;
	unsigned motions;
	long motion_at;		/* seconds since boot */
	int sleep_failed;
	uint8_t seen[32];	/* message types without a use here, logged once */
} st;

static void on_signal(int sig)
{
	if (sig == SIGUSR1)
		want_sleep = 1;
	else
		stop = 1;
}

static long now_s(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec;
}

static void put16(uint8_t *p, unsigned v)
{
	p[0] = v & 0xff;
	p[1] = v >> 8 & 0xff;
}

static int32_t get32(const uint8_t *p)
{
	return (int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 |
			 (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24);
}

/* ---- messages to the chip ---- */

static size_t build_status_req(uint8_t *m)
{
	memset(m, 0, LEN_STATUS_REQ);
	m[0] = MSG_STATUS_REQ;
	m[1] = LEN_STATUS_REQ;
	m[6] = 1;			/* battery camera */
	put16(m + 0x5c, 120);		/* battery report interval */
	m[0x5e] = 1;
	m[0x5f] = 3;
	m[0x66] = 10;			/* DTIM */
	m[0x6d] = 40;
	return LEN_STATUS_REQ;
}

static size_t build_mode_req(uint8_t *m, uint8_t mode)
{
	memset(m, 0, LEN_MODE_REQ);
	m[0] = MSG_MODE_REQ;
	m[1] = LEN_MODE_REQ;
	m[4] = mode;
	return LEN_MODE_REQ;
}

/* Asleep the chip still has to know who it reports to. */
static size_t build_sleep_req(uint8_t *m, const uint8_t *server)
{
	build_mode_req(m, MODE_SLEEP);
	memcpy(m + 0x14, server, 4);
	return LEN_MODE_REQ;
}

/*
 * When the motion sensor may wake the camera: four entries of 20 bytes, of
 * which the first says every day from 0 to 24 h. Without it the chip never does.
 */
static size_t build_sensor_hours(uint8_t *m)
{
	uint8_t *e = m + 8;
	int i;

	memset(m, 0, LEN_SENSOR_HOURS);
	m[0] = MSG_SENSOR_HOURS;
	m[1] = LEN_SENSOR_HOURS;
	for (i = 0; i < 4; i++)
		e[20 * i] = i;
	e[1] = 0x7f;			/* the days of the week */
	e[2] = 1;			/* valid */
	e[3] = 1;			/* on */
	e[6] = 24;			/* until; from is e[4] */
	return LEN_SENSOR_HOURS;
}

/*
 * The chip notices only with a report that its server has gone, so this decides
 * how long it takes to wake the camera from the network. It stops reporting
 * after the first one with 10 or 15 seconds.
 */
#define REPORT_MIN	30
#define REPORT_MAX	60
static int report_s = REPORT_MIN;

static size_t build_alive_req(uint8_t *m, const uint8_t *server)
{
	int i;

	memset(m, 0, LEN_ALIVE_REQ);
	m[0] = MSG_ALIVE_REQ;
	m[1] = LEN_ALIVE_REQ;
	for (i = 4; i < 0x14; i += 4)	/* room for four of them */
		memcpy(m + i, server, 4);
	m[0x16] = report_s;		/* seconds between two reports */
	return LEN_ALIVE_REQ;
}

static size_t build_connect_req(uint8_t *m, const char *ssid, const char *key)
{
	size_t sl = strlen(ssid), kl = strlen(key);

	if (!sl || sl > 32 || kl > FIELD_LEN)
		return 0;
	memset(m, 0, LEN_CONNECT_REQ);
	m[0] = MSG_CONNECT_REQ;
	m[1] = LEN_CONNECT_REQ;
	memcpy(m + 0x04, ssid, sl);
	memcpy(m + 0x44, key, kl);
	put16(m + 0x84, sl);
	put16(m + 0x86, kl);
	memcpy(m + 0x88, DEVICE_ID, 20);
	m[0x9c] = 2;			/* WPA/WPA2 */
	m[0x9d] = 2;			/* country */
	return LEN_CONNECT_REQ;
}

/* ---- wpa_supplicant.conf ---- */

/* Value of KEY= on this line without its quotes, or NULL. */
static char *conf_value(char *line, const char *name)
{
	size_t n = strlen(name);
	char *p = line, *end;

	while (*p == ' ' || *p == '\t')
		p++;
	if (strncmp(p, name, n) || p[n] != '=')
		return NULL;
	p += n + 1;
	end = p + strcspn(p, "\r\n");
	*end = '\0';
	if (*p == '"') {
		p++;
		end = strrchr(p, '"');
		if (end)
			*end = '\0';
	}
	return p;
}

/* The first network with both an SSID and a passphrase. */
static int load_conf(const char *path, char *ssid, char *key)
{
	char line[256], *v;
	FILE *f = fopen(path, "r");

	ssid[0] = key[0] = '\0';
	if (!f)
		return -1;
	while (!(ssid[0] && key[0]) && fgets(line, sizeof(line), f)) {
		if ((v = conf_value(line, "ssid")) && strlen(v) <= 32)
			strcpy(ssid, v);
		else if ((v = conf_value(line, "psk")) && strlen(v) <= FIELD_LEN)
			strcpy(key, v);
	}
	fclose(f);
	return ssid[0] && key[0] ? 0 : -1;
}

/* SERVER=a.b.c.d */
static int load_server(const char *path, uint8_t *server)
{
	unsigned a[4];
	char line[128], *v, rest;
	int i, ok = -1;
	FILE *f = fopen(path, "r");

	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f)) {
		if ((v = conf_value(line, "REPORT")) && atoi(v) >= REPORT_MIN && atoi(v) <= REPORT_MAX) {
			report_s = atoi(v);
			continue;
		}
		if (!ok || !(v = conf_value(line, "SERVER")) ||
		    sscanf(v, "%u.%u.%u.%u%c", a, a + 1, a + 2, a + 3, &rest) != 4 ||
		    (a[0] | a[1] | a[2] | a[3]) > 255 || !a[0])
			continue;
		for (i = 0; i < 4; i++)
			server[i] = a[i];
		ok = 0;
	}
	fclose(f);
	return ok;
}

/* ---- battery ---- */

/*
 * Battery level in percent, the way the stock ubia_first computes it: the ADC
 * value gives an index into its table of 300 entries, which is linear (within
 * 1 %) between these points.
 */
static int battery_percent(unsigned adc)
{
	static const struct { short idx, pct; } t[] = {
		{ 7, 0 }, { 38, 3 }, { 230, 98 }, { 236, 100 },
	};
	int i, idx = (int)(adc * 100 / 273) - 1100;

	if (idx <= t[0].idx)
		return 0;
	for (i = 1; i < (int)(sizeof(t) / sizeof(t[0])); i++)
		if (idx <= t[i].idx)
			return t[i - 1].pct + (idx - t[i - 1].idx) *
				(t[i].pct - t[i - 1].pct) / (t[i].idx - t[i - 1].idx);
	return 100;
}

/* ---- status file for hi3861-net, wlan and the web interface ---- */

static void put_ip(FILE *f, const char *name, const uint8_t *a)
{
	fprintf(f, "%s=%u.%u.%u.%u\n", name, a[0], a[1], a[2], a[3]);
}

static void write_status(void)
{
	static const char *const names[] = {
		"UNKNOWN", "DISCONNECTED", "CONNECTING", "CONNECTED"
	};
	char tmp[128];
	FILE *f;

	snprintf(tmp, sizeof(tmp), "%s.tmp", status_path);
	f = fopen(tmp, "w");
	if (!f)
		return;
	fprintf(f, "STATE=%s\nMODE=STA\nRSSI=%d\n", names[st.phase], (int)st.rssi);
	fprintf(f, "MAC=%02X:%02X:%02X:%02X:%02X:%02X\n", st.mac[0], st.mac[1],
		st.mac[2], st.mac[3], st.mac[4], st.mac[5]);
	put_ip(f, "IP", st.ip);
	put_ip(f, "NETMASK", st.mask);
	put_ip(f, "GATEWAY", st.gw);
	put_ip(f, "DNS", st.dns);
	put_ip(f, "DNS2", st.dns2);
	fprintf(f, "BATTERY_ADC=%u\nMCU_ASKED=%u\n", st.adc, st.mcu_asked);
	if (st.adc && st.power >= 0)
		fprintf(f, "BATTERY=%d\nPOWER=%d\n", battery_percent(st.adc), st.power);
	fprintf(f, "WOKE=%d\nWAKE_REASON=%d\nMOTIONS=%u\nMOTION_AT=%ld\n",
		st.woke, st.reason, st.motions, st.motion_at);
	if (st.sleep_failed)
		fprintf(f, "SLEEP_FAILED=1\n");
	if (fclose(f) || rename(tmp, status_path))
		unlink(tmp);
}

/* ---- messages from the chip ---- */

static void link_lost(void)
{
	st.have_ip = 0;
	memset(st.ip, 0, sizeof(st.ip));
	st.phase = PH_CONNECT;
}

/*
 * The clock of the SoC starts anew with every wake-up, the chip's goes on.
 * Whoever waits for the right time need not wait for the network then.
 */
static void clock_from_chip(int32_t t)
{
#ifndef UBIA_TEST
	struct timeval tv = { .tv_sec = t };
	FILE *f;

	if (t < CLOCK_OK || time(NULL) > t)
		return;
	if (settimeofday(&tv, NULL) == 0 && (f = fopen(clock_path, "w")))
		fclose(f);
#else
	(void)t;
#endif
}

/*
 * Asleep, the chip stays in the network, and its first answer has the
 * addresses. It does not react to a CONNECT request then. Netmask and name
 * servers mostly follow in a DHCP message.
 */
static void still_connected(const uint8_t *m)
{
	if (!get32(m + 0x0c))
		return;
	memcpy(st.mac, m + 0x06, 6);
	memcpy(st.ip, m + 0x0c, 4);
	memcpy(st.gw, m + 0x1c, 4);
	memcpy(st.dns, st.gw, 4);
	memset(st.mask, 0xff, 3);
	st.rssi = get32(m + 0x10);
	st.have_mac = st.have_ip = 1;
	st.warm = 1;
	st.phase = PH_UP;
}

/* Returns 1 when the status file has to be rewritten. */
static int handle_chip(const uint8_t *m, size_t len)
{
	if (len < 4)
		return 0;
	if (!st.answered) {
		st.answered = 1;
		st.cycled = unlink(marker_path) == 0;
	}
	switch (m[0]) {
	case MSG_STATUS_RSP:
		if (st.phase != PH_PROBE)
			return 0;
		st.phase = PH_CONNECT;
		if (len < 0x23) {
			printf("chip answered\n");
			return 1;
		}
		/* A repeated answer later on is no second wake-up. */
		st.level = m[0x22];
		if (!st.chip_time) {
			st.woke = m[4];
			st.reason = m[5];
			st.chip_time = get32(m + 0x18);
			clock_from_chip(st.chip_time);
			if (st.woke)
				still_connected(m);
			else
				st.no_server = st.chip_time >= CLOCK_OK;
		}
		printf("chip answered: woke %u, reason %u, motion level %u, clock %d\n",
		       m[4], m[5], m[0x22], (int)get32(m + 0x18));
		return 1;
	case MSG_CONNECT_RSP:
		if (len < 0x16)
			return 0;
		memcpy(st.mac, m + 0x10, 6);
		st.have_mac = 1;
		st.rssi = get32(m + 0x0c);
		break;
	case MSG_DHCP:
		if (len < 0x18)
			return 0;
		memcpy(st.dns, m + 0x04, 4);
		memcpy(st.dns2, m + 0x08, 4);
		memcpy(st.ip, m + 0x0c, 4);
		memcpy(st.mask, m + 0x10, 4);
		memcpy(st.gw, m + 0x14, 4);
		st.have_ip = get32(st.ip) != 0;
		break;
	case MSG_ADC:
		if (len < 0x0a)
			return 0;
		st.rssi = get32(m + 0x04);
		if (st.rssi == 0x7fffffff || st.rssi > 0 || st.rssi < -127)
			st.rssi = 0;
		st.adc = m[8] | m[9] << 8;
		if (len > 0x0a && st.power != (m[0x0a] != 0)) {
			st.power = m[0x0a] != 0;
			return 1;
		}
		return 0;
	case MSG_MOTION:
		st.motions++;
		st.motion_at = now_s();
		printf("motion\n");
		return 1;
	case MSG_KEY_WRONG:
		printf("the chip reports a wrong passphrase\n");
		link_lost();
		st.phase = PH_WAIT;	/* the usual delay before the next try */
		return 1;
	case MSG_REBOOT_REQ:
		/* Stock reboots here. Log it and connect again instead. */
		printf("chip asks for a reboot, reason %u\n", len > 4 ? m[4] : 0);
		link_lost();
		st.phase = PH_WAIT;
		return 1;
	case MSG_TIME:
		if (len >= 8 && st.chip_time != get32(m + 4)) {
			st.chip_time = get32(m + 4);
			printf("the chip's clock: %d\n", (int)st.chip_time);
		}
		return 0;
	default:
		if (!(st.seen[m[0] / 8] & 1 << m[0] % 8)) {
			st.seen[m[0] / 8] |= 1 << m[0] % 8;
			printf("message %02x, %u bytes\n", m[0], (unsigned)len);
		}
		return 0;
	}
	if (st.have_mac && st.have_ip) {
		if (st.phase != PH_UP)
			printf("connected, ip %u.%u.%u.%u\n",
			       st.ip[0], st.ip[1], st.ip[2], st.ip[3]);
		st.phase = PH_UP;
	}
	return 1;
}

/*
 * The chip has not said a word since start. Returns 1 when a power cycle is
 * worth trying: only once, until the chip answers again.
 */
static int claim_power_cycle(void)
{
	int fd = open(marker_path, O_WRONLY | O_CREAT | O_EXCL, 0644);

	if (fd < 0)
		return 0;	/* tried already, or it cannot be recorded */
	fsync(fd);
	close(fd);
	return 1;
}

/* ---- power MCU ---- */

static size_t mcu_frame(uint8_t *f, uint8_t op, const uint8_t *data, size_t n)
{
	uint8_t x = 0xff;
	size_t i;

	f[0] = MCU_HEAD;
	f[1] = n + 4;
	f[2] = op;
	memcpy(f + 3, data, n);
	for (i = 0; i < n + 3; i++)
		x ^= f[i];
	f[n + 3] = x;
	return n + 4;
}

static void mcu_send(int fd, uint8_t op, const uint8_t *data, size_t n)
{
	uint8_t f[32];
	size_t len = mcu_frame(f, op, data, n);

	if (fd >= 0 && write(fd, f, len) != (ssize_t)len)
		fprintf(stderr, "mcu write: %s\n", strerror(errno));
}

/*
 * Feed one received byte. Returns the opcode when it completes a valid
 * frame, otherwise -1.
 */
static int mcu_feed(uint8_t c)
{
	static uint8_t buf[32];
	static size_t n;
	uint8_t x = 0;
	size_t i, len;

	if (!n && c != MCU_HEAD)
		return -1;
	buf[n++] = c;
	if (n < 2)
		return -1;
	len = buf[1];
	if (len < 4 || len > sizeof(buf)) {
		n = 0;
		return -1;
	}
	if (n < len)
		return -1;
	n = 0;
	for (i = 0; i < len; i++)
		x ^= buf[i];
	if (x != 0xff)
		return -1;
	if (buf[2] != MCU_ASK_ALIVE) {	/* that one comes twice a minute */
		printf("mcu:");
		for (i = 2; i < len - 1; i++)
			printf(" %02x", buf[i]);
		printf("\n");
	}
	return buf[2];
}

static int mcu_open(void)
{
	struct termios t;
	int fd = open(mcu_path, O_RDWR | O_NOCTTY | O_NONBLOCK);

	if (fd < 0) {
		fprintf(stderr, "%s: %s\n", mcu_path, strerror(errno));
		return -1;
	}
	memset(&t, 0, sizeof(t));
	t.c_cflag = CS8 | CREAD | CLOCAL | PARENB;	/* 8E1 */
	cfsetispeed(&t, B9600);
	cfsetospeed(&t, B9600);
	if (tcsetattr(fd, TCSANOW, &t) < 0)
		fprintf(stderr, "%s: %s\n", mcu_path, strerror(errno));
	tcflush(fd, TCIOFLUSH);
	return fd;
}

/* Ask for power off, and on again one second later. Does not return on success. */
static int mcu_power_cycle(void)
{
	int i, fd = mcu_open();

	if (fd < 0)
		return 1;
	sync();
	for (i = 0; i < 3; i++) {
		mcu_send(fd, 0x98, (const uint8_t[]){ 0x00, 0x01 }, 2);
		sleep(2);
	}
	fprintf(stderr, "the MCU did not cut the power\n");
	return 1;
}

#ifndef UBIA_TEST
/* ---- netlink ---- */

static int nl_open(void)
{
	struct sockaddr_nl a = { .nl_family = AF_NETLINK, .nl_pid = NL_PID };
	int fd = socket(AF_NETLINK, SOCK_RAW, NL_PROTO_HICHANNEL);

	if (fd < 0)
		return -1;	/* driver not loaded yet */
	if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
		fprintf(stderr, "netlink bind: %s\n", strerror(errno));
		close(fd);
		return -1;
	}
	return fd;
}

static int nl_send(int fd, const uint8_t *msg, size_t len)
{
	uint8_t buf[NL_HDR + 256];
	struct sockaddr_nl k = { .nl_family = AF_NETLINK };
	struct nlmsghdr h = { .nlmsg_len = NL_HDR + len, .nlmsg_pid = NL_PID };

	if (!len || len > 256)
		return -1;
	memcpy(buf, &h, NL_HDR);
	memcpy(buf + NL_HDR, msg, len);
	if (sendto(fd, buf, NL_HDR + len, 0, (struct sockaddr *)&k, sizeof(k)) < 0) {
		fprintf(stderr, "netlink send: %s\n", strerror(errno));
		return -1;
	}
	return 0;
}

int main(int argc, char **argv)
{
	static uint8_t rx[4096];
	uint8_t msg[256], server[4] = { 0 };
	char ssid[FIELD_LEN + 1], key[FIELD_LEN + 1];
	int asleep_tries = 0;
	long sleep_at = 0;
	long started, last_rx, last_tx = -1000, last_file = 0, a2_at;
	int nl = -1, mcu, opt, no_conf_logged = 0, do_reboot = 0, gave_up = 0;

	while ((opt = getopt(argc, argv, "c:s:m:r")) != -1) {
		switch (opt) {
		case 'c': conf_path = optarg; break;
		case 's': status_path = optarg; break;
		case 'm': mcu_path = optarg; break;
		case 'r': do_reboot = 1; break;
		default:
			fprintf(stderr, "usage: %s [-c conf] [-s status file] [-m mcu tty] [-r]\n",
				argv[0]);
			return 2;
		}
	}
	if (do_reboot)
		return mcu_power_cycle();
	setvbuf(stdout, NULL, _IOLBF, 0);
	umask(022);
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	signal(SIGUSR1, on_signal);

	/* The MCU comes first: without it the power goes, Wi-Fi or not. */
	mcu = mcu_open();
	mcu_send(mcu, 0xee, (const uint8_t[]){ 0x01 }, 1);
	mcu_send(mcu, MCU_SENSOR_POWER, (const uint8_t[]){ 0x01 }, 1);
	st.power = -1;
	started = last_rx = now_s();
	a2_at = started + 3;
	write_status();

	while (!stop) {
		struct pollfd p[2];
		long t;
		int dirty = 0;

		if (nl < 0 && (nl = nl_open()) >= 0) {
			st.phase = PH_PROBE;
			last_rx = now_s();
			last_tx = -1000;
		}
		p[0] = (struct pollfd){ .fd = mcu, .events = POLLIN };
		p[1] = (struct pollfd){ .fd = nl, .events = POLLIN };
		if (poll(p, 2, 1000) < 0 && errno != EINTR)
			break;

		if (mcu >= 0 && (p[0].revents & POLLIN)) {
			uint8_t b[64];
			ssize_t i, n = read(mcu, b, sizeof(b));

			for (i = 0; i < n; i++)
				if (mcu_feed(b[i]) == MCU_ASK_ALIVE) {
					mcu_send(mcu, 0xe2, NULL, 0);
					st.mcu_asked++;
				}
		}
		if (nl >= 0 && p[1].revents) {
			ssize_t n = recv(nl, rx, sizeof(rx), MSG_DONTWAIT);

			if (n > NL_HDR) {
				last_rx = now_s();
				dirty |= handle_chip(rx + NL_HDR, n - NL_HDR);
			}
		}

		t = now_s();
		if (want_sleep && !asleep_tries) {
			want_sleep = 0;
			st.sleep_failed = 0;
			if (nl < 0 || mcu < 0 || st.phase != PH_UP) {
				printf("cannot sleep: no chip, MCU or network\n");
				st.sleep_failed = 1;
				dirty = 1;
			} else if (load_server(eco_path, server)) {
				printf("cannot sleep: no SERVER in %s\n", eco_path);
				st.sleep_failed = 1;
				dirty = 1;
			} else {
				mcu_send(mcu, MCU_SENSOR_POWER, (const uint8_t[]){ 0x01 }, 1);
				nl_send(nl, msg, build_sensor_hours(msg));
				nl_send(nl, msg, build_alive_req(msg, server));
				asleep_tries = SLEEP_TRIES;
				sleep_at = t + LOGIN_S;
			}
		}
		if (asleep_tries && t >= sleep_at) {
			if (--asleep_tries) {
				if (asleep_tries == SLEEP_TRIES - 1) {
					printf("going to sleep\n");
					nl_send(nl, msg, build_mode_req(msg,
							MODE_MOTION + MOTION_LEVEL));
					sleep(1);
				}
				mcu_send(mcu, MCU_SLEEP, NULL, 0);
				nl_send(nl, msg, build_sleep_req(msg, server));
				sleep_at = t + SLEEP_RETRY_S;
			} else {
				/* The chip has taken the network over; start afresh. */
				printf("still awake, restarting\n");
				st.sleep_failed = 1;
				write_status();
				mcu_power_cycle();
			}
		}
		if (asleep_tries)
			continue;	/* the chip stops talking before the power goes */
		if (a2_at && t >= a2_at) {
			mcu_send(mcu, 0xa2, (const uint8_t[]){ 0x00, 0x01 }, 2);
			a2_at = 0;
		}
		if (!st.answered && !gave_up && mcu >= 0 && t - started > NO_ANSWER_S) {
			gave_up = 1;
			if (claim_power_cycle()) {
				printf("no answer from the chip, power cycle\n");
				mcu_power_cycle();
			} else {
				printf("no answer from the chip, power cycle did not help\n");
			}
		}
		if (nl >= 0 && st.phase != PH_PROBE && t - last_rx > SILENCE_S) {
			printf("no message from the chip for %d s\n", SILENCE_S);
			link_lost();
			st.phase = PH_PROBE;
			last_rx = t;
			dirty = 1;
		}
		if (nl >= 0 && st.phase == PH_PROBE && t - last_tx >= STATUS_RETRY_S) {
			nl_send(nl, msg, build_status_req(msg));
			last_tx = t;
		}
		if (st.phase == PH_WAIT && t - last_tx >= CONNECT_RETRY_S)
			st.phase = PH_CONNECT;
		/* A power cut makes the chip forget to watch for motion. */
		if (nl >= 0 && st.phase == PH_UP && st.level != MOTION_LEVEL) {
			nl_send(nl, msg, build_sensor_hours(msg));
			nl_send(nl, msg, build_mode_req(msg, MODE_MOTION + MOTION_LEVEL));
			st.level = MOTION_LEVEL;
		}
		/*
		 * Without an answer from the server the chip wakes the camera
		 * too, but then keeps the network for itself. Only a reset
		 * helps; after that it does not know the time.
		 */
		if (st.no_server) {
			st.no_server = 0;
			if (t < NO_SERVER_S && !st.cycled && claim_power_cycle()) {
				printf("woken without the server, power cycle\n");
				mcu_power_cycle();
			}
		}
		if (nl >= 0 && st.warm) {
			st.warm = 0;
			printf("still connected\n");
			nl_send(nl, msg, build_mode_req(msg, MODE_AWAKE));
			nl_send(nl, msg, build_sensor_hours(msg));
		}
		if (nl >= 0 && st.phase == PH_CONNECT && t - last_tx >= 1) {
			if (load_conf(conf_path, ssid, key) < 0) {
				if (!no_conf_logged++)
					printf("no network in %s\n", conf_path);
				last_tx = t + 4;	/* look again in 5 s */
			} else {
				no_conf_logged = 0;
				nl_send(nl, msg, build_mode_req(msg, MODE_AWAKE));
				sleep(1);
				nl_send(nl, msg, build_connect_req(msg, ssid, key));
				memset(msg, 0, sizeof(msg));
				memset(key, 0, sizeof(key));
				last_tx = now_s();
				st.phase = PH_WAIT;
				dirty = 1;
			}
		}
		if (dirty || t - last_file >= 10) {
			write_status();
			last_file = t;
		}
	}
	return 0;
}
#endif
