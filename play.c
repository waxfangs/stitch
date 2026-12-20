/* STITCH - listening to a sound (see play.h). A thread decodes it into a ring of
 * samples a little ahead; the sound card's callback takes them from there. The
 * adapter is opened the way SKIFF and GRAFT do it, the Brick's own output as games do. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <pthread.h>
#include <SDL.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include "play.h"
#include "log.h"
#include "level.h"
#include "linemix.h"
#include "volkeys.h"

#define RATE 48000
#define RING 65536                 /* frames, a power of two: 1.4 s */
#define AHEAD (RATE / 8)           /* this much ready before it starts */

static float ring[RING * 2];
static unsigned ring_w, ring_r;    /* frames so far; only the thread writes w, only the callback r */
static pthread_t th;
static int th_on;
static SDL_AudioDeviceID dev;
static int on, adapter, vol = 10, chans;
static float lift;
static Limiter lim;
static char full_card[32];          /* the adapter whose own volume was turned all the way up */
static volatile int quit, src_done, src_bad, fading, gone;
static Uint32 empty_at;
static char path[900];
static int primed;                 /* callback only (reset before the output opens) */
/* the PREVIEW page: the sound as it will sit in the saved piece (frames at RATE) */
static long long lead, skip, total;  /* silence in front, cut from the front, whole length (-1: as it comes) */
static long long placed;             /* frames put in the ring so far, silence included */
static float gain;                 /* callback only, likewise */

#define VOL_STEPS 20
static volatile float want_gain = 1;
static void set_gain(void) { float k = (float)vol / VOL_STEPS; want_gain = adapter ? k * k : 1; }   /* the system does the Brick's own */

static void callback(void *u, Uint8 *stream, int len)
{
    (void)u;
    float *o = (float *)stream;
    int n = len / (int)(2 * sizeof(float));
    unsigned r = ring_r, w = __atomic_load_n(&ring_w, __ATOMIC_ACQUIRE);
    int have = (int)(w - r);
    if (!primed && (have >= AHEAD || src_done)) primed = 1;
    if (!primed) have = 0;
    for (int i = 0; i < n; i++) {
        gain += ((fading ? 0.f : want_gain) - gain) * .004f;      /* glides, so nothing clicks */
        if (i < have) {
            o[2 * i] = ring[(r & (RING - 1)) * 2] * gain;
            o[2 * i + 1] = ring[(r & (RING - 1)) * 2 + 1] * gain;
            r++;
        } else o[2 * i] = o[2 * i + 1] = 0;
    }
    __atomic_store_n(&ring_r, r, __ATOMIC_RELEASE);
}

/* waits for room, then adds n frames; 0 if told to stop (or the piece is full) */
static int put(const float *s, int n)
{
    if (total >= 0 && placed + n > total) n = (int)(total - placed);
    if (n <= 0) return total < 0 || placed < total;
    placed += n;
    while (n > 0) {
        unsigned w = ring_w;
        int room = RING - (int)(w - __atomic_load_n(&ring_r, __ATOMIC_ACQUIRE));
        if (quit) return 0;
        if (room <= 0) { usleep(10000); continue; }
        int k = n < room ? n : room, at = (int)(w & (RING - 1));
        if (k > RING - at) k = RING - at;
        memcpy(ring + at * 2, s, (size_t)k * 2 * sizeof(float));
        __atomic_store_n(&ring_w, w + (unsigned)k, __ATOMIC_RELEASE);
        s += k * 2; n -= k;
    }
    return total < 0 || placed < total;
}

static int put_silence(long long n)
{
    static const float z[1024 * 2];
    while (n > 0) {
        int k = n > 1024 ? 1024 : (int)n;
        if (!put(z, k)) return 0;
        n -= k;
    }
    return 1;
}

static int resample(SwrContext *swr, const AVFrame *fr)
{
    static float *buf;
    static int size;
    int room = swr_get_out_samples(swr, fr ? fr->nb_samples : 0);
    if (room <= 0) return 1;
    if (room > size) {
        float *b = realloc(buf, (size_t)room * 2 * sizeof(float));
        if (!b) return 0;
        buf = b; size = room;
    }
    uint8_t *out[1] = { (uint8_t *)buf };
    int n = swr_convert(swr, out, room, fr ? (const uint8_t **)fr->extended_data : NULL, fr ? fr->nb_samples : 0);
    if (n > 0 && chans == 1) for (int i = n - 1; i >= 0; i--) buf[2 * i] = buf[2 * i + 1] = buf[i];   /* both sides, at its full level */
    if (n > 0 && lift > 0) n = lim_run(&lim, buf, buf + 1, 2, n);
    int from = 0;
    if (n > 0 && skip > 0) { from = skip >= n ? n : (int)skip; skip -= from; }
    return n > from ? put(buf + from * 2, n - from) : 1;
}

static void *run(void *arg)
{
    (void)arg;
    AVFormatContext *f = NULL;
    AVCodecContext *dec = NULL;
    SwrContext *swr = NULL;
    const AVCodec *codec = NULL;
    AVPacket *pk = av_packet_alloc();
    AVFrame *fr = av_frame_alloc();
    AVChannelLayout to;
    int bad = 1, si;
    if (!pk || !fr || avformat_open_input(&f, path, NULL, NULL) < 0 || avformat_find_stream_info(f, NULL) < 0) goto done;
    si = av_find_best_stream(f, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    if (si < 0 || !codec) goto done;
    dec = avcodec_alloc_context3(codec);
    if (!dec || avcodec_parameters_to_context(dec, f->streams[si]->codecpar) < 0 || avcodec_open2(dec, codec, NULL) < 0) goto done;
    if (dec->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC)
        av_channel_layout_default(&dec->ch_layout, dec->ch_layout.nb_channels ? dec->ch_layout.nb_channels : 2);
    chans = dec->ch_layout.nb_channels == 1 ? 1 : 2;
    av_channel_layout_default(&to, chans);
    if (lift < 0) lift = level_lift(path, .35, &quit);       /* a quick listen first */
    if (lift > 0) lim_start(&lim, lift);
    if (swr_alloc_set_opts2(&swr, &to, AV_SAMPLE_FMT_FLT, RATE, &dec->ch_layout, dec->sample_fmt, dec->sample_rate, 0, NULL) < 0 ||
        swr_init(swr) < 0) goto done;
    if (lead > 0 && !put_silence(lead)) { bad = 0; goto done; }
    for (int end = 0; !end && !quit && (total < 0 || placed < total);) {
        if (av_read_frame(f, pk) < 0) { end = 1; avcodec_send_packet(dec, NULL); }
        else {
            if (pk->stream_index == si) avcodec_send_packet(dec, pk);      /* a damaged bit is skipped */
            av_packet_unref(pk);
        }
        while (!quit && avcodec_receive_frame(dec, fr) >= 0) {
            bad = 0;
            int go = resample(swr, fr);
            av_frame_unref(fr);
            if (!go) break;
        }
    }
    if (!quit && !bad) {
        resample(swr, NULL);
        if (lift > 0) {                                      /* what the limiter still holds */
            float z[LIM_N * 2] = { 0 };
            int n = lim_run(&lim, z, z + 1, 2, LIM_N - 1);
            if (n > 0) put(z, n);
        }
        if (total > placed) put_silence(total - placed);   /* filled with silence to the video's length */
    }
done:
    src_bad = bad && !quit;
    av_frame_free(&fr); av_packet_free(&pk);
    swr_free(&swr);
    avcodec_free_context(&dec);
    avformat_close_input(&f);
    src_done = 1;
    return NULL;
}

/* ---------- the output ---------- */

static SDL_AudioDeviceID open_one(const char *alsa, const char *label)
{
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = RATE; want.format = AUDIO_F32SYS; want.channels = 2; want.samples = 1024; want.callback = callback;
    if (alsa) setenv("AUDIODEV", alsa, 1);            /* SDL's ALSA driver opens this for the default device */
    SDL_AudioDeviceID id = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (alsa) unsetenv("AUDIODEV");
    if (id) nlog("listening on %s (%s), %d frames", label, alsa ? alsa : "default", have.samples);
    else nlog("output %s wouldn't open: %s", alsa ? alsa : "default", SDL_GetError());
    return id;
}

/* once: how the Brick's own sound is set, for when the speaker stays quiet */
static void note_setup(void)
{
    static int once;
    if (once++) return;
    FILE *p = popen("cat /proc/asound/cards; for f in /etc/asound.conf /sys/class/speaker/*; do "
                    "[ -f $f ] && [ -r $f ] && echo \"$f:\" && head -n 40 $f; done; amixer scontents | grep -E \"^Simple|%|\\[o|Item0\"", "r");
    if (!p) return;
    char line[200];
    for (int n = 0; n < 160 && fgets(line, sizeof(line), p); n++) {
        line[strcspn(line, "\r\n")] = 0;
        nlog("  sound setup: %s", line);
    }
    pclose(p);
}

/* the cards, straight from the kernel: " 1 [Device         ]: USB-Audio - USB Audio Device" */
static SDL_AudioDeviceID open_best(void)
{
    const char *drv = SDL_GetCurrentAudioDriver();
    char dev_of[8][64], ids[8][32];
    int usb[8], n = 0;
    FILE *f = drv && !strcmp(drv, "alsa") ? fopen("/proc/asound/cards", "r") : NULL;
    if (f) {
        char line[256];
        while (n < 8 && fgets(line, sizeof(line), f)) {
            int num;
            char id[32], kind[32], pcm[64];
            if (sscanf(line, " %d [%31[^] ] %*[^:]: %31s", &num, id, kind) != 3) continue;
            snprintf(pcm, sizeof(pcm), "/proc/asound/card%d/pcm0p", num);
            if (access(pcm, F_OK) != 0) continue;     /* it can't play */
            snprintf(ids[n], sizeof(ids[n]), "%s", id);
            usb[n] = !strncasecmp(kind, "usb", 3);
            snprintf(dev_of[n++], sizeof(dev_of[0]), "plughw:CARD=%s,DEV=0", id);
        }
        fclose(f);
    }
    for (int want = 1; want >= 0; want--) {
        if (!want) {
            /* the Brick itself: the system's own output first, as games do. Going straight
             * to the card played in headphones, but the speaker stayed silent. */
            adapter = 0;
            set_gain();
            note_setup();
            SDL_AudioDeviceID id = open_one(NULL, "the system's output");
            if (id) return id;
        }
        for (int i = 0; i < n; i++) {
            if (usb[i] != want) continue;
            adapter = want;
            set_gain();
            SDL_AudioDeviceID id = open_one(dev_of[i], want ? "the adapter" : "the Brick");
            if (id) {
                /* as SKIFF does: the adapter's own volume goes all the way up and the buttons
                 * turn STITCH. Only if they can be read, or nothing could turn it down. */
                if (adapter && volkeys_found() && strcmp(full_card, ids[i])) {
                    line_mix_full(ids[i]);
                    snprintf(full_card, sizeof(full_card), "%s", ids[i]);
                }
                return id;
            }
        }
    }
    return 0;
}

/* ---------- from the main loop ---------- */

void play_stop(void)
{
    if (dev) {
        if (!gone) { fading = 1; SDL_Delay(70); }
        SDL_CloseAudioDevice(dev);
        dev = 0;
    }
    quit = 1;
    if (th_on) pthread_join(th, NULL);
    th_on = on = 0;
}

int play_start(const char *p, float lift_db, char *err, int errn) { return play_piece(p, lift_db, 0, -1, err, errn); }

int play_piece(const char *p, float lift_db, double offset, double length, char *err, int errn)
{
    play_stop();
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            nlog("no sound: %s", SDL_GetError());
            snprintf(err, errn, "No sound output found");
            return 0;
        }
        nlog("audio driver: %s", SDL_GetCurrentAudioDriver());
    }
    snprintf(path, sizeof(path), "%s", p);
    ring_w = ring_r = 0;
    lift = lift_db;
    lead = offset > 0 ? (long long)(offset * RATE + .5) : 0;
    skip = offset < 0 ? (long long)(-offset * RATE + .5) : 0;
    total = length > 0 ? (long long)(length * RATE + .5) : -1;
    placed = 0;
    quit = src_done = src_bad = fading = gone = primed = 0;
    gain = 0;
    empty_at = 0;
    dev = open_best();
    if (!dev) { snprintf(err, errn, "The sound output wouldn't open"); return 0; }
    if (pthread_create(&th, NULL, run, NULL) != 0) { SDL_CloseAudioDevice(dev); dev = 0; snprintf(err, errn, "Couldn't play it"); return 0; }
    th_on = on = 1;
    SDL_PauseAudioDevice(dev, 0);
    return 1;
}

int play_tick(char *err, int errn)
{
    if (!on) return 0;
    if (gone) { play_stop(); full_card[0] = 0; snprintf(err, errn, "The sound output was unplugged"); return 1; }
    if (!src_done) return 0;
    if (src_bad) { play_stop(); snprintf(err, errn, "That sound seems damaged"); return 1; }
    if (__atomic_load_n(&ring_r, __ATOMIC_ACQUIRE) != ring_w) return 0;
    if (!empty_at) empty_at = SDL_GetTicks() | 1;     /* the card still holds the last few buffers: let them out */
    if (SDL_GetTicks() - empty_at < 120) return 0;
    play_stop();
    return 0;
}

void play_end(void) { play_stop(); line_mix_restore(); full_card[0] = 0; }
int play_on(void) { return on; }
const char *play_path(void) { return on ? path : ""; }
double play_pos(void) { return on ? __atomic_load_n(&ring_r, __ATOMIC_ACQUIRE) / (double)RATE : 0; }
void play_unplugged(unsigned id) { if (dev && id == dev) gone = 1; }
int play_on_adapter(void) { return on && adapter; }
int play_volume(int by)
{
    vol += by;
    if (vol < 0) vol = 0;
    if (vol > VOL_STEPS) vol = VOL_STEPS;
    set_gain();
    return vol * 100 / VOL_STEPS;
}
