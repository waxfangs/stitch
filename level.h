/* STITCH - how loud a sound is, and making a quiet one louder without distorting it */
#ifndef STITCH_LEVEL_H
#define STITCH_LEVEL_H

/* How many dB a sound can be lifted to a good level: 0 if it's loud enough already,
 * -1 if it can't be read (or quit was set). budget: seconds to spend at most, judging
 * by what was heard until then (0: the whole file). */
float level_lift(const char *path, double budget, volatile int *quit);

/* A limiter that looks ahead: it turns down gently before a peak instead of clipping it */
#define LIM_N 256
typedef struct {
    float gain;                       /* the lift, as a factor */
    float a[LIM_N], b[LIM_N], need[LIM_N], env[LIM_N];
    double sum;
    float e;
    unsigned n;
} Limiter;
void lim_start(Limiter *l, float db);
/* lifts n samples in place (b: the second channel or NULL; stride 2 if they're
 * interleaved). It runs LIM_N - 1 samples behind: returns how many came out. */
int lim_run(Limiter *l, float *a, float *b, int stride, int n);

#endif
