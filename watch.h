/* STITCH - plays a video's picture (no sound), small, round and round, so you can see
 * what's in it. A thread decodes; the screen only takes the picture that's due. */
#ifndef STITCH_WATCH_H
#define STITCH_WATCH_H
#include <stdint.h>

int  watch_start(const char *path, int maxw, int maxh);  /* stops what was playing; 0 if it can't */
/* the PREVIEW page: the same, but each picture is due when clock() (seconds into the
 * piece, from the sound) reaches it, so the picture follows the sound */
int  watch_follow(const char *path, int maxw, int maxh, double (*clock)(void));
void watch_stop(void);
int  watch_on(void);                                     /* 1 from watch_start to watch_stop */
const char *watch_path(void);
int  watch_failed(char *why, int why_n);                 /* 1 if it can't be played */
/* the picture to show now, w * h * 4 bytes, and how far in it is; NULL if there's no
 * new one. After a picture, call watch_give when it's copied. */
const uint8_t *watch_take(int *w, int *h, double *pos);
void watch_give(void);

#endif
