/* STITCH - one still picture from a video, so you can see which one it is */
#ifndef STITCH_STILL_H
#define STITCH_STILL_H
#include <stdint.h>

#define STILL_MAX_PIXELS (1920 * 1440)   /* bigger (4K) would need too much of the Brick's memory */

/* The whole picture, upright, as big as fits in maxw x maxh, into rgba (room for
 * maxw * maxh * 4 bytes). It's taken a little way in, as the start is often black.
 * quit: set to 1 to give up early. 1 if there's a picture, else why says what's wrong. */
int still_make(const char *path, int maxw, int maxh, uint8_t *rgba, int *w, int *h, volatile int *quit, char *why, int why_n);

#endif
