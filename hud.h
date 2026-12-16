/* STITCH - text and panels drawn over the picture */
#ifndef STITCH_HUD_H
#define STITCH_HUD_H
#include <stdint.h>

int  hud_init(void);
void hud_begin(int screen_w, int screen_h);
void hud_rect(float x, float y, float w, float h, uint32_t rgba);
void hud_frame(float x, float y, float w, float h, float t, uint32_t rgba);   /* an outline */
float hud_text(float x, float y, float size, uint32_t rgba, const char *s);  /* returns the width */
float hud_text_w(float size, const char *s);
void hud_image(unsigned tex, float x, float y, float w, float h);   /* over what's drawn so far, under what comes next */
void hud_lift(float k);      /* 0..1: everything brighter, for a screen that can't be turned up */
void hud_end(void);

/* colors: 0xRRGGBBAA */
#define C_AMBER  0xffb02effu
#define C_TEAL   0x3fd8c8ffu
#define C_TEXT   0xd6d4ccffu
#define C_DIM    0xb6b4acffu
#define C_WHITE  0xf2efe6ffu
#define C_PANEL  0x09090ae6u
#define C_LINE   0x3c3c42ffu
#define C_RED    0xff5a4effu

#endif
