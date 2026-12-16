/* STITCH - text and panels, batched into one draw */
#include <string.h>
#include <math.h>
#include "glmini.h"
#include "hud.h"
#include "font.h"

static const char *HVS =
    "attribute vec2 a_pos; attribute vec2 a_tc; attribute vec4 a_col;\n"
    "uniform vec2 u_scr;\n"
    "varying vec2 v_tc; varying vec4 v_col;\n"
    "void main(){ v_tc = a_tc; v_col = a_col;\n"
    "  gl_Position = vec4(a_pos.x / u_scr.x * 2.0 - 1.0, 1.0 - a_pos.y / u_scr.y * 2.0, 0.0, 1.0); }\n";
static const char *HFS =
    "precision mediump float;\n"
    "uniform sampler2D u_font;\n"
    "varying vec2 v_tc; varying vec4 v_col;\n"
    "void main(){ float a = v_tc.x < 0.0 ? 1.0 : texture2D(u_font, v_tc).a;\n"
    "  gl_FragColor = vec4(v_col.rgb, v_col.a * a); }\n";

static const char *IFS =
    "precision mediump float;\n"
    "uniform sampler2D u_font;\n"
    "varying vec2 v_tc; varying vec4 v_col;\n"
    "void main(){ gl_FragColor = vec4(pow(texture2D(u_font, v_tc).rgb, vec3(v_col.a)), 1.0); }\n";

#define FONT_EM 26.f        /* text size that draws the font at its own size */
#define MAXV 24000
typedef struct { float x, y, u, v, r, g, b, a; } V;
static V vb[MAXV];
static int nv;
static GLuint hprog, iprog, htex, hbuf;
static int sw, sh;

static GLuint sh_compile(GLenum t, const char *s)
{
    GLuint o = glCreateShader(t);
    glShaderSource(o, 1, &s, NULL);
    glCompileShader(o);
    GLint ok = 0;
    glGetShaderiv(o, GL_COMPILE_STATUS, &ok);
    return ok ? o : 0;
}

static GLuint program(const char *fs)
{
    GLuint v = sh_compile(GL_VERTEX_SHADER, HVS), f = sh_compile(GL_FRAGMENT_SHADER, fs);
    if (!v || !f) return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glBindAttribLocation(p, 0, "a_pos");
    glBindAttribLocation(p, 1, "a_tc");
    glBindAttribLocation(p, 2, "a_col");
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    return ok ? p : 0;
}

int hud_init(void)
{
    hprog = program(HFS);
    iprog = program(IFS);
    if (!hprog || !iprog) return 0;
    glGenTextures(1, &htex);
    glBindTexture(GL_TEXTURE_2D, htex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, FONT_W, FONT_H, 0, GL_ALPHA, GL_UNSIGNED_BYTE, FONT_PIX);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenBuffers(1, &hbuf);
    return 1;
}

void hud_begin(int w, int h) { sw = w; sh = h; nv = 0; }

static float lift;
void hud_lift(float k) { lift = k; }

static void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t c)
{
    if (nv + 6 > MAXV) return;
    float r = (c >> 24) / 255.f, g = ((c >> 16) & 255) / 255.f, b = ((c >> 8) & 255) / 255.f, a = (c & 255) / 255.f;
    if (lift > 0) { float p = 1 - lift * .45f; r = powf(r, p); g = powf(g, p); b = powf(b, p); }
    V q[4] = { { x0, y0, u0, v0, r, g, b, a }, { x1, y0, u1, v0, r, g, b, a },
               { x0, y1, u0, v1, r, g, b, a }, { x1, y1, u1, v1, r, g, b, a } };
    vb[nv++] = q[0]; vb[nv++] = q[1]; vb[nv++] = q[2];
    vb[nv++] = q[2]; vb[nv++] = q[1]; vb[nv++] = q[3];
}

void hud_rect(float x, float y, float w, float h, uint32_t c) { quad(x, y, x + w, y + h, -1, -1, -1, -1, c); }

void hud_frame(float x, float y, float w, float h, float t, uint32_t c)
{
    hud_rect(x, y, w, t, c); hud_rect(x, y + h - t, w, t, c);
    hud_rect(x, y + t, t, h - 2 * t, c); hud_rect(x + w - t, y + t, t, h - 2 * t, c);
}

float hud_text_w(float size, const char *s) { return (float)strlen(s) * size * FONT_CW / FONT_EM; }

float hud_text(float x, float y, float size, uint32_t c, const char *s)
{
    float k = size / FONT_EM, x0 = x;
    for (; *s; s++) {
        int i = (unsigned char)*s - 32;
        if (i < 0 || i > 94) i = '?' - 32;
        float u = (float)((i % FONT_COLS) * FONT_CW) / FONT_W, v = (float)((i / FONT_COLS) * FONT_CH) / FONT_H;
        if (*s != ' ') quad(x, y, x + FONT_CW * k, y + FONT_CH * k, u, v, u + (float)FONT_CW / FONT_W, v + (float)FONT_CH / FONT_H, c);
        x += FONT_CW * k;
    }
    return x - x0;
}

static void flush(GLuint prog, GLuint tex)
{
    if (!nv) return;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, sw, sh);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(prog);
    glUniform2f(glGetUniformLocation(prog, "u_scr"), (float)sw, (float)sh);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glUniform1i(glGetUniformLocation(prog, "u_font"), 0);
    glBindBuffer(GL_ARRAY_BUFFER, hbuf);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(nv * sizeof(V)), vb, GL_STREAM_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(V), (void *)0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(V), (void *)(2 * sizeof(float)));
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(V), (void *)(4 * sizeof(float)));
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glEnableVertexAttribArray(2);
    glDrawArrays(GL_TRIANGLES, 0, nv);
    glDisableVertexAttribArray(1);
    glDisableVertexAttribArray(2);
    glDisable(GL_BLEND);
    nv = 0;
}

void hud_end(void) { flush(hprog, htex); }

void hud_image(unsigned tex, float x, float y, float w, float h)
{
    flush(hprog, htex);
    quad(x, y, x + w, y + h, 0, 0, 1, 1, 0xffffff00u | (unsigned)(255 * (1 - lift * .45f)));
    flush(iprog, tex);
}
