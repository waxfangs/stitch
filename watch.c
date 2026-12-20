/* STITCH - plays a video's picture (see watch.h) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>
#include "pic.h"
#include "watch.h"
#include "log.h"

#define AHEAD 4                 /* pictures ready before they're due */
#define BIG (800 * 600)         /* above this, quicker and a little rougher */

typedef struct { uint8_t *px; int w, h; double due, pos; } Shot;

static struct {
    pthread_t th;
    pthread_mutex_t mu;
    pthread_cond_t room;
    int on, quit, failed;
    char path[900], why[60];
    int maxw, maxh;
    double (*clock)(void);      /* PREVIEW: the sound's clock leads; NULL: the picture keeps its own time */
    Shot q[AHEAD];
    int first, n;               /* the waiting ones */
} w = { .mu = PTHREAD_MUTEX_INITIALIZER, .room = PTHREAD_COND_INITIALIZER };

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* the time pictures are due by: the sound's place in the piece, or the wall clock */
static double clk(void) { return w.clock ? w.clock() : now_s(); }

static int quitting(void)
{
    pthread_mutex_lock(&w.mu);
    int q = w.quit;
    pthread_mutex_unlock(&w.mu);
    return q;
}

/* the place for the next picture, once there is one; NULL to stop */
static Shot *next_place(void)
{
    pthread_mutex_lock(&w.mu);
    while (w.n == AHEAD && !w.quit) pthread_cond_wait(&w.room, &w.mu);
    Shot *s = w.quit ? NULL : &w.q[(w.first + w.n) % AHEAD];
    pthread_mutex_unlock(&w.mu);
    return s;
}

static int rewind_to_start(Pic *p)
{
    int by_byte = p->f->iformat->flags & AVFMT_TS_DISCONT;      /* TS and PS have no list of where things are */
    if (by_byte ? av_seek_frame(p->f, -1, 0, AVSEEK_FLAG_BYTE) < 0
                : av_seek_frame(p->f, p->si, p->t0, AVSEEK_FLAG_BACKWARD) < 0) return 0;
    avcodec_flush_buffers(p->dec);
    return 1;
}

static void *run(void *arg)
{
    (void)arg;
    Pic p;
    PicConv cv = { 0 };
    char why[60];
    AVPacket *pk = av_packet_alloc();
    AVFrame *fr = av_frame_alloc();
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    int ok = pic_open(&p, w.path, cores >= 4 ? 4 : cores > 1 ? 2 : 1, FF_THREAD_FRAME | FF_THREAD_SLICE, why, sizeof(why)) && pk && fr;
    if (!ok) goto done;
    int big = (long long)p.st->codecpar->width * p.st->codecpar->height > BIG;
    if (big) p.dec->skip_loop_filter = AVDISCARD_NONREF;
    AVRational fps = p.st->avg_frame_rate;
    double step = fps.num > 0 && fps.den > 0 ? av_q2d(av_inv_q(fps)) : .04;
    if (step > 1) step = 1;

    double zero = -1;           /* when this time round began, on the clock */
    double last_t = 0, last_put = 0, slow = 0;
    int got = 0, end = 0, shown = 0, missed = 0;         /* got: pictures this time round */
    while (!quitting()) {
        if (!end) {
            if (av_read_frame(p.f, pk) < 0) { end = 1; avcodec_send_packet(p.dec, NULL); }
            else {
                if (pk->stream_index == p.si) avcodec_send_packet(p.dec, pk);
                av_packet_unref(pk);
            }
        }
        int r;
        while ((r = avcodec_receive_frame(p.dec, fr)) >= 0) {
            double t = fr->best_effort_timestamp != AV_NOPTS_VALUE ? (fr->best_effort_timestamp - p.t0) * p.tb : got ? last_t + step : 0;
            if (t < 0) t = 0;
            got++;
            last_t = t;
            double now = clk();
            if (zero < 0) zero = w.clock ? 0 : now - t;          /* following the sound: the piece starts at 0 */
            double late = now - (zero + t);
            /* can't keep up: first leave out pictures nothing else needs, then some of the
             * showing, and if that isn't enough let it play slower rather than stop */
            p.dec->skip_frame = late > .15 ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
            if (late > .5 && !w.clock) { zero += late; slow += late; late = 0; p.dec->skip_loop_filter = AVDISCARD_ALL; }
            if (late > .5) p.dec->skip_loop_filter = AVDISCARD_ALL;    /* following the sound: it catches up instead */
            if (late > .06 && now_s() - last_put < .2) { missed++; av_frame_unref(fr); continue; }
            Shot *s = next_place();
            if (!s) goto done;
            AVRational sar = fr->sample_aspect_ratio.num ? fr->sample_aspect_ratio : p.st->sample_aspect_ratio;
            if (pic_convert(&cv, fr, sar, p.rot, w.maxw, w.maxh, big ? SWS_FAST_BILINEAR : SWS_AREA, s->px, &s->w, &s->h)) {
                s->due = zero + t;
                s->pos = t;
                last_put = now_s();
                shown++;
                pthread_mutex_lock(&w.mu);
                w.n++;
                pthread_mutex_unlock(&w.mu);
            }
            av_frame_unref(fr);
        }
        if (end && r != AVERROR(EAGAIN)) {               /* round again */
            if (!got || !shown) { ok = shown > 0; snprintf(why, sizeof(why), "no picture in it"); break; }
            if (zero >= 0) zero += last_t + step;
            got = end = 0;
            if (!rewind_to_start(&p)) break;             /* it stays on the last picture */
        }
    }
done:
    nlog("played %s: %d pictures, %d left out, %.1f s behind%s%s", w.path, ok ? shown : 0, ok ? missed : 0, ok ? slow : 0, ok ? "" : ": ", ok ? "" : why);
    if (!ok) {
        pthread_mutex_lock(&w.mu);
        w.failed = 1;
        snprintf(w.why, sizeof(w.why), "%s", why);
        pthread_mutex_unlock(&w.mu);
    }
    pic_convert_end(&cv);
    av_frame_free(&fr);
    av_packet_free(&pk);
    pic_close(&p);
    return NULL;
}

int watch_start(const char *path, int maxw, int maxh) { return watch_follow(path, maxw, maxh, NULL); }

int watch_follow(const char *path, int maxw, int maxh, double (*clock)(void))
{
    watch_stop();
    w.clock = clock;
    snprintf(w.path, sizeof(w.path), "%s", path);
    w.maxw = maxw; w.maxh = maxh;
    w.quit = w.failed = w.first = w.n = 0;
    int ok = 1;
    for (int i = 0; i < AHEAD; i++) if (!(w.q[i].px = malloc((size_t)maxw * maxh * 4))) ok = 0;
    if (ok && pthread_create(&w.th, NULL, run, NULL) == 0) { w.on = 1; return 1; }
    for (int i = 0; i < AHEAD; i++) { free(w.q[i].px); w.q[i].px = NULL; }
    return 0;
}

void watch_stop(void)
{
    if (!w.on) return;
    pthread_mutex_lock(&w.mu);
    w.quit = 1;
    pthread_cond_signal(&w.room);
    pthread_mutex_unlock(&w.mu);
    pthread_join(w.th, NULL);
    w.on = 0;
    for (int i = 0; i < AHEAD; i++) { free(w.q[i].px); w.q[i].px = NULL; }
}

int watch_on(void) { return w.on; }
const char *watch_path(void) { return w.path; }

int watch_failed(char *why, int why_n)
{
    pthread_mutex_lock(&w.mu);
    int f = w.failed;
    if (f) snprintf(why, why_n, "%s", w.why);
    pthread_mutex_unlock(&w.mu);
    return f;
}

static void drop_first(void) { w.first = (w.first + 1) % AHEAD; w.n--; pthread_cond_signal(&w.room); }

const uint8_t *watch_take(int *ww, int *hh, double *pos)
{
    const uint8_t *px = NULL;
    double now = clk();
    pthread_mutex_lock(&w.mu);
    while (w.n > 1 && w.q[(w.first + 1) % AHEAD].due <= now) drop_first();    /* a newer one is due too */
    if (w.n && w.q[w.first].due <= now) {
        Shot *s = &w.q[w.first];
        px = s->px; *ww = s->w; *hh = s->h; *pos = s->pos;
    }
    pthread_mutex_unlock(&w.mu);
    return px;
}

void watch_give(void)
{
    pthread_mutex_lock(&w.mu);
    drop_first();
    pthread_mutex_unlock(&w.mu);
}
