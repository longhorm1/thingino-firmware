/*
 * ubia-recordings: what is on the card, for the recordings page. A CGI program
 * behind x/recordings.cgi, which checks the login.
 *
 *   ?days                           ["2026-12-28", ...]
 *   ?day=2026-12-28                 [["22/22-08-19.mp4", bytes, finished], ...]
 *   ?file=2026-12-28/22/22-08-19.mp4   the file, whole or the range asked for
 *
 * The names are those rmr gives: DAY/HOUR/HOUR-MIN-SEC.mp4, with _R before the
 * dot for the second lens.
 *
 * rmr writes fragments and no index, so a player would have to fetch the whole
 * file to learn how long it is and where to jump to. Files are sent with an
 * index (sidx) put in between the header and the first fragment.
 */
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define BASE "/mnt/mmcblk0p1/raptor"
#define OPEN_FOR 8	/* seconds: a file written to more recently is not finished */

/* In a pattern 0 stands for a digit, everything else for itself. */
static int matches(const char *s, const char *pattern)
{
	for (; *pattern; s++, pattern++)
		if (*pattern == '0' ? *s < '0' || *s > '9' : *s != *pattern)
			return 0;
	return !*s;
}

static int is_day(const char *s)
{
	return matches(s, "0000-00-00");
}

static int is_file(const char *s)
{
	return matches(s, "00-00-00.mp4") || matches(s, "00-00-00_R.mp4");
}

static int fail(const char *status)
{
	printf("Status: %s\r\nContent-Type: text/plain\r\n\r\n%s\n", status, status);
	return 0;
}

static void json(void)
{
	printf("Content-Type: application/json\r\nCache-Control: no-store\r\n\r\n[");
}

static int list_days(void)
{
	struct dirent **e;
	const char *comma = "";
	int n = scandir(BASE, &e, NULL, alphasort);

	json();
	for (int i = 0; i < n; i++)
		if (is_day(e[i]->d_name)) {
			printf("%s\"%s\"", comma, e[i]->d_name);
			comma = ",";
		}
	puts("]");
	return 0;
}

static int list_day(const char *day)
{
	char path[128];
	const char *comma = "";
	time_t now = time(NULL);

	json();
	for (int hour = 0; hour < 24; hour++) {
		struct dirent **e;
		int n;

		snprintf(path, sizeof(path), BASE "/%s/%02d", day, hour);
		n = scandir(path, &e, NULL, alphasort);
		for (int i = 0; i < n; i++) {
			struct stat st;

			if (is_file(e[i]->d_name)) {
				snprintf(path, sizeof(path), BASE "/%s/%02d/%.20s", day, hour,
					e[i]->d_name);
				if (!stat(path, &st)) {
					printf("%s[\"%02d/%s\",%lld,%d]", comma, hour,
						e[i]->d_name, (long long)st.st_size,
						now - st.st_mtime > OPEN_FOR);
					comma = ",";
				}
			}
			free(e[i]);
		}
		if (n >= 0)
			free(e);
	}
	puts("]");
	return 0;
}

#define MAX_REFS 2048
#define SIDX_HEAD 40
#define CACHE "/tmp/ubia-recordings.index"

static struct index {
	char name[40];
	int64_t file_size;
	int64_t head;		/* ftyp and moov, the index goes here */
	int64_t end;		/* of the last whole fragment */
	uint32_t len;
	uint8_t sidx[SIDX_HEAD + 12 * MAX_REFS];
} idx;

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static uint8_t *put32(uint8_t *p, uint32_t v)
{
	p[0] = v >> 24;
	p[1] = v >> 16;
	p[2] = v >> 8;
	p[3] = v;
	return p + 4;
}

/* The box called name within len bytes at p, its contents in *size. */
static const uint8_t *box(const uint8_t *p, uint32_t len, const char *name, uint32_t *size)
{
	while (len >= 8) {
		uint32_t s = get32(p);

		if (s < 8 || s > len)
			return NULL;
		if (!memcmp(p + 4, name, 4)) {
			*size = s - 8;
			return p + 8;
		}
		p += s;
		len -= s;
	}
	return NULL;
}

/* One reference per group of pictures: a player can only start at a key frame. */
static int make_index(int fd)
{
	static uint8_t moof[65536];
	uint8_t h[8], *ref = idx.sidx + SIDX_HEAD;
	int64_t pos = 0, start = 0;
	int64_t since = 0, until = 0;	/* time of the group: from its start, to its end */
	int refs = 0;

	idx.head = 0;
	idx.end = 0;
	while (pread(fd, h, 8, pos) == 8) {
		const uint8_t *traf, *run, *when;
		uint32_t size = get32(h), n, len, count;
		int64_t next, now;

		if (size < 8)
			break;
		if (memcmp(h + 4, "moof", 4)) {
			if (idx.head)
				break;
			pos += size;
			continue;
		}
		if (!idx.head)
			idx.head = start = pos;
		if (size > sizeof(moof) || pread(fd, moof, size, pos) != (ssize_t)size ||
		    pread(fd, h, 8, pos + size) != 8 || memcmp(h + 4, "mdat", 4))
			break;
		next = pos + size + get32(h);
		if (next > idx.file_size)
			break;

		/* Video comes first, but now and then there is only sound. */
		traf = box(moof + 8, size - 8, "traf", &len);
		run = traf ? box(traf, len, "trun", &n) : NULL;
		if (!run || n < 4)
			return -1;
		if ((get32(run) & 0xffffff) == 0x301) {
			idx.end = pos = next;
			continue;
		}
		if ((get32(run) & 0xffffff) != 0xf01 || n < 28)
			return -1;
		count = get32(run + 4);
		if (count > (n - 12) / 16)
			return -1;
		when = box(traf, len, "tfdt", &len);
		if (!when || len < 12 || when[0] != 1)
			return -1;
		now = (int64_t)get32(when + 4) << 32 | get32(when + 8);

		/* Frames may be missing, so go by the times, not by what adds up. */
		if (!(get32(run + 20) & 0x10000) && until) {
			if (refs == MAX_REFS - 1)
				return -1;
			ref = put32(put32(put32(ref, pos - start), now - since), 0x90000000);
			refs++;
			start = pos;
			since = now;
		}
		until = now;
		for (uint32_t i = 0; i < count; i++)
			until += get32(run + 12 + 16 * i);
		idx.end = pos = next;
	}
	if (idx.end <= start || until <= since)
		return -1;
	ref = put32(put32(put32(ref, idx.end - start), until - since), 0x90000000);
	refs++;

	idx.len = ref - idx.sidx;
	ref = put32(idx.sidx, idx.len);
	memcpy(ref, "sidx", 4);
	ref = put32(ref + 4, 1u << 24);
	ref = put32(put32(ref, 1), 90000);	/* rmr's clock */
	ref = put32(put32(ref, 0), 0);
	ref = put32(put32(ref, 0), 0);
	/* 16 bits reserved, 16 bits of count */
	idx.sidx[SIDX_HEAD - 2] = refs >> 8;
	idx.sidx[SIDX_HEAD - 1] = refs;
	return 0;
}

/* A player asks for many ranges of one file, so keep the last index. */
static void find_index(int fd, const char *name, int64_t size)
{
	char tmp[64];
	int c = open(CACHE, O_RDONLY | O_NOFOLLOW);

	if (c >= 0) {
		ssize_t n = read(c, &idx, sizeof(idx));

		close(c);
		if (n == sizeof(idx) && !strncmp(idx.name, name, sizeof(idx.name)) &&
		    idx.file_size == size)
			return;
	}
	memset(&idx, 0, sizeof(idx));
	snprintf(idx.name, sizeof(idx.name), "%s", name);
	idx.file_size = size;
	if (make_index(fd)) {
		idx.head = idx.end = size;
		idx.len = 0;
	}
	snprintf(tmp, sizeof(tmp), CACHE ".%d", (int)getpid());
	c = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
	if (c < 0)
		return;
	if (write(c, &idx, sizeof(idx)) != sizeof(idx) || rename(tmp, CACHE))
		unlink(tmp);
	close(c);
}

static int put(const void *p, size_t n)
{
	const char *b = p;

	while (n) {
		ssize_t w = write(STDOUT_FILENO, b, n);

		if (w <= 0)
			return -1;
		b += w;
		n -= w;
	}
	return 0;
}

/* What lies in [from, to) of the file, which starts at base of what is sent. */
static int put_part(int fd, int64_t from, int64_t to, int64_t base)
{
	static char buf[65536];

	for (from -= base, to -= base; from < to;) {
		ssize_t n = pread(fd, buf, to - from < (int64_t)sizeof(buf) ?
			(size_t)(to - from) : sizeof(buf), from);

		if (n <= 0 || put(buf, n))
			return -1;
		from += n;
	}
	return 0;
}

static int64_t min64(int64_t a, int64_t b)
{
	return a < b ? a : b;
}

static int64_t max64(int64_t a, int64_t b)
{
	return a > b ? a : b;
}

static int send_file(const char *name)
{
	const char *range = getenv("HTTP_RANGE");
	char path[128];
	int64_t from = 0, to, size, a, b;
	struct stat st;
	int fd, partial = 0;

	snprintf(path, sizeof(path), BASE "/%s", name);
	fd = open(path, O_RDONLY | O_NOFOLLOW);
	if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode))
		return fail("404 Not Found");
	find_index(fd, name, st.st_size);
	size = idx.end + idx.len;
	to = size;

	if (range && !strncmp(range, "bytes=", 6) && !strchr(range, ',')) {
		char *end;

		range += 6;
		if (*range == '-') {
			from = max64(size - atoll(range + 1), 0);
		} else {
			from = strtoll(range, &end, 10);
			if (*end == '-' && end[1])
				to = min64(atoll(end + 1) + 1, size);
		}
		if (from < 0 || from >= to) {
			printf("Status: 416 Range Not Satisfiable\r\n"
			       "Content-Range: bytes */%lld\r\n\r\n", (long long)size);
			return 0;
		}
		partial = 1;
	}

	printf("Status: %s\r\n", partial ? "206 Partial Content" : "200 OK");
	if (partial)
		printf("Content-Range: bytes %lld-%lld/%lld\r\n", (long long)from,
			(long long)to - 1, (long long)size);
	printf("Content-Type: video/mp4\r\nAccept-Ranges: bytes\r\n"
	       "Content-Length: %lld\r\nCache-Control: private, max-age=3600\r\n\r\n",
	       (long long)(to - from));
	fflush(stdout);

	if (put_part(fd, from, min64(to, idx.head), 0))
		return 1;
	a = max64(from, idx.head);
	b = min64(to, idx.head + idx.len);
	if (a < b && put(idx.sidx + (a - idx.head), b - a))
		return 1;
	return put_part(fd, max64(from, idx.head + idx.len), to, idx.len) ? 1 : 0;
}

int main(void)
{
	const char *q = getenv("QUERY_STRING");
	char day[11];

	if (!q)
		return fail("400 Bad Request");
	if (!strcmp(q, "days"))
		return list_days();
	if (!strncmp(q, "day=", 4) && is_day(q + 4))
		return list_day(q + 4);
	if (!strncmp(q, "file=", 5) && strlen(q) > 5 + 14) {
		q += 5;
		memcpy(day, q, 10);
		day[10] = 0;
		if (is_day(day) && q[10] == '/' && q[11] >= '0' && q[11] <= '9' &&
		    q[12] >= '0' && q[12] <= '9' && q[13] == '/' && is_file(q + 14))
			return send_file(q);
	}
	return fail("400 Bad Request");
}
