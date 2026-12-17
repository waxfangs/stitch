/* STITCH - the square code the iPad's camera reads */
#ifndef STITCH_QR_H
#define STITCH_QR_H
#include <stdint.h>

#define QR_N 29              /* squares along each side (a "version 3" code) */
#define QR_MAX 42            /* the longest text it holds */

/* 1 if it's made; m[row][column] is 1 for a dark square. It needs 4 light squares around it. */
int qr_make(const char *text, uint8_t m[QR_N][QR_N]);

#endif
