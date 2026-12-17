/* STITCH - a still from a video (see still.h) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/display.h>
#include <libswscale/swscale.h>
#include "pic.h"
#include "still.h"

#define PATIENCE 2.0      /* seconds to spend on the way to the wanted moment, then take what's there */

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static int rotation(const AVStream *st)
{
    const AVPacketSideData *sd = av_packet_side_data_get(st->codecpar->coded_side_data,
                                                         st->codecpar->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
    if (!sd || sd->size < 9 * 4) return 0;
    double th = -av_display_rotation_get((const int32_t *)sd->data);
    if (isnan(th)) return 0;
    int r = ((int)lround(th / 90.0) * 90) % 360;
    return r < 0 ? r + 360 : r;
}

int pic_convert(PicConv *c, const AVFrame *f, AVRational sar, int rot, int maxw, int maxh, int flags, uint8_t *rgba, int *w, int *h)
{
    int side = rot == 90 || rot == 270;
    double fw = f->width, fh = f->height;
    if (sar.num > 0 && sar.den > 0) fw *= av_q2d(sar);
    double k = fmin((side ? maxh : maxw) / fw, (side ? maxw : maxh) / fh);
    int ow = (int)(fw * k), oh = (int)(fh * k);           /* its size before turning */
    if (ow < 2) ow = 2;
    if (oh < 2) oh = 2;
    if (ow > (side ? maxh : maxw) || oh > (side ? maxw : maxh)) return 0;
    int full = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P ||
               f->format == AV_PIX_FMT_YUVJ422P || f->format == AV_PIX_FMT_YUVJ444P;
    int cs = f->colorspace == AVCOL_SPC_BT709 || (f->colorspace == AVCOL_SPC_UNSPECIFIED && f->height >= 720) ? SWS_CS_ITU709 : SWS_CS_DEFAULT;
    int key[8] = { f->width, f->height, f->format, ow, oh, flags, full, cs };
    if (!c->sws || memcmp(key, c->key, sizeof(key))) {    /* the same from one picture to the next, mostly */
        pic_convert_end(c);
        c->sws = sws_getContext(f->width, f->height, f->format, ow, oh, AV_PIX_FMT_RGBA, flags, NULL, NULL, NULL);
        c->tmp = malloc((size_t)(ow + 16) * oh * 4);
        if (!c->sws || !c->tmp) { pic_convert_end(c); return 0; }
        sws_setColorspaceDetails(c->sws, sws_getCoefficients(cs), full, sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
        memcpy(c->key, key, sizeof(key));
    }
    uint8_t *dst[4] = { c->tmp };
    int ls[4] = { (ow + 16) * 4 };                        /* spare room: fast scalers may write a little past a row */
    sws_scale(c->sws, (const uint8_t *const *)f->data, f->linesize, 0, f->height, dst, ls);
    *w = side ? oh : ow;
    *h = side ? ow : oh;
    const uint32_t *in = (const uint32_t *)c->tmp;
    uint32_t *out = (uint32_t *)rgba;
    int st = ow + 16;
    if (!rot) for (int y = 0; y < oh; y++) memcpy(out + y * ow, in + y * st, (size_t)ow * 4);
    else for (int y = 0; y < *h; y++)
        for (int x = 0; x < *w; x++)
            out[y * *w + x] = rot == 90 ? in[(oh - 1 - x) * st + y] : rot == 270 ? in[x * st + ow - 1 - y]
                            : in[(oh - 1 - y) * st + ow - 1 - x];
    return 1;
}

void pic_convert_end(PicConv *c)
{
    sws_freeContext(c->sws);
    free(c->tmp);
    c->sws = NULL; c->tmp = NULL;
}

int pic_open(Pic *p, const char *path, int threads, int type, char *why, int why_n)
{
    const AVCodec *codec = NULL;
    memset(p, 0, sizeof(*p));
    snprintf(why, why_n, "no preview");
    if (avformat_open_input(&p->f, path, NULL, NULL) < 0) return 0;
    for (unsigned i = 0; i < p->f->nb_streams; i++) {    /* before any decoding */
        AVCodecParameters *c = p->f->streams[i]->codecpar;
        if (c->codec_type == AVMEDIA_TYPE_VIDEO && (long long)c->width * c->height > STILL_MAX_PIXELS) { snprintf(why, why_n, "too big to preview"); return 0; }
    }
    if (avformat_find_stream_info(p->f, NULL) < 0) return 0;
    p->si = av_find_best_stream(p->f, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (p->si < 0 || !codec) return 0;
    p->st = p->f->streams[p->si];
    if ((long long)p->st->codecpar->width * p->st->codecpar->height > STILL_MAX_PIXELS) { snprintf(why, why_n, "too big to preview"); return 0; }
    p->dec = avcodec_alloc_context3(codec);
    if (!p->dec || avcodec_parameters_to_context(p->dec, p->st->codecpar) < 0) return 0;
    p->dec->thread_count = threads;
    p->dec->thread_type = type;
    if (avcodec_open2(p->dec, codec, NULL) < 0) return 0;
    p->t0 = p->st->start_time != AV_NOPTS_VALUE ? p->st->start_time : 0;
    p->tb = av_q2d(p->st->time_base);
    p->dur = p->f->duration > 0 ? p->f->duration / (double)AV_TIME_BASE : 0;
    p->rot = rotation(p->st);
    return 1;
}

void pic_close(Pic *p)
{
    avcodec_free_context(&p->dec);
    avformat_close_input(&p->f);
}

int still_make(const char *path, int maxw, int maxh, uint8_t *rgba, int *w, int *h, volatile int *quit, char *why, int why_n)
{
    int ok = 0;
    Pic p;
    PicConv cv = { 0 };
    AVPacket *pk = av_packet_alloc();
    AVFrame *fr = av_frame_alloc(), *keep = av_frame_alloc();
    /* slices: frame threads would only hold the first picture back */
    if (!pic_open(&p, path, 2, FF_THREAD_SLICE, why, why_n) || !pk || !fr || !keep) goto done;
    AVFormatContext *f = p.f;
    AVCodecContext *dec = p.dec;
    int si = p.si;
    int64_t t0 = p.t0;
    double tb = p.tb;
    double aim = p.dur * .3;
    if (aim > 1) av_seek_frame(f, si, t0 + (int64_t)(aim / tb), AVSEEK_FLAG_BACKWARD);
    double give_up = now_s() + PATIENCE;
    int end = 0, found = 0;
    while (!found && !(quit && *quit)) {
        if (!end) {
            if (av_read_frame(f, pk) < 0) { end = 1; avcodec_send_packet(dec, NULL); }
            else {
                if (pk->stream_index == si) {
                    int64_t ts = pk->pts != AV_NOPTS_VALUE ? pk->pts : pk->dts;
                    dec->skip_frame = ts != AV_NOPTS_VALUE && (ts - t0) * tb < aim - .3 ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
                    avcodec_send_packet(dec, pk);
                }
                av_packet_unref(pk);
            }
        }
        int r;
        while (!found && (r = avcodec_receive_frame(dec, fr)) >= 0) {
            double t = fr->best_effort_timestamp != AV_NOPTS_VALUE ? (fr->best_effort_timestamp - t0) * tb : aim;
            av_frame_unref(keep);
            av_frame_move_ref(keep, fr);
            if (t >= aim - .001) found = 1;
        }
        if (end || (keep->width && now_s() > give_up)) break;
        if (now_s() > give_up + 4) break;                /* nothing at all comes out of it */
    }
    if (!(quit && *quit) && keep->width) {
        AVRational sar = keep->sample_aspect_ratio.num ? keep->sample_aspect_ratio : p.st->sample_aspect_ratio;
        ok = pic_convert(&cv, keep, sar, p.rot, maxw, maxh, SWS_AREA, rgba, w, h);
    }
done:
    av_frame_free(&fr); av_frame_free(&keep);
    av_packet_free(&pk);
    pic_convert_end(&cv);
    pic_close(&p);
    return ok;
}
