/*
 * ubia-head: keep the position of the head over a power cut.
 *
 * The motors have no sensors: after every start the head runs against its
 * stops to find out where it is. When the camera has only slept or rebooted,
 * nobody has moved it, so remember the position and hand it to the driver.
 *
 *   ubia-head save                  before the power goes
 *   ubia-head restore XMAX YMAX     before motors-daemon starts; exit 0 when
 *                                   the position is known, no homing needed
 *
 * The driver accepts one opener at a time, so save reads its proc file. The
 * file is used once: after a crash or a flat battery the head does its run.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define POSITION "/etc/ubia-head"
#define KNOWN    "/run/motor-position-known"	/* for motors-daemon */
#define INFO     "/proc/jz/motor/motor_info"

#define MOTOR_STOP       0x1
#define MOTOR_RESET      0x2
#define MOTOR_SPEED      0x5

struct reset_data {
	unsigned int x_max, y_max, x, y;
};

static int fd;
static volatile int done;

static int save(void)
{
	char line[128];
	int x, y, found = 0;
	FILE *f = fopen(INFO, "r");

	if (!f)
		return 1;
	while (fgets(line, sizeof(line), f)) {
		if (strstr(line, "status of motor is running"))
			break;		/* it is not where it will stop */
		if (sscanf(line, "The pos of motor is (%d, %d)", &x, &y) == 2)
			found = 1;
	}
	fclose(f);
	if (!found || x < 0 || y < 0)
		return 1;
	f = fopen(POSITION ".new", "w");
	if (!f)
		return 1;
	fprintf(f, "%d %d\n", x, y);
	fflush(f);
	fsync(fileno(f));
	if (fclose(f) || rename(POSITION ".new", POSITION))
		return 1;
	return 0;
}

/*
 * MOTOR_RESET takes the position, but then drives the head to the middle and
 * waits for that. Stop it right there; the few steps it makes are counted.
 */
static void *stopper(void *arg)
{
	(void)arg;
	while (!done) {
		ioctl(fd, MOTOR_STOP, 0);
		usleep(1000);
	}
	return NULL;
}

static int restore(int x_max, int y_max)
{
	struct reset_data d = { x_max, y_max, 0, 0 };
	int speed = 100, ret;
	pthread_t t;
	FILE *f = fopen(POSITION, "r");

	unlink(KNOWN);
	if (!f)
		return 1;
	ret = fscanf(f, "%u %u", &d.x, &d.y);
	fclose(f);
	unlink(POSITION);
	sync();
	if (ret != 2 || x_max <= 0 || y_max <= 0 || d.x > d.x_max || d.y > d.y_max)
		return 1;
	fd = open("/dev/motor", O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "/dev/motor: %s\n", strerror(errno));
		return 1;
	}
	ioctl(fd, MOTOR_SPEED, &speed);
	if (pthread_create(&t, NULL, stopper, NULL))
		return 1;
	ret = ioctl(fd, MOTOR_RESET, &d);
	done = 1;
	pthread_join(t, NULL);
	close(fd);
	if (ret < 0) {
		fprintf(stderr, "MOTOR_RESET: %s\n", strerror(errno));
		return 1;
	}
	f = fopen(KNOWN, "w");
	if (!f)
		return 1;
	fclose(f);
	printf("head at %u,%u\n", d.x, d.y);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "save"))
		return save();
	if (argc == 4 && !strcmp(argv[1], "restore"))
		return restore(atoi(argv[2]), atoi(argv[3]));
	fprintf(stderr, "usage: %s save | restore XMAX YMAX\n", argv[0]);
	return 2;
}
