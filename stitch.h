/* STITCH - puts a sound under a video and saves one MP4.
 * The picture is copied as it is (no re-encoding, no quality lost); the sound is
 * turned into AAC so every phone, iPad and computer can play the file. */
#ifndef STITCH_CORE_H
#define STITCH_CORE_H

/* the sound's quality in the saved file (AAC, kbit/s) */
#define STITCH_KBPS 320
#define STITCH_KBPS_MONO 160

enum { FIT_VIDEO, FIT_AUDIO, FIT_SHORTER, FIT_COUNT };   /* how long the result is */

typedef struct {
    double dur;          /* seconds (0 if unknown) */
    int ok;              /* 1: Stitch can use it */
    char desc[96];       /* a short line about it, or why it can't be used */
} Probe;

void stitch_quiet(void);   /* once, at the start: only real problems go in the log */

/* what kind of file this is, how long, and whether it can be used */
void stitch_probe(const char *path, int video, Probe *p);

typedef struct {
    const char *video, *audio, *out;   /* out: the finished file's path */
    int fit;                           /* FIT_* */
    int offset_ms;                     /* > 0: the sound starts later; < 0: earlier (its start is cut) */
    int loud;                          /* 1: lift a quiet sound to a good level */
    volatile float *progress;          /* 0..1 while it works (may be NULL) */
    volatile int *cancel;              /* set to 1 to stop (may be NULL) */
} StitchJob;

/* does the whole job; 1 when the file is saved. On failure err says why in plain
 * words and nothing is left behind. dur: how long the saved file is. */
int stitch_run(const StitchJob *j, char *err, int errn, double *dur);

#endif
