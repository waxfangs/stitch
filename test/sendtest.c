/* STITCH - runs the SEND page without the app (for test/send-test.py):
 *   sendtest FILE...     prints the address, then runs until it gets a line (or the end) on stdin;
 *   "again" gives it the list again, "off" and "on" stop and start it
 *   sendtest qr TEXT     prints the square code as 0s and 1s */
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <sys/stat.h>
#include "../send.h"
#include "../still.h"
#include "../qr.h"

void nlog(const char *f, ...) { va_list a; va_start(a, f); vfprintf(stderr, f, a); va_end(a); fputc('\n', stderr); }
int still_make(const char *path, int mw, int mh, uint8_t *px, int *w, int *h, volatile int *quit, char *why, int n)
{
    (void)path; (void)mh; (void)quit; (void)why; (void)n;
    *w = mw - 3; *h = 60;                   /* an odd width: rows in a BMP are padded */
    for (int i = 0; i < *w * *h; i++) { px[i * 4] = 255; px[i * 4 + 1] = i / *w < 30 ? 255 : 0; px[i * 4 + 2] = 0; px[i * 4 + 3] = 255; }
    return 1;
}
static void offer(int c, char **v)
{
    send_list_begin();
    for (int i = 1; i < c; i++) {
        struct stat st = { 0 };
        stat(v[i], &st);
        send_list_add(strstr(v[i], ".wav") ? SEND_SOUND : i == 1 ? SEND_DONE : SEND_VIDEO, v[i], i == 1 ? "" : "Apps/<RASTER> & co", st.st_size, st.st_mtime);
    }
    send_list_end();
}
int main(int c, char **v)
{
    char err[100], l[100];
    if (c == 3 && !strcmp(v[1], "qr")) {
        uint8_t m[QR_N][QR_N];
        if (!qr_make(v[2], m)) return 1;
        for (int y = 0; y < QR_N; y++) { for (int x = 0; x < QR_N; x++) putchar('0' + m[y][x]); putchar('\n'); }
        return 0;
    }
    offer(c, v);
    if (!send_start(err, sizeof(err))) { puts(err); return 1; }
    printf("%s\n", send_url(100)); fflush(stdout);
    while (fgets(l, sizeof(l), stdin)) {
        if (!strncmp(l, "again", 5)) offer(c, v);
        else if (!strncmp(l, "off", 3)) send_stop();
        else if (!strncmp(l, "on", 2)) send_start(err, sizeof(err));
        else break;
        SendState s; send_state(&s);
        printf("seen %d going %d sent %d last %s\n", s.seen, s.going, s.sent, s.last); fflush(stdout);
    }
    send_stop();
    send_list_begin(); send_list_end();
    return 0;
}
