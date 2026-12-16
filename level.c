/* STITCH - loudness (see level.h) */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include "level.h"

#define TARGET -14.0      /* dB: where the loud parts of a sound should sit */
#define CEILING .84f      /* -1.5 dB: no peak goes over this */
#define SQUEEZE 6.0       /* the limiter never has to hold peaks down by more than this */
#define MOST 30.0

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

float level_lift(const char *path, double budget, volatile int *quit)
{
    /* blocks of 0.4 s, counted by level in 1 dB steps: the loud tenth of them decides,
     * so gaps and fades don't make a sound seem quiet */
    int hist[121] = { 0 }, blocks = 0, si, ch = 0, rate = 0, n = 0, room = 0;
    double sum = 0, until = budget > 0 ? now_s() + budget : 0;
    float peak = 0, lift = -1, *buf = NULL;
    AVFormatContext *f = NULL;
    AVCodecContext *dec = NULL;
    SwrContext *swr = NULL;
    const AVCodec *codec = NULL;
    AVPacket *pk = av_packet_alloc();
    AVFrame *fr = av_frame_alloc();
    if (!pk || !fr || avformat_open_input(&f, path, NULL, NULL) < 0 || avformat_find_stream_info(f, NULL) < 0) goto done;
    si = av_find_best_stream(f, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    if (si < 0 || !codec) goto done;
    dec = avcodec_alloc_context3(codec);
    if (!dec || avcodec_parameters_to_context(dec, f->streams[si]->codecpar) < 0 || avcodec_open2(dec, codec, NULL) < 0) goto done;
    if (dec->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC)
        av_channel_layout_default(&dec->ch_layout, dec->ch_layout.nb_channels ? dec->ch_layout.nb_channels : 2);
    ch = dec->ch_layout.nb_channels == 1 ? 1 : 2;
    rate = dec->sample_rate;
    AVChannelLayout to;
    av_channel_layout_default(&to, ch);
    if (rate <= 0 || swr_alloc_set_opts2(&swr, &to, AV_SAMPLE_FMT_FLT, rate, &dec->ch_layout, dec->sample_fmt, rate, 0, NULL) < 0 ||
        swr_init(swr) < 0) goto done;
    int block = rate * 2 / 5;
    for (int end = 0; !end;) {
        if (quit && *quit) goto done;
        if (until > 0 && now_s() > until) break;
        if (av_read_frame(f, pk) < 0) { end = 1; avcodec_send_packet(dec, NULL); }
        else {
            if (pk->stream_index == si) avcodec_send_packet(dec, pk);
            av_packet_unref(pk);
        }
        while (avcodec_receive_frame(dec, fr) >= 0) {
            if (fr->nb_samples > room) {
                float *b = realloc(buf, (size_t)fr->nb_samples * ch * sizeof(float));
                if (!b) goto done;
                buf = b; room = fr->nb_samples;
            }
            uint8_t *out[1] = { (uint8_t *)buf };
            int got = swr_convert(swr, out, room, (const uint8_t **)fr->extended_data, fr->nb_samples);
            av_frame_unref(fr);
            for (int i = 0; i < got; i++) {
                for (int c = 0; c < ch; c++) {
                    float x = buf[i * ch + c];
                    if (!(fabsf(x) < 100)) x = 0;         /* a broken float file */
                    if (fabsf(x) > peak) peak = fabsf(x);
                    sum += x * x / ch;
                }
                if (++n == block) {
                    int db = (int)lround(10 * log10(sum / n + 1e-12));
                    hist[db > 0 ? 120 : db + 120]++;
                    blocks++; n = 0; sum = 0;
                }
            }
        }
    }
    if (!blocks && n) { int db = (int)lround(10 * log10(sum / n + 1e-12)); hist[db > 0 ? 120 : db + 120]++; blocks = 1; }
    if (!blocks) goto done;
    int top = 120, seen = 0;
    while (top > 0 && (seen += hist[top]) < (blocks + 9) / 10) top--;
    lift = 0;
    if (top - 120 > -70 && peak > 0) {                    /* below that it's silence: leave it */
        double up = TARGET - (top - 120), most = 20 * log10(CEILING / peak) + SQUEEZE;
        if (up > most) up = most;
        if (up > MOST) up = MOST;
        if (up > 1) lift = (float)up;
    }
done:
    free(buf);
    av_frame_free(&fr); av_packet_free(&pk);
    swr_free(&swr);
    avcodec_free_context(&dec);
    avformat_close_input(&f);
    return lift;
}

void lim_start(Limiter *l, float db)
{
    memset(l, 0, sizeof(*l));
    l->gain = powf(10, db / 20);
    for (int i = 0; i < LIM_N; i++) l->need[i] = l->env[i] = 1;
    l->sum = LIM_N;
    l->e = 1;
}

/* Every output sample's gain is an average of LIM_N values, each one no higher than what
 * that sample needs, so nothing can get over the ceiling. */
int lim_run(Limiter *l, float *a, float *b, int stride, int n)
{
    int out = 0;
    for (int i = 0; i < n; i++) {
        unsigned k = l->n % LIM_N, d = (l->n + 1) % LIM_N;
        float x = a[i * stride] * l->gain, y = b ? b[i * stride] * l->gain : 0;
        float p = fabsf(x) > fabsf(y) ? fabsf(x) : fabsf(y);
        l->a[k] = x; l->b[k] = y;
        l->need[k] = p > CEILING ? CEILING / p : 1;
        float m = l->e + (1 - l->e) * .0001f;             /* lets go over about 0.2 s */
        if (m > l->need[k]) m = l->need[k];
        if (m < 1) for (int j = 0; j < LIM_N; j++) if (l->need[j] < m) m = l->need[j];
        l->e = m;
        l->sum += m - l->env[k];
        l->env[k] = m;
        l->n++;
        if (l->n < LIM_N) continue;
        float g = (float)(l->sum / LIM_N);
        a[out * stride] = l->a[d] * g;
        if (b) b[out * stride] = l->b[d] * g;
        out++;
    }
    return out;
}
