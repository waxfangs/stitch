/* STITCH - log file */
#include <stdio.h>
#include <stdarg.h>
#include <unistd.h>
#include "log.h"

static FILE *lf;

void nlog_open(const char *path) { lf = fopen(path, "w"); }

void nlog(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (lf) {
        va_list cp;
        va_copy(cp, ap);
        vfprintf(lf, fmt, cp);
        va_end(cp);
        fputc('\n', lf);
        fflush(lf);          /* no fsync: waiting for the SD card here made the picture stutter */
    }
    vprintf(fmt, ap);
    putchar('\n');
    fflush(stdout);
    va_end(ap);
}

/* make sure it's on the card, in case what comes next freezes the whole Brick */
void nlog_safe(void) { if (lf) fsync(fileno(lf)); }

void nlog_close(void) { if (lf) { fclose(lf); lf = NULL; } }
