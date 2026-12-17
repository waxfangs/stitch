/* STITCH - plays a video for some seconds as the app does, without a screen:
 *   watchtest FILE SECONDS [picture.ppm] */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <stdarg.h>
#include "../watch.h"
#include "../log.h"
void nlog(const char *fmt, ...) { va_list a; va_start(a, fmt); vprintf(fmt, a); va_end(a); puts(""); }
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    double t0 = now_s(), end = t0 + atof(argv[2]), first = 0, last = 0, gap = 0, pos, was = -1;
    int n = 0, rounds = 0, w = 0, h = 0;
    char why[60];
    if (!watch_start(argv[1], 377, 282)) return 1;
    while (now_s() < end) {
        const uint8_t *px = watch_take(&w, &h, &pos);
        if (px) {
            double t = now_s();
            if (!n++) first = t - t0; else if (t - last > gap) gap = t - last;
            if (pos < was) rounds++;
            last = t; was = pos;
            if (argc > 3 && n == 12) {
                FILE *f = fopen(argv[3], "wb");
                if (f) { fprintf(f, "P6 %d %d 255\n", w, h); for (int i = 0; i < w * h; i++) fwrite(px + i * 4, 1, 3, f); fclose(f); }
            }
            watch_give();
        }
        if (watch_failed(why, sizeof(why))) { printf("failed: %s\n", why); break; }
        nanosleep(&(struct timespec){ 0, 16000000 }, NULL);
    }
    double t = now_s();
    watch_stop();
    printf("%dx%d: %d shown, first after %.2f s, longest gap %.3f s, %d rounds, stopped in %.3f s\n", w, h, n, first, gap, rounds, now_s() - t);
    return 0;
}
