/*
 * ubia-lens: zoom and focus for UBIA (UBox) cameras with a motorised lens.
 *
 * The lens has its own controller on UART3 (115200 8N1). Frame, both ways:
 *
 *   02, command, checksum, data length, data (little endian)
 *
 * The checksum is the low byte of 2 + command + the sum of the data; the
 * length is not part of it. All commands below are the stock application's.
 *
 * After homing the controller focuses by itself, but it needs somebody to look
 * at the picture: it asks for sharpness values (31), takes one about every
 * 30 ms (32) and says when it is done (33). They come from the ISP through
 * the rvd control socket. The controller does not refocus after a zoom, so
 * autofocus() does that with manual focus steps.
 *
 * Without -d the arguments are sent to the running daemon:
 *   status | home | af | zoom POS | focus STEPS | ircut 0|1
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define CMD_FV_START   0x31	/* from the lens: send sharpness values */
#define CMD_FV         0x32
#define CMD_FV_DONE    0x33	/* from the lens */
#define CMD_FV_ABORT   0x34
#define CMD_HOME       0x36
#define CMD_ZOOM_TO    0x45
#define CMD_FOCUS_UP   0x46
#define CMD_FOCUS_DOWN 0x47
#define CMD_ZOOM_MAX   0x53
#define CMD_ZOOM_POS   0x56	/* from the lens, while the zoom moves */
#define CMD_VERSION    0x61
#define CMD_STATE      0x62
#define CMD_IRCUT      0x64

#define FV_PERIOD_MS   33
#define FV_LIMIT_MS    15000
#define HOME_LIMIT_MS  25000
#define ZOOM_LIMIT_MS  12000

/* Focus travel is about 240 steps; both ends stop the motor safely. */
#define FOCUS_TRAVEL   300
#define COARSE         20
#define FINE           5
#define SETTLE_MS      250

static const char *tty_path = "/dev/ttyS3";
static const char *rvd_path = "/run/rss/rvd.sock";
static const char *sock_path = "/run/ubia-lens.sock";

static int tty = -1;
static volatile sig_atomic_t stop;

static struct {
	int answered;
	int version;
	int zoom_max;
	int zoom;		/* -1: not known */
	int feeding;		/* the lens wants sharpness values */
	int fv_done;
	long long feed_since;
	uint8_t rx[64];
	size_t rx_len;
	uint32_t last_fv;
} lens = { .zoom_max = 761, .zoom = -1 };

static void on_signal(int sig)
{
	(void)sig;
	stop = 1;
}

static long long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/* ---- lens controller ---- */

static int lens_send(uint8_t cmd, const uint8_t *data, uint8_t len)
{
	uint8_t f[4 + 16];
	unsigned sum = 2u + cmd;

	if (len > 16)
		return -1;
	for (int i = 0; i < len; i++) {
		sum += data[i];
		f[4 + i] = data[i];
	}
	f[0] = 2;
	f[1] = cmd;
	f[2] = sum & 0xff;
	f[3] = len;
	return write(tty, f, 4u + len) == 4 + len ? 0 : -1;
}

static int lens_send16(uint8_t cmd, unsigned v)
{
	uint8_t d[2] = { v & 0xff, v >> 8 & 0xff };

	return lens_send(cmd, d, 2);
}

static void lens_handle(uint8_t cmd, const uint8_t *d, uint8_t len)
{
	unsigned v = len > 1 ? d[0] | d[1] << 8 : len ? d[0] : 0;

	lens.answered = 1;
	switch (cmd) {
	case CMD_FV_START:
		if (!lens.feeding)
			lens.feed_since = now_ms();
		lens.feeding = 1;
		break;
	case CMD_FV_DONE:
		lens.feeding = 0;
		lens.fv_done = 1;
		break;
	case CMD_ZOOM_POS:
		lens.zoom = v;
		break;
	case CMD_ZOOM_MAX:
		if (v)
			lens.zoom_max = v;
		break;
	case CMD_VERSION:
		lens.version = v;
		break;
	}
}

static void lens_parse(const uint8_t *b, size_t n)
{
	while (n--) {
		uint8_t *r = lens.rx;

		r[lens.rx_len++] = *b++;
		while (lens.rx_len) {
			size_t need = lens.rx_len > 3 ? 4u + r[3] : 4;
			unsigned sum;

			if (r[0] == 2 && (lens.rx_len < 4 || (r[3] <= 16 && lens.rx_len < need)))
				break;	/* incomplete */
			if (r[0] == 2 && r[3] <= 16) {
				sum = 2u + r[1];
				for (int i = 0; i < r[3]; i++)
					sum += r[4 + i];
				if ((sum & 0xff) == r[2]) {
					lens_handle(r[1], r + 4, r[3]);
					lens.rx_len -= need;
					memmove(r, r + need, lens.rx_len);
					continue;
				}
			}
			/* Not a frame: resynchronise on the next byte. */
			memmove(r, r + 1, --lens.rx_len);
		}
	}
}

/* ---- sharpness from the ISP ---- */

static int read_full(int fd, void *buf, size_t n)
{
	uint8_t *p = buf;

	while (n) {
		ssize_t r = read(fd, p, n);

		if (r <= 0)
			return -1;
		p += r;
		n -= r;
	}
	return 0;
}

static int unix_connect(const char *path, int timeout_ms)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	struct timeval tv = { timeout_ms / 1000, timeout_ms % 1000 * 1000 };
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);

	if (fd < 0)
		return -1;
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	if (connect(fd, (struct sockaddr *)&a, sizeof(a))) {
		close(fd);
		return -1;
	}
	return fd;
}

static int get_fv(uint32_t *fv)
{
	static const char req[] = "\0\020{\"cmd\":\"get-af\"}";
	uint8_t hdr[2];
	char resp[512], *p;
	int ret = -1, fd = unix_connect(rvd_path, 500);
	size_t len;

	if (fd < 0)
		return -1;
	if (write(fd, req, sizeof(req) - 1) == (ssize_t)sizeof(req) - 1 &&
	    !read_full(fd, hdr, 2)) {
		len = hdr[0] << 8 | hdr[1];
		if (len < sizeof(resp) && !read_full(fd, resp, len)) {
			resp[len] = 0;
			p = strstr(resp, "\"af\":");
			if (p) {
				*fv = strtoul(p + 5, NULL, 10);
				lens.last_fv = *fv;
				ret = 0;
			}
		}
	}
	close(fd);
	return ret;
}

/* Serves the lens for ms milliseconds, or until *until is set. */
static void pump(int ms, const int *until)
{
	long long end = now_ms() + ms, next_fv = 0;

	do {
		struct pollfd p = { .fd = tty, .events = POLLIN };
		long long now = now_ms();
		long long wait = end - now;
		uint8_t b[64];
		uint32_t fv;

		if (lens.feeding) {
			if (now - lens.feed_since > FV_LIMIT_MS) {
				lens_send(CMD_FV_ABORT, NULL, 0);
				lens.feeding = 0;
			} else if (now >= next_fv) {
				if (!get_fv(&fv)) {
					uint8_t d[8] = { fv, fv >> 8, fv >> 16, fv >> 24 };

					lens_send(CMD_FV, d, 8);
				}
				next_fv = now + FV_PERIOD_MS;
			}
			if (wait > 5)
				wait = 5;
		}
		if (poll(&p, 1, wait > 0 ? (int)wait : 0) > 0) {
			ssize_t n = read(tty, b, sizeof(b));

			if (n > 0)
				lens_parse(b, n);
			else if (n == 0 || (errno != EINTR && errno != EAGAIN))
				stop = 1;
		}
	} while (!stop && now_ms() < end && !(until && *until));
}

/* ---- operations ---- */

static void focus(int steps)
{
	if (steps)
		lens_send16(steps > 0 ? CMD_FOCUS_UP : CMD_FOCUS_DOWN, abs(steps));
	pump(SETTLE_MS + abs(steps) * 3, NULL);
}

static int measure(uint32_t *out)
{
	uint32_t a, b;

	if (get_fv(&a))
		return -1;
	pump(45, NULL);		/* the next frame */
	if (get_fv(&b))
		return -1;
	*out = a / 2 + b / 2;
	return 0;
}

/*
 * Runs up from the lower end in coarse steps, then around the best one in fine
 * steps. The end of travel is the reference, so lost steps cannot add up.
 */
static int autofocus(uint32_t *result)
{
	uint32_t fv, best = 0;
	int at, best_at = 0;

	focus(-FOCUS_TRAVEL);
	for (at = 0; ; at += COARSE) {
		if (measure(&fv))
			return -1;
		if (fv > best) {
			best = fv;
			best_at = at;
		} else if (at - best_at >= 4 * COARSE && fv < best / 2) {
			break;
		}
		if (stop || at >= FOCUS_TRAVEL)
			break;
		focus(COARSE);
	}
	if (!best)
		return -1;
	focus(-FOCUS_TRAVEL);
	at = best_at > COARSE ? best_at - COARSE : 0;
	focus(at);
	best = 0;
	for (int end = best_at + COARSE; ; at += FINE) {
		if (measure(&fv))
			return -1;
		if (fv > best) {
			best = fv;
			best_at = at;
		}
		if (stop || at >= end)
			break;
		focus(FINE);
	}
	focus(best_at - at);
	return measure(result);
}

static int zoom_to(int pos)
{
	long long end = now_ms() + ZOOM_LIMIT_MS;

	if (pos < 0 || pos > lens.zoom_max)
		return -1;
	if (pos == lens.zoom)
		return 0;
	lens_send16(CMD_ZOOM_TO, pos);
	while (!stop && lens.zoom != pos && now_ms() < end)
		pump(50, NULL);
	return lens.zoom == pos ? 0 : -1;
}

/* Homes the lens; the controller then focuses with the values we feed it. */
static int home(void)
{
	lens.fv_done = 0;
	lens.feeding = 0;
	lens_send(CMD_HOME, NULL, 0);
	pump(HOME_LIMIT_MS, &lens.fv_done);
	if (!lens.fv_done)
		return -1;
	lens.zoom = 0;
	return 0;
}

static void answer(int fd, const char *req)
{
	char out[256] = "error\n";
	uint32_t fv = 0;
	int v;

	if (!strcmp(req, "status")) {
		if (get_fv(&fv))
			fv = 0;
		snprintf(out, sizeof(out),
			 "LENS=%s\nVERSION=0x%02x\nZOOM=%d\nZOOM_MAX=%d\nFOCUSING=%d\nSHARPNESS=%u\n",
			 lens.answered ? "ok" : "silent", lens.version, lens.zoom,
			 lens.zoom_max, lens.feeding, (unsigned)fv);
	} else if (!strcmp(req, "home")) {
		if (!home())
			snprintf(out, sizeof(out), "ok sharpness %u\n", (unsigned)lens.last_fv);
	} else if (!strcmp(req, "af")) {
		if (!autofocus(&fv))
			snprintf(out, sizeof(out), "ok sharpness %u\n", (unsigned)fv);
	} else if (sscanf(req, "zoom %d", &v) == 1) {
		if (!zoom_to(v) && !autofocus(&fv))
			snprintf(out, sizeof(out), "ok zoom %d sharpness %u\n",
				 lens.zoom, (unsigned)fv);
	} else if (sscanf(req, "focus %d", &v) == 1 && abs(v) <= FOCUS_TRAVEL) {
		focus(v);
		if (!get_fv(&fv))
			snprintf(out, sizeof(out), "ok sharpness %u\n", (unsigned)fv);
	} else if (sscanf(req, "ircut %d", &v) == 1 && (v == 0 || v == 1)) {
		uint8_t d = v;

		if (!lens_send(CMD_IRCUT, &d, 1))
			strcpy(out, "ok\n");
	}
	if (write(fd, out, strlen(out)) < 0)
		return;
}

static int open_tty(const char *path)
{
	struct termios t;
	int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);

	if (fd < 0 || tcgetattr(fd, &t))
		return -1;
	cfmakeraw(&t);
	t.c_cflag |= CLOCAL | CREAD;
	t.c_cflag &= ~(PARENB | CSTOPB);
	cfsetispeed(&t, B115200);
	cfsetospeed(&t, B115200);
	if (tcsetattr(fd, TCSANOW, &t))
		return -1;
	tcflush(fd, TCIOFLUSH);
	return fd;
}

static int serve(void)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	uint32_t fv = 0;
	int ls;

	tty = open_tty(tty_path);
	if (tty < 0) {
		perror(tty_path);
		return 1;
	}
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", sock_path);
	unlink(sock_path);
	ls = socket(AF_UNIX, SOCK_STREAM, 0);
	if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof(a)) ||
	    chmod(sock_path, 0600) || listen(ls, 4)) {
		perror(sock_path);
		return 1;
	}

	lens_send(CMD_VERSION, NULL, 0);
	pump(200, NULL);
	lens_send(CMD_ZOOM_MAX, NULL, 0);
	pump(200, NULL);
	printf("lens %s, version 0x%02x, zoom range %d\n",
	       lens.answered ? "found" : "silent", lens.version, lens.zoom_max);

	/* Focusing needs a picture: wait for the video. */
	for (int i = 0; !stop && i < 120 && (get_fv(&fv) || !fv); i++)
		pump(500, NULL);
	if (!stop) {
		int ret = home();

		printf("homing %s, sharpness %u\n", ret ? "failed" : "done",
		       (unsigned)lens.last_fv);
		ret = autofocus(&fv);
		printf("focus %s, sharpness %u\n", ret ? "failed" : "done", (unsigned)fv);
	}

	while (!stop) {
		struct pollfd p[2] = {
			{ .fd = tty, .events = POLLIN },
			{ .fd = ls, .events = POLLIN },
		};

		if (lens.feeding)
			pump(HOME_LIMIT_MS, &lens.fv_done);
		if (poll(p, 2, -1) <= 0)
			continue;
		if (p[0].revents) {
			lens.fv_done = 0;
			pump(0, NULL);
		}
		if (p[1].revents) {
			struct timeval tv = { 1, 0 };
			char req[64];
			ssize_t n;
			int c = accept(ls, NULL, NULL);

			if (c < 0)
				continue;
			setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
			n = read(c, req, sizeof(req) - 1);
			if (n > 0) {
				req[n] = 0;
				answer(c, req);
			}
			close(c);
		}
	}
	unlink(sock_path);
	return 0;
}

static int client(int argc, char **argv)
{
	char req[64] = "", buf[256];
	int fd, ok = 0;
	ssize_t n;

	for (int i = 0; i < argc; i++) {
		size_t l = strlen(req);

		snprintf(req + l, sizeof(req) - l, "%s%s", i ? " " : "", argv[i]);
	}
	fd = unix_connect(sock_path, 60000);
	if (fd < 0) {
		fprintf(stderr, "ubia-lens is not running\n");
		return 1;
	}
	if (write(fd, req, strlen(req)) < 0)
		return 1;
	while ((n = read(fd, buf, sizeof(buf))) > 0) {
		if (!ok)
			ok = strncmp(buf, "error", 5) ? 1 : -1;
		fwrite(buf, 1, n, stdout);
	}
	return ok == 1 ? 0 : 1;
}

int main(int argc, char **argv)
{
	int c, daemon = 0;

	while ((c = getopt(argc, argv, "+dt:r:s:")) != -1) {
		switch (c) {
		case 'd': daemon = 1; break;
		case 't': tty_path = optarg; break;
		case 'r': rvd_path = optarg; break;
		case 's': sock_path = optarg; break;
		default: return 2;
		}
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGPIPE, SIG_IGN);
	if (daemon) {
		signal(SIGTERM, on_signal);
		signal(SIGINT, on_signal);
		return serve();
	}
	if (optind == argc) {
		fprintf(stderr, "usage: ubia-lens status | home | af | zoom POS |"
			" focus STEPS | ircut 0|1\n");
		return 2;
	}
	return client(argc - optind, argv + optind);
}
