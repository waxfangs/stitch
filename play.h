/* STITCH - plays a sound so you can hear it before choosing it. It goes to the USB
 * adapter if one is plugged in, else the Brick's own speaker or headphones. */
#ifndef STITCH_PLAY_H
#define STITCH_PLAY_H

/* lift: dB to make it louder by, or -1 if that isn't known yet */
int  play_start(const char *path, float lift, char *err, int errn);  /* stops what was playing; 0 and err if it can't */
/* the PREVIEW page: offset > 0 puts that many seconds of silence in front, < 0 cuts that
 * much from its start; length > 0 cuts it there, or fills it up with silence */
int  play_piece(const char *path, float lift, double offset, double length, char *err, int errn);
void play_stop(void);                                    /* fades out quickly */
int  play_on(void);                                      /* 1 while a sound is playing */
const char *play_path(void);
double play_pos(void);                                   /* seconds into it */
/* call every time round: ends a finished sound. 1 once if it stopped because of a
 * problem (err says which). */
int  play_tick(char *err, int errn);
void play_unplugged(unsigned id);                        /* SDL says an output went away */

/* the adapter's volume, which the system's buttons can't change: 0..20 */
int  play_on_adapter(void);
void play_end(void);                                     /* on quitting: puts the adapter's own volume back */
int  play_volume(int by);                                /* changes it and returns it in percent */

#endif
