/* STITCH - sends files to an iPad, phone or computer on the same Wi-Fi: a small
 * web page that's only there while the SEND page is open. It can only read the
 * files it was given; it never writes, and nothing goes out to the internet. */
#ifndef STITCH_SEND_H
#define STITCH_SEND_H
#include <time.h>

enum { SEND_DONE, SEND_VIDEO, SEND_SOUND, SEND_KINDS };   /* finished here, other videos, sounds */

/* the files to offer (copied). Call send_list_begin, send_list_add for each, send_list_end. */
void send_list_begin(void);
void send_list_add(int kind, const char *path, const char *shown_folder, long long size, time_t when);
void send_list_end(void);

int  send_start(char *err, int errn);     /* 1 if the page is there */
void send_stop(void);                     /* cuts off anything still going */
int  send_on(void);

/* the address to open, "" while there's no Wi-Fi. Looks again every 2 seconds. */
const char *send_url(double now);

#define SEND_SHOW 3
typedef struct {
    int seen;                             /* someone has opened the page */
    int going;                            /* downloads right now */
    struct { char name[96]; float part; } now[SEND_SHOW];
    int sent;                             /* finished downloads since the page was opened */
    char last[96];
} SendState;
void send_state(SendState *s);

#endif
