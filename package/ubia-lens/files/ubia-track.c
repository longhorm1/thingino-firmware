/*
 * ubia-track: follows a person with the head and the zoom of UBIA (UBox)
 * cameras with a fixed and a moving lens.
 *
 * The person detector is the stock application's: libpersonDet_inf.so and
 * libvenus.so with the model person_det_2M.bin, which run on the neural network
 * unit of the T40. They are not part of this package; without them the program
 * says so and ends. They need memory of their own, nmem= on the kernel command
 * line, 5.5 MB at least.
 *
 * The fixed lens sees everything all the time, so it tells where to turn the
 * head first and again when the moving lens has lost the person. The moving
 * lens then keeps the person in the middle, and the zoom at a useful size.
 * When nobody has been seen for a minute the head goes home, also from where
 * somebody turned it by hand.
 *
 * Without the fixed lens (see S31raptor) the moving one has to find people by
 * itself. When it loses one it turns once the way that person went, zooms out,
 * and is home again within a quarter of a minute: it sees too little from there.
 *
 * The camera may hang from a ceiling or stand on a table. The detector only
 * knows people the right way up, so every now and then it gets the picture
 * turned round, and more often once that has shown somebody.
 *
 * It runs apart from the video daemon, so nothing here can stop the picture.
 *
 *   ubia-track [-n] [-v] [-l LIBDIR]     follow (-n: only say what it sees)
 *   ubia-track -w                        touch nothing, only note in
 *                                        /run/ubia-track.seen when (in seconds
 *                                        since boot) somebody was there last
 *   ubia-track -t FILE...                look at raw NV12 frames, 640x360
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define W 640
#define H 360
#define FRAME_SIZE (W * H * 3 / 2)
#define MOVING 1		/* raptor's channels of the two preview streams */
#define FIXED  3

#define NMEM_SIZE 0x580000	/* what the stock application gives it */

/* The head: 9 steps to a degree. */
#define STEPS_PER_RAD (9.0f * 57.29578f)
#define PAN_MAX  3200
#define TILT_MAX 1200
#define FOCAL    410.0f		/* of the moving lens at its widest, in pixels */

#define SCORE_NEW  0.60f	/* to start following */
#define SCORE_KEEP 0.50f
#define SEEN_FIRST 2		/* looks in a row that must show somebody */
#define WATCH_MS   220
#define GONE_MS    700		/* then ask the fixed lens */
#define CHASE_S    1.5f		/* without the fixed lens: how far after somebody */
#define WIDE_MS    1500		/* then zoom out */
#define LOST_MS    10000	/* then watch out for anybody again */
#define HOME_MS    60000	/* nobody for this long: go home */
#define HOME_ALONE_MS 15000	/* the same after losing one without the fixed lens */
#define HOLD_S     20		/* leave the head alone after a turn by hand */

#define OTHER_COST 220		/* that far off it must be somebody else */
#define OTHER_MS   1500		/* who gets followed after this long */
#define ZOOM_LOOKS 5		/* in a row that find the person too small */

#define STILL_MS   3000		/* somebody who sits: look for one who walks */
#define GLANCE_MS  900
#define PLACE_MS   10000	/* how long to remember where somebody was */

#define DEAD_X     60		/* pixels off the middle that do not matter */
#define DEAD_Y     50
#define TURN_S     0.35f	/* how long a turn should take */
#define SPEED_MIN  120
#define SPEED_MAX  900
#define LEAD_S     0.25f
#define FRAME_AGE  120		/* ms, of a frame that just came; measured */
#define PACE_S     0.45f	/* how slowly the pace of a person is learnt */
#define SIZE_GOOD  0.65f	/* height of a person in the picture */
#define SIZE_SMALL 0.50f
#define SIZE_BIG   0.85f
#define ZOOM_TOP   450
#define ZOOM_IN_MS 1200		/* between two zooms */
#define ZOOM_OUT_MS 500
#define FOCUS_MS   2000		/* standing still that long: focus properly */

static const char *lib_dir = "/usr/lib/ubia";
static const char *frame_path = "/run/ubia-track.yuv";
static const char *state_path = "/run/ubia-track.state";
static const char *hold_path = "/run/ubia-track.hold";

static const char *seen_path = "/run/ubia-track.seen";

static int verbose, dry, only_watch;
static volatile sig_atomic_t stop;

static long long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static void on_signal(int sig)
{
	(void)sig;
	stop = 1;
}

static void say(const char *fmt, ...)
{
	va_list a;

	va_start(a, fmt);
	if (verbose) {
		dprintf(2, "%lld ", now_ms() % 1000000);
		vdprintf(2, fmt, a);
		dprintf(2, "\n");
	} else {
		vsyslog(LOG_INFO, fmt, a);
	}
	va_end(a);
}

/* ---- what the library expects of the stock system ---- */

/*
 * /dev/nna_lock shares the unit and its memory among programs. There is only
 * this one here, so its three requests are answered on the spot.
 */
#define LOCK_ALLOC 0x6307
static int lock_fd = -1;
static uint32_t nmem_addr;

static int do_open(const char *path, int flags, int mode)
{
	if (!strcmp(path, "/dev/nna_lock"))
		return lock_fd = syscall(SYS_open, "/dev/null", O_RDWR, 0);
	return syscall(SYS_open, path, flags, mode);
}

int lib_open(const char *path, int flags, ...) __asm__("open");
int lib_open(const char *path, int flags, ...)
{
	va_list a;
	int mode;

	va_start(a, flags);
	mode = flags & O_CREAT ? va_arg(a, int) : 0;
	va_end(a);
	return do_open(path, flags, mode);
}

int ioctl(int fd, unsigned long req, ...)
{
	va_list a;
	void *arg;

	va_start(a, req);
	arg = va_arg(a, void *);
	va_end(a);
	if (fd >= 0 && fd == lock_fd) {
		if ((req & 0xffff) == LOCK_ALLOC)
			((uint32_t *)arg)[1] = nmem_addr;
		return 0;
	}
	return syscall(SYS_ioctl, fd, req, arg);
}

/* ---- detector ---- */

struct person {
	float x1, y1, x2, y2, score;
};

struct ivs {
	void *param;
	int param_size, pixfmt;
	int (*init)(struct ivs *);
	void (*exit)(struct ivs *);
	int (*prepare)(struct ivs *, void *frame);
	int (*process)(struct ivs *, void *frame);
	int (*result)(struct ivs *, void **result);
	int (*release)(struct ivs *, void *result);
	void *get_param, *set_param, *flush, *priv;
};

static struct ivs *net;
static int flip;	/* the picture is upside down */
static uint8_t *frame;

static int find_nmem(void)
{
	char buf[1024];
	unsigned mb, addr;
	int fd = open("/proc/cmdline", O_RDONLY);
	ssize_t n = fd < 0 ? 0 : read(fd, buf, sizeof(buf) - 1);
	const char *p;

	close(fd);
	buf[n > 0 ? n : 0] = 0;
	p = strstr(buf, "nmem=");
	if (!p || sscanf(p, "nmem=%uM@%x", &mb, &addr) != 2 || mb << 20 < NMEM_SIZE)
		return -1;
	nmem_addr = addr;
	return 0;
}

static int net_open(void)
{
	static int param[64];
	static char model[128];
	struct ivs *(*create)(void *);
	char path[128];
	void *h;

	if (find_nmem()) {
		say("no nmem= of 6 MB on the kernel command line");
		return -1;
	}
	snprintf(path, sizeof(path), "%s/libvenus.so", lib_dir);
	h = dlopen(path, RTLD_LAZY | RTLD_GLOBAL);
	if (h) {
		snprintf(path, sizeof(path), "%s/libpersonDet_inf.so", lib_dir);
		h = dlopen(path, RTLD_LAZY | RTLD_GLOBAL);
	}
	create = h ? (struct ivs *(*)(void *))dlsym(h, "PersonDetInterfaceInit") : NULL;
	if (!create) {
		say("no detector: %s", dlerror());
		return -1;
	}
	snprintf(model, sizeof(model), "%s/person_det_2M.bin", lib_dir);
	param[0] = 8;			/* the kind of input */
	param[1] = NMEM_SIZE;
	param[2] = 1;			/* the memory comes through the lock */
	param[3] = (int)(intptr_t)model;
	param[5] = 5;			/* sensitivity, 5 finds the most */
	param[6] = 3;			/* 640 pixels wide, for the farthest */
	param[57] = W;
	param[58] = H;
	net = create(param);
	if (!net || net->init(net)) {
		say("the detector does not start");
		return -1;
	}
	return posix_memalign((void **)&frame, 4096, W * (H + 8) * 3 / 2) ? -1 : 0;
}

/* Turns the frame by 180 degrees. */
static void turn_round(void)
{
	uint8_t *a = frame, *b = frame + W * H - 1;

	for (; a < b; a++, b--) {
		uint8_t t = *a;

		*a = *b;
		*b = t;
	}
	uint16_t *c = (uint16_t *)(frame + W * H), *d = (uint16_t *)(frame + FRAME_SIZE) - 1;

	for (; c < d; c++, d--) {
		uint16_t t = *c;

		*c = *d;
		*d = t;
	}
}

/* Looks at the frame. Returns the number of people. */
static int net_run(struct person *out, int max)
{
	int f[16] = { 0 }, n = 0;
	int64_t us = now_ms() * 1000;
	int *res = NULL;

	f[2] = W;
	f[3] = H;
	f[4] = 10;	/* NV12 */
	f[5] = FRAME_SIZE;
	f[7] = (int)(intptr_t)frame;
	memcpy(f + 10, &us, sizeof(us));
	if (flip)
		turn_round();
	if (net->prepare(net, f) < 0 || net->process(net, f) < 0 ||
	    net->result(net, (void **)&res) || !res)
		return -1;
	/* A count, and from byte 808 on 50 places of 44 bytes for people. */
	for (int i = 0; i < res[0] && i < 50 && n < max; i++) {
		const int *b = res + 202 + i * 11;
		float score;

		memcpy(&score, b + 10, sizeof(score));
		if (!(score >= SCORE_KEEP) || b[2] <= b[0] || b[3] <= b[1])
			continue;
		out[n++] = flip ? (struct person){ W - b[2], H - b[3], W - b[0], H - b[1], score } :
			(struct person){ b[0], b[1], b[2], b[3], score };
	}
	net->release(net, res);
	return n;
}

/* ---- the rest of the camera ---- */

static int unix_connect(const char *path, int timeout_ms)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	struct timeval tv = { timeout_ms / 1000, timeout_ms % 1000 * 1000 };
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);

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

static int load_frame(const char *path)
{
	int ret, fd = open(path, O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return -1;
	ret = read_full(fd, frame, FRAME_SIZE);
	close(fd);
	return ret;
}

/* The next frame of a preview stream. */
static int grab(int channel)
{
	uint8_t hdr[2];
	char buf[512];
	int ret = -1, n, fd = unix_connect("/run/rss/rvd.sock", 2000);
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
			ret = strstr(buf, "\"status\":\"ok\"") && strstr(buf, "\"width\":640") ?
				0 : -1;
		}
	}
	close(fd);
	if (!ret)
		ret = load_frame(frame_path);
	unlink(frame_path);
	return ret;
}

/* Runs a program; what it prints goes to out, if there is one. */
static int run(char *out, size_t size, char *const argv[])
{
	extern char **environ;
	posix_spawn_file_actions_t fa;
	int p[2] = { -1, -1 }, status = -1;
	size_t len = 0;
	ssize_t n;
	pid_t pid;

	if (out && pipe2(p, O_CLOEXEC))
		return -1;
	posix_spawn_file_actions_init(&fa);
	if (out)
		posix_spawn_file_actions_adddup2(&fa, p[1], 1);
	if (posix_spawnp(&pid, argv[0], &fa, NULL, argv, environ))
		pid = -1;
	posix_spawn_file_actions_destroy(&fa);
	if (out) {
		close(p[1]);
		while (pid > 0 && len + 1 < size && (n = read(p[0], out + len, size - 1 - len)) > 0)
			len += n;
		out[len] = 0;
		close(p[0]);
	}
	if (pid > 0)
		while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
			;
	return status;
}

static struct {
	float pan, tilt;
	int busy;
	float to_pan, to_tilt;	/* where it was sent */
	long long sent;
} head;

static struct {
	long long t;
	float pan, tilt;
} trail[16];			/* where the head was lately */
static unsigned trail_n;

/* Where the head was at that time. */
static void head_at(long long t, float *pan, float *tilt)
{
	*pan = head.pan;
	*tilt = head.tilt;
	for (unsigned i = trail_n; i > 1 && i + 14 > trail_n; i--) {
		int b = (i - 1) % 16, a = (i - 2) % 16;
		float k;

		if (trail[b].t <= t)
			return;
		*pan = trail[a].pan;
		*tilt = trail[a].tilt;
		if (trail[a].t > t)
			continue;
		k = (float)(t - trail[a].t) / (trail[b].t - trail[a].t);
		*pan += k * (trail[b].pan - trail[a].pan);
		*tilt += k * (trail[b].tilt - trail[a].tilt);
		return;
	}
}

static int head_read(void)
{
	char out[160], *argv[] = { "motors", "-j", NULL }, *s;
	int busy, x, y;

	if (run(out, sizeof(out), argv) || !(s = strstr(out, "{\"status\"")) ||
	    sscanf(s, "{\"status\":\"%d\",\"xpos\":\"%d\",\"ypos\":\"%d\"", &busy, &x, &y) != 3)
		return -1;
	/* It takes the driver a moment to say so. */
	head.busy = busy || now_ms() - head.sent < 120;
	head.pan = x;
	head.tilt = y;
	trail[trail_n % 16].t = now_ms();
	trail[trail_n % 16].pan = x;
	trail[trail_n++ % 16].tilt = y;
	return 0;
}

static float clamp(float v, float lo, float hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

/* The driver queues moves, so a new one has to wait until the old one is off. */
static void head_stop(void)
{
	char *argv[] = { "motors", "-d", "s", NULL };

	if (dry)
		return;
	for (int i = 0; i < 6 && head.busy; i++) {
		run(NULL, 0, argv);
		usleep(30000);
		head.sent = 0;
		if (head_read())
			return;
	}
}

static void head_turn(float pan, float tilt)
{
	char x[16], y[16], s[16];
	char *argv[] = { "motors", "-d", "h", "-s", s, "-x", x, "-y", y, NULL };
	float way;

	if (head_read())
		return;
	if (head.busy)
		head_stop();
	pan = clamp(pan, 1, PAN_MAX);
	tilt = clamp(tilt, 1, TILT_MAX);
	way = fmaxf(fabsf(pan - head.pan), fabsf(tilt - head.tilt));
	snprintf(x, sizeof(x), "%d", (int)lrintf(pan));
	snprintf(y, sizeof(y), "%d", (int)lrintf(tilt));
	snprintf(s, sizeof(s), "%d", (int)clamp(way / TURN_S, SPEED_MIN, SPEED_MAX));
	head.to_pan = pan;
	head.to_tilt = tilt;
	say("turn %d,%d -> %s,%s speed %s", (int)head.pan, (int)head.tilt, x, y, s);
	if (!dry)
		run(NULL, 0, argv);
	head.busy = 1;
	head.sent = now_ms();
}

/* How much the lens magnifies at a zoom position, measured. */
static const struct {
	int pos;
	float ratio;
} zooms[] = { { 0, 1.0f }, { 100, 1.2f }, { 200, 1.5f }, { 300, 1.87f },
	      { 400, 2.45f }, { 550, 3.5f }, { 761, 5.5f } };
#define ZOOMS (int)(sizeof(zooms) / sizeof(zooms[0]))

static float ratio_at(int pos)
{
	int i = 1;

	while (i < ZOOMS - 1 && pos > zooms[i].pos)
		i++;
	return zooms[i - 1].ratio + (zooms[i].ratio - zooms[i - 1].ratio) *
		(pos - zooms[i - 1].pos) / (zooms[i].pos - zooms[i - 1].pos);
}

static int pos_for(float ratio)
{
	int i = 1;

	if (ratio <= 1)
		return 0;
	while (i < ZOOMS - 1 && ratio > zooms[i].ratio)
		i++;
	return clamp(zooms[i - 1].pos + (zooms[i].pos - zooms[i - 1].pos) *
		     (ratio - zooms[i - 1].ratio) / (zooms[i].ratio - zooms[i - 1].ratio),
		     0, ZOOM_TOP);
}

static struct {
	int pos, to;
	int fd;			/* open while the lens is at work */
	int blurred;		/* zoomed and not focused properly since */
	long long since;
} lens = { .fd = -1 };

static void lens_update(void)
{
	char buf[64];
	int fd;

	if (lens.fd >= 0) {
		struct pollfd p = { .fd = lens.fd, .events = POLLIN };

		if (poll(&p, 1, 0) > 0 || now_ms() - lens.since > 20000) {
			close(lens.fd);
			lens.fd = -1;
		}
	}
	fd = open("/run/ubia-lens.zoom", O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		ssize_t n = read(fd, buf, sizeof(buf) - 1);

		close(fd);
		if (n > 0) {
			buf[n] = 0;
			lens.pos = atoi(buf);
		}
	}
	if (lens.fd < 0)
		lens.to = lens.pos;
}

/* The lens answers when it is done; a newer request ends an older one. */
static void lens_ask(const char *req)
{
	if (lens.fd >= 0)
		close(lens.fd);
	lens.since = now_ms();
	say("lens: %s", req);
	lens.fd = dry ? -1 : unix_connect("/run/ubia-lens.sock", 1000);
	if (lens.fd >= 0 && write(lens.fd, req, strlen(req)) < 0) {
		close(lens.fd);
		lens.fd = -1;
	}
}

static void lens_zoom(int pos)
{
	char req[32];

	snprintf(req, sizeof(req), "follow %d", pos);
	lens_ask(req);
	lens.to = pos;
	lens.blurred = 1;
}

static void go_home(void)
{
	char *argv[] = { "ubia-ptz", "home", NULL };

	say("home");
	if (!dry)
		run(NULL, 0, argv);
}

static long long nobody;	/* since when there is nobody, or the hand let go */
static int lost;			/* somebody went out of sight */
static int away = 1;		/* not at home, as far as is known here */

/*
 * S31raptor had to do without the fixed lens. rvd answers for its channel all
 * the same, with the picture of the moving one, which would mislead the head.
 */
static int one_lens(void)
{
	return !access("/run/raptor-one-lens.conf", F_OK);
}

/* Goes home from wherever the head is, when there was nobody for a while. */
static void home_if_nobody(void)
{
	static float pan = -1, tilt;	/* home, once the head has got there */
	long long t = now_ms();

	if (t - nobody < (lost && one_lens() ? HOME_ALONE_MS : HOME_MS) || head_read() || head.busy)
		return;
	nobody = t;
	if (away || (pan >= 0 && hypotf(head.pan - pan, head.tilt - tilt) > 5)) {
		go_home();
		away = lost = 0;
		pan = -1;
	} else if (pan < 0) {
		pan = head.pan;
		tilt = head.tilt;
	}
}

/* watch or follow, for the panel */
/* For ubia-eco, which lets the camera sleep when nobody is there. */
static void note_seen(void)
{
	static long long last;
	long long t = now_ms();
	char tmp[64];
	FILE *f;

	if (last && t - last < 2000)
		return;
	last = t;
	snprintf(tmp, sizeof(tmp), "%s.new", seen_path);
	f = fopen(tmp, "w");
	if (!f)
		return;
	fprintf(f, "%lld\n", t / 1000);
	if (!fclose(f))
		rename(tmp, seen_path);
}

static void set_state(const char *s)
{
	FILE *f = fopen(state_path, "w");

	if (f) {
		fprintf(f, "%s\n", s);
		fclose(f);
	}
}

/* Somebody turned the head or zoomed a moment ago. */
static int held(void)
{
	struct stat st;
	time_t t = time(NULL);

	/* the clock may be set after the start */
	if (stat(hold_path, &st) || t - st.st_mtime >= HOLD_S || st.st_mtime > t + 1)
		return 0;
	nobody = now_ms() - (t - st.st_mtime) * 1000LL;
	away = 1;
	lost = 0;
	return 1;
}

/* ---- where things are ---- */

struct aim {
	float pan, tilt;
};

/*
 * Head position that brings a point of the fixed lens's picture to the middle
 * of the moving one. Fitted to features seen by both lenses in 21 positions;
 * the error is half a degree for pan and one for tilt.
 */
static struct aim from_fixed(float x, float y)
{
	static const float pan[6] = { 1627.3f, 3.2f, 29.4f, 631.9f, 65.0f, 13.5f };
	static const float tilt[6] = { 952.6f, -324.4f, 51.4f, -3.8f, 32.7f, 32.5f };
	float a = (x - W / 2) / (W / 2), b = (y - H / 2) / (H / 2);
	float v[6] = { 1, b, b * b, a, a * b, a * a };
	struct aim r = { 0, 0 };

	for (int i = 0; i < 6; i++) {
		r.pan += pan[i] * v[i];
		r.tilt += tilt[i] * v[i];
	}
	return r;
}

/* The same for a point of the moving lens's picture, taken at a position. */
#define LEVEL 1000.0f		/* tilt where the lens looks straight ahead */
static struct aim from_moving(float x, float y, struct aim at, float ratio)
{
	float u = (x - W / 2) / (FOCAL * ratio), v = -(y - H / 2) / (FOCAL * ratio);
	float e = (at.tilt - LEVEL) / STEPS_PER_RAD;
	float up = v * cosf(e) + sinf(e), ahead = cosf(e) - v * sinf(e);

	return (struct aim){ at.pan + atan2f(u, ahead) * STEPS_PER_RAD,
			     LEVEL + atan2f(up, hypotf(u, ahead)) * STEPS_PER_RAD };
}

/* Where to look at a person: a little nearer to the head than to the feet. */
static float aim_y(const struct person *p)
{
	return p->y1 + (flip ? 0.55f : 0.45f) * (p->y2 - p->y1);
}

static float aim_x(const struct person *p)
{
	return (p->x1 + p->x2) / 2;
}

static int biggest(const struct person *p, int n, float score)
{
	int best = -1;
	float top = 0;

	for (int i = 0; i < n; i++) {
		float size = (p[i].x2 - p[i].x1) * (p[i].y2 - p[i].y1);

		if (p[i].score >= score && size > top) {
			top = size;
			best = i;
		}
	}
	return best;
}

/* ---- following ---- */

static struct {
	struct aim at;		/* where the person is, and how fast it goes */
	float v_pan, v_tilt;
	long long seen;		/* by the moving lens, 0: not yet */
	long long any;		/* by either lens */
	long long zoomed, still;
	float size;		/* height at no zoom, in pixels */
	int small;		/* looks */
	int chased;		/* turned the way the person went */
	struct aim guess;	/* of the fixed lens; counts when it says so twice */
	long long guessed;
	long long glanced, only;	/* until then nobody else will do */
	int walks;		/* glances in a row that saw another one walk */
} who;

static int look(int channel, struct person *p, int max)
{
	long long t0 = now_ms(), t1;
	int n = (channel == FIXED && one_lens()) || grab(channel) ? -1 : 0;

	t1 = now_ms();
	if (!n)
		n = net_run(p, max);
	if (verbose > 2)
		say("  look %d: %lld ms for the frame, %lld ms for the network", channel,
		    t1 - t0, now_ms() - t1);
	if (verbose > 1)
		for (int i = 0; i < n; i++)
			say("  %s: %.0f,%.0f-%.0f,%.0f %.2f", channel == FIXED ? "fixed" : "moving",
			    p[i].x1, p[i].y1, p[i].x2, p[i].y2, p[i].score);
	return n;
}

/* Where the fixed lens saw people, to tell who walks from who sits. */
static struct {
	float x, y;
	long long t;
} place[64];
static unsigned places;

static int sits(const struct person *p, long long t)
{
	float x = aim_x(p), y = aim_y(p), near = fmaxf(12, 0.15f * (p->y2 - p->y1));

	for (unsigned i = 0; i < 64 && i < places; i++)
		if (t - place[i].t > 700 && t - place[i].t < PLACE_MS &&
		    hypotf(place[i].x - x, place[i].y - y) < near)
			return 1;
	return 0;
}

/* The fixed lens: whom to follow, somebody who walks before who sits. */
static int look_wide(struct person *p, int max, int *walks, int other)
{
	int n = look(FIXED, p, max), best = -1;
	long long t = now_ms();
	float top = 0;

	*walks = 0;
	for (int i = 0; i < n; i++) {
		float size = (p[i].x2 - p[i].x1) * (p[i].y2 - p[i].y1);
		struct aim a = from_fixed(aim_x(&p[i]), aim_y(&p[i]));
		int w = !sits(&p[i], t);

		if (p[i].score < SCORE_KEEP ||
		    (other && hypotf(a.pan - who.at.pan, a.tilt - who.at.tilt) < 250))
			continue;
		if (w)
			size *= 20;
		if (size > top) {
			top = size;
			best = i;
			*walks = w;
		}
	}
	for (int i = 0; i < n; i++, places++) {
		place[places % 64].x = aim_x(&p[i]);
		place[places % 64].y = aim_y(&p[i]);
		place[places % 64].t = t;
	}
	return best;
}

/* While the one in view sits: has somebody else come who walks? */
static void glance(void)
{
	struct person p[16];
	int walks, f = look_wide(p, 16, &walks, 1);

	who.glanced = now_ms();
	who.walks = f >= 0 && walks && p[f].score >= SCORE_NEW ? who.walks + 1 : 0;
	if (who.walks < 2)
		return;
	who.at = from_fixed(aim_x(&p[f]), aim_y(&p[f]));
	who.v_pan = who.v_tilt = who.size = 0;
	who.seen = who.still = 0;
	who.walks = who.small = 0;
	who.any = who.glanced;
	who.only = who.glanced + 2500;
	say("somebody else walks at %.0f,%.0f", who.at.pan, who.at.tilt);
	if (lens.to > 0)
		lens_zoom(0);
	head_turn(who.at.pan, who.at.tilt);
}

static void follow_zoom(const struct person *p, float ratio, float off, long long t)
{
	float size = (p->y2 - p->y1) / H, want = ratio * SIZE_GOOD / size;
	int cut = p->y1 < 4 && p->y2 > H - 5;
	int pos;

	who.small = size <= SIZE_SMALL && p->score >= SCORE_NEW ? who.small + 1 : 0;
	if (lens.fd >= 0 && lens.to != lens.pos)
		return;
	if (cut)
		want = ratio * 0.6f;
	else if (size > SIZE_SMALL && size < SIZE_BIG)
		return;
	pos = pos_for(want);
	if (abs(pos - lens.pos) < 30)
		return;
	if (pos > lens.pos ? who.small < ZOOM_LOOKS || off > 0.45f || t - who.zoomed < ZOOM_IN_MS :
			     t - who.zoomed < ZOOM_OUT_MS)
		return;
	who.zoomed = t;
	lens_zoom(pos);
}

/* One look and what comes of it. Returns 0 when the person is gone. */
static int follow(void)
{
	struct person p[16];
	struct aim at, a[16], to;
	long long t0, t;
	float ratio, dt, px, dx, dy, lead, dead_x, dead_y, best = 1e9f;
	int n, pick = -1;

	lens_update();
	if (head_read())
		return 1;
	n = grab(MOVING) ? -1 : 0;
	t = now_ms();
	t0 = t - FRAME_AGE;
	head_read();
	head_at(t0, &at.pan, &at.tilt);
	if (!n)
		n = net_run(p, 16);
	/* On the way between two zooms take the longer: that turns too little. */
	ratio = ratio_at(lens.to > lens.pos ? lens.to : lens.pos);
	px = STEPS_PER_RAD / (FOCAL * ratio);

	dt = (t0 - who.seen) / 1000.0f;
	for (int i = 0; i < n; i++) {
		float d, h = (p[i].y2 - p[i].y1) / ratio;

		a[i] = from_moving(aim_x(&p[i]), aim_y(&p[i]), at, ratio);
		d = who.seen && dt < 2 ?
			hypotf(a[i].pan - who.at.pan - who.v_pan * dt,
			       a[i].tilt - who.at.tilt - who.v_tilt * dt) :
			hypotf(a[i].pan - who.at.pan, a[i].tilt - who.at.tilt);
		/* With two people in view stay with the one it is about. */
		d /= px * ratio;
		if (who.size > 0)
			d += 150 * fabsf(logf(h / who.size));
		if (who.size > 0 && d > OTHER_COST && t0 - who.seen < OTHER_MS)
			continue;
		if (t0 < who.only && d > OTHER_COST)
			continue;
		if (d < best) {
			best = d;
			pick = i;
		}
	}
	if (verbose > 1)
		for (int i = 0; i < n; i++)
			say("  moving: %.0f,%.0f-%.0f,%.0f %.2f", p[i].x1, p[i].y1, p[i].x2,
			    p[i].y2, p[i].score);

	if (pick < 0) {
		int f, walks;

		if (t - who.seen < GONE_MS && who.seen)
			return 1;
		f = look_wide(p, 16, &walks, 0);
		t = now_ms();
		if (f >= 0) {
			to = from_fixed(aim_x(&p[f]), aim_y(&p[f]));
			int sure = t - who.guessed < 2000 &&
				   hypotf(to.pan - who.guess.pan, to.tilt - who.guess.tilt) < 150;

			who.guess = to;
			who.guessed = t;
			if (!sure)
				return t - who.any < LOST_MS;
			who.any = t;
			note_seen();
			who.at = to;
			who.v_pan = who.v_tilt = 0;
			if (lens.to > 0)
				lens_zoom(0);
			if (hypotf(to.pan - (head.busy ? head.to_pan : head.pan),
				   to.tilt - (head.busy ? head.to_tilt : head.tilt)) > 60)
				head_turn(to.pan, to.tilt);
			return 1;
		}
		if (!who.chased && who.seen && one_lens()) {
			who.chased = 1;
			if (fabsf(who.v_pan) > 40 || fabsf(who.v_tilt) > 40)
				head_turn(who.at.pan + who.v_pan * CHASE_S,
					  who.at.tilt + who.v_tilt * CHASE_S);
		}
		if (t - who.any > WIDE_MS && lens.to > 0)
			lens_zoom(0);
		return t - who.any < LOST_MS;
	}

	if (who.seen && dt > 0.05f && dt < 1) {
		float k = dt / (dt + PACE_S);

		who.v_pan += k * (clamp((a[pick].pan - who.at.pan) / dt, -500, 500) - who.v_pan);
		who.v_tilt += k * (clamp((a[pick].tilt - who.at.tilt) / dt, -300, 300) - who.v_tilt);
	} else {
		who.v_pan = who.v_tilt = 0;
	}
	who.at = a[pick];
	who.size = (p[pick].y2 - p[pick].y1) / ratio;
	who.seen = who.any = t0;
	who.chased = 0;
	note_seen();

	/* Lead somebody who walks, but not the noise of somebody who stands. */
	to = who.at;
	lead = LEAD_S + (now_ms() - t0) / 1000.0f;
	if (fabsf(who.v_pan) > 40)
		to.pan += who.v_pan * lead;
	if (fabsf(who.v_tilt) > 40)
		to.tilt += who.v_tilt * lead;
	dx = fabsf(to.pan - (head.busy ? head.to_pan : head.pan)) / px;
	dy = fabsf(to.tilt - (head.busy ? head.to_tilt : head.tilt)) / px;
	/* Somebody close fills the picture: there is no middle to be exact about. */
	dead_x = fmaxf(DEAD_X, 0.22f * (p[pick].x2 - p[pick].x1)) * (head.busy ? 1.6f : 1);
	dead_y = fmaxf(DEAD_Y, 0.2f * (p[pick].y2 - p[pick].y1)) * (head.busy ? 1.6f : 1);
	if (dx > dead_x || dy > dead_y) {
		head_turn(to.pan, to.tilt);
		who.still = 0;
	} else if (!head.busy && !who.still) {
		who.still = t;
	}
	follow_zoom(&p[pick], ratio, hypotf(dx / (W / 2), dy / (H / 2)), t);
	if (lens.blurred && lens.fd < 0 && who.still && t - who.still > FOCUS_MS &&
	    t - who.zoomed > FOCUS_MS) {
		lens.blurred = 0;
		lens_ask("refocus");
	}
	if (who.still && t - who.still > STILL_MS && t - who.glanced > GLANCE_MS)
		glance();
	return 1;
}

static void watch(void)
{
	static int turn, hits, usual;
	struct person p[16];
	int channel = turn++ & 1 || one_lens() ? MOVING : FIXED, n, i;
	long long t = now_ms(), left;

	/* Two looks of six are for the other way up, unless there was somebody. */
	if (!hits)
		flip = turn % 6 >= 4 ? !usual : usual;
	n = look(channel, p, 16);
	i = n > 0 ? biggest(p, n, SCORE_NEW) : -1;
	if (i >= 0)
		hits += 2;
	else if (hits > 0)
		hits--;
	if (i >= 0 && hits >= 2 * SEEN_FIRST - 1)
		note_seen();
	if (only_watch) {
		if (i >= 0)
			usual = flip;
		left = 2 * WATCH_MS - (now_ms() - t);
		if (left > 0)
			usleep(left * 1000);
		return;
	}
	if (i >= 0 && hits >= 2 * SEEN_FIRST - 1 && !head_read()) {
		struct aim at = { head.pan, head.tilt };

		lens_update();
		hits = 0;
		usual = flip;
		memset(&who, 0, sizeof(who));
		who.any = now_ms();
		who.at = channel == FIXED ? from_fixed(aim_x(&p[i]), aim_y(&p[i])) :
			from_moving(aim_x(&p[i]), aim_y(&p[i]), at, ratio_at(lens.pos));
		say("somebody at %.0f,%.0f (%s lens, %.2f%s)", who.at.pan, who.at.tilt,
		    channel == FIXED ? "fixed" : "moving", p[i].score, flip ? ", upside down" : "");
		set_state("follow");
		if (channel == FIXED)
			head_turn(who.at.pan, who.at.tilt);
		while (!stop && !held() && follow())
			;
		away = 1;
		if (!held()) {
			nobody = who.any;
			lost = 1;
		}
		set_state("watch");
		say("watching");
		return;
	}
	home_if_nobody();
	left = WATCH_MS - (now_ms() - t);
	if (left > 0)
		usleep(left * 1000);
}

int main(int argc, char **argv)
{
	int c, test = 0;

	while ((c = getopt(argc, argv, "nvtwl:")) != -1) {
		switch (c) {
		case 'n': dry = 1; break;
		case 'v': verbose++; break;
		case 'w': only_watch = dry = 1; break;
		case 't': test = 1; break;
		case 'l': lib_dir = optarg; break;
		default: return 2;
		}
	}
	/*
	 * libstdc++, which the libraries need, may only be next to them. The
	 * loader reads this variable at the start and at no other time.
	 */
	if (!getenv("LD_LIBRARY_PATH") && !setenv("LD_LIBRARY_PATH", lib_dir, 1))
		execv("/proc/self/exe", argv);
	unsetenv("LD_LIBRARY_PATH");
	prctl(PR_SET_NAME, "ubia-track");	/* and not "exe" */
	openlog("ubia-track", 0, LOG_DAEMON);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	setenv("UBIA_TRACK", "1", 1);	/* tells ubia-ptz that it is not somebody else */
	/* The library talks a lot. */
	if (!freopen("/dev/null", "w", stdout) || net_open())
		return 1;
	if (test) {
		for (int i = 2 * optind; i < 2 * argc; i++) {
			struct person p[16];
			long long t = now_ms();
			int n;

			flip = i & 1;
			n = load_frame(argv[i / 2]) ? -1 : net_run(p, 16);
			dprintf(2, "%s%s: %d (%lld ms)\n", argv[i / 2], flip ? " turned" : "", n,
				now_ms() - t);
			for (int k = 0; k < n; k++)
				dprintf(2, "  %.0f,%.0f-%.0f,%.0f %.2f\n", p[k].x1, p[k].y1,
					p[k].x2, p[k].y2, p[k].score);
		}
		net->exit(net);
		return 0;
	}
	if (!only_watch)
		set_state("watch");
	say(only_watch ? "looking out for people" : "watching");
	nobody = now_ms();
	while (!stop) {
		if (held())
			usleep(500000);
		else
			watch();
	}
	if (!only_watch)
		unlink(state_path);
	net->exit(net);
	return 0;
}
