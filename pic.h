/* STITCH - decoding a video's pictures: what the still and the playing share */
#ifndef STITCH_PIC_H
#define STITCH_PIC_H
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>

typedef struct {
    AVFormatContext *f;
    AVCodecContext *dec;
    AVStream *st;
    int si, rot;                /* rot: how far to turn it, 0, 90, 180 or 270 */
    int64_t t0;                 /* its first time, in units of tb seconds */
    double tb, dur;
} Pic;

/* 0 and why if it can't be shown. Always pic_close after, also when it failed. */
int  pic_open(Pic *p, const char *path, int threads, int type, char *why, int why_n);
void pic_close(Pic *p);

typedef struct { struct SwsContext *sws; uint8_t *tmp; int key[8]; } PicConv;    /* starts as zeros */

/* the whole picture, upright, as big as fits in maxw x maxh */
int  pic_convert(PicConv *c, const AVFrame *f, AVRational sar, int rot, int maxw, int maxh, int flags, uint8_t *rgba, int *w, int *h);
void pic_convert_end(PicConv *c);

#endif
