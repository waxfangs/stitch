/* STITCH - the volume buttons (see volkeys.h) */
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <linux/input.h>
#include "volkeys.h"
#include "log.h"

#define MAXDEV 4

static int fd[MAXDEV], nfd;
static int down_now, up_now;           /* held right now */
static double next_repeat;

static int has_key(const unsigned char *bits, int k) { return (bits[k / 8] >> (k % 8)) & 1; }

void volkeys_open(void)
{
    nfd = 0;
    for (int i = 0; i < 32 && nfd < MAXDEV; i++) {
        char path[32], name[64] = "";
        unsigned char bits[KEY_MAX / 8 + 1];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int f = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (f < 0) continue;
        memset(bits, 0, sizeof(bits));
        if (ioctl(f, EVIOCGBIT(EV_KEY, sizeof(bits)), bits) < 0 ||
            (!has_key(bits, KEY_VOLUMEUP) && !has_key(bits, KEY_VOLUMEDOWN))) { close(f); continue; }
        if (ioctl(f, EVIOCGNAME(sizeof(name) - 1), name) < 0) name[0] = 0;
        nlog("volume buttons: reading %s (%s)", path, name);
        fd[nfd++] = f;
    }
    if (!nfd) nlog("volume buttons: none found");
}

int volkeys_found(void) { return nfd > 0; }

int volkeys_poll(double now)
{
    int steps = 0;
    for (int d = 0; d < nfd; d++) {
        struct input_event e;
        while (read(fd[d], &e, sizeof(e)) == (ssize_t)sizeof(e)) {
            if (e.type != EV_KEY || (e.code != KEY_VOLUMEUP && e.code != KEY_VOLUMEDOWN)) continue;
            if (e.value == 2) continue;              /* the system's own repeat: STITCH does its own */
            int *held = e.code == KEY_VOLUMEUP ? &up_now : &down_now;
            *held = e.value == 1;
            if (e.value == 1) { steps += e.code == KEY_VOLUMEUP ? 1 : -1; next_repeat = now + 0.4; }
        }
    }
    if ((up_now || down_now) && now >= next_repeat) { steps += up_now ? 1 : -1; next_repeat = now + 0.1; }
    return steps;
}

void volkeys_close(void)
{
    for (int d = 0; d < nfd; d++) close(fd[d]);
    nfd = 0;
}
