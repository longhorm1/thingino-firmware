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
 * After homing and after a zoom the controller tries to focus by itself and
 * asks for sharpness values (31). It takes no other command until that is over,
 * and with this lens its search does not settle, so it is called off (34) and
 * autofocus() does the job with manual focus steps.
 *
 * The ISP's own sharpness metric rates a blurred picture above a sharp one when
 * there is a lamp in view, so sharpness is worked out here, from raw frames of
 * the preview stream (640x360, about 40 ms each).
 *
 * Without -d the arguments are sent to the running daemon:
 *   status | home | af | refocus | zoom POS | step STEPS | glide in|out |
 *   follow POS | focus STEPS | ircut 0|1 | cancel | save
 * "refocus" and every zoom go to the focus that was right last time for this
 * position of head and zoom, and look farther only if it is not right any more.
 * "save" writes the list of those to the flash, see ubia-scan.
 * "follow" is a zoom that only puts the focus where it was best last time,
 * without looking for the best place: that takes no longer than the zoom.
 * Requests wait for their turn, but a newer zoom ends a focusing, and "cancel"
 * does so at once. A glide goes on while /run/ubia-lens.glide exists: a stop
 * that overtakes the start still counts that way.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define CMD_FV_START   0x31	/* from the lens: arrived, wants sharpness values */
#define CMD_FV_DONE    0x33	/* from the lens */
#define CMD_FV_ABORT   0x34
#define CMD_HOME       0x36
#define CMD_ZOOM_OUT   0x43	/* by steps */
#define CMD_ZOOM_IN    0x44
#define CMD_ZOOM_TO    0x45
#define CMD_FOCUS_UP   0x46
#define CMD_FOCUS_DOWN 0x47
#define CMD_ZOOM_MAX   0x53
#define CMD_ZOOM_RATIO 0x56	/* from the lens, while the zoom moves: 10 is 1.0x */
#define CMD_VERSION    0x61
#define CMD_STATE      0x62
#define CMD_IRCUT      0x64

#define MOVE_LIMIT_MS  15000
#define DONE_LIMIT_MS  2500

/*
 * Focus travel is about 240 steps. A move that would pass an end is ignored
 * as a whole, so long ways are made of short moves.
 */
#define FOCUS_TRAVEL   300
#define COARSE         15
#define FINE           4
#define NEAR           8	/* a multiple of FINE */
#define NEAR_STEPS     4
#define NEAR_COUNT     30
#define LOOKS          3
#define BELOW          4	/* FINE steps, more than the play of the gears */
#define POLISH_DOWN    10	/* how far the place found before may be off */
#define POLISH_STEP    2
#define POLISH_COUNT   12
#define RECALL_DOWN    8	/* the same for a place that was remembered */
#define RECALL_COUNT   8
#define DETAIL_MS      70	/* enough by day; the frames are fresh */
#define STEP_MS        3
#define SETTLE_MS      130
#define SWEEP_MS       15	/* while looking for the place on the move */
#define SWEEP_LAG      3	/* how far the picture lags then, in FINE steps */

/*
 * The lens zooms at 335 steps a second, all the way in 2.3 s, and takes new
 * steps on the way. It only asks for sharpness values 450 ms after the last.
 */
#define GLIDE_STEP     8
#define GLIDE_MS       45

static const char *tty_path = "/dev/ttyS3";
static const char *rvd_path = "/run/rss/rvd.sock";
static const char *sock_path = "/run/ubia-lens.sock";
static const char *frame_path = "/run/ubia-lens.yuv";
static const char *zoom_path = "/run/ubia-lens.zoom";
static const char *glide_path = "/run/ubia-lens.glide";
static const char *map_path = "/etc/ubia-focus.map";
static const char *scan_path = "/run/ubia-scan.state";

static int tty = -1;
static int listener = -1;
static struct {
	int fd;
	char req[64];
} queue[8];			/* requests that wait for their turn */
static int queued;
static int cancelled;		/* give up focusing */
static volatile sig_atomic_t stop;

static struct {
	int answered;
	int version;
	int zoom_max;
	int zoom;		/* the position asked for, -1: not known */
	int ratio;		/* tenths */
	int arrived;
	int done;
	uint8_t rx[64];
	size_t rx_len;
} lens = { .zoom_max = 761, .zoom = -1, .ratio = 10 };

/*
 * Where the focus is, in steps up from the lower end of its travel. Every zoom
 * takes it somewhere else, after the table of the controller, and steps past
 * the end get lost; so go to the end once after a zoom and count from there.
 * That comes out the same within some four steps, from wherever the zoom came.
 */
static int at;
static int known;		/* and not only guessed */
#define TRAVEL 240
#define LEAD   50		/* the controller goes about that far above curve() */

/* Where things some ten metres away are sharp, measured. */
static const struct { short zoom, at; } far_away[] = {
	{ 0, 12 }, { 25, 27 }, { 50, 33 }, { 100, 57 }, { 150, 73 }, { 200, 84 },
	{ 240, 98 }, { 290, 117 }, { 380, 144 }, { 425, 163 }, { 470, 182 },
	{ 560, 198 }, { 610, 204 }, { 650, 190 }, { 685, 159 }, { 710, 132 },
	{ 735, 94 }, { 761, 32 },
};

static int curve(int zoom)
{
	int i = 1, n = sizeof(far_away) / sizeof(far_away[0]);

	while (i < n - 1 && far_away[i].zoom < zoom)
		i++;
	return far_away[i - 1].at + (far_away[i].at - far_away[i - 1].at) *
	       (zoom - far_away[i - 1].zoom) / (far_away[i].zoom - far_away[i - 1].zoom);
}

/* How far from curve() it was sharp last time: farther up for near things. */
static int offset;

/*
 * The focus for every place the head has looked at: the offset from
 * curve() for a position of the head and the zoom. ubia-scan fills it for the whole range. "fv" is
 * how sharp it was, "flat" is 1 where there is so little detail that climb()
 * finds nothing.
 */
#define PLACES 400
#define CLOSE  30
static struct place { int x, y, zoom, offset, fv, flat; } places[PLACES];
static int nplaces;

static int verbose;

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
		lens.arrived = 1;
		lens_send(CMD_FV_ABORT, NULL, 0);
		break;
	case CMD_FV_DONE:
		lens.done = 1;
		break;
	case CMD_ZOOM_RATIO:
		lens.ratio = v;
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

/* ---- sharpness ---- */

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

/*
 * How sharp the best half a percent of the picture is, in hundredths of a grey
 * level: the second derivative of 5x5 means, which smooth gradients do not
 * have, less what noise alone would give. Overexposed areas and their
 * surroundings are left out, and so are the rows with the overlay text.
 */
#define BOX      5
#define STEP     6
#define MARGIN_X 8
#define MARGIN_Y 24
#define GLARE    235
#define GLARE_R  8
#define CLEAR_PEAK 1000
#define MAX_W    1024
#define MAX_H    1024

static uint32_t sharpness(const uint8_t *y, int w, int h)
{
	static uint32_t hist[2 * BOX * BOX * 255 + 1];
	static uint16_t box[2 * STEP + 1][MAX_W];	/* rows of 5x5 sums */
	static uint16_t col[MAX_W];
	static int glare[MAX_W];			/* last row with glare near */
	const int r = BOX / 2, reach = STEP + GLARE_R;
	uint32_t total = 0, seen = 0, top, taken = 0, median = 0;
	uint64_t sum = 0;
	int first = MARGIN_Y, last = h - MARGIN_Y, left = MARGIN_X, right = w - MARGIN_X;

	if (w > MAX_W || h > MAX_H || right - left < 64 || last - first < 64)
		return 0;
	memset(hist, 0, sizeof(hist));
	memset(col, 0, sizeof(col));
	for (int x = 0; x < w; x++)
		glare[x] = -MAX_H;

	/* row: the newest one read; the point judged lies STEP + r above it. */
	for (int row = first; row < last; row++) {
		const uint8_t *p = y + row * w;
		uint16_t *b = box[(row - first) % (2 * STEP + 1)];
		unsigned s = 0;
		int c = row - r - STEP;

		for (int x = left; x < right; x++) {
			col[x] += p[x];
			if (row - first >= BOX)
				col[x] -= p[x - BOX * w];
			if (p[x] > GLARE)
				for (int i = x - reach < left ? left : x - reach;
				     i <= x + reach && i < right; i++)
					glare[i] = row;
		}
		for (int x = left; x < right; x++) {
			s += col[x];
			if (x - left >= BOX)
				s -= col[x - BOX];
			if (x - left >= BOX - 1)
				b[x - r] = s;
		}
		if (row - first < BOX - 1 + 2 * STEP)
			continue;
		const uint16_t *up = box[(row - first + 1) % (2 * STEP + 1)];
		const uint16_t *mid = box[(row - first + 1 + STEP) % (2 * STEP + 1)];

		for (int x = left + r + STEP; x < right - r - STEP; x++) {
			int h2, v2;

			if (glare[x] >= c - reach)
				continue;
			h2 = abs(2 * mid[x] - mid[x - STEP] - mid[x + STEP]);
			v2 = abs(2 * mid[x] - up[x] - b[x]);
			hist[h2 > v2 ? h2 : v2]++;
			total++;
		}
	}
	top = total / 200;
	if (!top)
		return 0;
	while (seen + hist[median] <= total / 2)
		seen += hist[median++];
	for (int i = 2 * BOX * BOX * 255; i >= 0 && taken < top; i--) {
		uint32_t n = hist[i] < top - taken ? hist[i] : top - taken;

		sum += (uint64_t)n * i;
		taken += n;
	}
	sum = sum * 100 / top;
	return sum > median * 350u ? (sum - median * 350u) / (BOX * BOX) : 0;
}

static int json_int(const char *s, const char *key)
{
	const char *p = strstr(s, key);

	return p ? atoi(p + strlen(key)) : 0;
}

/*
 * How sharp a whole frame of the main stream is: the mean second derivative of
 * 2x2 means, two pixels apart, in thousandths of a grey level. The small frames
 * above are blind to the last few focus steps, and even read a little lower at
 * the best place, but there half of the detail of the full picture is at stake.
 * This one has a narrow peak, so it is only good once the place is nearly right.
 */
static uint32_t detail(const uint8_t *y, int w, int h)
{
	uint64_t sum = 0;
	uint32_t total = 0;

	for (int row = 48; row < h - 48; row += 2) {
		const uint8_t *p = y + row * w, *q = p + w;
		const uint8_t *u = p - 2 * w, *v = q - 2 * w;
		const uint8_t *d = p + 2 * w, *e = q + 2 * w;

		for (int x = 16; x < w - 16; x += 2) {
			int m = p[x] + p[x + 1] + q[x] + q[x + 1], h2, v2;

			if (m > GLARE * 4)
				continue;
			h2 = abs(2 * m - (p[x - 2] + p[x - 1] + q[x - 2] + q[x - 1])
				 - (p[x + 2] + p[x + 3] + q[x + 2] + q[x + 3]));
			v2 = abs(2 * m - (u[x] + u[x + 1] + v[x] + v[x + 1])
				 - (d[x] + d[x + 1] + e[x] + e[x + 1]));
			sum += h2 > v2 ? h2 : v2;
			total++;
		}
	}
	return total ? sum * 250 / total : 0;
}

/* Has the next frame of a stream written to a file and opens that. */
static int grab(int channel, int *w, int *h)
{
	uint8_t hdr[2];
	char buf[512];
	int ret = -1, n, fd = unix_connect(rvd_path, 2000);
	size_t len;

	if (fd < 0)
		return -1;
	n = snprintf(buf + 2, sizeof(buf) - 2,
		     "{\"cmd\":\"save\",\"format\":\"raw\",\"channel\":%d,\"file\":\"%s\"}",
		     channel, frame_path);
	buf[0] = n >> 8;
	buf[1] = n;
	if (write(fd, buf, n + 2) == n + 2 && !read_full(fd, hdr, 2)) {
		len = hdr[0] << 8 | hdr[1];
		if (len < sizeof(buf) && !read_full(fd, buf, len)) {
			buf[len] = 0;
			ret = strstr(buf, "\"status\":\"ok\"") ? 0 : -1;
		}
	}
	close(fd);
	if (ret)
		return -1;
	*w = json_int(buf, "\"width\":");
	*h = json_int(buf, "\"height\":");
	fd = open(frame_path, O_RDONLY);
	unlink(frame_path);
	return fd;
}

/* The sharpness of the next frame: 1 for a flat picture, so never 0. */
static int get_fv(uint32_t *fv)
{
	static uint8_t frame[MAX_W * MAX_H];
	int ret, w, h, fd = grab(1, &w, &h);

	if (fd < 0)
		return -1;
	ret = w > 0 && h > 0 && w <= MAX_W && h <= MAX_H ? read_full(fd, frame, w * h) : -1;
	close(fd);
	if (ret)
		return -1;
	*fv = sharpness(frame, w, h) + 1;
	return 0;
}

static int get_detail(uint32_t *fv)
{
	int w, h, fd = grab(0, &w, &h);
	uint8_t *y;

	if (fd < 0)
		return -1;
	y = w > 64 && h > 128 && lseek(fd, 0, SEEK_END) >= (off_t)w * h ?
		mmap(NULL, (size_t)w * h, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
	close(fd);
	if (y == MAP_FAILED)
		return -1;
	*fv = detail(y, w, h) + 1;
	munmap(y, (size_t)w * h);
	return 0;
}

/*
 * Now and then a frame reads far too low, never too high, so a sudden drop
 * from the place before is only believed when the next frame shows it too.
 */
static int get_steady_fv(uint32_t *fv, uint32_t before)
{
	uint32_t again;

	if (get_fv(fv))
		return -1;
	if (*fv < before / 10 * 8) {
		if (get_fv(&again))
			return -1;
		if (again > *fv)
			*fv = again;
	}
	return 0;
}

static int is_zoom(const char *req)
{
	return !strncmp(req, "zoom", 4) || !strncmp(req, "step", 4) ||
	       !strncmp(req, "glide", 5) || !strncmp(req, "follow", 6);
}

/* Queues the next request, or does it if it is one that cannot wait. */
static void take(void)
{
	struct timeval tv = { 1, 0 };
	char *req = queue[queued].req;
	int c = accept(listener, NULL, NULL);
	ssize_t n;

	if (c < 0)
		return;
	setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	n = read(c, req, sizeof(queue[0].req) - 1);
	if (n > 0) {
		req[n] = 0;
		if (!strcmp(req, "cancel")) {
			cancelled = 1;
		} else {
			if (is_zoom(req))
				cancelled = 1;
			queue[queued++].fd = c;
			return;
		}
		if (write(c, "ok\n", 3) < 0)
			perror("answer");
	}
	close(c);
}

/* Listens to the lens for ms milliseconds, or until *until is set. */
static void pump(int ms, const int *until)
{
	long long end = now_ms() + ms;

	do {
		/* poll skips a negative descriptor */
		struct pollfd p[2] = {
			{ .fd = tty, .events = POLLIN },
			{ .fd = queued < 8 ? listener : -1, .events = POLLIN },
		};
		long long wait = end - now_ms();
		uint8_t b[64];

		if (poll(p, 2, wait > 0 ? (int)wait : 0) <= 0)
			continue;
		if (p[1].revents)
			take();
		if (p[0].revents) {
			ssize_t n = read(tty, b, sizeof(b));

			if (n > 0)
				lens_parse(b, n);
			else if (n == 0 || (errno != EINTR && errno != EAGAIN))
				stop = 1;
		}
	} while (!stop && now_ms() < end && !(until && *until));
}

/* ---- operations ---- */

static void focus_settle(int steps, int settle)
{
	while (steps && !stop && !cancelled) {
		int n = abs(steps) > COARSE ? COARSE : abs(steps);

		lens_send16(steps > 0 ? CMD_FOCUS_UP : CMD_FOCUS_DOWN, n);
		pump(20 + n * STEP_MS, NULL);
		at += steps > 0 ? n : -n;
		if (at < 0)
			at = 0;
		if (at > TRAVEL)
			known = 0;
		steps += steps > 0 ? -n : n;
	}
	pump(settle, NULL);
}

static void focus(int steps) { focus_settle(steps, SETTLE_MS); }

static void find_end(int steps)
{
	focus_settle(-steps, 0);
	if (stop || cancelled)
		return;
	at = 0;
	known = 1;
}

/* Always up from below, for the play of the gears. */
static void focus_at(int pos, int settle)
{
	if (pos < 0)
		pos = 0;
	focus_settle(pos - BELOW * FINE - at, 0);
	focus_settle(pos - at, settle);
}

/*
 * Goes up in steps until the picture has clearly been sharper before. Returns
 * how many steps ago that was, or -1.
 */
/* count: NEAR_COUNT at most */
static int scan(int step, int settle, int count, int past, int percent, uint32_t *best,
		int *len)
{
	uint32_t v[NEAR_COUNT + 1], fv = 0, top = 0;
	int i, best_i = 0;

	*best = 0;
	for (i = 0; ; i++) {
		if (get_steady_fv(&fv, fv))
			return -1;
		if (verbose)
			printf(" %u", (unsigned)fv);
		v[i] = fv;
		if (fv > *best) {
			*best = fv;
			best_i = i;
		}
		if (stop || cancelled || i >= count ||
		    (*best > CLEAR_PEAK && i - best_i >= past && fv < *best / 100 * percent))
			break;
		focus_settle(step, settle);
	}
	/* Something in the picture may flicker, so let the neighbours vote. */
	for (int k = 0; k <= i; k++) {
		uint32_t sum = 2 * v[k] + v[k ? k - 1 : k] + v[k < i ? k + 1 : k];

		if (sum > top) {
			top = sum;
			best_i = k;
		}
	}
	*best = top / 4;
	if (verbose)
		printf(" : best %u, %d back\n", (unsigned)*best, i - best_i);
	*len = i;
	return cancelled ? -1 : i - best_i;
}

/*
 * Goes back to a place that was passed on the way up. The gears have play, so
 * come from below again: what gets lost on the way down gets lost on the way
 * up as well. What the picture shows may have changed since, so its sharpness
 * is only good for telling that something went wrong.
 */
static int back_to(int back, uint32_t best, uint32_t *result)
{
	focus_at(at - back * FINE, SETTLE_MS);
	if (cancelled || get_steady_fv(result, best))
		return -1;
	if (verbose)
		printf(" final %u\n", (unsigned)*result);
	return *result >= best / 2 ? 0 : -1;
}

/* ---- what the focus was here last time ---- */

static int head(int *x, int *y)
{
	FILE *f = popen("motors -p 2>/dev/null", "r");
	int n;

	if (!f)
		return -1;
	n = fscanf(f, "%d,%d", x, y);
	pclose(f);
	return n == 2 ? 0 : -1;
}

/* In parts of what one picture shows, more or less. Zoomed in it shows less. */
static int distance(const struct place *p, int x, int y, int zoom)
{
	return abs(p->x - x) / 4 + abs(p->y - y) / 2 + abs(p->zoom - zoom) / 2;
}

static struct place *nearest(int x, int y, int zoom, int limit)
{
	struct place *best = NULL;

	for (int i = 0; i < nplaces; i++) {
		int d = distance(&places[i], x, y, zoom);

		if (d < limit) {
			limit = d;
			best = &places[i];
		}
	}
	return best;
}

static void load_places(void)
{
	FILE *f = fopen(map_path, "r");
	struct place p;

	nplaces = 0;
	if (!f)
		return;
	while (nplaces < PLACES &&
	       fscanf(f, "%d %d %d %d %d %d", &p.x, &p.y, &p.zoom, &p.offset, &p.fv,
		      &p.flat) == 6)
		places[nplaces++] = p;
	fclose(f);
}

static int save_places(void)
{
	char tmp[64];
	FILE *f;
	int ret;

	snprintf(tmp, sizeof(tmp), "%s.tmp", map_path);
	f = fopen(tmp, "w");
	if (!f)
		return -1;
	for (int i = 0; i < nplaces; i++)
		fprintf(f, "%d %d %d %d %d %d\n", places[i].x, places[i].y, places[i].zoom,
			places[i].offset, places[i].fv, places[i].flat);
	ret = ferror(f);
	ret |= fclose(f);
	return ret ? -1 : rename(tmp, map_path);
}

static void learn(int x, int y, int fv, int flat)
{
	struct place *p = nearest(x, y, lens.zoom, nplaces < PLACES ? CLOSE : INT32_MAX);
	int news = !p || abs(p->offset - offset) > 4 || p->flat != flat;

	if (!known)
		return;
	if (!p)
		p = &places[nplaces++];
	*p = (struct place){ x, y, lens.zoom, offset, fv, flat };
	if (news && access(scan_path, F_OK))
		save_places();
}

/*
 * Where it should be sharp: from the place itself, or between the nearest ones
 * with less and with more zoom. Returns the place itself, if there is one.
 */
static struct place *expect(int x, int y, int zoom, int *pos)
{
	struct place *lo = NULL, *hi = NULL, *p = nearest(x, y, zoom, 2 * CLOSE);
	int lo_d = 400, hi_d = 400, o = offset;

	for (int i = 0; !p && i < nplaces; i++) {
		int d = distance(&places[i], x, y, zoom);

		if (places[i].flat)
			continue;
		if (places[i].zoom <= zoom && d < lo_d) {
			lo_d = d;
			lo = &places[i];
		}
		if (places[i].zoom >= zoom && d < hi_d) {
			hi_d = d;
			hi = &places[i];
		}
	}
	if (p)
		o = p->offset;
	else if (lo && hi && hi->zoom > lo->zoom)
		o = lo->offset + (hi->offset - lo->offset) * (zoom - lo->zoom) /
		    (hi->zoom - lo->zoom);
	else if (lo || hi)
		o = lo ? lo->offset : hi->offset;
	*pos = curve(zoom) + o;
	return p;
}

/*
 * The last few steps, judged by the full picture. Always up from below, for the
 * play of the gears. Returns 0 if there was a clear peak, 1 if all looks the same.
 */
static int stands_out;		/* the peak against the lowest value, in tenths */

static int climb(int down, int count)
{
	uint32_t v[POLISH_COUNT + 1], best = 0, low = UINT32_MAX, now = 0, before;
	int i, best_i = 0;

	focus_at(at - down, DETAIL_MS);
	for (i = 0; ; i++) {
		if (stop || cancelled || get_detail(&v[i]))
			return -1;
		if (verbose)
			printf(" %u", (unsigned)v[i]);
		if (v[i] < low)
			low = v[i];
		if (v[i] > best) {
			best = v[i];
			best_i = i;
		}
		/* There are little false peaks; the real one stands out. */
		if (i >= count || (i - best_i >= 2 && best_i && best / 2 > low &&
				   v[i] < best / 100 * 85))
			break;
		focus_settle(POLISH_STEP, DETAIL_MS);
	}
	if (verbose)
		printf(" : detail %u, %d back\n", (unsigned)best, i - best_i);
	stands_out = best / (low / 10 + 1);
	/* To just below it, then single steps: the peak is that narrow. */
	focus_at(at - (i - best_i + 1) * POLISH_STEP, DETAIL_MS);
	if (!best_i || best_i == i || best < low + low / 4) {
		focus(POLISH_STEP);
		return best < low + low / 4 ? 1 : -1;
	}
	for (i = 0, before = 0; i < 3 * POLISH_STEP; i++, before = now) {
		if (stop || cancelled || get_detail(&now))
			return -1;
		if (verbose)
			printf(" %u", (unsigned)now);
		if (now < before && before >= best / 100 * 85) {	/* one too far */
			focus_at(at - 1, SETTLE_MS);
			break;
		}
		if (now >= best)
			break;
		focus_settle(1, DETAIL_MS);
	}
	if (verbose)
		printf(" : done, at %d\n", at);
	return 0;
}

/* Straight to where it was sharp last time, and a short look around there. */
static int recall(uint32_t *result, int x, int y)
{
	int pos, edge;
	struct place *p = expect(x, y, lens.zoom, &pos);

	/* Learning anew does not take the old for granted. */
	if (!access(scan_path, F_OK))
		p = NULL;
	if (verbose)
		printf("recall %d%s", pos, p ? p->flat ? " flat\n" : " known" : "");
	focus_at(pos, p && p->flat ? SETTLE_MS : 0);
	if (p && p->flat)
		return get_fv(result) || *result < (uint32_t)p->fv / 2 ? -1 : 0;
	edge = climb(RECALL_DOWN, RECALL_COUNT);
	/* The best was the first or the last: once more, around that. */
	if (edge < 0 && !cancelled)
		edge = climb(RECALL_DOWN, RECALL_COUNT);
	if (edge || get_fv(result)) {
		if (!cancelled)
			focus_at(pos, 0);
		return -1;
	}
	/* A false peak looks clear as well, but the picture is not sharp there. */
	if (stands_out < (p ? 15 : 20) || *result <= CLEAR_PEAK ||
	    (p && *result < (uint32_t)p->fv / 2)) {
		focus_at(pos, 0);
		return -1;
	}
	offset = at - curve(lens.zoom);
	learn(x, y, *result, 0);
	return 0;
}

/* Back to the best place of a search, then the last steps; and remember that. */
static int found(int back, uint32_t best, uint32_t *result, int x, int y, int there)
{
	int flat;

	if (back_to(back, best, result))
		return -1;
	flat = climb(POLISH_DOWN, POLISH_COUNT);
	if (cancelled)
		return -1;
	offset = at - curve(lens.zoom);
	if (flat >= 0 && there)
		learn(x, y, *result, flat);
	return 0;
}

/* From the lower end up in coarse steps, around the best place in fine ones. */
static int autofocus(uint32_t *result, int x, int y, int there)
{
	uint32_t best;
	int back, len;

	find_end(FOCUS_TRAVEL);
	back = scan(COARSE, SETTLE_MS, FOCUS_TRAVEL / COARSE, 4, 70, &best, &len);
	if (back < 0)
		return -1;
	focus(-(back + 2) * COARSE);
	back = scan(FINE, SETTLE_MS, 4 * COARSE / FINE, 5, 70, &best, &len);
	if (back < 0)
		return -1;
	return found(back, best, result, x, y, there) || !*result ? -1 : 0;
}

/*
 * After a turn or a zoom the best place is usually near, so look there first:
 * that is faster and the picture stays usable. If the first place looked at is
 * the best, it is farther down.
 */
static int refocus(uint32_t *result)
{
	uint32_t best;
	int back, len, down = NEAR_STEPS, x = 0, y = 0, there = !head(&x, &y);

	/* The guess is right within ten steps or so. autofocus() goes all the way. */
	if (!known)
		find_end(at + 40);
	if (there && !recall(result, x, y))
		return 0;
	if (cancelled)
		return -1;
	if (!there)
		focus_at(curve(lens.zoom) + offset, 0);
	for (int look = 0; look < LOOKS; look++) {
		int end;

		focus(-down * NEAR);
		end = !at;
		back = scan(NEAR, SWEEP_MS, NEAR_COUNT, 3, 75, &best, &len);
		if (back < 0)
			return -1;
		if (back == len && !end) {
			down = len + 2 * NEAR_STEPS;
			continue;
		}
		if (back == 0 || best <= CLEAR_PEAK)
			break;
		/*
		 * On the move, and with the long exposures of the night, the
		 * values come out too low to go back to. Pass it once more
		 * and stop for each.
		 */
		focus(-(back * NEAR / FINE + SWEEP_LAG + 3) * FINE);
		end = !at;
		back = scan(FINE, SETTLE_MS, 4 * COARSE / FINE, 2, 85, &best, &len);
		if (back < 0)
			return -1;
		if ((back == len && !end) || found(back, best, result, x, y, there))
			break;
		return 0;
	}
	return cancelled ? -1 : autofocus(result, x, y, there);
}

static void set_zoom(int pos)
{
	FILE *f = fopen(zoom_path, "w");

	lens.zoom = pos;
	at = curve(pos) + LEAD;
	known = 0;
	if (f) {
		fprintf(f, "%d\n", pos);
		fclose(f);
	}
}

static int zoom_to(int pos)
{
	if (pos < 0)
		pos = 0;
	if (pos > lens.zoom_max)
		pos = lens.zoom_max;
	if (pos == lens.zoom)
		return 0;
	lens.arrived = 0;
	lens_send16(CMD_ZOOM_TO, pos);
	pump(MOVE_LIMIT_MS, &lens.arrived);
	if (!lens.arrived) {
		lens.zoom = -1;
		return -1;
	}
	set_zoom(pos);
	pump(200, NULL);
	return 0;
}

static int home(void)
{
	/* It may still be focusing after a restart of this program. */
	lens.done = 0;
	lens_send(CMD_FV_ABORT, NULL, 0);
	pump(DONE_LIMIT_MS, &lens.done);
	lens.arrived = lens.done = 0;
	lens_send(CMD_HOME, NULL, 0);
	pump(MOVE_LIMIT_MS, &lens.arrived);
	if (!lens.arrived)
		return -1;
	pump(DONE_LIMIT_MS, &lens.done);
	set_zoom(0);
	return 0;
}

/* Zooms evenly until it is stopped, a newer zoom or the end of the range. */
static int glide(int in)
{
	int pos;

	if (lens.zoom < 0 && home())
		return -1;
	pos = lens.zoom;
	lens.arrived = 0;
	while (!stop && !cancelled && !access(glide_path, F_OK)) {
		int n = in ? lens.zoom_max - pos : pos;

		if (n <= 0)
			break;
		if (n > GLIDE_STEP)
			n = GLIDE_STEP;
		lens_send16(in ? CMD_ZOOM_IN : CMD_ZOOM_OUT, n);
		pos += in ? n : -n;
		pump(GLIDE_MS, NULL);
	}
	if (pos == lens.zoom)
		return 0;
	set_zoom(pos);
	pump(MOVE_LIMIT_MS, &lens.arrived);
	pump(200, NULL);
	return lens.arrived ? 0 : -1;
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
			 "LENS=%s\nVERSION=0x%02x\nZOOM=%d\nZOOM_MAX=%d\nRATIO=%d.%d\nSHARPNESS=%u\n",
			 lens.answered ? "ok" : "silent", lens.version, lens.zoom,
			 lens.zoom_max, lens.ratio / 10, lens.ratio % 10, (unsigned)fv);
	} else if (!strcmp(req, "home")) {
		if (!home())
			strcpy(out, "ok\n");
	} else if (!strcmp(req, "af")) {
		int x = 0, y = 0, there = !head(&x, &y);

		if (!autofocus(&fv, x, y, there))
			snprintf(out, sizeof(out), "ok sharpness %u\n", (unsigned)fv);
		else if (cancelled)
			strcpy(out, "cancelled\n");
	} else if (!strcmp(req, "refocus")) {
		if (!refocus(&fv))
			snprintf(out, sizeof(out), "ok sharpness %u\n", (unsigned)fv);
		else if (cancelled)
			strcpy(out, "cancelled\n");
	} else if (sscanf(req, "follow %d", &v) == 1) {
		int ret = lens.zoom < 0 ? home() : 0;

		if (!ret)
			ret = zoom_to(v);
		if (!ret && !cancelled) {
			int x, y, pos = curve(lens.zoom) + offset;

			if (!head(&x, &y))
				expect(x, y, lens.zoom, &pos);
			focus_settle(pos - at, 0);
		}
		if (!ret)
			snprintf(out, sizeof(out), "ok zoom %d\n", lens.zoom);
	} else if (is_zoom(req)) {
		int ret;

		if (!strncmp(req, "glide", 5))
			ret = glide(!strcmp(req, "glide in"));
		else if (sscanf(req, "step %d", &v) == 1)
			ret = zoom_to(lens.zoom + v);
		else
			ret = sscanf(req, "zoom %d", &v) == 1 ? zoom_to(v) : -1;
		if (!ret && !cancelled && !refocus(&fv))
			snprintf(out, sizeof(out), "ok zoom %d sharpness %u\n",
				 lens.zoom, (unsigned)fv);
		else if (!ret && cancelled)
			strcpy(out, "cancelled\n");
	} else if (!strcmp(req, "save")) {
		if (!save_places())
			snprintf(out, sizeof(out), "ok %d places\n", nplaces);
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
	listener = ls;
	load_places();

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

		printf("homing %s\n", ret ? "failed" : "done");
		ret = refocus(&fv);
		printf("focus %s, sharpness %u\n", ret ? "failed" : "done", (unsigned)fv);
	}

	while (!stop) {
		char req[sizeof(queue[0].req)];
		int c = queue[0].fd;

		if (!queued) {
			pump(60000, &queued);
			continue;
		}
		strcpy(req, queue[0].req);
		memmove(queue, queue + 1, --queued * sizeof(queue[0]));
		/* A zoom that is waiting makes focusing for this one useless. */
		cancelled = 0;
		for (int i = 0; i < queued; i++)
			cancelled |= is_zoom(queue[i].req);
		answer(c, req);
		close(c);
	}
	unlink(sock_path);
	unlink(zoom_path);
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

	while ((c = getopt(argc, argv, "+dvt:r:s:f:")) != -1) {
		switch (c) {
		case 'd': daemon = 1; break;
		case 'v': verbose = 1; break;
		case 't': tty_path = optarg; break;
		case 'r': rvd_path = optarg; break;
		case 's': sock_path = optarg; break;
		case 'f': frame_path = optarg; break;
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
		fprintf(stderr, "usage: ubia-lens status | home | af | refocus | zoom POS |"
			" step STEPS | glide in|out | follow POS | focus STEPS | ircut 0|1 | cancel | save\n");
		return 2;
	}
	return client(argc - optind, argv + optind);
}
