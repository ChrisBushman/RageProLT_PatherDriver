/* tools/ragegl/qe_seq.c - replays a multi-layer QE update sequence in ONE context (state toggling between layers/passes, as in the real compositor) and checks that redrawing the desktop
 * layer over a vacated area REPLACES everything that was there (the "trail" case):
 *   1. desktop (16 bpp RGB, internal GL_RGB, texel alpha bit 0), blend off, op 255, two passes (both blend off), over the whole target
 *   2. translucent window (32 bpp premultiplied RGBA), pass 0 blend on src1=TEXTURE, pass 1 blend off (opacity 1.0) / blend on src1=CONSTANT (opacity < 1)
 *   3. shadow (GL_ALPHA map, black, blend ONE/ONE_MINUS_SRC_ALPHA, MODULATE)
 *   4. desktop again over the rectangle R that contains the window and its shadow: every pixel in R must be the desktop colour again.
 * Build: cc -o qe_seq qe_seq.c -framework ApplicationServices -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#define W 192
#define H 160
#define RECT 0x84f5
static unsigned short desk[64 * 64]; static unsigned int win[32 * 32]; static unsigned char shd[32 * 32];
static void env(int src1_texture)
{
    static const float white[4] = { 1, 1, 1, 1 };
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, 0x8570);
    glTexEnvi(GL_TEXTURE_ENV, 0x8571, 0x2100); glTexEnvi(GL_TEXTURE_ENV, 0x8572, 0x2100);
    glTexEnvi(GL_TEXTURE_ENV, 0x8580, 0x8578); glTexEnvi(GL_TEXTURE_ENV, 0x8588, 0x8578);
    glTexEnvi(GL_TEXTURE_ENV, 0x8581, 0x1702); glTexEnvi(GL_TEXTURE_ENV, 0x8589, src1_texture ? 0x1702 : 0x8576);
    glTexEnvi(GL_TEXTURE_ENV, 0x8590, 0x300); glTexEnvi(GL_TEXTURE_ENV, 0x8598, 0x302); glTexEnvi(GL_TEXTURE_ENV, 0x8591, 0x300); glTexEnvi(GL_TEXTURE_ENV, 0x8599, 0x302);
    glTexEnvfv(GL_TEXTURE_ENV, 0x2201, white);
}
static void quad(int x0, int y0, int x1, int y1, int tw, int th)   /* maps the whole texture onto the rectangle (texel coordinates) */
{ glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(x0, y0); glTexCoord2f(tw, 0); glVertex2f(x1, y0); glTexCoord2f(tw, th); glVertex2f(x1, y1); glTexCoord2f(0, th); glVertex2f(x0, y1); glEnd(); }
static GLuint mk(int w, int h, int ifmt, int type, const void *p)
{
    GLuint t; glGenTextures(1, &t); glBindTexture(RECT, t); glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(0x0cf2, w);
    glTexParameteri(RECT, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(RECT, GL_TEXTURE_MAG_FILTER, GL_NEAREST); glTexParameteri(RECT, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(RECT, GL_TEXTURE_WRAP_T, GL_CLAMP);
    glTexImage2D(RECT, 0, ifmt, w, h, 0, ifmt == GL_ALPHA ? GL_ALPHA : 0x80e1, type, p); return t;
}
static void desktop(GLuint t, int x0, int y0, int x1, int y1)
{
    glBindTexture(RECT, t); glEnable(RECT); env(0); glBlendFunc(1, 0x303); glColor4ub(255, 255, 255, 255);
    glDisable(GL_BLEND); quad(x0, y0, x1, y1, 64, 64);            /* pass 0 */
    glDisable(GL_BLEND); quad(x0, y0, x1, y1, 64, 64);            /* pass 1 */
}
int main(int argc, char **argv)
{
    int opw = argc > 1 ? atoi(argv[1]) : 255, x, y, bad = 0, n = 0; unsigned char mem[W * H * 4], rb[W * H * 4]; GLuint td, tw, ts;
    CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADisplayMask, (CGLPixelFormatAttribute)1, (CGLPixelFormatAttribute)0 };
    CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long np = 0;
    CGLChoosePixelFormat(at, &pf, &np); CGLCreateContext(pf, NULL, &ctx); CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
    for (y = 0; y < 64; y++) for (x = 0; x < 64; x++) desk[y * 64 + x] = (unsigned short)((0u << 15) | (10u << 10) | (20u << 5) | 6u);     /* desktop colour, alpha bit 0 */
    for (y = 0; y < 32; y++) for (x = 0; x < 32; x++) { int a = x < 8 ? 0 : (x < 24 ? 160 : 255); win[y * 32 + x] = ((unsigned)a << 24) | ((unsigned)(230 * a / 255) << 16) | ((unsigned)(40 * a / 255) << 8) | (unsigned)(40 * a / 255); shd[y * 32 + x] = (unsigned char)(x * 8); }
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, 0, H, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glDisable(GL_DEPTH_TEST); glDisable(GL_LIGHTING); glClearColor(1.f, 0.f, 1.f, 1.f); glClear(GL_COLOR_BUFFER_BIT); glColorMask(1, 1, 1, 1);
    td = mk(64, 64, GL_RGB, 0x8366, desk); tw = mk(32, 32, GL_RGBA, 0x8367, win); ts = mk(32, 32, GL_ALPHA, GL_UNSIGNED_BYTE, shd);
    desktop(td, 0, 0, W, H);                                                         /* 1: desktop over everything */
    glBindTexture(RECT, tw); glEnable(RECT); glBlendFunc(1, 0x303);                   /* 2: translucent window at (60..92, 60..92) */
    env(1); glEnable(GL_BLEND); glColor4ub((GLubyte)opw, (GLubyte)opw, (GLubyte)opw, (GLubyte)opw); quad(60, 60, 92, 92, 32, 32);           /* pass 0 */
    env(0); if (opw == 255) glDisable(GL_BLEND); quad(60, 60, 92, 92, 32, 32);                                                              /* pass 1 (opaque part) */
    glBindTexture(RECT, ts); env(0); glEnable(GL_BLEND); glColor4ub(0, 0, 0, 200); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE); quad(50, 50, 82, 82, 32, 32);       /* 3: shadow */
    desktop(td, 40, 40, 110, 110);                                                   /* 4: desktop over R = (40..110)^2 */
    glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    for (y = 41; y < 109; y += 3) for (x = 41; x < 109; x += 3) { unsigned char *q = rb + ((size_t)y * W + x) * 4, *ref = rb + ((size_t)10 * W + 10) * 4; n++;
        if (abs(q[0] - ref[0]) > 3 || abs(q[1] - ref[1]) > 3 || abs(q[2] - ref[2]) > 3) { if (bad < 8) printf("  trail at (%d,%d): %02x %02x %02x  desktop %02x %02x %02x\n", x, y, q[0], q[1], q[2], ref[0], ref[1], ref[2]); bad++; } }
    {   /* exact edge check of R = [40,110) x [40,110) (GL rows, y up): the quad must cover the first and last column / row, and nothing outside */
        unsigned char *ref = rb + ((size_t)10 * W + 10) * 4; int e[4] = { 0, 0, 0, 0 }, o[4] = { 0, 0, 0, 0 };
        for (y = 40; y < 110; y++) { unsigned char *l = rb + ((size_t)y * W + 40) * 4, *r = rb + ((size_t)y * W + 109) * 4;
            if (abs(l[0] - ref[0]) > 3 || abs(l[1] - ref[1]) > 3) e[0]++; if (abs(r[0] - ref[0]) > 3 || abs(r[1] - ref[1]) > 3) e[1]++; }
        for (x = 40; x < 110; x++) { unsigned char *b = rb + ((size_t)40 * W + x) * 4, *t = rb + ((size_t)109 * W + x) * 4;
            if (abs(b[0] - ref[0]) > 3 || abs(b[1] - ref[1]) > 3) e[2]++; if (abs(t[0] - ref[0]) > 3 || abs(t[1] - ref[1]) > 3) e[3]++; }
        for (y = 40; y < 110; y++) { unsigned char *l = rb + ((size_t)y * W + 39) * 4, *r = rb + ((size_t)y * W + 110) * 4;
            if (abs(l[0] - ref[0]) <= 3 && abs(l[1] - ref[1]) <= 3) o[0]++; if (abs(r[0] - ref[0]) <= 3 && abs(r[1] - ref[1]) <= 3) o[1]++; }
        for (x = 40; x < 110; x++) { unsigned char *b = rb + ((size_t)39 * W + x) * 4, *t = rb + ((size_t)110 * W + x) * 4;
            if (abs(b[0] - ref[0]) <= 3 && abs(b[1] - ref[1]) <= 3) o[2]++; if (abs(t[0] - ref[0]) <= 3 && abs(t[1] - ref[1]) <= 3) o[3]++; }
        printf("edge pixels NOT desktop colour inside R (70 each): left %d right %d bottom %d top %d | desktop colour OUTSIDE R (must be 0): left %d right %d bottom %d top %d\n", e[0], e[1], e[2], e[3], o[0], o[1], o[2], o[3]); }
    printf("opacity %d: %d of %d samples in R are not the desktop colour -> %s\n", opw, bad, n, bad ? "TRAIL" : "ok");
    return bad != 0;
}
