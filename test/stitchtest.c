/* STITCH - runs the joining from the command line (for the tests):
 *   stitchtest VIDEO AUDIO OUT FIT OFFSET_MS [loud]     (FIT: video, audio or shorter)
 *   stitchtest probe FILE video|audio */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../stitch.h"
int main(int argc, char **argv)
{
    stitch_quiet();
    if (argc == 4 && !strcmp(argv[1], "probe")) {
        Probe p; stitch_probe(argv[2], !strcmp(argv[3], "video"), &p);
        printf("ok=%d dur=%.2f %s\n", p.ok, p.dur, p.desc); return !p.ok;
    }
    if (argc != 6 && argc != 7) { fprintf(stderr, "usage: see the top of test/stitchtest.c\n"); return 2; }
    volatile float prog = 0; volatile int cancel = 0;
    StitchJob j = { argv[1], argv[2], argv[3], !strcmp(argv[4], "audio") ? FIT_AUDIO : !strcmp(argv[4], "shorter") ? FIT_SHORTER : FIT_VIDEO,
                    atoi(argv[5]), argc == 7, &prog, &cancel };
    char err[200]; double d;
    int ok = stitch_run(&j, err, sizeof(err), &d);
    if (ok) printf("saved %.2f s (progress %.2f)\n", d, prog); else printf("FAILED: %s\n", err);
    return !ok;
}
