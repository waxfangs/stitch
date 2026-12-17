/* STITCH - the small web page behind SEND (see send.h) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <stdint.h>
#include <errno.h>
#include <ctype.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <ifaddrs.h>
#include "send.h"
#include "still.h"
#include "log.h"

#define CODE_LEN 5
#define MAX_CONN 16
#define THUMB_W 160
#define THUMB_H 120

/* ---------- the files on offer ---------- */

typedef struct { char *path, *folder; int kind; long long size; time_t when; uint64_t id; } File;
typedef struct { File *f; int n, cap; } List;
static List files, next;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;

static void list_free(List *l)
{
    for (int i = 0; i < l->n; i++) { free(l->f[i].path); free(l->f[i].folder); }
    free(l->f);
    memset(l, 0, sizeof(*l));
}

void send_list_begin(void) { list_free(&next); }

void send_list_add(int kind, const char *path, const char *folder, long long size, time_t when)
{
    if (next.n == next.cap) {
        int cap = next.cap ? next.cap * 2 : 64;
        File *f = realloc(next.f, (size_t)cap * sizeof(File));
        if (!f) return;
        next.f = f; next.cap = cap;
    }
    File f = { strdup(path), strdup(folder), kind, size, when, 14695981039346656037ull };
    if (!f.path || !f.folder) { free(f.path); free(f.folder); return; }
    for (const char *p = path; *p; p++) f.id = (f.id ^ (uint8_t)*p) * 1099511628211ull;   /* the same file keeps its link */
    next.f[next.n++] = f;
}

void send_list_end(void)
{
    pthread_mutex_lock(&mu);
    List old = files; files = next;
    pthread_mutex_unlock(&mu);
    memset(&next, 0, sizeof(next));
    list_free(&old);
}

static const char *base(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }

/* ---------- who's connected ---------- */

typedef struct { int fd, used, download; char name[96]; long long sent, total; } Conn;
static Conn conn[MAX_CONN];
static int nconn, seen, nsent;
static char last_name[96];
static volatile int quit;
static int lfd = -1, port;
static pthread_t listener;
static int listening;
static char code[CODE_LEN + 1];

/* ---------- writing ---------- */

static int put(int fd, const void *p, size_t n)
{
    const char *s = p;
    while (n) {
        ssize_t w = send(fd, s, n, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0 || quit) return 0;
        s += w; n -= (size_t)w;
    }
    return 1;
}

typedef struct { char *s; size_t n, cap; int bad; } Buf;

static void add(Buf *b, const char *s, size_t n)
{
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = (b->cap ? b->cap * 2 : 32768) + n;
        char *t = realloc(b->s, cap);
        if (!t) { b->bad = 1; return; }
        b->s = t; b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}
static void adds(Buf *b, const char *s) { add(b, s, strlen(s)); }
static void __attribute__((format(printf, 2, 3))) addf(Buf *b, const char *fmt, ...)
{
    char t[600];
    va_list ap; va_start(ap, fmt);
    vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    adds(b, t);
}
static void add_html(Buf *b, const char *s)
{
    for (; *s; s++) switch (*s) {
        case '&': adds(b, "&amp;"); break;
        case '<': adds(b, "&lt;"); break;
        case '>': adds(b, "&gt;"); break;
        case '"': adds(b, "&quot;"); break;
        case '\'': adds(b, "&#39;"); break;
        default: add(b, s, 1);
    }
}
static void add_url(Buf *b, const char *s)
{
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (isascii(c) && (isalnum(c) || strchr("-_.~", c))) add(b, s, 1);
        else addf(b, "%%%02X", c);
    }
}

#define SAFE "Connection: close\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n"

static void plain(int fd, const char *status, const char *text)
{
    char h[700];
    int n = snprintf(h, sizeof(h), "HTTP/1.1 %s\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: %zu\r\n" SAFE "\r\n%s",
                     status, strlen(text), text);
    put(fd, h, (size_t)n);
}

/* ---------- the page ---------- */

static const char *HEAD =
"<!doctype html><html lang=en><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
"<title>Stitch</title><style>"
":root{color-scheme:dark}*{box-sizing:border-box}"
"body{margin:0 auto;max-width:820px;padding:20px 16px 60px;background:#0b0b0d;color:#d6d4cc;font:17px/1.4 -apple-system,system-ui,sans-serif}"
"h1{margin:0;color:#ffb02e;font:700 28px ui-monospace,Menlo,monospace;letter-spacing:2px}"
"h1+p{margin:6px 0 0;color:#b6b4ac}"
"h2{margin:34px 0 4px;padding-bottom:10px;color:#f2efe6;font-size:19px;border-bottom:2px dashed #ffb02e}"
"h2 span{color:#b6b4ac;font-weight:400}"
".f{display:flex;flex-wrap:wrap;align-items:center;gap:12px;padding:12px 0;border-bottom:1px solid #26262a}"
".f img{width:96px;height:72px;object-fit:contain;background:#000;border-radius:4px}"
".t{flex:1 1 180px;min-width:0}.t b{display:block;color:#f2efe6;overflow-wrap:anywhere}.t small{color:#b6b4ac;overflow-wrap:anywhere}"
"a,button{display:inline-block;min-height:44px;padding:10px 16px;border-radius:8px;font-family:inherit;font-size:16px;font-weight:600;line-height:22px;text-decoration:none;cursor:pointer}"
"a{background:#ffb02e;color:#0b0b0c;border:1px solid #ffb02e}button{background:none;color:#3fd8c8;border:1px solid #2b7d75}"
"video,audio{flex:1 1 100%;width:100%;max-height:70vh;background:#000}.no{flex:1 1 100%;margin:0;color:#b6b4ac}"
"@media(max-width:560px){.t:first-child{flex-basis:100%}}"
"footer{margin-top:34px;color:#b6b4ac;font-size:15px}"
"</style><h1>STITCH</h1><p>Tap Download and it lands in your Downloads. On an iPad that's in the Files app.</p>";

/* stills load one at a time, and only when scrolled to, so the Brick keeps up */
static const char *TAIL =
"<footer>Keep the SEND page open on the Brick while you download.<br>"
"To put a video in Photos: open it in Files, tap Share, then Save Video.</footer><script>"
"var q=[],on=0;function go(){if(on||!q.length)return;on=1;var i=q.shift();i.onload=i.onerror=function(){on=0;go()};i.src=i.dataset.s}"
"if(window.IntersectionObserver){var o=new IntersectionObserver(function(e){e.forEach(function(x){if(x.isIntersecting){o.unobserve(x.target);q.push(x.target)}});go()},{rootMargin:'200px'});"
"document.querySelectorAll('img').forEach(function(i){o.observe(i)})}"
"document.addEventListener('click',function(e){var b=e.target;if(b.tagName!='BUTTON')return;var f=b.parentNode,m=f.querySelector('video,audio,.no');"
"if(m){if(m.pause)m.pause();m.remove();b.textContent='Play';return}"
"document.querySelectorAll('video,audio').forEach(function(x){x.pause()});"
"m=document.createElement(b.dataset.k);m.controls=true;m.playsInline=true;"
"m.onerror=function(){if(!m.parentNode)return;var p=document.createElement('p');p.className='no';p.textContent=\"This browser can't play this kind of file, but you can still download it.\";m.replaceWith(p)};"
"m.src=b.dataset.p;f.appendChild(m);b.textContent='Close';var r=m.play();if(r)r.catch(function(){})})"
"</script></html>";

static void size_text(char *b, int n, long long s)
{
    if (s >= 1000000000) snprintf(b, n, "%.1f GB", s / 1e9);
    else if (s >= 1000000) snprintf(b, n, "%.1f MB", s / 1e6);
    else snprintf(b, n, "%lld KB", (s + 999) / 1000);
}

static void page(int fd, int head)
{
    static const char *title[SEND_KINDS] = { "Finished videos", "Other videos", "Sounds" };
    Buf b = { 0 };
    adds(&b, HEAD);
    pthread_mutex_lock(&mu);
    for (int k = 0; k < SEND_KINDS; k++) {
        int n = 0;
        for (int i = 0; i < files.n; i++) n += files.f[i].kind == k;
        if (!n) continue;
        addf(&b, "<h2>%s <span>%d</span></h2>", title[k], n);
        for (int i = 0; i < files.n; i++) {
            const File *f = &files.f[i];
            if (f->kind != k) continue;
            char sz[32], when[40] = "", link[80];
            struct tm tm;
            size_text(sz, sizeof(sz), f->size);
            if (localtime_r(&f->when, &tm)) strftime(when, sizeof(when), " &middot; %b %e, %H:%M", &tm);
            snprintf(link, sizeof(link), "%016llx", (unsigned long long)f->id);
            adds(&b, "<div class=f>");
            if (k != SEND_SOUND) addf(&b, "<img alt='' data-s='/%s/t/%s'>", code, link);
            adds(&b, "<div class=t><b>"); add_html(&b, base(f->path));
            addf(&b, "</b><small>%s%s", sz, when);
            if (f->folder[0]) { adds(&b, " &middot; "); add_html(&b, f->folder); }
            addf(&b, "</small></div><button data-k=%s data-p='/%s/p/%s/", k == SEND_SOUND ? "audio" : "video", code, link);
            add_url(&b, base(f->path));
            addf(&b, "'>Play</button><a download href='/%s/d/%s/", code, link);
            add_url(&b, base(f->path));
            adds(&b, "'>Download</a></div>");
        }
    }
    if (!files.n) adds(&b, "<h2>Nothing here yet</h2><p>Make a video in Stitch or Raster first, then open SEND again.</p>");
    pthread_mutex_unlock(&mu);
    adds(&b, TAIL);
    if (b.bad) { free(b.s); plain(fd, "500 Error", "The Brick ran out of memory."); return; }
    char h[400];
    int n = snprintf(h, sizeof(h), "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n" SAFE "\r\n", b.n);
    if (put(fd, h, (size_t)n) && !head) put(fd, b.s, b.n);
    free(b.s);
}

/* ---------- a still, as a BMP (no picture encoder needed) ---------- */

static void le(uint8_t *p, uint32_t v, int n) { for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }

static void thumb(int fd, const char *path)
{
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;     /* one at a time: each takes memory and time */
    while (pthread_mutex_trylock(&one) != 0) { if (quit) return; usleep(20000); }
    uint8_t *px = malloc(THUMB_W * THUMB_H * 4);
    char why[60];
    int w = 0, h = 0, ok = px && still_make(path, THUMB_W, THUMB_H, px, &w, &h, &quit, why, sizeof(why));
    pthread_mutex_unlock(&one);
    int row = (w * 3 + 3) & ~3, size = 54 + row * h;
    uint8_t *bmp = ok && !quit ? calloc(1, (size_t)size) : NULL;
    if (!bmp) { free(px); if (!quit) plain(fd, "404 Not Found", "No picture"); return; }
    bmp[0] = 'B'; bmp[1] = 'M';
    le(bmp + 2, (uint32_t)size, 4); le(bmp + 10, 54, 4); le(bmp + 14, 40, 4);
    le(bmp + 18, (uint32_t)w, 4); le(bmp + 22, (uint32_t)h, 4); le(bmp + 26, 1, 2); le(bmp + 28, 24, 2); le(bmp + 34, (uint32_t)(row * h), 4);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const uint8_t *s = px + ((size_t)(h - 1 - y) * w + x) * 4;
            uint8_t *d = bmp + 54 + y * row + x * 3;
            d[0] = s[2]; d[1] = s[1]; d[2] = s[0];
        }
    char hd[300];
    int n = snprintf(hd, sizeof(hd), "HTTP/1.1 200 OK\r\nContent-Type: image/bmp\r\nContent-Length: %d\r\nCache-Control: private, max-age=3600\r\n" SAFE "\r\n", size);
    if (put(fd, hd, (size_t)n)) put(fd, bmp, (size_t)size);
    free(bmp); free(px);
}

/* ---------- a file ---------- */

static const char *type_of(const char *name)
{
    static const char *t[][2] = { { ".mp4", "video/mp4" }, { ".m4v", "video/mp4" }, { ".mov", "video/quicktime" }, { ".mkv", "video/x-matroska" },
        { ".avi", "video/x-msvideo" }, { ".ts", "video/mp2t" }, { ".3gp", "video/3gpp" }, { ".wav", "audio/wav" }, { ".aif", "audio/aiff" },
        { ".aiff", "audio/aiff" }, { ".mp3", "audio/mpeg" }, { ".m4a", "audio/mp4" }, { ".aac", "audio/aac" }, { ".flac", "audio/flac" },
        { ".ogg", "audio/ogg" }, { ".opus", "audio/ogg" }, { ".caf", "audio/x-caf" } };
    const char *e = strrchr(name, '.');
    for (size_t i = 0; e && i < sizeof(t) / sizeof(t[0]); i++) if (!strcasecmp(e, t[i][0])) return t[i][1];
    return "application/octet-stream";
}

/* the value of a header in the request, "" if it isn't there */
static void header(const char *req, const char *name, char *v, int n)
{
    v[0] = 0;
    size_t len = strlen(name);
    for (const char *l = strstr(req, "\r\n"); l; l = strstr(l, "\r\n")) {
        l += 2;
        if (strncasecmp(l, name, len) || l[len] != ':') continue;
        l += len + 1;
        while (*l == ' ' || *l == '\t') l++;
        int i = 0;
        while (l[i] && l[i] != '\r' && i < n - 1) { v[i] = l[i]; i++; }
        v[i] = 0;
        return;
    }
}

/* "bytes=a-b", "bytes=a-" or "bytes=-n": 1 a part, 0 the whole file, -1 outside the file */
static int part_of(const char *r, long long size, long long *a, long long *b)
{
    *a = 0; *b = size - 1;
    if (strncmp(r, "bytes=", 6) || strchr(r, ',')) return 0;
    r += 6;
    char *e;
    errno = 0;
    if (*r == '-') {
        if (!isdigit((unsigned char)r[1])) return 0;
        long long n = strtoll(r + 1, &e, 10);
        if (*e) return 0;
        if (errno || n > size) n = size;
        if (n <= 0) return -1;
        *a = size - n;
        return 1;
    }
    if (!isdigit((unsigned char)*r)) return 0;
    *a = strtoll(r, &e, 10);
    if (*e != '-') return 0;
    if (errno) return -1;
    r = e + 1;
    if (*r) {
        if (!isdigit((unsigned char)*r)) return 0;
        long long to = strtoll(r, &e, 10);
        if (*e || to < *a) return 0;
        if (!errno && to < *b) *b = to;
    }
    return *a >= size ? -1 : 1;
}

static void file(Conn *c, const char *req, const char *path, int download, int head)
{
    int in = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (in < 0 || fstat(in, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (in >= 0) close(in);
        plain(c->fd, "404 Not Found", "That file isn't on the card any more. Press Y on the Brick, then reload this page.");
        return;
    }
    long long size = st.st_size, a, b;
    char range[100], ifr[100], tag[60], h[300];
    snprintf(tag, sizeof(tag), "\"%llx-%llx\"", (unsigned long long)size, (unsigned long long)st.st_mtime);
    header(req, "Range", range, sizeof(range));
    header(req, "If-Range", ifr, sizeof(ifr));
    if (ifr[0] && strcmp(ifr, tag)) range[0] = 0;                /* the file changed: from the start */
    int part = part_of(range, size, &a, &b);
    if (!part) { a = 0; b = size - 1; }                          /* asked for in a way it doesn't know: all of it */
    if (part < 0) {
        int n = snprintf(h, sizeof(h), "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */%lld\r\nContent-Length: 0\r\n" SAFE "\r\n", size);
        put(c->fd, h, (size_t)n);
        close(in);
        return;
    }
    Buf o = { 0 };
    addf(&o, "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %lld\r\nAccept-Ranges: bytes\r\nETag: %s\r\nCache-Control: no-cache\r\n" SAFE,
         part ? "206 Partial Content" : "200 OK", type_of(path), b - a + 1, tag);
    if (part) addf(&o, "Content-Range: bytes %lld-%lld/%lld\r\n", a, b, size);
    adds(&o, download ? "Content-Disposition: attachment; filename*=UTF-8''" : "Content-Disposition: inline; filename*=UTF-8''");
    add_url(&o, base(path));
    adds(&o, "\r\n\r\n");
    int ok = !o.bad && put(c->fd, o.s, o.n);
    free(o.s);
    if (ok && !head) {
        if (download) {
            pthread_mutex_lock(&mu);
            snprintf(c->name, sizeof(c->name), "%s", base(path));
            c->sent = a; c->total = size; c->download = 1;
            pthread_mutex_unlock(&mu);
            nlog("send: %s from %lld of %lld", base(path), a, size);
        }
        size_t cap = 128 * 1024;
        char *buf = malloc(cap);
        long long left = b - a + 1;
        ok = buf && lseek(in, (off_t)a, SEEK_SET) >= 0;
        while (ok && left > 0 && !quit) {
            ssize_t n = read(in, buf, left < (long long)cap ? (size_t)left : cap);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0 || !put(c->fd, buf, (size_t)n)) { ok = 0; break; }
            left -= n;
            pthread_mutex_lock(&mu);
            c->sent += n;
            pthread_mutex_unlock(&mu);
        }
        free(buf);
        if (download) {
            int all = ok && !left && b == size - 1;
            pthread_mutex_lock(&mu);
            c->download = 0;
            if (all) { nsent++; snprintf(last_name, sizeof(last_name), "%s", base(path)); }
            pthread_mutex_unlock(&mu);
            nlog("send: %s %s", base(path), all ? "sent" : "stopped before its end");
        }
    }
    close(in);
}

/* ---------- a request ---------- */

static void answer(Conn *c)
{
    char req[8192];
    size_t n = 0;
    for (;;) {
        if (n == sizeof(req) - 1) { plain(c->fd, "431 Too Large", "Too long"); return; }
        ssize_t r = recv(c->fd, req + n, sizeof(req) - 1 - n, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0 || quit) return;
        n += (size_t)r;
        req[n] = 0;
        if (strstr(req, "\r\n\r\n")) break;
    }
    char method[8], url[1600];
    if (sscanf(req, "%7s %1599s", method, url) != 2) { plain(c->fd, "400 Bad Request", "?"); return; }
    int head = !strcmp(method, "HEAD");
    if (!head && strcmp(method, "GET")) { plain(c->fd, "405 Method Not Allowed", "This page only sends files."); return; }
    char *q = strchr(url, '?');
    if (q) *q = 0;
    if (url[0] != '/' || strncmp(url + 1, code, CODE_LEN) || (url[1 + CODE_LEN] && url[1 + CODE_LEN] != '/')) {
        /* browsers ask for these by themselves; anything else is a wrong code, and guessing is made slow */
        if (strcmp(url, "/") && strcmp(url, "/favicon.ico") && strncmp(url, "/apple-touch-icon", 17))
            for (int i = 0; i < 20 && !quit; i++) usleep(50000);
        plain(c->fd, "404 Not Found", "Scan the code on the Brick's SEND page again, or type the whole address, with the letters at its end.");
        return;
    }
    const char *p = url + 1 + CODE_LEN;
    if (!p[0] || !strcmp(p, "/")) {
        pthread_mutex_lock(&mu); seen = 1; pthread_mutex_unlock(&mu);
        page(c->fd, head);
        return;
    }
    if (p[1] && strchr("dpt", p[1]) && p[2] == '/') {
        char *e;
        uint64_t id = strtoull(p + 3, &e, 16);
        char *path = NULL;
        int kind = 0;
        pthread_mutex_lock(&mu);
        for (int i = 0; e == p + 19 && i < files.n; i++)
            if (files.f[i].id == id) { path = strdup(files.f[i].path); kind = files.f[i].kind; break; }
        pthread_mutex_unlock(&mu);
        if (path) {
            if (p[1] != 't') file(c, req, path, p[1] == 'd', head);
            else if (kind != SEND_SOUND && !head) thumb(c->fd, path);
            else plain(c->fd, "404 Not Found", "No picture");
            free(path);
            return;
        }
    }
    plain(c->fd, "404 Not Found", "That isn't here any more. Go back and reload the page.");
}

static void *conn_run(void *arg)
{
    Conn *c = arg;
    answer(c);
    if (!quit) {                /* let the last of it arrive before hanging up */
        shutdown(c->fd, SHUT_WR);
        struct timeval tv = { 5, 0 };
        setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        char t[512];
        for (int i = 0; i < 64 && recv(c->fd, t, sizeof(t), 0) > 0; i++) { }
    }
    pthread_mutex_lock(&mu);
    close(c->fd);
    c->used = 0;
    nconn--;
    pthread_mutex_unlock(&mu);
    return NULL;
}

static void *listen_run(void *arg)
{
    (void)arg;
    while (!quit) {
        struct pollfd pf = { lfd, POLLIN, 0 };
        if (poll(&pf, 1, 100) <= 0) continue;
        int fd = accept(lfd, NULL, NULL);
        if (fd < 0) { usleep(20000); continue; }
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        struct timeval in = { 10, 0 }, out = { 60, 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &in, sizeof(in));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &out, sizeof(out));
        Conn *c = NULL;
        pthread_mutex_lock(&mu);
        for (int i = 0; i < MAX_CONN && !c; i++) if (!conn[i].used) c = &conn[i];
        if (c) { memset(c, 0, sizeof(*c)); c->fd = fd; c->used = 1; nconn++; }
        pthread_mutex_unlock(&mu);
        if (!c) { plain(fd, "503 Busy", "The Brick is busy. Try again in a moment."); close(fd); continue; }
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        pthread_t th;
        if (pthread_create(&th, &at, conn_run, c) != 0) {
            pthread_mutex_lock(&mu); close(fd); c->used = 0; nconn--; pthread_mutex_unlock(&mu);
        }
        pthread_attr_destroy(&at);
    }
    return NULL;
}

/* ---------- on and off ---------- */

static void make_code(void)
{
    static const char *abc = "abcdefghjkmnpqrstuvwxyz23456789";      /* nothing that looks like something else */
    uint8_t r[CODE_LEN] = { 0 };
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC), ok = fd >= 0 && read(fd, r, sizeof(r)) == (ssize_t)sizeof(r);
    if (fd >= 0) close(fd);
    if (!ok) for (int i = 0; i < CODE_LEN; i++) r[i] = (uint8_t)((unsigned)time(NULL) * 2654435761u >> (i * 5)) ^ (uint8_t)getpid();
    for (int i = 0; i < CODE_LEN; i++) code[i] = abc[r[i] % 31];
    code[CODE_LEN] = 0;
}

int send_on(void) { return listening; }

int send_start(char *err, int errn)
{
    if (listening) return 1;
    if (!code[0]) make_code();                /* the same until Stitch is closed, so an open page keeps working */
    lfd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (lfd < 0) { snprintf(err, errn, "The network isn't available"); nlog("send: socket: %s", strerror(errno)); return 0; }
    int yes = 1, ok = 0;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    for (port = 8080; port < 8090; port++) {
        struct sockaddr_in a = { 0 };
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        a.sin_port = htons((uint16_t)port);
        if (bind(lfd, (struct sockaddr *)&a, sizeof(a)) == 0 && listen(lfd, 16) == 0) { ok = 1; break; }
    }
    quit = 0;
    seen = nsent = 0; last_name[0] = 0;
    if (ok) ok = pthread_create(&listener, NULL, listen_run, NULL) == 0;
    if (!ok) { snprintf(err, errn, "Couldn't start sending"); nlog("send: %s", strerror(errno)); close(lfd); lfd = -1; return 0; }
    listening = 1;
    nlog("send: on, port %d, %d files", port, files.n);
    return 1;
}

void send_stop(void)
{
    if (!listening) return;
    quit = 1;
    pthread_join(listener, NULL);
    close(lfd);
    lfd = -1;
    for (;;) {                                /* everyone off the line, then wait until they've let go */
        pthread_mutex_lock(&mu);
        int n = nconn;
        for (int i = 0; i < MAX_CONN; i++) if (conn[i].used) shutdown(conn[i].fd, SHUT_RDWR);
        pthread_mutex_unlock(&mu);
        if (!n) break;
        usleep(10000);
    }
    listening = 0;
    nlog("send: off, %d sent", nsent);
}

const char *send_url(double now)
{
    static char url[64], was[64];
    static double at = -10;
    if (now - at < 2) return url;
    at = now;
    struct ifaddrs *all, *i;
    char ip[INET_ADDRSTRLEN] = "", wifi[INET_ADDRSTRLEN] = "";
    if (getifaddrs(&all) == 0) {
        for (i = all; i; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
            if (!(i->ifa_flags & IFF_UP) || !(i->ifa_flags & IFF_RUNNING) || (i->ifa_flags & IFF_LOOPBACK)) continue;
            struct in_addr in = ((struct sockaddr_in *)i->ifa_addr)->sin_addr;
            if (ntohl(in.s_addr) >> 16 == 0xa9fe) continue;          /* 169.254: no real address yet */
            inet_ntop(AF_INET, &in, !strncmp(i->ifa_name, "wl", 2) ? wifi : ip, INET_ADDRSTRLEN);
        }
        freeifaddrs(all);
    }
    const char *use = wifi[0] ? wifi : ip;
    if (use[0]) snprintf(url, sizeof(url), "http://%s:%d/%s", use, port, code);
    else url[0] = 0;
    if (strcmp(url, was)) { nlog("send: %s", use[0] ? use : "no Wi-Fi"); snprintf(was, sizeof(was), "%s", url); }
    return url;
}

void send_state(SendState *s)
{
    memset(s, 0, sizeof(*s));
    pthread_mutex_lock(&mu);
    s->seen = seen; s->sent = nsent;
    snprintf(s->last, sizeof(s->last), "%s", last_name);
    for (int i = 0; i < MAX_CONN; i++) {
        if (!conn[i].used || !conn[i].download) continue;
        if (s->going < SEND_SHOW) {
            snprintf(s->now[s->going].name, sizeof(s->now[0].name), "%s", conn[i].name);
            s->now[s->going].part = conn[i].total ? (float)((double)conn[i].sent / (double)conn[i].total) : 0;
        }
        s->going++;
    }
    pthread_mutex_unlock(&mu);
}
