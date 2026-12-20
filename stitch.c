/* STITCH - the joining: copy the video's packets, decode the sound, encode it as
 * AAC, and write both into one MP4, in time order. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <math.h>
#include <unistd.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include "stitch.h"
#include "still.h"
#include "level.h"

#define FAIL(...) do { snprintf(err, errn, __VA_ARGS__); goto done; } while (0)

/* FFmpeg's real problems go in launch-log.txt; open_copy's refusals aren't one */
static void ff_log(void *p, int level, const char *fmt, va_list ap)
{
    if (level > AV_LOG_ERROR || strstr(fmt, "whitelist")) return;
    av_log_default_callback(p, level, fmt, ap);
}
void stitch_quiet(void) { av_log_set_level(AV_LOG_ERROR); av_log_set_callback(ff_log); }

/* opens a video to copy it. Reading its details may decode a picture or two (Raster's
 * MPEG-4 files need that: their size isn't in the file's header). A 4K one would take a
 * lot of memory, and its header does say: there, no decoder is started. */
static int open_copy(AVFormatContext **f, const char *path)
{
    if (avformat_open_input(f, path, NULL, NULL) < 0) return 0;
    for (unsigned i = 0; i < (*f)->nb_streams; i++) {
        AVCodecParameters *c = (*f)->streams[i]->codecpar;
        if (c->codec_type == AVMEDIA_TYPE_VIDEO && (long long)c->width * c->height > STILL_MAX_PIXELS && !(*f)->codec_whitelist)
            (*f)->codec_whitelist = av_strdup("none");
    }
    return 1;
}

void stitch_probe(const char *path, int video, Probe *p)
{
    memset(p, 0, sizeof(*p));
    AVFormatContext *f = NULL;
    if (video ? !open_copy(&f, path) : avformat_open_input(&f, path, NULL, NULL) < 0) { snprintf(p->desc, sizeof(p->desc), "can't open"); return; }
    if (avformat_find_stream_info(f, NULL) < 0) { snprintf(p->desc, sizeof(p->desc), "can't read"); goto out; }
    if (f->duration > 0) p->dur = f->duration / (double)AV_TIME_BASE;
    int i = av_find_best_stream(f, video ? AVMEDIA_TYPE_VIDEO : AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    if (i < 0) { snprintf(p->desc, sizeof(p->desc), video ? "no picture in it" : "no sound in it"); goto out; }
    AVCodecParameters *c = f->streams[i]->codecpar;
    const char *name = avcodec_get_name(c->codec_id);
    if (video) {
        const AVOutputFormat *mp4 = av_guess_format("mp4", NULL, NULL);
        if (avformat_query_codec(mp4, c->codec_id, FF_COMPLIANCE_NORMAL) != 1) {
            snprintf(p->desc, sizeof(p->desc), "%s video can't go in an MP4", name); goto out;
        }
        AVRational fr = f->streams[i]->avg_frame_rate;
        if (c->width) snprintf(p->desc, sizeof(p->desc), "%dx%d %s%s", c->width, c->height, name, fr.num && fr.den ? "" : "");
        else snprintf(p->desc, sizeof(p->desc), "%s", name);
        if (fr.num && fr.den) snprintf(p->desc + strlen(p->desc), sizeof(p->desc) - strlen(p->desc), " %.0ffps", av_q2d(fr));
        if (f->streams[i]->duration > 0 && p->dur <= 0) p->dur = f->streams[i]->duration * av_q2d(f->streams[i]->time_base);
    } else {
        if (!avcodec_find_decoder(c->codec_id)) { snprintf(p->desc, sizeof(p->desc), "%s sound isn't supported", name); goto out; }
        snprintf(p->desc, sizeof(p->desc), "%s %d Hz %s", name, c->sample_rate,
                 c->ch_layout.nb_channels == 1 ? "mono" : c->ch_layout.nb_channels == 2 ? "stereo" : "surround");
    }
    p->ok = 1;
out:
    avformat_close_input(&f);
}

/* ---------- the picture: packets, looped if needed ---------- */

typedef struct {
    const char *path;
    AVFormatContext *f;
    int si;
    int64_t start, len, frame;       /* in the stream's time base: first time, one pass, one frame */
    int64_t loop_off, last_dts;
    AVPacket *pk;
    int have, eof;
} Vid;

static int vid_open(Vid *v)
{
    avformat_close_input(&v->f);
    if (!open_copy(&v->f, v->path)) return 0;
    if (avformat_find_stream_info(v->f, NULL) < 0) return 0;
    v->si = av_find_best_stream(v->f, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    return v->si >= 0;
}

/* one look through the whole video: where it starts and how long one pass is */
static int vid_measure(Vid *v)
{
    AVStream *s = v->f->streams[v->si];
    AVRational fr = s->avg_frame_rate.num ? s->avg_frame_rate : s->r_frame_rate;
    v->frame = fr.num && fr.den ? av_rescale_q(1, av_inv_q(fr), s->time_base) : 0;
    if (v->frame <= 0) v->frame = av_rescale_q(1, (AVRational){ 1, 30 }, s->time_base);
    int64_t lo = INT64_MAX, hi = INT64_MIN;
    int n = 0;
    AVPacket *pk = av_packet_alloc();
    while (av_read_frame(v->f, pk) >= 0) {
        if (pk->stream_index == v->si) {
            int64_t t = pk->pts != AV_NOPTS_VALUE ? pk->pts : pk->dts;
            if (t != AV_NOPTS_VALUE) {
                int64_t d = pk->duration > 0 ? pk->duration : v->frame;
                if (t < lo) lo = t;
                if (t + d > hi) hi = t + d;
                n++;
            }
        }
        av_packet_unref(pk);
    }
    av_packet_free(&pk);
    if (!n || hi <= lo) return 0;
    v->start = lo;
    v->len = hi - lo;
    return vid_open(v);   /* back to the beginning */
}

/* the next picture packet, with its time in the result; 0 at the end of a pass */
static int vid_next(Vid *v)
{
    if (v->have) return 1;
    if (v->eof) return 0;
    for (;;) {
        int r = av_read_frame(v->f, v->pk);
        if (r < 0) { v->eof = 1; return 0; }
        if (v->pk->stream_index != v->si) { av_packet_unref(v->pk); continue; }
        int64_t pts = v->pk->pts, dts = v->pk->dts;
        if (pts == AV_NOPTS_VALUE) pts = dts;
        if (dts == AV_NOPTS_VALUE) dts = pts;
        if (pts == AV_NOPTS_VALUE) { av_packet_unref(v->pk); continue; }
        pts += v->loop_off - v->start;
        dts += v->loop_off - v->start;
        if (v->last_dts != INT64_MIN && dts <= v->last_dts) dts = v->last_dts + 1;
        if (pts < dts) pts = dts;
        v->pk->pts = pts;
        v->pk->dts = dts;
        if (v->pk->duration <= 0) v->pk->duration = v->frame;
        v->have = 1;
        return 1;
    }
}

/* ---------- the sound: decode, resample, place in time, encode ---------- */

typedef struct {
    AVFormatContext *f;
    int si;
    AVCodecContext *dec, *enc;
    SwrContext *swr;
    AVAudioFifo *fifo;
    AVFrame *in, *out;
    AVPacket *rd, *pk;
    int rate, ch;
    int64_t lead;        /* silence still to put in front (samples) */
    int64_t skip;        /* samples still to cut from the front */
    int64_t pushed;      /* samples placed so far (silence included) */
    int64_t limit, pad;  /* stop at limit; fill with silence up to pad (-1: no) */
    int64_t real;        /* samples that came from the file */
    int64_t enc_pts;
    int src_done, flushed, have, done;
    int loud;
    Limiter lim;
} Aud;

static int push(Aud *a, uint8_t **data, int n)
{
    if (a->limit >= 0 && a->pushed + n > a->limit) n = (int)(a->limit - a->pushed);
    if (n <= 0) return 0;
    if (av_audio_fifo_write(a->fifo, (void **)data, n) < n) return -1;
    a->pushed += n;
    return n;
}

static int push_silence(Aud *a, int64_t n)
{
    float z[1024] = { 0 };
    uint8_t *d[8];
    for (int c = 0; c < a->ch; c++) d[c] = (uint8_t *)z;
    while (n > 0) {
        int k = n > 1024 ? 1024 : (int)n;
        if (push(a, d, k) < 0) return -1;
        n -= k;
        if (a->limit >= 0 && a->pushed >= a->limit) break;
    }
    return 0;
}

/* converted samples into the fifo, handling the cut at the front */
static int place(Aud *a, uint8_t **data, int n)
{
    if (a->lead > 0) { int64_t l = a->lead; a->lead = 0; if (push_silence(a, l) < 0) return -1; }
    int from = 0;
    if (a->skip > 0) { from = a->skip >= n ? n : (int)a->skip; a->skip -= from; }
    if (from >= n) return 0;
    uint8_t *d[8];
    for (int c = 0; c < a->ch; c++) d[c] = data[c] + from * sizeof(float);
    int k = push(a, d, n - from);
    if (k > 0) a->real += k;
    return k < 0 ? -1 : 0;
}

static int convert(Aud *a, const AVFrame *fr)
{
    int room = swr_get_out_samples(a->swr, fr ? fr->nb_samples : 0);
    if (room <= 0) return 0;
    a->out->nb_samples = room;
    a->out->format = AV_SAMPLE_FMT_FLTP;
    a->out->sample_rate = a->rate;
    av_channel_layout_copy(&a->out->ch_layout, &a->enc->ch_layout);
    if (av_frame_get_buffer(a->out, 0) < 0) return -1;
    int n = swr_convert(a->swr, a->out->data, room, fr ? (const uint8_t **)fr->extended_data : NULL, fr ? fr->nb_samples : 0);
    if (n > 0 && a->loud) n = lim_run(&a->lim, (float *)a->out->data[0], a->ch > 1 ? (float *)a->out->data[1] : NULL, 1, n);
    int r = n > 0 ? place(a, a->out->data, n) : 0;
    av_frame_unref(a->out);
    return n < 0 ? -1 : r;
}

/* more samples into the fifo from the file; sets src_done at its end */
static int feed(Aud *a)
{
    if (a->limit >= 0 && a->pushed >= a->limit) { a->src_done = 1; return 0; }
    int r = avcodec_receive_frame(a->dec, a->in);
    if (r == 0) { r = convert(a, a->in); av_frame_unref(a->in); return r; }
    if (r == AVERROR_EOF) {
        convert(a, NULL);                    /* what the resampler still holds */
        if (a->loud) {                       /* and the limiter */
            float z[2][LIM_N] = { { 0 } };
            uint8_t *d[8] = { (uint8_t *)z[0], (uint8_t *)z[1] };
            int n = lim_run(&a->lim, z[0], a->ch > 1 ? z[1] : NULL, 1, LIM_N - 1);
            if (n > 0) place(a, d, n);
        }
        a->src_done = 1;
        if (a->lead > 0) { push_silence(a, a->lead); a->lead = 0; }
        if (a->pad >= 0 && a->pushed < a->pad) push_silence(a, a->pad - a->pushed);
        return 0;
    }
    if (r != AVERROR(EAGAIN)) return -1;
    for (;;) {
        r = av_read_frame(a->f, a->rd);
        if (r < 0) return avcodec_send_packet(a->dec, NULL) < 0 ? -1 : 0;
        if (a->rd->stream_index == a->si) break;
        av_packet_unref(a->rd);
    }
    r = avcodec_send_packet(a->dec, a->rd);
    av_packet_unref(a->rd);
    return r < 0 && r != AVERROR_INVALIDDATA ? -1 : 0;   /* a damaged bit: skip it */
}

/* the next encoded sound packet; 0 when the sound is finished, -1 on error */
static int aud_next(Aud *a)
{
    if (a->have) return 1;
    if (a->done) return 0;
    int fs = a->enc->frame_size;
    for (;;) {
        int r = avcodec_receive_packet(a->enc, a->pk);
        if (r == 0) { a->have = 1; return 1; }
        if (r == AVERROR_EOF) { a->done = 1; return 0; }
        if (r != AVERROR(EAGAIN)) return -1;
        while (!a->src_done && av_audio_fifo_size(a->fifo) < fs) if (feed(a) < 0) return -1;
        int n = av_audio_fifo_size(a->fifo);
        if (n == 0 && a->src_done) {
            if (!a->flushed) { a->flushed = 1; avcodec_send_frame(a->enc, NULL); continue; }
            a->done = 1; return 0;
        }
        if (n > fs) n = fs;
        a->out->nb_samples = n;
        a->out->format = AV_SAMPLE_FMT_FLTP;
        a->out->sample_rate = a->rate;
        av_channel_layout_copy(&a->out->ch_layout, &a->enc->ch_layout);
        if (av_frame_get_buffer(a->out, 0) < 0) return -1;
        av_audio_fifo_read(a->fifo, (void **)a->out->data, n);
        a->out->pts = a->enc_pts;
        a->enc_pts += n;
        r = avcodec_send_frame(a->enc, a->out);
        av_frame_unref(a->out);
        if (r < 0) return -1;
    }
}

static int aud_open(Aud *a, const char *path, char *err, int errn)
{
    if (avformat_open_input(&a->f, path, NULL, NULL) < 0) { snprintf(err, errn, "Can't open the sound file"); return 0; }
    if (avformat_find_stream_info(a->f, NULL) < 0) { snprintf(err, errn, "Can't read the sound file"); return 0; }
    a->si = av_find_best_stream(a->f, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    if (a->si < 0) { snprintf(err, errn, "There's no sound in that file"); return 0; }
    AVCodecParameters *cp = a->f->streams[a->si]->codecpar;
    const AVCodec *dc = avcodec_find_decoder(cp->codec_id);
    if (!dc) { snprintf(err, errn, "That kind of sound (%s) isn't supported", avcodec_get_name(cp->codec_id)); return 0; }
    a->dec = avcodec_alloc_context3(dc);
    avcodec_parameters_to_context(a->dec, cp);
    if (avcodec_open2(a->dec, dc, NULL) < 0) { snprintf(err, errn, "Can't decode the sound file"); return 0; }
    if (a->dec->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC)
        av_channel_layout_default(&a->dec->ch_layout, a->dec->ch_layout.nb_channels ? a->dec->ch_layout.nb_channels : 2);

    const AVCodec *ec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    a->enc = avcodec_alloc_context3(ec);
    a->rate = a->dec->sample_rate == 44100 ? 44100 : 48000;
    a->ch = a->dec->ch_layout.nb_channels == 1 ? 1 : 2;
    av_channel_layout_default(&a->enc->ch_layout, a->ch);
    a->enc->sample_rate = a->rate;
    a->enc->sample_fmt = AV_SAMPLE_FMT_FLTP;
    a->enc->bit_rate = a->ch == 1 ? STITCH_KBPS_MONO * 1000 : STITCH_KBPS * 1000;   /* as high as AAC usefully goes */
    a->enc->time_base = (AVRational){ 1, a->rate };
    a->enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if (avcodec_open2(a->enc, ec, NULL) < 0) { snprintf(err, errn, "Can't start the AAC encoder"); return 0; }

    if (swr_alloc_set_opts2(&a->swr, &a->enc->ch_layout, AV_SAMPLE_FMT_FLTP, a->rate,
                            &a->dec->ch_layout, a->dec->sample_fmt, a->dec->sample_rate, 0, NULL) < 0) {
        snprintf(err, errn, "Can't convert that sound"); return 0;
    }
    /* a longer, finer filter when the rate changes (96k or 22k sounds): cleaner highs, no
     * aliasing. It costs a little time, only while saving. */
    av_opt_set_int(a->swr, "filter_size", 64, 0);
    av_opt_set_int(a->swr, "phase_shift", 12, 0);
    av_opt_set_double(a->swr, "cutoff", .97, 0);
    if (swr_init(a->swr) < 0) {
        snprintf(err, errn, "Can't convert that sound"); return 0;
    }
    a->fifo = av_audio_fifo_alloc(AV_SAMPLE_FMT_FLTP, a->ch, 4096);
    a->in = av_frame_alloc(); a->out = av_frame_alloc();
    a->rd = av_packet_alloc(); a->pk = av_packet_alloc();
    return a->fifo && a->in && a->out && a->rd && a->pk;
}

static void aud_close(Aud *a)
{
    av_packet_free(&a->rd); av_packet_free(&a->pk);
    av_frame_free(&a->in); av_frame_free(&a->out);
    if (a->fifo) av_audio_fifo_free(a->fifo);
    swr_free(&a->swr);
    avcodec_free_context(&a->dec);
    avcodec_free_context(&a->enc);
    avformat_close_input(&a->f);
}

/* ---------- the whole job ---------- */

int stitch_run(const StitchJob *j, char *err, int errn, double *dur)
{
    int ok = 0, opened = 0;
    char tmp[700];
    snprintf(tmp, sizeof(tmp), "%s.part", j->out);
    snprintf(err, errn, "Something went wrong");
    if (dur) *dur = 0;
    Vid v = { .path = j->video, .last_dts = INT64_MIN };
    Aud a = { .limit = -1, .pad = -1 };
    AVFormatContext *o = NULL;
    v.pk = av_packet_alloc();

    if (!vid_open(&v)) FAIL("Can't open the video file");
    AVCodecParameters *vp = v.f->streams[v.si]->codecpar;
    if (avformat_query_codec(av_guess_format("mp4", NULL, NULL), vp->codec_id, FF_COMPLIANCE_NORMAL) != 1)
        FAIL("This video (%s) can't be copied into an MP4", avcodec_get_name(vp->codec_id));
    if (!vid_measure(&v)) FAIL("The video seems to be empty");
    vp = v.f->streams[v.si]->codecpar;      /* measuring opened the file again: the old details are gone */
    AVRational vtb = v.f->streams[v.si]->time_base;
    double vlen = v.len * av_q2d(vtb);

    if (!aud_open(&a, j->audio, err, errn)) goto done;
    if (j->loud) {
        float db = level_lift(j->audio, 0, j->cancel);
        if (db > 0) { a.loud = 1; lim_start(&a.lim, db); }
    }
    int64_t off = (int64_t)j->offset_ms * a.rate / 1000;
    if (off > 0) a.lead = off; else a.skip = -off;
    int64_t vsamp = (int64_t)llround(vlen * a.rate);
    if (j->fit == FIT_VIDEO) { a.limit = vsamp; a.pad = vsamp; }
    else if (j->fit == FIT_SHORTER) a.limit = vsamp;
    /* a rough length for the progress bar */
    double alen = a.f->duration > 0 ? a.f->duration / (double)AV_TIME_BASE + j->offset_ms / 1000.0 : vlen;
    double goal = j->fit == FIT_VIDEO ? vlen : j->fit == FIT_AUDIO ? alen : (alen < vlen ? alen : vlen);
    if (goal < .1) goal = .1;

    if (avformat_alloc_output_context2(&o, NULL, "mp4", tmp) < 0 || !o) FAIL("Can't make the new file");
    AVStream *ov = avformat_new_stream(o, NULL), *oa = avformat_new_stream(o, NULL);
    if (!ov || !oa) FAIL("Can't make the new file");
    avcodec_parameters_copy(ov->codecpar, vp);
    ov->codecpar->codec_tag = 0;
    if (vp->codec_id == AV_CODEC_ID_HEVC) ov->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');   /* else iPhones and Macs won't play it */
    ov->time_base = vtb;
    AVRational sar = v.f->streams[v.si]->sample_aspect_ratio;
    if (sar.num) ov->sample_aspect_ratio = sar;
    avcodec_parameters_from_context(oa->codecpar, a.enc);
    oa->time_base = a.enc->time_base;
    if (avio_open(&o->pb, tmp, AVIO_FLAG_WRITE) < 0) FAIL("Can't write to the SD card (is it full or locked?)");
    opened = 1;
    AVDictionary *mo = NULL;
    av_dict_set(&mo, "movflags", "+faststart", 0);
    int hr = avformat_write_header(o, &mo);
    av_dict_free(&mo);
    if (hr < 0) FAIL("Can't start writing the new file");

    /* both streams, in time order */
    double vend = INFINITY;              /* the picture stops here (when the sound decides) */
    double last = 0;
    int vdone = 0, adone = 0;
    for (;;) {
        if (j->cancel && *j->cancel) FAIL("Stopped");
        if (!vdone && !vid_next(&v)) {
            if (j->fit == FIT_AUDIO && !adone) {        /* loop the picture */
                v.loop_off += v.len;
                v.eof = 0;
                if (!vid_open(&v)) FAIL("Can't read the video again for the loop");
                if (!vid_next(&v)) vdone = 1;
            } else vdone = 1;
        }
        if (!adone) {
            int r = aud_next(&a);
            if (r < 0) FAIL("The sound file seems damaged");
            if (r == 0) {
                adone = 1;
                if (!a.real) {
                    if (j->offset_ms < 0) FAIL("The nudge cut off the whole sound: move it back toward 0");
                    FAIL("No sound came out of that file");
                }
                if (j->fit != FIT_VIDEO) vend = (double)a.pushed / a.rate;
            }
        }
        double tv = vdone ? INFINITY : v.pk->pts * av_q2d(vtb);
        double ta = adone ? INFINITY : a.pk->pts / (double)a.rate;
        if (!vdone && tv >= vend - 1e-6) { av_packet_unref(v.pk); v.have = 0; vdone = 1; tv = INFINITY; }
        if (vdone && adone) break;
        int r;
        if (tv <= ta) {
            last = tv;
            v.last_dts = v.pk->dts;
            v.pk->stream_index = ov->index;
            v.pk->pos = -1;
            av_packet_rescale_ts(v.pk, vtb, ov->time_base);
            r = av_interleaved_write_frame(o, v.pk);
            v.have = 0;
        } else {
            last = ta;
            a.pk->stream_index = oa->index;
            av_packet_rescale_ts(a.pk, a.enc->time_base, oa->time_base);
            r = av_interleaved_write_frame(o, a.pk);
            a.have = 0;
        }
        if (r < 0) FAIL("Couldn't write the new file (is the SD card full?)");
        if (j->progress) { float p = (float)(last / goal) * .97f; *j->progress = p > .97f ? .97f : p < 0 ? 0 : p; }
    }
    if (av_write_trailer(o) < 0) FAIL("Couldn't finish the new file (is the SD card full?)");
    avio_closep(&o->pb);
    opened = 0;
    if (rename(tmp, j->out) != 0) FAIL("Couldn't name the new file");
    if (dur) *dur = (double)a.pushed / a.rate;
    if (j->progress) *j->progress = 1;
    ok = 1;
done:
    if (o) { if (opened) avio_closep(&o->pb); avformat_free_context(o); }
    if (!ok) unlink(tmp);
    aud_close(&a);
    av_packet_free(&v.pk);
    avformat_close_input(&v.f);
    return ok;
}
