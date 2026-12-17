/* STITCH - makes a QR code: always version 3, level M (15% may be unreadable), bytes */
#include <string.h>
#include <stdlib.h>
#include "qr.h"

#define DATA 44              /* bytes of data and of error correction, all in one block */
#define ECC  26

static uint8_t gmul(uint8_t a, uint8_t b)
{
    int r = 0;
    for (int i = 7; i >= 0; i--) { r = (r << 1) ^ ((r >> 7) * 0x11d); if ((b >> i) & 1) r ^= a; }
    return (uint8_t)r;
}

static void ecc(const uint8_t *d, uint8_t *e)
{
    uint8_t g[ECC] = { 0 }, root = 1;
    g[ECC - 1] = 1;
    for (int i = 0; i < ECC; i++) {
        for (int j = 0; j < ECC; j++) { g[j] = gmul(g[j], root); if (j + 1 < ECC) g[j] ^= g[j + 1]; }
        root = gmul(root, 2);
    }
    memset(e, 0, ECC);
    for (int i = 0; i < DATA; i++) {
        uint8_t f = d[i] ^ e[0];
        memmove(e, e + 1, ECC - 1);
        e[ECC - 1] = 0;
        for (int j = 0; j < ECC; j++) e[j] ^= gmul(g[j], f);
    }
}

static int masked(int k, int r, int c)
{
    switch (k) {
    case 0: return (r + c) % 2 == 0;
    case 1: return r % 2 == 0;
    case 2: return c % 3 == 0;
    case 3: return (r + c) % 3 == 0;
    case 4: return (r / 2 + c / 3) % 2 == 0;
    case 5: return r * c % 2 + r * c % 3 == 0;
    case 6: return (r * c % 2 + r * c % 3) % 2 == 0;
    default: return ((r + c) % 2 + r * c % 3) % 2 == 0;
    }
}

static void format(uint8_t m[QR_N][QR_N], int mask)
{
    int d = mask, rem = d;                              /* level M is 00 */
    for (int i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = (d << 10 | rem) ^ 0x5412;
#define BIT(i) ((bits >> (i)) & 1)
    for (int i = 0; i <= 5; i++) m[i][8] = BIT(i);
    m[7][8] = BIT(6); m[8][8] = BIT(7); m[8][7] = BIT(8);
    for (int i = 9; i < 15; i++) m[8][14 - i] = BIT(i);
    for (int i = 0; i < 8; i++) m[8][QR_N - 1 - i] = BIT(i);
    for (int i = 8; i < 15; i++) m[QR_N - 15 + i][8] = BIT(i);
    m[QR_N - 8][8] = 1;
#undef BIT
}

/* how hard it'd be to read: long runs, plain blocks, too dark or too light */
static int penalty(uint8_t m[QR_N][QR_N])
{
    int p = 0, dark = 0;
    for (int way = 0; way < 2; way++)
        for (int a = 0; a < QR_N; a++) {
            int run = 0, was = -1;
            unsigned last = 0;
            for (int b = 0; b < QR_N; b++) {
                int v = way ? m[b][a] : m[a][b];
                if (v == was) { if (++run == 5) p += 3; else if (run > 5) p++; } else { was = v; run = 1; }
                last = (last << 1 | (unsigned)v) & 0x7ff;
                if (b >= 10 && (last == 0x5d0 || last == 0x05d)) p += 40;   /* looks like a corner square */
                if (!way) dark += v;
            }
        }
    for (int r = 0; r + 1 < QR_N; r++)
        for (int c = 0; c + 1 < QR_N; c++)
            if (m[r][c] == m[r][c + 1] && m[r][c] == m[r + 1][c] && m[r][c] == m[r + 1][c + 1]) p += 3;
    return p + abs(dark * 20 - QR_N * QR_N * 10) / (QR_N * QR_N) * 10;
}

int qr_make(const char *text, uint8_t out[QR_N][QR_N])
{
    int n = (int)strlen(text);
    if (n < 1 || n > QR_MAX) return 0;
    uint8_t cw[DATA + ECC] = { 0 };
    /* 4 bits: bytes follow; 8 bits: how many; the text; then a 4 bit end and padding */
    cw[0] = (uint8_t)(0x40 | n >> 4);
    cw[1] = (uint8_t)(n << 4);
    for (int i = 0; i < n; i++) { uint8_t ch = (uint8_t)text[i]; cw[i + 1] |= ch >> 4; cw[i + 2] = (uint8_t)(ch << 4); }
    for (int i = n + 2, k = 0; i < DATA; i++, k++) cw[i] = k & 1 ? 0x11 : 0xec;
    ecc(cw, cw + DATA);

    uint8_t m[QR_N][QR_N] = { { 0 } }, fixed[QR_N][QR_N] = { { 0 } };
    for (int i = 0; i < QR_N; i++) { m[6][i] = m[i][6] = i % 2 == 0; fixed[6][i] = fixed[i][6] = 1; }
    static const int corner[3][2] = { { 3, 3 }, { 3, QR_N - 4 }, { QR_N - 4, 3 } };
    for (int k = 0; k < 3; k++)
        for (int y = -4; y <= 4; y++)
            for (int x = -4; x <= 4; x++) {
                int r = corner[k][0] + y, c = corner[k][1] + x, d = abs(x) > abs(y) ? abs(x) : abs(y);
                if (r < 0 || c < 0 || r >= QR_N || c >= QR_N) continue;
                m[r][c] = d != 2 && d != 4; fixed[r][c] = 1;
            }
    for (int y = -2; y <= 2; y++)
        for (int x = -2; x <= 2; x++) { m[22 + y][22 + x] = (abs(x) > abs(y) ? abs(x) : abs(y)) != 1; fixed[22 + y][22 + x] = 1; }
    for (int i = 0; i < 9; i++) fixed[8][i] = fixed[i][8] = 1;
    for (int i = 0; i < 8; i++) fixed[8][QR_N - 1 - i] = fixed[QR_N - 1 - i][8] = 1;

    int bit = 0, total = (DATA + ECC) * 8;
    for (int right = QR_N - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int v = 0; v < QR_N; v++)
            for (int j = 0; j < 2; j++) {
                int c = right - j, up = ((right + 1) & 2) == 0, r = up ? QR_N - 1 - v : v;
                if (fixed[r][c]) continue;
                if (bit < total) m[r][c] = (cw[bit >> 3] >> (7 - (bit & 7))) & 1;
                bit++;
            }
    }
    int best = -1;
    for (int k = 0; k < 8; k++) {
        uint8_t t[QR_N][QR_N];
        for (int r = 0; r < QR_N; r++) for (int c = 0; c < QR_N; c++) t[r][c] = m[r][c] ^ (!fixed[r][c] && masked(k, r, c));
        format(t, k);
        int p = penalty(t);
        if (best < 0 || p < best) { best = p; memcpy(out, t, sizeof(t)); }
    }
    return 1;
}
