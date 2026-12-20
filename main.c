/* STITCH - puts your sound under a video on the TrimUI Brick Pro.
 * Pick a video, pick a sound, save: one MP4 in Apps/STITCH/output.
 * The picture is copied as it is, so nothing is lost and it's quick. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <signal.h>
#include <pthread.h>
#include <dirent.h>
#include <strings.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <ctype.h>
#include <SDL.h>
#include "glmini.h"
#include "hud.h"
#include "log.h"
#include "stitch.h"
#include "still.h"
#include "play.h"
#include "watch.h"
#include "volkeys.h"
#include "level.h"
#include "linemix.h"
#include "send.h"
#include "qr.h"

#define VERSION "0.5.0"

enum { B_UP, B_DOWN, B_LEFT, B_RIGHT, B_A, B_B, B_X, B_Y,
       B_L1, B_R1, B_L2, B_R2, B_START, B_SELECT, B_MENU, B_L3, B_COUNT };
static const char *BNAME[B_COUNT] = { "up","down","left","right","a","b","x","y",
                                      "l1","r1","l2","r2","start","select","menu","l3" };

static volatile int running = 1;
static int held[B_COUNT];
static double held_since[B_COUNT], repeat_at[B_COUNT];
static int nintendo_labels = 1;
static int raw_btn[B_COUNT];
static int raw_l2_axis = 2, raw_r2_axis = 5;
static char search_dir[256] = "", out_dir[256] = "output";
static int max_depth = 5;

/* a pad SDL doesn't know: the setup SKIFF, GRAFT and RASTER already made (pad.cfg) */
enum { SRC_NONE, SRC_BTN, SRC_HAT, SRC_AXIS };
typedef struct { int type, idx, val, base; } Src;
static Src pmap[B_COUNT];
static int pad_learned;

static Uint64 perf0;
static double clock_now(void) { return (double)(SDL_GetPerformanceCounter() - perf0) / (double)SDL_GetPerformanceFrequency(); }
static void on_signal(int s) { (void)s; running = 0; }

static char toast[160];
static double toast_until;
static void say(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    vsnprintf(toast, sizeof(toast), fmt, ap);
    va_end(ap);
    toast_until = clock_now() + 3;
}

/* ---------- settings ---------- */

static void load_config(void)
{
    int def[B_COUNT] = { -1, -1, -1, -1, 1, 0, 3, 2, 4, 5, -1, -1, 7, 6, 8, 9 };
    memcpy(raw_btn, def, sizeof(def));
    FILE *f = fopen("controls.cfg", "r");
    if (!f) return;
    char line[300];
    while (fgets(line, sizeof(line), f)) {
        char k[32], v[256];
        if (line[0] == '#' || sscanf(line, " %31[^= ] = %255[^\n]", k, v) != 2) continue;
        char *e = v + strlen(v);
        while (e > v && (e[-1] == ' ' || e[-1] == '\r')) *--e = 0;
        if (!strcmp(k, "labels")) nintendo_labels = !strncmp(v, "nintendo", 8);
        else if (!strcmp(k, "search_folder")) snprintf(search_dir, sizeof(search_dir), "%s", v);
        else if (!strcmp(k, "output_folder")) snprintf(out_dir, sizeof(out_dir), "%s", v);
        else if (!strcmp(k, "search_depth")) max_depth = atoi(v);
        else if (!strcmp(k, "raw_l2_axis")) raw_l2_axis = atoi(v);
        else if (!strcmp(k, "raw_r2_axis")) raw_r2_axis = atoi(v);
        else if (!strncmp(k, "raw_", 4))
            for (int i = 0; i < B_COUNT; i++) if (!strcmp(k + 4, BNAME[i])) raw_btn[i] = atoi(v);
    }
    fclose(f);
}

static void load_pad(void)
{
    FILE *f = fopen("pad.cfg", "r");
    if (!f) return;
    char line[128];
    int n = 0;
    while (fgets(line, sizeof(line), f)) {
        char name[16], type[8];
        int idx, val, base = 0;
        if (line[0] == '#' || sscanf(line, "%15s %7s %d %d %d", name, type, &idx, &val, &base) < 4) continue;
        for (int p = 0; p < B_COUNT; p++) {
            if (strcmp(name, BNAME[p])) continue;
            pmap[p].type = !strcmp(type, "btn") ? SRC_BTN : !strcmp(type, "hat") ? SRC_HAT : !strcmp(type, "axis") ? SRC_AXIS : SRC_NONE;
            pmap[p].idx = idx; pmap[p].val = val; pmap[p].base = base;
            n++;
        }
    }
    fclose(f);
    pad_learned = n > 0;
    if (pad_learned && pmap[B_L3].type == SRC_NONE) {       /* the usual place for a left stick click */
        int used = 0;
        for (int p = 0; p < B_COUNT; p++) if (pmap[p].type == SRC_BTN && pmap[p].idx == 9) used = 1;
        if (!used) { pmap[B_L3].type = SRC_BTN; pmap[B_L3].idx = 9; }
    }
    nlog("pad.cfg: %d controls", n);
}

/* ---------- the Brick's screen: click the left stick for brighter ---------- */

#define LCD_SET 0x102                    /* Allwinner's display driver: backlight, 0..255 */
#define LCD_GET 0x103
static int light, lcd_was = -1;          /* 0 normal, 1 bright, 2 brightest; the Brick's own backlight */

static int lcd(int cmd, int value)
{
    int fd = open("/dev/disp", O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    unsigned long p[4] = { 0, (unsigned long)value, 0, 0 };
    int r = ioctl(fd, cmd, p);
    close(fd);
    return r;
}

static void put_number(const char *path, int n) { FILE *f = fopen(path, "w"); if (f) { fprintf(f, "%d\n", n); fclose(f); } }
static int get_number(const char *path) { int n = -1; FILE *f = fopen(path, "r"); if (f) { if (fscanf(f, "%d", &n) != 1) n = -1; fclose(f); } return n; }

static void light_apply(void)
{
    int known = lcd_was > 0 && lcd_was <= 255;
    if (known) lcd(LCD_SET, light ? 255 : lcd_was);
    /* when the backlight can't go up (or already was), the colors are lifted instead */
    hud_lift(light == 2 ? .75f : light == 1 && (!known || lcd_was > 230) ? .35f : 0);
}

static void light_start(void)
{
    int left = get_number(".light-was");             /* a run that didn't finish left it bright */
    lcd_was = left > 0 ? left : lcd(LCD_GET, 0);
    nlog("backlight: %d of 255", lcd_was);
    if (lcd_was > 0) put_number(".light-was", lcd_was);
    light = get_number("light.cfg");
    if (light < 0) light = get_number("../RASTER/light.cfg");    /* the first time: as RASTER has it */
    if (light < 0) { say("Screen too dark? Click the left stick"); put_number("light.cfg", 0); }   /* said once */
    if (light < 0 || light > 2) light = 0;
    light_apply();
}

static void light_next(void)
{
    static const char *n[3] = { "Screen: normal", "Screen: bright", "Screen: brightest" };
    light = (light + 1) % 3;
    light_apply();
    put_number("light.cfg", light);
    say("%s", n[light]);
}

static void light_end(void)
{
    if (lcd_was > 0 && lcd_was <= 255) lcd(LCD_SET, lcd_was);
    remove(".light-was");
}

static float K = 1;     /* screen pixels per unit; the screen is 768 units high */

/* ---------- the files on the card ---------- */

enum { TAB_VIDEO, TAB_SOUND, TAB_PREVIEW, TAB_SAVE, TAB_SEND, TAB_COUNT };
static const char *TAB_NAME[TAB_COUNT] = { "VIDEO", "SOUND", "PREVIEW", "SAVE", "SEND" };
static int tab, row[TAB_COUNT];

typedef struct { char *path, *name, *folder; time_t when; long long size; int probed; Probe p; } Item;
#define MAX_ITEMS 600
static Item vids[MAX_ITEMS], auds[MAX_ITEMS];
static int nvids, nauds;
static char out_real[4096];

static int ext_in(const char *n, const char **list)
{
    const char *e = strrchr(n, '.');
    if (!e || n[0] == '.') return 0;
    for (int i = 0; list[i]; i++) if (!strcasecmp(e, list[i])) return 1;
    return 0;
}
static const char *VEXT[] = { ".mp4", ".mov", ".m4v", ".mkv", ".avi", ".ts", ".3gp", NULL };
static const char *AEXT[] = { ".wav", ".aif", ".aiff", ".mp3", ".m4a", ".aac", ".flac", ".ogg", ".opus", ".caf", NULL };

/* folders full of things that are never your videos or sounds */
static int skip_dir(const char *n)
{
    static const char *no[] = { "roms", "imgs", "emus", "retroarch", "bios", "system", "trimui", "themes", "saves",
                                "cheats", "overlays", "shaders", "thumbnails", "lib", "lost+found", "cores", "playlists", NULL };
    if (n[0] == '.') return 1;
    for (int i = 0; no[i]; i++) if (!strcasecmp(n, no[i])) return 1;
    return 0;
}

static void add(Item *list, int *n, const char *path, const char *name, const char *folder, time_t when, long long size)
{
    if (*n >= MAX_ITEMS) return;
    Item *it = &list[(*n)++];
    memset(it, 0, sizeof(*it));
    it->path = strdup(path); it->name = strdup(name); it->folder = strdup(folder); it->when = when; it->size = size;
}

static void walk(const char *dir, int depth)
{
    char real[4096];
    if (realpath(dir, real) && !strcmp(real, out_real)) return;    /* not the finished ones */
    DIR *d = opendir(dir);
    if (!d) return;
    const char *folder = strrchr(dir, '/') ? strrchr(dir, '/') + 1 : dir;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[900];
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) { if (depth < max_depth && !skip_dir(e->d_name)) walk(p, depth + 1); continue; }
        if (!S_ISREG(st.st_mode) || st.st_size < 1000) continue;
        if (ext_in(e->d_name, VEXT)) add(vids, &nvids, p, e->d_name, folder, st.st_mtime, st.st_size);
        else if (ext_in(e->d_name, AEXT)) add(auds, &nauds, p, e->d_name, folder, st.st_mtime, st.st_size);
    }
    closedir(d);
}

/* a folder's place on the card, without the card's own long name */
static const char *on_card(const char *dir)
{
    size_t n = strlen(search_dir);
    if (!n || strncmp(dir, search_dir, n)) return dir;
    return dir + n + (dir[n] == '/');
}

static int newest_first(const void *a, const void *b)
{
    const Item *x = a, *y = b;
    if (x->when != y->when) return x->when < y->when ? 1 : -1;
    return strcasecmp(x->name, y->name);
}

/* how long each file is, found out one by one in the background */
static pthread_t prober;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static volatile int probe_quit, probe_running;
static volatile int want_v = -1, want_a = -1;    /* the highlighted ones go first */

static int next_unprobed(int *isv)
{
    int w;
    if ((w = want_v) >= 0 && w < nvids && !vids[w].probed) { *isv = 1; return w; }
    if ((w = want_a) >= 0 && w < nauds && !auds[w].probed) { *isv = 0; return w; }
    for (int i = 0; i < nvids; i++) if (!vids[i].probed) { *isv = 1; return i; }
    for (int i = 0; i < nauds; i++) if (!auds[i].probed) { *isv = 0; return i; }
    return -1;
}

static void *probe_run(void *arg)
{
    (void)arg;
    while (!probe_quit) {
        int isv, i;
        pthread_mutex_lock(&mu);
        i = next_unprobed(&isv);
        char path[900] = "";
        if (i >= 0) snprintf(path, sizeof(path), "%s", (isv ? vids : auds)[i].path);
        pthread_mutex_unlock(&mu);
        if (i < 0) break;
        Probe p;
        stitch_probe(path, isv, &p);
        pthread_mutex_lock(&mu);
        Item *it = &(isv ? vids : auds)[i];
        it->p = p; it->probed = 1;
        pthread_mutex_unlock(&mu);
    }
    probe_running = 0;
    return NULL;
}

static void probe_stop(void)
{
    if (!probe_running && !prober) return;
    probe_quit = 1;
    if (prober) pthread_join(prober, NULL);
    prober = 0;
    probe_quit = 0;
}

/* chosen files, kept by path so a fresh look at the card doesn't lose them */
static char pick_v[900], pick_a[900];
static Probe pick_vp, pick_ap;

/* ---------- a still of the highlighted video ---------- */

#define STILL_W 302                 /* its place on the screen, in units */
#define STILL_H 226
#define NSTILLS 24                  /* the last ones seen are kept, so going back is instant */
typedef struct { char path[900], why[60]; GLuint tex; int w, h; } Still;
static Still stills[NSTILLS];
static int still_next;
static struct { pthread_t th; int busy; volatile int done, quit; char path[900], why[60]; int maxw, maxh, ok, w, h; uint8_t *px; } sj;

static void *still_run(void *arg)
{
    (void)arg;
    sj.ok = still_make(sj.path, sj.maxw, sj.maxh, sj.px, &sj.w, &sj.h, &sj.quit, sj.why, sizeof(sj.why));
    __atomic_store_n(&sj.done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static Still *still_for(const char *path)
{
    for (int i = 0; i < NSTILLS; i++) if (stills[i].path[0] && !strcmp(stills[i].path, path)) return &stills[i];
    return NULL;
}

static void still_collect(int give_up)
{
    if (!sj.busy) return;
    if (give_up) sj.quit = 1;
    else if (!__atomic_load_n(&sj.done, __ATOMIC_ACQUIRE)) return;
    pthread_join(sj.th, NULL);
    sj.busy = 0;
    if (!sj.quit) {
        Still *s = &stills[still_next];
        still_next = (still_next + 1) % NSTILLS;
        snprintf(s->path, sizeof(s->path), "%s", sj.path);
        snprintf(s->why, sizeof(s->why), "%s", sj.why);
        s->w = s->h = 0;
        if (sj.ok) {
            if (!s->tex) glGenTextures(1, &s->tex);
            glBindTexture(GL_TEXTURE_2D, s->tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, sj.w, sj.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, sj.px);
            s->w = sj.w; s->h = sj.h;
        }
    }
    free(sj.px);
    sj.px = NULL;
}

static void still_forget(void)      /* the card may have changed */
{
    still_collect(1);
    for (int i = 0; i < NSTILLS; i++) stills[i].path[0] = 0;
}

/* makes the highlighted video's still, once you stop on it for a moment */
static void still_tick(double now, int wanted, float scale)
{
    static int was = -1;
    static double since;
    int r = row[TAB_VIDEO];
    if (r != was) { was = r; since = now; }
    const char *p = wanted && r < nvids ? vids[r].path : NULL;
    if (sj.busy && (!p || strcmp(p, sj.path))) sj.quit = 1;       /* moved on: don't finish it */
    still_collect(0);
    if (sj.busy || !p || now - since < .15 || still_for(p)) return;
    sj.maxw = (int)(STILL_W * scale); sj.maxh = (int)(STILL_H * scale);
    if (!(sj.px = malloc((size_t)sj.maxw * sj.maxh * 4))) return;
    snprintf(sj.path, sizeof(sj.path), "%s", p);
    sj.done = sj.quit = 0;
    sj.busy = pthread_create(&sj.th, NULL, still_run, NULL) == 0;
    if (!sj.busy) { free(sj.px); sj.px = NULL; }
}

/* ---------- how loud the sounds are ---------- */

#define NLEVELS 64
static struct { char path[900]; float db; } levels[NLEVELS];
static int level_next;
static struct { pthread_t th; int busy; volatile int done, quit; char path[900]; float db; } lj;

static void *level_run(void *arg)
{
    (void)arg;
    lj.db = level_lift(lj.path, 0, &lj.quit);
    __atomic_store_n(&lj.done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* how many dB this sound could be lifted, -1 if that isn't known (yet) */
static float level_of(const char *path)
{
    for (int i = 0; i < NLEVELS; i++) if (levels[i].path[0] && !strcmp(levels[i].path, path)) return levels[i].db;
    return -1;
}
static int level_known(const char *path)
{
    for (int i = 0; i < NLEVELS; i++) if (levels[i].path[0] && !strcmp(levels[i].path, path)) return 1;
    return 0;
}

static void level_collect(int give_up)
{
    if (!lj.busy) return;
    if (give_up) lj.quit = 1;
    else if (!__atomic_load_n(&lj.done, __ATOMIC_ACQUIRE)) return;
    pthread_join(lj.th, NULL);
    lj.busy = 0;
    if (lj.quit) return;
    snprintf(levels[level_next].path, sizeof(levels[0].path), "%s", lj.path);
    levels[level_next].db = lj.db;
    level_next = (level_next + 1) % NLEVELS;
}

/* listens through one sound in the background: the one that matters on this page */
static void level_tick(double now, const char *p)
{
    static char was[900];
    static double since;
    if (!p) p = "";
    if (strcmp(p, was)) { snprintf(was, sizeof(was), "%s", p); since = now; }
    if (lj.busy && strcmp(p, lj.path)) lj.quit = 1;
    level_collect(0);
    if (lj.busy || !p[0] || now - since < .25 || level_known(p)) return;
    snprintf(lj.path, sizeof(lj.path), "%s", p);
    lj.done = lj.quit = 0;
    lj.busy = pthread_create(&lj.th, NULL, level_run, NULL) == 0;
}

static void set_want(void);
static void preview_stop(void);
static void scan(void)
{
    probe_stop();
    still_forget();
    level_collect(1);
    for (int i = 0; i < NLEVELS; i++) levels[i].path[0] = 0;
    preview_stop();
    for (int i = 0; i < nvids; i++) { free(vids[i].path); free(vids[i].name); free(vids[i].folder); }
    for (int i = 0; i < nauds; i++) { free(auds[i].path); free(auds[i].name); free(auds[i].folder); }
    nvids = nauds = 0;
    mkdir(out_dir, 0755);
    if (!realpath(out_dir, out_real)) snprintf(out_real, sizeof(out_real), "%s", out_dir);
    double t0 = clock_now();
    walk(search_dir, 0);
    qsort(vids, nvids, sizeof(Item), newest_first);
    qsort(auds, nauds, sizeof(Item), newest_first);
    nlog("looked through %s: %d videos, %d sounds (%.1f s)", search_dir, nvids, nauds, clock_now() - t0);
    if (row[TAB_VIDEO] >= nvids) row[TAB_VIDEO] = nvids ? nvids - 1 : 0;
    if (row[TAB_SOUND] >= nauds) row[TAB_SOUND] = nauds ? nauds - 1 : 0;
    set_want();
    probe_running = 1;
    if (pthread_create(&prober, NULL, probe_run, NULL) != 0) { probe_running = 0; prober = 0; }
}

static const char *base(const char *p);
static struct { int on, want, dirty, silent; double changed, len; } pv;    /* the PREVIEW page */

/* ---------- the saving ---------- */

static struct {
    pthread_t th;
    int busy;                 /* 1 working, 2 finished (look at ok) */
    volatile int done, cancel;
    volatile float progress;
    int ok;
    double dur, t0, took;
    char err[200], out[700], name[128], video[900], audio[900];
    int fit, offset_ms, loud;
} job;

static void *job_run(void *arg)
{
    (void)arg;
    StitchJob j = { job.video, job.audio, job.out, job.fit, job.offset_ms, job.loud, &job.progress, &job.cancel };
    job.ok = stitch_run(&j, job.err, sizeof(job.err), &job.dur);
    job.done = 1;
    return NULL;
}

static int fit = FIT_VIDEO, offset_ms, loud;
static const char *FIT_NAME[FIT_COUNT] = { "Video length", "Sound length", "Shorter one" };
static const char *FIT_SAYS[FIT_COUNT] = { "Sound is cut, or filled with silence, to fit the video",
                                           "Video loops (or is cut) to fit the sound",
                                           "Ends when the shorter one ends" };

/* ---------- the name of the saved video ---------- */

enum { N_BOTH, N_DATE, N_NUMBER, N_OWN, N_COUNT };
static const char *NAME_STYLE[N_COUNT] = { "Video + sound", "Date + time", "Numbered", "Your own" };
static int name_style;
static char own_name[48];

static void name_load(void)
{
    FILE *f = fopen("name.cfg", "r");
    if (!f) return;
    char line[120];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "style=", 6)) { name_style = atoi(line + 6); if (name_style < 0 || name_style >= N_COUNT) name_style = N_BOTH; }
        else if (!strncmp(line, "own=", 4)) snprintf(own_name, sizeof(own_name), "%s", line + 4);
    }
    fclose(f);
}

static void name_save(void)
{
    FILE *f = fopen("name.cfg", "w");
    if (!f) return;
    fprintf(f, "style=%d\nown=%s\n", name_style, own_name);
    fclose(f);
}

/* a file's name without its folder or ending, safe on any phone, computer or website:
 * letters, digits, spaces, - and _ only, at most max letters */
static void clean_name(char *o, int on, const char *in, int max, int cut_ending)
{
    char t[300];
    snprintf(t, sizeof(t), "%s", in);
    char *dot = cut_ending ? strrchr(t, '.') : NULL;
    if (dot && dot != t) *dot = 0;
    int n = 0;
    for (const char *c = t; *c && n < on - 1 && n < max; c++) {
        char ch = isalnum((unsigned char)*c) || *c == '-' || *c == ' ' ? *c : '_';
        if ((ch == '_' || ch == ' ') && (!n || o[n - 1] == '_' || o[n - 1] == ' ')) continue;    /* no doubles, none in front */
        o[n++] = ch;
    }
    while (n && (o[n - 1] == '_' || o[n - 1] == ' ')) n--;
    o[n] = 0;
}

/* the name it would be saved as (with .mp4); the first that isn't taken in the output folder */
static void name_for(char *name, int nn)
{
    char stem[100], a[40], b[40];
    if (name_style == N_BOTH) {
        clean_name(a, sizeof(a), pick_v[0] ? base(pick_v) : "video", 28, 1);
        clean_name(b, sizeof(b), pick_a[0] ? base(pick_a) : "sound", 28, 1);
        snprintf(stem, sizeof(stem), "%s_%s", a[0] ? a : "video", b[0] ? b : "sound");
    } else if (name_style == N_DATE) {
        time_t t = time(NULL);
        struct tm tm;
        localtime_r(&t, &tm);
        strftime(stem, sizeof(stem), "st_%Y-%m-%d_%H%M", &tm);
    } else if (name_style == N_OWN) {
        clean_name(stem, sizeof(stem), own_name, 47, 0);
        if (!stem[0]) snprintf(stem, sizeof(stem), "untitled");
    } else snprintf(stem, sizeof(stem), "st");
    char path[900];
    for (int n = 1; n < 10000; n++) {
        if (name_style == N_NUMBER) snprintf(name, nn, "%s_%03d.mp4", stem, n);
        else if (n == 1) snprintf(name, nn, "%s.mp4", stem);
        else snprintf(name, nn, "%s_%d.mp4", stem, n);      /* already taken: a number goes on the end */
        snprintf(path, sizeof(path), "%s/%s", out_dir, name);
        if (access(path, F_OK) != 0) return;
    }
}

/* the same, looked up at most once a second for the screen */
static const char *name_shown(double now)
{
    static char shown[128], key[2000];
    static double at = -9;
    char k[2000];
    snprintf(k, sizeof(k), "%d|%s|%s|%s", name_style, own_name, pick_v, pick_a);
    if (strcmp(k, key) || now - at > 1) { name_for(shown, sizeof(shown)); snprintf(key, sizeof(key), "%s", k); at = now; }
    return shown;
}

static void start_save(void)
{
    if (job.busy == 1) return;
    if (!pick_v[0]) { say("Pick a video first"); return; }
    if (!pick_a[0]) { say("Pick a sound first"); return; }
    preview_stop();
    mkdir(out_dir, 0755);
    name_for(job.name, sizeof(job.name));
    snprintf(job.out, sizeof(job.out), "%s/%s", out_dir, job.name);
    snprintf(job.video, sizeof(job.video), "%s", pick_v);
    snprintf(job.audio, sizeof(job.audio), "%s", pick_a);
    job.fit = fit; job.offset_ms = offset_ms; job.loud = loud;
    job.done = job.cancel = 0; job.progress = 0; job.ok = 0; job.err[0] = 0;
    job.t0 = clock_now();
    pv.want = 0;
    nlog("saving %s: video %s, sound %s, %s, nudge %+d ms%s", job.name, job.video, job.audio, FIT_NAME[fit], offset_ms, loud ? ", louder" : "");
    if (pthread_create(&job.th, NULL, job_run, NULL) != 0) { say("Couldn't start saving"); return; }
    job.busy = 1;
}

static void job_tick(void)
{
    if (job.busy != 1 || !job.done) return;
    pthread_join(job.th, NULL);
    job.busy = 2;
    job.took = clock_now() - job.t0;
    if (job.ok) nlog("saved %s: %.1f s long, took %.1f s", job.out, job.dur, job.took);
    else nlog("not saved: %s", job.err);
    sync();
}

/* ---------- the screen state ---------- */

enum { S_NAME, S_LENGTH, S_NUDGE, S_LOUD, S_GO, S_COUNT };
enum { P_COUNT = 3 };      /* the PREVIEW page's rows: LENGTH, NUDGE and LOUDNESS, as on SAVE */

static void set_want(void)
{
    want_v = row[TAB_VIDEO];
    want_a = row[TAB_SOUND];
}

/* ---------- sending ---------- */

/* everything on the card, and the finished videos (looked up again each time) */
static void send_offer(void)
{
    static Item done[MAX_ITEMS];
    int n = 0;
    DIR *d = opendir(out_dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        char p[900];
        struct stat st;
        if (!ext_in(e->d_name, VEXT)) continue;
        snprintf(p, sizeof(p), "%s/%s", out_dir, e->d_name);
        if (stat(p, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 1000) add(done, &n, p, e->d_name, "", st.st_mtime, st.st_size);
    }
    if (d) closedir(d);
    qsort(done, n, sizeof(Item), newest_first);
    send_list_begin();
    for (int i = 0; i < n; i++) {
        send_list_add(SEND_DONE, done[i].path, "", done[i].size, done[i].when);
        free(done[i].path); free(done[i].name); free(done[i].folder);
    }
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < (k ? nauds : nvids); i++) {
            const Item *it = &(k ? auds : vids)[i];
            char dir[900];
            snprintf(dir, sizeof(dir), "%s", it->path);
            char *slash = strrchr(dir, '/');
            if (slash) *slash = 0;
            send_list_add(k ? SEND_SOUND : SEND_VIDEO, it->path, on_card(dir), it->size, it->when);
        }
    send_list_end();
}

static char send_err[100];
static double leave_until;

/* the web page is there only while this page is */
static void send_tick(void)
{
    if (tab != TAB_SEND) { if (send_on()) send_stop(); send_err[0] = 0; return; }
    if (send_on() || send_err[0]) return;
    send_offer();
    send_start(send_err, sizeof(send_err));
}

/* leaving cuts off a download, so that takes a second press */
static int may_leave(void)
{
    SendState st;
    if (tab != TAB_SEND || !send_on()) return 1;
    send_state(&st);
    if (!st.going || clock_now() < leave_until) return 1;
    leave_until = clock_now() + 3;
    say("Still sending. Press again to stop it");
    return 0;
}

static void choose(Item *it, int isv)
{
    pthread_mutex_lock(&mu);
    if (isv) { snprintf(pick_v, sizeof(pick_v), "%s", it->path); pick_vp = it->p; if (!it->probed) pick_vp.ok = -1; }
    else { snprintf(pick_a, sizeof(pick_a), "%s", it->path); pick_ap = it->p; if (!it->probed) pick_ap.ok = -1; }
    pthread_mutex_unlock(&mu);
}

/* refresh what's known about the chosen files (their length may arrive later) */
static void picks_tick(void)
{
    pthread_mutex_lock(&mu);
    for (int i = 0; i < nvids; i++) if (vids[i].probed && !strcmp(vids[i].path, pick_v)) pick_vp = vids[i].p;
    for (int i = 0; i < nauds; i++) if (auds[i].probed && !strcmp(auds[i].path, pick_a)) pick_ap = auds[i].p;
    pthread_mutex_unlock(&mu);
}

/* X on the SOUND page: hear it, or stop */
static void listen(void)
{
    if (!nauds) return;
    Item *it = &auds[row[TAB_SOUND]];
    if (play_on()) { play_stop(); return; }
    pthread_mutex_lock(&mu);
    int bad = it->probed && !it->p.ok;
    pthread_mutex_unlock(&mu);
    if (bad) { say("Can't play that one: %s", it->p.desc); return; }
    char err[100];
    if (!play_start(it->path, level_of(it->path), err, sizeof(err))) say("%s", err);
}

/* it only plays while its file is the highlighted one */
static void listen_tick(double now)
{
    char err[100];
    if (play_on() && !pv.on && (tab != TAB_SOUND || job.busy || !nauds || strcmp(play_path(), auds[row[TAB_SOUND]].path))) play_stop();
    if (play_tick(err, sizeof(err))) { say("%s", err); pv.want = 0; }     /* a problem: the preview doesn't go round again */
    int steps = volkeys_poll(now);       /* always read, so old presses don't pile up */
    if (steps && play_on_adapter()) say("Volume %d%%", play_volume(steps));
}

/* ---------- the highlighted video, playing in the still's place ---------- */

static struct { GLuint tex; int w, h, tw, th; double pos; } wv;      /* w is 0 until its first picture is there */

/* X on the VIDEO page: play it, or stop */
static void watch_x(void)
{
    if (watch_on()) { watch_stop(); return; }
    if (!nvids) return;
    Still *s = still_for(vids[row[TAB_VIDEO]].path);
    if (s && !s->w) { say("Can't play that one: %s", s->why); return; }
    wv.w = 0; wv.pos = 0;
    if (!watch_start(vids[row[TAB_VIDEO]].path, (int)(STILL_W * K), (int)(STILL_H * K))) say("Can't play that one");
}

/* it only plays while its file is the highlighted one; takes the picture that's due */
static void watch_tick(void)
{
    if (!watch_on()) return;
    if (!pv.on && (tab != TAB_VIDEO || job.busy || !nvids || strcmp(watch_path(), vids[row[TAB_VIDEO]].path))) { watch_stop(); return; }
    char why[60];
    if (watch_failed(why, sizeof(why))) {
        if (pv.on) { preview_stop(); pv.want = 0; }
        watch_stop();
        say("Can't play that one: %s", why);
        return;
    }
    int w, h;
    const uint8_t *px = watch_take(&w, &h, &wv.pos);
    if (!px) return;
    if (!wv.tex) glGenTextures(1, &wv.tex);
    glBindTexture(GL_TEXTURE_2D, wv.tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (w != wv.tw || h != wv.th) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        wv.tw = w; wv.th = h;
    } else glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    watch_give();
    wv.w = w; wv.h = h;
}

/* ---------- PREVIEW: the piece as it will be saved, picture and sound together ---------- */

#define PV_X 24                     /* the picture's place, in units */
#define PV_Y 74
#define PV_W 620
#define PV_H 465

/* how long the saved piece will be; 0 while that isn't known yet */
static double piece_len(void)
{
    if (pick_vp.ok != 1 || pick_ap.ok != 1 || pick_vp.dur <= 0 || pick_ap.dur <= 0) return 0;
    double a = pick_ap.dur + offset_ms / 1000.0, v = pick_vp.dur;
    double d = fit == FIT_VIDEO ? v : fit == FIT_AUDIO ? a : (a < v ? a : v);
    return d > 0 ? d : 0;
}

/* the picture follows the sound; what's heard now left the Brick a moment ago */
static double preview_clock(void)
{
    double t = play_pos() - .03;
    return t < 0 ? 0 : t;
}

static void preview_stop(void)
{
    if (pv.on) { play_stop(); watch_stop(); }
    pv.on = pv.dirty = pv.silent = 0;
}

static void preview_start(void)
{
    preview_stop();
    pv.len = piece_len();
    if (pv.len <= 0) return;
    char err[100];
    float lift = !loud ? 0 : level_known(pick_a) ? level_of(pick_a) : -1;
    wv.w = 0; wv.pos = 0;
    if (!play_piece(pick_a, lift, offset_ms / 1000.0, pv.len, err, sizeof(err))) {
        say("%s: showing the picture only", err);           /* no sound output: the picture on its own */
        if (watch_start(pick_v, (int)(PV_W * K), (int)(PV_H * K))) pv.on = pv.silent = 1;
        return;
    }
    if (!watch_follow(pick_v, (int)(PV_W * K), (int)(PV_H * K), preview_clock)) { play_stop(); say("Can't play that video"); return; }
    pv.on = 1;
}

/* a setting changed: it starts again with it, once the buttons rest a moment */
static void preview_changed(void) { if (pv.on) { pv.dirty = 1; pv.changed = clock_now(); } }

static void preview_tick(double now)
{
    if (tab != TAB_PREVIEW || job.busy) { preview_stop(); return; }
    int ready = pick_v[0] && pick_a[0] && piece_len() > 0;
    if (!pv.want || !ready) { preview_stop(); return; }
    if (!pv.on) { preview_start(); return; }
    if (pv.dirty && now - pv.changed > .35) { preview_start(); return; }
    if (!pv.silent && !play_on()) preview_start();          /* the end of the piece: round again */
}

static void nudge(int by)
{
    offset_ms += by;
    if (offset_ms > 60000) offset_ms = 60000;
    if (offset_ms < -60000) offset_ms = -60000;
}

/* ---------- typing a name: a small keyboard ---------- */

static const char *KB_ROW[] = { "1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm_" };
#define KB_ROWS 4
enum { K_CAPS, K_SPACE, K_DEL, K_DONE, K_ACTIONS };
static const char *KB_ACT[K_ACTIONS] = { "ABC", "space", "delete", "done" };
static struct { int on, r, c, caps; char text[48]; } kb;

static int kb_len(int r) { return r < KB_ROWS ? (int)strlen(KB_ROW[r]) : K_ACTIONS; }

static void kb_open(void)
{
    char now[128];
    name_for(now, sizeof(now));                 /* starts from the name it would have now */
    char *e = strrchr(now, '.');
    if (e) *e = 0;
    snprintf(kb.text, sizeof(kb.text), "%s", name_style == N_OWN ? own_name : now);
    kb.on = 1; kb.r = 1; kb.c = 0;
}

static void kb_type(char ch)
{
    size_t n = strlen(kb.text);
    if (n < sizeof(kb.text) - 1) { kb.text[n] = ch; kb.text[n + 1] = 0; }
}

static void kb_done(void)
{
    char c[48];
    clean_name(c, sizeof(c), kb.text, 47, 0);
    kb.on = 0;
    if (!c[0]) { say("No name typed: nothing changed"); return; }
    snprintf(own_name, sizeof(own_name), "%s", c);
    name_style = N_OWN;
    name_save();
}

static void kb_press(int b, int rep)
{
    int n = kb_len(kb.r);
    switch (b) {
    case B_UP: case B_DOWN: {
        int was = kb_len(kb.r);
        kb.r = (kb.r + (b == B_DOWN ? 1 : KB_ROWS)) % (KB_ROWS + 1);
        int now = kb_len(kb.r);
        if (now != was) kb.c = kb.c * now / was;          /* about the same place across */
        if (kb.c >= now) kb.c = now - 1;
        break;
    }
    case B_LEFT: kb.c = (kb.c + n - 1) % n; break;
    case B_RIGHT: kb.c = (kb.c + 1) % n; break;
    case B_A:
        if (kb.r < KB_ROWS) { char ch = KB_ROW[kb.r][kb.c]; kb_type(kb.caps && isalpha((unsigned char)ch) ? (char)toupper((unsigned char)ch) : ch); }
        else if (rep) break;
        else if (kb.c == K_CAPS) kb.caps = !kb.caps;
        else if (kb.c == K_SPACE) kb_type(' ');
        else if (kb.c == K_DEL) { size_t l = strlen(kb.text); if (l) kb.text[l - 1] = 0; }
        else kb_done();
        break;
    case B_B: { size_t l = strlen(kb.text); if (l) kb.text[l - 1] = 0; else if (!rep) kb.on = 0; break; }   /* empty: B leaves */
    case B_X: if (!rep) kb_type(' '); break;
    case B_Y: if (!rep) kb.caps = !kb.caps; break;
    case B_START: if (!rep) kb_done(); break;
    case B_SELECT: case B_MENU: if (!rep) kb.on = 0; break;
    }
}

/* the settings that are on both PREVIEW and SAVE */
static void setting(int which, int d, int rep, int b)
{
    if (which == S_NAME && !rep) { name_style = (name_style + N_COUNT + d) % N_COUNT; name_save(); }
    else if (which == S_LENGTH && !rep) { fit = (fit + FIT_COUNT + d) % FIT_COUNT; preview_changed(); }
    else if (which == S_NUDGE) {
        double h = clock_now() - held_since[b];
        nudge(d * (h > 2.5 ? 100 : h > 1.2 ? 50 : 10));
        preview_changed();
    } else if (which == S_LOUD && !rep) { loud = !loud; preview_changed(); }
}

static void press(int b, int rep)
{
    if (b < 0) return;
    if (!rep) { held[b] = 1; held_since[b] = repeat_at[b] = clock_now(); }
    if (b == B_L3) { if (!rep) light_next(); return; }
    if (kb.on) { kb_press(b, rep); return; }
    if (job.busy == 1) {                              /* while saving: only B (stop) */
        if (b == B_B && !rep) { job.cancel = 1; say("Stopping..."); }
        return;
    }
    if (job.busy == 2) {                              /* the result: any button closes it */
        if (!rep && b == B_R1 && job.ok) { job.busy = 0; tab = TAB_SEND; return; }
        if (!rep && (b == B_A || b == B_B || b == B_START)) {
            job.busy = 0;                             /* (finished videos aren't in the lists, so no new look needed) */
        }
        return;
    }
    int n = tab == TAB_VIDEO ? nvids : tab == TAB_SOUND ? nauds : tab == TAB_PREVIEW ? P_COUNT : tab == TAB_SAVE ? S_COUNT : 0;
    int which = tab == TAB_SAVE ? row[tab] : tab == TAB_PREVIEW ? row[tab] + S_LENGTH : -1;   /* the setting that's highlighted */
    switch (b) {
    case B_L1: if (!rep && may_leave()) { tab = (tab + TAB_COUNT - 1) % TAB_COUNT; if (tab == TAB_PREVIEW) pv.want = 1; } break;
    case B_R1: if (!rep && may_leave()) { tab = (tab + 1) % TAB_COUNT; if (tab == TAB_PREVIEW) pv.want = 1; } break;
    case B_UP: if (n) row[tab] = (row[tab] + n - 1) % n; break;
    case B_DOWN: if (n) row[tab] = (row[tab] + 1) % n; break;
    case B_LEFT: case B_RIGHT: {
        int d = b == B_RIGHT ? 1 : -1;
        if (which >= 0) setting(which, d, rep, b);
        else if ((tab == TAB_VIDEO || tab == TAB_SOUND) && n && !rep) {   /* a page at a time */
            row[tab] += d * 10;
            if (row[tab] < 0) row[tab] = 0;
            if (row[tab] >= n) row[tab] = n - 1;
        }
        break;
    }
    case B_A:
        if (rep) break;
        if ((tab == TAB_VIDEO && nvids) || (tab == TAB_SOUND && nauds)) {
            Item *it = &(tab == TAB_VIDEO ? vids : auds)[row[tab]];
            if (it->probed && !it->p.ok) { say("Can't use that one: %s", it->p.desc); break; }
        }
        if (tab == TAB_VIDEO && nvids) {
            choose(&vids[row[tab]], 1);
            say("Video: %s", vids[row[tab]].name);
            tab = pick_a[0] ? TAB_PREVIEW : TAB_SOUND;
            pv.want = 1;                              /* both chosen: the preview starts by itself */
        } else if (tab == TAB_SOUND && nauds) {
            choose(&auds[row[tab]], 0);
            say("Sound: %s", auds[row[tab]].name);
            tab = pick_v[0] ? TAB_PREVIEW : TAB_VIDEO;
            pv.want = 1;
        } else if (tab == TAB_PREVIEW) {
            pv.want = !pv.want;
        } else if (tab == TAB_SAVE) {
            if (row[tab] == S_GO) start_save();
            else if (row[tab] == S_NAME) kb_open();
            else if (row[tab] == S_LENGTH) fit = (fit + 1) % FIT_COUNT;
            else if (row[tab] == S_LOUD) loud = !loud;
            else row[tab] = S_GO;
        }
        break;
    case B_B: if (!rep && tab > 0 && may_leave()) { tab--; if (tab == TAB_PREVIEW) pv.want = 1; } break;
    case B_X:
        if (rep) break;
        if (tab == TAB_SAVE) { offset_ms = 0; say("Nudge back to 0"); }
        else if (tab == TAB_PREVIEW) pv.want = !pv.want;
        else if (tab == TAB_SOUND) listen();
        else if (tab == TAB_VIDEO) watch_x();
        break;
    case B_Y: if (!rep && tab != TAB_SAVE && tab != TAB_PREVIEW) { scan(); if (tab == TAB_SEND) { send_err[0] = 0; send_offer(); } say("Looked through the card again: %d videos, %d sounds", nvids, nauds); } break;
    case B_START: if (!rep && tab != TAB_SEND) start_save(); break;
    }
    set_want();
}

static void release(int b) { if (b >= 0) held[b] = 0; }

/* holding a direction repeats it */
static void repeats(double now)
{
    static const int rb[] = { B_UP, B_DOWN, B_LEFT, B_RIGHT };
    for (int i = 0; i < 4; i++) {
        int b = rb[i];
        if (!held[b] || now - held_since[b] < .35) continue;
        double gap = (b == B_LEFT || b == B_RIGHT) && (tab == TAB_SAVE || tab == TAB_PREVIEW) && !kb.on ? .05 : .07;
        if (now - repeat_at[b] >= gap) { repeat_at[b] = now; press(b, 1); }
    }
    if (held[B_L2] && held[B_R2] && now - (held_since[B_L2] > held_since[B_R2] ? held_since[B_L2] : held_since[B_R2]) > .8) {
        if (job.busy == 1) job.cancel = 1;
        running = 0;
    }
}

/* ---------- input ---------- */

static int swap_label(int b)
{
    if (!nintendo_labels) return b;
    switch (b) { case B_A: return B_B; case B_B: return B_A; case B_X: return B_Y; case B_Y: return B_X; }
    return b;
}

static int key_to_btn(SDL_Keycode k)
{
    switch (k) {
    case SDLK_UP: return B_UP;   case SDLK_DOWN: return B_DOWN;
    case SDLK_LEFT: return B_LEFT; case SDLK_RIGHT: return B_RIGHT;
    case SDLK_z: return B_A; case SDLK_x: return B_B; case SDLK_a: return B_X; case SDLK_s: return B_Y;
    case SDLK_q: return B_L1; case SDLK_w: return B_R1; case SDLK_1: return B_L2; case SDLK_2: return B_R2;
    case SDLK_RETURN: return B_START; case SDLK_BACKSPACE: return B_SELECT; case SDLK_m: return B_MENU;
    case SDLK_l: return B_L3;
    case SDLK_ESCAPE: running = 0; return -1;
    }
    return -1;
}

static int cbutton_to_btn(int cb)
{
    switch (cb) {
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return B_UP;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return B_DOWN;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return B_LEFT;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return B_RIGHT;
    case SDL_CONTROLLER_BUTTON_A: return swap_label(B_A);
    case SDL_CONTROLLER_BUTTON_B: return swap_label(B_B);
    case SDL_CONTROLLER_BUTTON_X: return swap_label(B_X);
    case SDL_CONTROLLER_BUTTON_Y: return swap_label(B_Y);
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return B_L1;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return B_R1;
    case SDL_CONTROLLER_BUTTON_START: return B_START;
    case SDL_CONTROLLER_BUTTON_BACK: return B_SELECT;
    case SDL_CONTROLLER_BUTTON_GUIDE: return B_MENU;
    case SDL_CONTROLLER_BUTTON_LEFTSTICK: return B_L3;
    }
    return -1;
}

static void trigger(int b, int value)
{
    if (value > 16000 && !held[b]) press(b, 0);
    else if (value < 8000 && held[b]) release(b);
}

static void pad_raw_event(const SDL_Event *e)
{
    for (int p = 0; p < B_COUNT; p++) {
        const Src *m = &pmap[p];
        if (e->type == SDL_JOYBUTTONDOWN || e->type == SDL_JOYBUTTONUP) {
            if (m->type != SRC_BTN || m->idx != e->jbutton.button) continue;
            if (e->type == SDL_JOYBUTTONDOWN) press(p, 0); else release(p);
        } else if (e->type == SDL_JOYHATMOTION) {
            if (m->type != SRC_HAT || m->idx != e->jhat.hat) continue;
            int on = (e->jhat.value & m->val) != 0;
            if (on && !held[p]) press(p, 0);
            else if (!on && held[p]) release(p);
        } else if (e->type == SDL_JOYAXISMOTION) {
            if (m->type != SRC_AXIS || m->idx != e->jaxis.axis) continue;
            float v = (float)(e->jaxis.value - m->base) * (float)m->val / 32767.f;
            if (v > .5f && !held[p]) press(p, 0);
            else if (v < .25f && held[p]) release(p);
        }
    }
}

/* ---------- drawing ---------- */

static void R(float x, float y, float w, float h, uint32_t c) { hud_rect(x * K, y * K, w * K, h * K, c); }
static void F(float x, float y, float w, float h, uint32_t c) { hud_frame(x * K, y * K, w * K, h * K, K, c); }
static float T(float x, float y, float s, uint32_t c, const char *str) { return hud_text(x * K, y * K, s * K, c, str) / K; }
static float TW(float s, const char *str) { return hud_text_w(s * K, str) / K; }
static void TR(float x, float y, float s, uint32_t c, const char *str) { T(x - TW(s, str), y, s, c, str); }

static void fit_text(char *b, float size, float w)
{
    int n = (int)(w / (TW(size * 10, "M") / 10));
    if (n < 3) n = 3;
    if ((int)strlen(b) > n) { b[n] = 0; b[n - 1] = b[n - 2] = '.'; }
}

static void mmss(char *b, int n, double s)
{
    if (s <= 0) { snprintf(b, n, "-:--"); return; }
    int t = (int)(s + .5);
    if (t >= 3600) snprintf(b, n, "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60);
    else snprintf(b, n, "%d:%02d", t / 60, t % 60);
}

static const char *base(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }

static void draw_list(float W, int isv, Item *list, int n, int r, const char *pick, uint32_t mark, const char *letter, const char *empty1, const char *empty2)
{
    char b[1000];
    float lx = 24, lw = W - 48 - 340, rh = 40, sx = W - 24 - 316;
    int vis = 15;
    if (!n) {
        T(lx, 100, 26, C_TEXT, empty1);
        T(lx, 150, 20, C_DIM, empty2);
        T(lx, 182, 20, C_DIM, "Then press Y to look through the card again.");
        return;
    }
    int top = r - vis / 2;
    if (top > n - vis) top = n - vis;
    if (top < 0) top = 0;
    pthread_mutex_lock(&mu);
    for (int i = top; i < n && i < top + vis; i++) {
        float y = 74 + (i - top) * rh;
        int s = i == r, chosen = !strcmp(list[i].path, pick);
        int bad = list[i].probed && !list[i].p.ok;
        if (s) { R(lx - 8, y, lw + 16, rh - 2, 0xffb02e30u); R(lx - 8, y, 4, rh - 2, C_AMBER); }
        float nx = lx + 8;
        if (chosen) { R(nx, y + 7, 24, 24, mark); T(nx + 5.5f, y + 7, 22, 0x0b0b0cff, letter); nx += 32; }
        if (list[i].probed) mmss(b, sizeof(b), list[i].p.dur); else snprintf(b, sizeof(b), "...");
        if (bad) snprintf(b, sizeof(b), "can't use");
        float dw = TW(18, b);
        TR(lx + lw - 4, y + 9, 18, bad ? C_RED : C_DIM, b);
        float room = lw - (nx - lx) - dw - 24;
        snprintf(b, sizeof(b), "%s", list[i].name);
        fit_text(b, 22, room * .66f);
        float w = T(nx, y + 6, 22, bad ? C_DIM : s ? C_AMBER : C_TEXT, b);
        snprintf(b, sizeof(b), "%s", list[i].folder);
        fit_text(b, 15, room - w - 14);
        if (room - w - 14 > 40) T(nx + w + 14, y + 11, 15, 0x8e8c85ff, b);
    }
    if (n > vis) { R(lx + lw + 12, 74, 4, vis * rh, 0x26262aff); R(lx + lw + 12, 74 + (float)top / n * vis * rh, 4, (float)vis / n * vis * rh, C_DIM); }
    /* about the highlighted one */
    Item *it = &list[r];
    float y = 84;
    F(sx - 14, 74, 330, isv ? 470 : 372, C_LINE);
    if (isv) {
        Still *s = still_for(it->path);
        float bx = sx;
        int me = watch_on() && !strcmp(watch_path(), it->path);
        R(bx, y, STILL_W, STILL_H, 0x000000ff);
        if (me && wv.w) {
            float w = wv.w / K, h = wv.h / K;
            hud_image(wv.tex, (int)((bx + (STILL_W - w) / 2) * K), (int)((y + (STILL_H - h) / 2) * K), wv.w, wv.h);
            float part = it->probed && it->p.dur > 0 ? (float)(wv.pos / it->p.dur) : 0;
            if (part > 1) part = 1;
            R(sx, y + STILL_H + 4, STILL_W, 5, 0x1c1c20ff);
            R(sx, y + STILL_H + 4, STILL_W * part, 5, C_TEAL);
        } else if (s && s->w) {
            float w = s->w / K, h = s->h / K;
            hud_image(s->tex, (int)((bx + (STILL_W - w) / 2) * K), (int)((y + (STILL_H - h) / 2) * K), s->w, s->h);
        } else {
            const char *m = s ? s->why : "...";
            T(bx + (STILL_W - TW(17, m)) / 2, y + STILL_H / 2 - 10, 17, C_DIM, m);
        }
        if (!s || s->w) T(sx, 508, 20, me ? C_TEAL : C_TEXT, me ? "X  stop" : "X  play");
        y += STILL_H + 16;
    }
    snprintf(b, sizeof(b), "%s", it->name); fit_text(b, 20, 300); T(sx, y, 20, C_WHITE, b); y += 36;
    if (it->probed) {
        mmss(b, sizeof(b), it->p.dur); T(sx, y, 34, it->p.ok ? C_AMBER : C_DIM, b); y += 52;
        snprintf(b, sizeof(b), "%s", it->p.desc); fit_text(b, 17, 300); T(sx, y, 17, it->p.ok ? C_TEXT : C_RED, b); y += 30;
    } else { T(sx, y, 20, C_DIM, "looking..."); y += 82; }
    T(sx, y, 15, C_DIM, "FOLDER"); y += 22;
    snprintf(b, sizeof(b), "%s", it->path);
    char *slash = strrchr(b, '/'); if (slash) *slash = 0;
    const char *shown = on_card(b);
    char sh[1000];
    if (!shown[0]) shown = "(top of the card)";
    int room = (int)(300 / TW(17, "M"));
    if ((int)strlen(shown) > room) snprintf(sh, sizeof(sh), "..%s", shown + strlen(shown) - room + 2);   /* keep the end */
    else snprintf(sh, sizeof(sh), "%s", shown);
    T(sx, y, 17, C_TEXT, sh);
    if (!isv) {
        float db = level_of(it->path);
        if (db >= 4) {
            T(sx, 272, 17, C_AMBER, "A quiet one");
            T(sx, 296, 15, C_DIM, "X plays it louder than it is");
        }
        int me = play_on() && !strcmp(play_path(), it->path);
        y = 336;
        if (me) {
            double d = it->probed ? it->p.dur : 0, at = play_pos();
            float part = d > 0 ? (float)(at / d) : 0;
            if (part > 1) part = 1;
            R(sx, y, STILL_W, 12, 0x1c1c20ff);
            R(sx, y, STILL_W * part, 12, C_TEAL);
            mmss(b, sizeof(b), at < .5 ? .01 : at); TR(sx + STILL_W, y + 30, 20, C_TEAL, b);
        } else R(sx, y, STILL_W, 1, C_LINE);
        if (!it->probed || it->p.ok) T(sx, y + 30, 20, me ? C_TEAL : C_TEXT, me ? "X  stop" : "X  listen");
    }
    pthread_mutex_unlock(&mu);
}

static const char *FIT_SHORT[FIT_COUNT] = { "sound cut or filled to the video", "video loops to fit the sound", "ends with the shorter one" };

/* one setting's row (on SAVE and PREVIEW): label, < value >, a line under it */
static void draw_setting(int which, float x, float y, float w, float h, int sel, float vsize, float nsize, int compact)
{
    char b[300];
    static const char *labels[S_COUNT] = { "NAME", "LENGTH", "NUDGE", "LOUDNESS", "" };
    if (sel) { R(x - 16, y, w + 32, h, 0xffb02e20u); R(x - 16, y, 4, h, C_AMBER); }
    float vx = compact ? x : x + 190, vy = compact ? y + 30 : y + 6, ny = compact ? y + 30 + vsize + 10 : y + 44, nw = compact ? w : w - 190;
    T(x, y + 12, 17, sel ? C_AMBER : C_DIM, labels[which]);
    const char *note = "";
    uint32_t ncol = C_DIM;
    if (which == S_NAME) {
        snprintf(b, sizeof(b), "<  %s  >", NAME_STYLE[name_style]);
        T(vx, vy, vsize, sel ? C_WHITE : C_TEXT, b);
        return;     /* its line is drawn by draw_save, it needs the time */
    } else if (which == S_LENGTH) {
        snprintf(b, sizeof(b), "<  %s  >", FIT_NAME[fit]);
        note = compact ? FIT_SHORT[fit] : FIT_SAYS[fit];
    } else if (which == S_NUDGE) {
        snprintf(b, sizeof(b), "<  %+.2f s  >", offset_ms / 1000.0);
        note = offset_ms > 0 ? (compact ? "sound starts later" : "Sound starts later than the picture   (X: back to 0)")
             : offset_ms < 0 ? (compact ? "sound earlier, its start cut" : "Sound starts earlier (its start is cut)   (X: back to 0)")
             : (compact ? "together   (hold to move faster)" : "Sound and picture start together   (hold to move faster)");
    } else {
        int known = pick_a[0] && level_known(pick_a);
        float db = known ? level_of(pick_a) : 0;
        snprintf(b, sizeof(b), "%s", loud ? "<  Louder  >" : "<  As it is  >");
        static char nb[120];
        if (!pick_a[0]) snprintf(nb, sizeof(nb), "%s", loud ? "Lifts a quiet sound to a good level" : "The sound keeps its own level");
        else if (!known) snprintf(nb, sizeof(nb), "Listening to how loud it is...");
        else if (db < 1) snprintf(nb, sizeof(nb), "Loud enough already%s", loud ? ": nothing changes" : "");
        else if (loud) snprintf(nb, sizeof(nb), "Lifted by %.0f dB (your file isn't changed)", db);
        else if (db >= 4) { snprintf(nb, sizeof(nb), "A quiet one: Louder lifts it %.0f dB", db); ncol = C_AMBER; }
        else snprintf(nb, sizeof(nb), "The sound keeps its own level");
        note = nb;
    }
    T(vx, vy, vsize, sel ? C_WHITE : C_TEXT, b);
    snprintf(b, sizeof(b), "%s", note); fit_text(b, nsize, nw);
    T(vx, ny, nsize, ncol, b);
}

static void draw_save(float W, double now)
{
    char b[1000], c[64];
    float lx = 40, vx = 230, y = 80, rw = W - 2 * lx;
    int r = row[TAB_SAVE];
    /* what's going in */
    T(lx, y + 4, 17, C_DIM, "VIDEO");
    if (pick_v[0]) {
        snprintf(b, sizeof(b), "%s", base(pick_v)); fit_text(b, 22, W - vx - 180); T(vx, y, 22, C_TEXT, b);
        mmss(c, sizeof(c), pick_vp.dur); TR(W - 40, y + 2, 20, C_TEAL, c);
    } else T(vx, y, 22, C_DIM, "none yet: L1 to pick one");
    y += 38;
    T(lx, y + 4, 17, C_DIM, "SOUND");
    if (pick_a[0]) {
        snprintf(b, sizeof(b), "%s", base(pick_a)); fit_text(b, 22, W - vx - 180); T(vx, y, 22, C_TEXT, b);
        mmss(c, sizeof(c), pick_ap.dur); TR(W - 40, y + 2, 20, C_AMBER, c);
    } else T(vx, y, 22, C_DIM, "none yet: L1 to pick one");
    y += 52;
    R(lx - 16, y - 12, rw + 32, 1, C_LINE);

    /* the choices */
    const float rh = 80;
    for (int i = 0; i < S_COUNT; i++) {
        float ry = y + i * rh;
        int sel = i == r;
        if (i == S_GO) {
            int ready = pick_v[0] && pick_a[0];
            uint32_t col = !ready ? C_LINE : sel ? C_AMBER : 0x8a6a2aff;
            R(lx - 16, ry, rw + 32, 64, sel && ready ? 0xffb02e30u : 0);
            F(lx - 16, ry, rw + 32, 64, col);
            const char *m = ready ? "SAVE  -  press A" : "pick a video and a sound first";
            T(W / 2 - TW(28, m) / 2, ry + 15, 28, ready ? (sel ? C_AMBER : C_TEXT) : C_DIM, m);
            continue;
        }
        draw_setting(i, lx, ry, rw, rh - 6, sel, 26, 17, 0);
        if (i == S_NAME) {
            snprintf(b, sizeof(b), "%s", name_shown(now)); fit_text(b, 17, rw - 190 - 150);
            float w = T(vx, ry + 44, 17, C_TEAL, b);
            T(vx + w + 16, ry + 44, 17, C_DIM, sel ? "A: type your own" : "");
        }
    }
    y += S_GO * rh + 78;
    /* how long, and how good */
    double d = piece_len();
    if (d > 0) {
        mmss(c, sizeof(c), d);
        snprintf(b, sizeof(b), "About %s long.   Picture copied exactly, nothing lost.   Sound: AAC %d kbps.", c, STITCH_KBPS);
    } else snprintf(b, sizeof(b), "Picture copied exactly, nothing lost.   Sound: AAC %d kbps.", STITCH_KBPS);
    fit_text(b, 17, rw);
    T(W / 2 - TW(17, b) / 2, y, 17, C_DIM, b);
}

static void draw_preview(float W, double now)
{
    (void)now;
    char b[200], c[32], e[32];
    float px = PV_X, py = PV_Y, rx = PV_X + PV_W + 30, rw = W - rx - 24;
    R(px, py, PV_W, PV_H, 0x000000ff);
    int ready = pick_v[0] && pick_a[0];
    double len = piece_len();
    if (!ready || len <= 0) {
        const char *m = !pick_v[0] ? "Pick a video first (L1)" : !pick_a[0] ? "Pick a sound first (L1)"
                       : pick_ap.ok == 1 && pick_ap.dur > 0 && pick_vp.dur > 0 ? "The nudge cuts off the whole sound" : "Looking at the files...";
        T(px + (PV_W - TW(22, m)) / 2, py + PV_H / 2 - 14, 22, C_DIM, m);
    } else if (pv.on && wv.w) {
        float w = wv.w / K, h = wv.h / K;
        hud_image(wv.tex, (int)((px + (PV_W - w) / 2) * K), (int)((py + (PV_H - h) / 2) * K), wv.w, wv.h);
    } else {
        Still *s = still_for(pick_v);
        if (s && s->w) {        /* the still from the VIDEO page, until it plays */
            float w = s->w / K, h = s->h / K, k = w / h > (float)PV_W / PV_H ? PV_W / w : PV_H / h;
            hud_image(s->tex, (int)((px + (PV_W - w * k) / 2) * K), (int)((py + (PV_H - h * k) / 2) * K), (int)(w * k * K), (int)(h * k * K));
        }
        const char *m = pv.want ? "starting..." : "X  play";
        float tw = TW(24, m) + 40;
        R(px + (PV_W - tw) / 2, py + PV_H / 2 - 24, tw, 48, 0x09090ae0u);
        T(px + (PV_W - tw) / 2 + 20, py + PV_H / 2 - 13, 24, pv.want ? C_DIM : C_WHITE, m);
    }
    /* where it is in the piece */
    double at = pv.on && !pv.silent ? preview_clock() : 0;
    if (at > len) at = len;
    float by = py + PV_H + 12;
    R(px, by, PV_W, 8, 0x1c1c20ff);
    if (offset_ms > 0 && len > 0) R(px, by, PV_W * (float)(offset_ms / 1000.0 / len > 1 ? 1 : offset_ms / 1000.0 / len), 8, 0x3a3a40ff);   /* silence in front */
    if (len > 0) R(px, by, PV_W * (float)(at / len), 8, C_TEAL);
    mmss(c, sizeof(c), at < .5 ? .01 : at); mmss(e, sizeof(e), len);
    snprintf(b, sizeof(b), "%s / %s", pv.on ? c : "0:00", e);
    T(px, by + 18, 20, pv.on ? C_TEAL : C_DIM, b);
    TR(px + PV_W, by + 18, 20, pv.on ? C_TEAL : C_TEXT, pv.on ? "X  stop" : "X  play");
    if (pv.dirty) T(px + 170, by + 20, 17, C_DIM, "starting again...");

    /* the quick changes */
    for (int i = 0; i < P_COUNT; i++)
        draw_setting(S_LENGTH + i, rx, PV_Y + i * 110, rw, 100, row[TAB_PREVIEW] == i, 22, 15, 1);
    float y = PV_Y + P_COUNT * 110 + 20;
    R(rx - 16, y - 10, rw + 32, 1, C_LINE);
    T(rx, y + 6, 17, C_DIM, "Changes start it again.");
    T(rx, y + 32, 17, C_DIM, "What you see is what's saved.");
    T(rx, y + 74, 20, C_AMBER, "START  save it");
    snprintf(b, sizeof(b), "as %s", name_shown(now)); fit_text(b, 15, rw);
    T(rx, y + 104, 15, C_TEAL, b);
}

static void draw_kb(float W)
{
    char b[80];
    float w = 760, x = W / 2 - w / 2, y = 150, h = 470;
    R(0, 0, W, 768, 0x000000b0u);
    R(x, y, w, h, 0x09090afau);
    F(x, y, w, h, C_AMBER);
    T(x + 30, y + 22, 20, C_AMBER, "NAME THE VIDEO");
    R(x + 30, y + 58, w - 60, 48, 0x1c1c20ff);
    snprintf(b, sizeof(b), "%s", kb.text); fit_text(b, 26, w - 140);
    float tw = T(x + 44, y + 66, 26, C_WHITE, b);
    if ((int)(clock_now() * 2) % 2 == 0) R(x + 46 + tw, y + 68, 3, 28, C_AMBER);
    TR(x + w - 44, y + 74, 17, C_DIM, ".mp4");
    float ky = y + 126, kw = (w - 60) / 10.f, kh = 52;
    for (int r = 0; r <= KB_ROWS; r++) {
        int n = kb_len(r);
        float cw = r < KB_ROWS ? kw : (w - 60) / K_ACTIONS;
        for (int c = 0; c < n; c++) {
            float cx = x + 30 + c * cw, cy = ky + r * (kh + 6);
            int sel = kb.r == r && kb.c == c;
            R(cx + 2, cy, cw - 4, kh, sel ? 0xffb02e40u : 0x1c1c20ff);
            if (sel) F(cx + 2, cy, cw - 4, kh, C_AMBER);
            if (r < KB_ROWS) {
                char ch = KB_ROW[r][c];
                b[0] = kb.caps && isalpha((unsigned char)ch) ? (char)toupper((unsigned char)ch) : ch; b[1] = 0;
            } else snprintf(b, sizeof(b), "%s", c == K_CAPS && kb.caps ? "abc" : KB_ACT[c]);
            float sz = r < KB_ROWS ? 26 : 20;
            T(cx + (cw - TW(sz, b)) / 2, cy + (kh - sz) / 2 - 2, sz, sel ? C_WHITE : C_TEXT, b);
        }
    }
    T(x + 30, y + h - 34, 16, C_DIM, "A type   B delete   X space   Y capitals   START done");
}

static void draw_send(float W, double now)
{
    static uint8_t qr[QR_N][QR_N];
    static char qr_of[64];
    char b[200];
    const char *url = send_url(now);
    float side = 400, x = 40, y = 92, tx = x + side + 44;
    SendState st;
    if (!send_on() || !url[0]) {
        T(x, 110, 30, C_TEXT, send_on() ? "No Wi-Fi right now" : send_err[0] ? send_err : "...");
        T(x, 170, 20, C_DIM, send_on() ? "Turn Wi-Fi on in the Brick's own settings, then come back here."
                                       : "Press Y to try again.");
        if (send_on()) T(x, 202, 20, C_DIM, "This page shows the code as soon as there's a connection.");
        return;
    }
    if (strcmp(url, qr_of)) { if (!qr_make(url, qr)) memset(qr, 0, sizeof(qr)); snprintf(qr_of, sizeof(qr_of), "%s", url); }
    /* whole screen pixels, so every square is as sharp as can be */
    int one = (int)(side * K) / (QR_N + 8), x0 = (int)(x * K), y0 = (int)(y * K), all = one * (QR_N + 8);
    hud_rect(x0, y0, all, all, 0xffffffffu);
    for (int r = 0; r < QR_N; r++)
        for (int c = 0; c < QR_N; c++) {
            int n = 0;
            while (c + n < QR_N && qr[r][c + n]) n++;
            if (n) hud_rect(x0 + (c + 4) * one, y0 + (r + 4) * one, n * one, one, 0x000000ffu);
            c += n;
        }
    send_state(&st);
    T(tx, y, 26, C_AMBER, "Send to your iPad");
    T(tx, y + 54, 19, C_TEXT, "1. Same Wi-Fi as the Brick");
    T(tx, y + 88, 19, C_TEXT, "2. Scan this with the camera");
    T(tx, y + 122, 19, C_TEXT, "3. Tap Download");
    T(tx, y + 176, 15, C_DIM, "OR TYPE THIS IN SAFARI");
    snprintf(b, sizeof(b), "%s", url + 7);              /* without the http:// */
    float s = 26, room = W - tx - 24;
    if (TW(s, b) > room) s *= room / TW(s, b);
    T(tx, y + 200, s, C_TEAL, b);
    T(tx, y + 262, 15, C_DIM, "Only this Wi-Fi can reach it, and only");
    T(tx, y + 284, 15, C_DIM, "with the code, while this page is open.");
    T(tx, y + 306, 15, C_DIM, "Your files are never changed.");

    float ay = y + side + 24, aw = W - 2 * x;
    R(x, ay - 12, aw, 1, C_LINE);
    if (st.going) {
        for (int i = 0; i < st.going && i < SEND_SHOW; i++) {
            float ry = ay + i * 50;
            snprintf(b, sizeof(b), "%s", st.now[i].name); fit_text(b, 20, aw - 100);
            T(x, ry, 20, C_WHITE, b);
            snprintf(b, sizeof(b), "%d%%", (int)(st.now[i].part * 100)); TR(x + aw, ry, 20, C_AMBER, b);
            R(x, ry + 30, aw, 8, 0x1c1c20ff);
            R(x, ry + 30, aw * st.now[i].part, 8, C_AMBER);
        }
    } else if (st.sent) {
        snprintf(b, sizeof(b), "Sent: %s", st.last); fit_text(b, 22, aw);
        T(x, ay + 8, 22, C_TEAL, b);
        if (st.sent > 1) { snprintf(b, sizeof(b), "%d files so far", st.sent); T(x, ay + 44, 17, C_DIM, b); }
    } else T(x, ay + 8, 20, st.seen ? C_TEAL : C_DIM, st.seen ? "Connected. Pick something to download over there" : "Waiting for someone to open the page...");
}

static void draw_job(float W)
{
    char b[300], c[64];
    float w = 640, x = W / 2 - w / 2, y = 250, h = 240;
    R(0, 0, W, 768, 0x000000a0u);
    R(x, y, w, h, 0x09090afau);
    if (job.busy == 1) {
        F(x, y, w, h, C_AMBER);
        T(x + 40, y + 34, 30, C_AMBER, job.cancel ? "STOPPING" : "SAVING");
        snprintf(b, sizeof(b), "%s", job.name); fit_text(b, 20, w - 280);
        TR(x + w - 40, y + 40, 20, C_DIM, b);
        R(x + 40, y + 104, w - 80, 26, 0x1c1c20ff);
        R(x + 40, y + 104, (w - 80) * job.progress, 26, C_AMBER);
        snprintf(b, sizeof(b), "%d%%", (int)(job.progress * 100));
        T(x + 40, y + 146, 20, C_TEXT, b);
        TR(x + w - 40, y + 186, 18, C_DIM, "B to stop");
    } else {
        F(x, y, w, h, job.ok ? C_TEAL : C_RED);
        if (job.ok) {
            T(x + 40, y + 34, 30, C_TEAL, "SAVED");
            mmss(c, sizeof(c), job.dur);
            snprintf(b, sizeof(b), "%s   %s long", job.name, c); fit_text(b, 24, w - 80);
            T(x + 40, y + 92, 24, C_WHITE, b);
            snprintf(b, sizeof(b), "in Apps/STITCH/%s", out_dir);
            T(x + 40, y + 132, 18, C_TEXT, b);
            snprintf(b, sizeof(b), "took %.0f s", job.took < 1 ? 1 : job.took);
            T(x + 40, y + 160, 16, C_DIM, b);
        } else {
            T(x + 40, y + 34, 30, C_RED, strcmp(job.err, "Stopped") ? "NOT SAVED" : "STOPPED");
            snprintf(b, sizeof(b), "%s", job.err); fit_text(b, 20, w - 80);
            T(x + 40, y + 96, 20, C_WHITE, b);
            T(x + 40, y + 132, 16, C_DIM, "Nothing was written. Details are in stitch-log.txt.");
        }
        if (job.ok) T(x + 40, y + 196, 18, C_TEAL, "R1  send it to your iPad");
        TR(x + w - 40, y + 196, 18, C_DIM, "A  OK");
    }
}

static void draw(int sw, int sh, double now)
{
    K = sh / 768.f;
    float W = sw / K;
    char b[200];
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, sw, sh);
    glClearColor(.035f, .035f, .04f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    hud_begin(sw, sh);
    R(0, 0, W, 58, C_PANEL); R(0, 58, W, 1, C_LINE);
    float x = T(24, 13, 30, C_AMBER, "STITCH") + 24;
    x += T(x + 10, 27, 14, C_DIM, VERSION) + 34;
    for (int t = 0; t < TAB_COUNT; t++) {
        int on = t == tab;
        float w = TW(20, TAB_NAME[t]) + 32;
        if (on) { R(x, 10, w, 38, 0xffb02e30u); R(x, 46, w, 2, C_AMBER); }
        int done = (t == TAB_VIDEO && pick_v[0]) || (t == TAB_SOUND && pick_a[0]);
        T(x + 16, 19, 20, on ? C_AMBER : done ? C_TEXT : C_DIM, TAB_NAME[t]);
        if (done) R(x + w - 10, 16, 6, 6, t == TAB_VIDEO ? C_TEAL : C_AMBER);
        x += w + 8;
    }
    if (tab == TAB_VIDEO) { snprintf(b, sizeof(b), "%d videos", nvids); TR(W - 24, 19, 18, C_DIM, b); }
    if (tab == TAB_SOUND) { snprintf(b, sizeof(b), "%d sounds", nauds); TR(W - 24, 19, 18, C_DIM, b); }

    if (tab == TAB_VIDEO)
        draw_list(W, 1, vids, nvids, row[tab], pick_v, C_TEAL, "V", "No videos found on the card",
                  "Raster's recordings and any MP4 or MOV on the SD card show up here.");
    else if (tab == TAB_SOUND)
        draw_list(W, 0, auds, nauds, row[tab], pick_a, C_AMBER, "S", "No sounds found on the card",
                  "Copy WAV, AIFF, MP3, M4A or FLAC files anywhere on the SD card.");
    else if (tab == TAB_PREVIEW) draw_preview(W, now);
    else if (tab == TAB_SAVE) draw_save(W, now);
    else draw_send(W, now);

    R(0, 700, W, 68, C_PANEL); R(0, 700, W, 1, C_LINE);
    const char *hint = tab == TAB_SEND ? "L1/R1 pages   Y look through the card again   B back"
                     : tab == TAB_SAVE ? "L1/R1 pages   up/down choose   left/right change   B back"
                     : tab == TAB_PREVIEW ? "X play/stop   up/down choose   left/right change   START save   L1/R1 pages"
                     : tab == TAB_SOUND ? "A choose   X listen   L1/R1 pages   Y look again   left/right jump"
                                        : "A choose   X play   L1/R1 pages   Y look again   left/right jump";
    T(24, 722, 20, C_TEXT, hint);
    TR(W - 24, 725, 16, C_DIM, "hold L2+R2 to quit");
    if (kb.on) draw_kb(W);
    if (job.busy) draw_job(W);
    if (toast[0] && now < toast_until && !job.busy) {
        snprintf(b, sizeof(b), "%s", toast); fit_text(b, 22, W - 64);
        float w = TW(22, b) + 40, tx = W / 2 - w / 2;
        R(tx, 640, w, 42, 0x09090af8u); F(tx, 640, w, 42, C_AMBER);
        T(tx + 20, 649, 22, C_WHITE, b);
    }
    hud_end();
}

#ifdef STITCH_TEST
/* the tests: press buttons by script and save pictures of the screen (test/run-ui.sh) */
static void test_shot(int sw, int sh, const char *name)
{
    static unsigned char px[2048 * 1536 * 4];
    if (sw * sh * 4 > (int)sizeof(px)) return;
    glReadPixels(0, 0, sw, sh, GL_RGBA, GL_UNSIGNED_BYTE, px);
    char p[300]; snprintf(p, sizeof(p), "shots/%s.ppm", name);
    FILE *f = fopen(p, "wb"); if (!f) return;
    fprintf(f, "P6 %d %d 255\n", sw, sh);
    for (int y = sh - 1; y >= 0; y--) for (int x = 0; x < sw; x++) fwrite(px + (y * sw + x) * 4, 1, 3, f);
    fclose(f);
}
static void tap(int b) { press(b, 0); release(b); }
static void test_tick(int fr, int sw, int sh)
{
    static int wait_result, sent_at;
    char b[40];
    if (getenv("STITCH_TOUR")) {       /* look at every video, hear every sound, stop some early */
        int n = fr / 60;
        if (fr % 60 == 50 && n < nvids) { snprintf(b, sizeof(b), "v%02d", n); test_shot(sw, sh, b); tap(B_DOWN); }
        if (fr == nvids * 60) { tap(B_R1); row[TAB_SOUND] = 0; }
        int a = fr - nvids * 60;
        if (a > 0 && a % 120 == 10) tap(B_X);
        if (a > 0 && a % 120 == 70) { snprintf(b, sizeof(b), "a%02d", a / 120); test_shot(sw, sh, b); }
        if (a > 0 && a % 120 == 110) { if (a / 120 + 1 >= nauds) running = 0; else tap(B_DOWN); }
        return;
    }
    switch (fr) {
    case 30: tap(B_X); break;
    case 55: test_shot(sw, sh, "1-video-playing"); break;
    case 60: test_shot(sw, sh, "1-video"); if (!watch_on()) nlog("TEST: it isn't playing"); tap(B_DOWN); tap(B_A); break;
    case 65: if (watch_on()) nlog("TEST: it still plays on another page"); break;
    case 70: tap(B_X); break;
    case 130: test_shot(sw, sh, "2-sound-playing"); tap(B_DOWN); break;
    case 150: test_shot(sw, sh, "2-sound"); tap(B_X); break;
    case 160: tap(B_A); break;                                   /* both chosen: PREVIEW, playing */
    case 200: test_shot(sw, sh, "2b-preview"); tap(B_DOWN); for (int i = 0; i < 25; i++) tap(B_RIGHT); break;
    case 230: test_shot(sw, sh, "2c-preview-nudged"); tap(B_R1); break;
    case 235: tap(B_A); break;                                   /* NAME: the keyboard */
    case 236: tap(B_B); tap(B_B); tap(B_A); tap(B_START); break;
    case 238: test_shot(sw, sh, "2d-named"); tap(B_LEFT); break;  /* and back to Numbered */
    case 240: test_shot(sw, sh, "3-save"); tap(B_DOWN); tap(B_RIGHT); tap(B_DOWN); tap(B_DOWN); tap(B_A); tap(B_DOWN); tap(B_L3); tap(B_L3); break;
    case 250: test_shot(sw, sh, "4-save-loop"); tap(B_A); break;
    case 251: test_shot(sw, sh, "5-saving"); wait_result = 1; break;
    }
    if (wait_result && job.busy == 2) { test_shot(sw, sh, "6-saved"); wait_result = 0; tap(B_R1); sent_at = fr; }
    if (sent_at && fr == sent_at + 30) test_shot(sw, sh, "7-send");
    if (sent_at && fr == sent_at + 40 && system("python3 ../test/send-fetch.py &")) { }
    if (sent_at && fr == sent_at + 130) { test_shot(sw, sh, "8-sending"); tap(B_R1); }
    if (sent_at && fr == sent_at + 131) test_shot(sw, sh, "9-leaving");
    if (sent_at && fr == sent_at + 400) test_shot(sw, sh, "10-sent");
    if (sent_at && fr == sent_at + 410) { tap(B_R1); }
    if (sent_at && fr == sent_at + 420) { test_shot(sw, sh, "11-left"); running = 0; }
    if (fr > 3000) running = 0;
}
#endif

/* ---------- start ---------- */

static void *gl_getproc(const char *n) { return SDL_GL_GetProcAddress(n); }

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    setvbuf(stdout, NULL, _IOLBF, 0);
    nlog_open("stitch-log.txt");
    nlog("STITCH %s", VERSION);
    stitch_quiet();
    load_config();
    name_load();
    if (!search_dir[0]) {
        struct stat st;
        snprintf(search_dir, sizeof(search_dir), "%s", stat("/mnt/SDCARD", &st) == 0 ? "/mnt/SDCARD" : "..");
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) != 0) {
        nlog("SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    perf0 = SDL_GetPerformanceCounter();
    SDL_GameControllerAddMappingsFromFile("gamecontrollerdb.txt");
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_Window *win = SDL_CreateWindow("STITCH", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 1024, 768,
                                       SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN_DESKTOP);
    if (!win) win = SDL_CreateWindow("STITCH", 0, 0, 1024, 768, SDL_WINDOW_OPENGL);
    if (!win) { nlog("window failed: %s", SDL_GetError()); return 1; }
    SDL_ShowCursor(SDL_DISABLE);
    SDL_GLContext ctx = SDL_GL_CreateContext(win);
    if (!ctx) { nlog("no OpenGL ES 2 on this system: %s", SDL_GetError()); return 1; }
    const char *miss = gl_load(gl_getproc);
    if (miss) { nlog("graphics: missing %s", miss); return 1; }
    int vs = SDL_GL_SetSwapInterval(1);
    int sw, sh;
    SDL_GL_GetDrawableSize(win, &sw, &sh);
    nlog("video driver %s, screen %dx%d", SDL_GetCurrentVideoDriver(), sw, sh);
    if (!hud_init()) { nlog("hud failed"); return 1; }

    SDL_GameController *pad = NULL;
    SDL_Joystick *joy = NULL;
    load_pad();
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        nlog("  pad %d: %s (mapped: %s)", i, SDL_JoystickNameForIndex(i), SDL_IsGameController(i) ? "yes" : "no");
        if (!pad && !joy) {
            if (!pad_learned && SDL_IsGameController(i)) pad = SDL_GameControllerOpen(i);
            else joy = SDL_JoystickOpen(i);
        }
    }
    volkeys_open();
    line_mix_restore();      /* a run that didn't finish left the adapter turned up */
    light_start();
    scan();
    set_want();
    toast_until = clock_now() + 5;      /* looking through the card took a while: the tip starts now */

    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
            case SDL_QUIT: running = 0; break;
            case SDL_KEYDOWN: if (!e.key.repeat) press(key_to_btn(e.key.keysym.sym), 0); break;
            case SDL_KEYUP: release(key_to_btn(e.key.keysym.sym)); break;
            case SDL_CONTROLLERBUTTONDOWN: press(cbutton_to_btn(e.cbutton.button), 0); break;
            case SDL_CONTROLLERBUTTONUP: release(cbutton_to_btn(e.cbutton.button)); break;
            case SDL_CONTROLLERAXISMOTION:
                if (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) trigger(B_L2, e.caxis.value);
                if (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) trigger(B_R2, e.caxis.value);
                break;
            case SDL_JOYBUTTONDOWN:
            case SDL_JOYBUTTONUP:
                if (pad) break;
                if (pad_learned) { pad_raw_event(&e); break; }
                for (int b = 0; b < B_COUNT; b++)
                    if (raw_btn[b] == e.jbutton.button) { if (e.type == SDL_JOYBUTTONDOWN) press(b, 0); else release(b); }
                break;
            case SDL_JOYHATMOTION:
                if (pad) break;
                if (pad_learned) { pad_raw_event(&e); break; }
                {
                    Uint8 v = e.jhat.value;
                    int want[4] = { !!(v & SDL_HAT_UP), !!(v & SDL_HAT_DOWN), !!(v & SDL_HAT_LEFT), !!(v & SDL_HAT_RIGHT) };
                    for (int i = 0; i < 4; i++) {
                        if (want[i] && !held[B_UP + i]) press(B_UP + i, 0);
                        if (!want[i] && held[B_UP + i]) release(B_UP + i);
                    }
                }
                break;
            case SDL_JOYAXISMOTION:
                if (pad) break;
                if (pad_learned) { pad_raw_event(&e); break; }
                if (e.jaxis.axis == raw_l2_axis) trigger(B_L2, e.jaxis.value);
                if (e.jaxis.axis == raw_r2_axis) trigger(B_R2, e.jaxis.value);
                break;
            case SDL_AUDIODEVICEREMOVED: if (!e.adevice.iscapture) play_unplugged(e.adevice.which); break;
            case SDL_JOYDEVICEADDED: if (!pad && !joy) joy = SDL_JoystickOpen(e.jdevice.which); break;
            case SDL_CONTROLLERDEVICEADDED:
                if (!pad && !pad_learned) { pad = SDL_GameControllerOpen(e.cdevice.which); if (pad && joy) { SDL_JoystickClose(joy); joy = NULL; } }
                break;
            }
        }
        double now = clock_now();
        repeats(now);
        job_tick();
        picks_tick();
        listen_tick(now);
        preview_tick(now);
        watch_tick();
        send_tick();
        level_tick(now, job.busy ? NULL : tab == TAB_SOUND && nauds ? auds[row[TAB_SOUND]].path : pick_a);
        still_tick(now, (tab == TAB_VIDEO || tab == TAB_PREVIEW) && !job.busy, sh / 768.f);
        draw(sw, sh, now);
#ifdef STITCH_TEST
        { static int tf; test_tick(++tf, sw, sh); }
#endif
        SDL_GL_SwapWindow(win);
        double spent = clock_now() - now, want = job.busy == 1 ? 1.0 / 20 : 1.0 / 60;   /* lighter while saving */
        if (vs != 0 || job.busy == 1) { if (spent < want) SDL_Delay((Uint32)((want - spent) * 1000)); }
    }

    if (job.busy == 1) { job.cancel = 1; pthread_join(job.th, NULL); }
    send_stop();
    probe_stop();
    play_end();
    watch_stop();
    still_collect(1);
    level_collect(1);
    light_end();
    volkeys_close();
    if (pad) SDL_GameControllerClose(pad);
    if (joy) SDL_JoystickClose(joy);
    SDL_GL_DeleteContext(ctx);
    SDL_Quit();
    sync();
    nlog("bye");
    nlog_close();
    return 0;
}
