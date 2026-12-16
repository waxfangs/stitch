/* STITCH - the adapter's output volume, done with the system's amixer tool */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "linemix.h"
#include "log.h"

#define RESTORE_FILE "line-restore.txt"

static int safe_id(const char *s)
{
    if (!s || !*s) return 0;
    for (; *s; s++) if (!(*s == '_' || *s == '-' || (*s >= '0' && *s <= '9') || (*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z'))) return 0;
    return 1;
}
static int safe_ctl(const char *s)
{
    for (; *s; s++) if (*s == '\'' || *s == '"' || *s == '\\' || *s == '$' || *s == '`') return 0;
    return 1;
}

/* the playback volume of one control in %, or -1 if it has none */
static int playback_pct(const char *card, const char *ctl)
{
    char cmd[512], line[256];
    snprintf(cmd, sizeof(cmd), "amixer -c %s sget '%s' 2>/dev/null", card, ctl);
    FILE *p = popen(cmd, "r");
    if (!p) return -1;
    int has_pvol = 0, pct = -1;
    while (fgets(line, sizeof(line), p)) {
        if (strstr(line, "Capabilities:") && (strstr(line, "pvolume") || strstr(line, " volume"))) has_pvol = 1;
        char *b = strchr(line, '[');
        if (pct < 0 && b && strstr(line, "Playback") && strchr(b, '%')) pct = atoi(b + 1);
    }
    pclose(p);
    return has_pvol ? pct : -1;
}

void line_mix_full(const char *card)
{
    if (!safe_id(card)) return;
    char cmd[512], line[256];
    snprintf(cmd, sizeof(cmd), "amixer -c %s scontrols 2>/dev/null", card);
    FILE *p = popen(cmd, "r");
    if (!p) { nlog("adapter volume: amixer not available"); return; }
    char ctl[16][64];
    int n = 0;
    while (n < 16 && fgets(line, sizeof(line), p)) {
        char *a = strchr(line, '\''), *b = a ? strrchr(line, '\'') : NULL;
        if (!a || b <= a || b - a - 1 >= 64) continue;
        snprintf(ctl[n], sizeof(ctl[n]), "%.*s", (int)(b - a - 1), a + 1);
        /* outputs only: turning up a mic or line-in control would play the input
         * straight back out (feedback) */
        if (safe_ctl(ctl[n]) && !strstr(ctl[n], "Mic") && !strstr(ctl[n], "Capture") && !strstr(ctl[n], "Input") &&
            !strstr(ctl[n], "Sidetone") && strcmp(ctl[n], "Line") != 0) n++;
    }
    pclose(p);
    /* remember what it was (only the first time, so a second LINE doesn't overwrite it) */
    FILE *old = fopen(RESTORE_FILE, "r");
    int have_old = old != NULL;
    if (old) fclose(old);
    FILE *f = have_old ? NULL : fopen(RESTORE_FILE, "w");
    for (int i = 0; i < n; i++) {
        int pct = playback_pct(card, ctl[i]);
        if (pct < 0) continue;
        if (f) fprintf(f, "%s|%s|%d\n", card, ctl[i], pct);
        snprintf(cmd, sizeof(cmd), "amixer -q -c %s sset '%s' playback 100%% unmute >/dev/null 2>&1 || amixer -q -c %s sset '%s' playback 100%% >/dev/null 2>&1",
                 card, ctl[i], card, ctl[i]);
        int rc = system(cmd);
        nlog("adapter volume: %s '%s' was %d%%, now 100%% (%s)", card, ctl[i], pct, rc == 0 ? "ok" : "failed");
    }
    if (f) fclose(f);
}

void line_mix_restore(void)
{
    FILE *f = fopen(RESTORE_FILE, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char card[64], ctl[64];
        int pct;
        if (sscanf(line, "%63[^|]|%63[^|]|%d", card, ctl, &pct) != 3 || !safe_id(card) || !safe_ctl(ctl)) continue;
        char cmd[512];
        snprintf(cmd, sizeof(cmd), "amixer -q -c %s sset '%s' playback %d%% >/dev/null 2>&1", card, ctl, pct);
        int rc = system(cmd);
        nlog("adapter volume back: %s '%s' back to %d%% (%s)", card, ctl, pct, rc == 0 ? "ok" : "failed");
    }
    fclose(f);
    remove(RESTORE_FILE);
}
