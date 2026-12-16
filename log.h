/* STITCH - a log file that is written out line by line (stitch-log.txt),
 * so it is complete even if the Brick is switched off without quitting. */
#ifndef STITCH_LOG_H
#define STITCH_LOG_H

void nlog_open(const char *path);
void nlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void nlog_safe(void);
void nlog_close(void);

#endif
