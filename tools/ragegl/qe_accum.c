/* tools/ragegl/qe_accum.c - the dock-animation update loop on ONE persistent target (never cleared, as the Quartz Extreme compositor): update k repaints the strip [top_k, H) with
 *   1. the desktop layer: 16 bpp RGB rectangle texture, blend OFF, COMBINE (PREVIOUS x TEXTURE rgb, alpha PREVIOUS x CONSTANT), two passes
 *   2. the dock bar: unit 0 = 16 bpp premultiplied colour map (same COMBINE), unit 1 = GL_ALPHA mask (GL_MODULATE), blend ONE / ONE_MINUS_SRC_ALPHA ON
 * An update is idempotent: repainting the same strip again must give the same pixels.  Prints the pixel of a few rows after every update and reports the rows that change between
 * updates that cover them (accumulation).  Build: cc -o qe_accum qe_accum.c -framework ApplicationServices -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#define W 512
#define H 128
#define RECT 0x84f5
#define GL_TEXTURE0_ARB 0x84c0
#define GL_TEXTURE1_ARB 0x84c1
static unsigned short desk[W * H], bar[W * H]; static unsigned char mask[W * H]; static unsigned char mem[W * H * 4], rb[W * H * 4];
static void combine(void)
{
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, 0x8570);
    glTexEnvi(GL_TEXTURE_ENV, 0x8571, 0x2100); glTexEnvi(GL_TEXTURE_ENV, 0x8572, 0x2100);
    glTexEnvi(GL_TEXTURE_ENV, 0x8580, 0x8578); glTexEnvi(GL_TEXTURE_ENV, 0x8588, 0x8578);
    glTexEnvi(GL_TEXTURE_ENV, 0x8581, 0x1702); glTexEnvi(GL_TEXTURE_ENV, 0x8589, 0x8576);
    glTexEnvi(GL_TEXTURE_ENV, 0x8590, 0x300); glTexEnvi(GL_TEXTURE_ENV, 0x8598, 0x302); glTexEnvi(GL_TEXTURE_ENV, 0x8591, 0x300); glTexEnvi(GL_TEXTURE_ENV, 0x8599, 0x302);
}
static GLuint mk(int ifmt, int fmt, int type, const void *p)
{
    GLuint t; glGenTextures(1, &t); glBindTexture(RECT, t); glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(0x0cf2, W);
    glTexParameteri(RECT, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(RECT, GL_TEXTURE_MAG_FILTER, GL_NEAREST); glTexParameteri(RECT, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(RECT, GL_TEXTURE_WRAP_T, GL_CLAMP);
    glTexImage2D(RECT, 0, ifmt, W, H, 0, fmt, type, p); return t;
}
static void quad2(int top, int two)
{
    glBegin(GL_QUADS);
    glMultiTexCoord2f(GL_TEXTURE0_ARB, 0, top); if (two) glMultiTexCoord2f(GL_TEXTURE1_ARB, 0, top); glVertex2f(0, top);
    glMultiTexCoord2f(GL_TEXTURE0_ARB, W, top); if (two) glMultiTexCoord2f(GL_TEXTURE1_ARB, W, top); glVertex2f(W, top);
    glMultiTexCoord2f(GL_TEXTURE0_ARB, W, H); if (two) glMultiTexCoord2f(GL_TEXTURE1_ARB, W, H); glVertex2f(W, H);
    glMultiTexCoord2f(GL_TEXTURE0_ARB, 0, H); if (two) glMultiTexCoord2f(GL_TEXTURE1_ARB, 0, H); glVertex2f(0, H);
    glEnd();
}
int main(void)
{
    static const int tops[] = { 114, 100, 70, 60, 60, 60, 20, 20 }; static const int rows[] = { 119, 110, 90, 65, 40, 25 };
    int x, y, k, r, nbad = 0; GLuint td, tb, tm; unsigned prev[8][6][3];
    CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADisplayMask, (CGLPixelFormatAttribute)1, (CGLPixelFormatAttribute)0 };
    CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long np = 0;
    for (y = 0; y < H; y++) for (x = 0; x < W; x++) { desk[y * W + x] = (unsigned short)((10u << 10) | ((unsigned)(10 + y / 8) << 5) | (unsigned)(18 + (x * 8 / W))); bar[y * W + x] = (unsigned short)((12u << 10) | (12u << 5) | 13u); mask[y * W + x] = 100; }
    CGLChoosePixelFormat(at, &pf, &np); CGLCreateContext(pf, NULL, &ctx); CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glDisable(GL_DEPTH_TEST); glDisable(GL_LIGHTING); glClearColor(0.f, 0.f, 0.f, 1.f); glClear(GL_COLOR_BUFFER_BIT);
    glActiveTexture(GL_TEXTURE0_ARB); td = mk(GL_RGB, 0x80e1, 0x8366, desk); tb = mk(GL_RGB, 0x80e1, 0x8366, bar);
    glActiveTexture(GL_TEXTURE1_ARB); tm = mk(GL_ALPHA, GL_ALPHA, GL_UNSIGNED_BYTE, mask);
    for (k = 0; k < 8; k++) {
        glColor4ub(255, 255, 255, 255);
        glActiveTexture(GL_TEXTURE1_ARB); glDisable(RECT);                                     /* 1: desktop, blend off, two passes */
        glActiveTexture(GL_TEXTURE0_ARB); glBindTexture(RECT, td); glEnable(RECT); combine(); glDisable(GL_BLEND);
        quad2(tops[k], 0); quad2(tops[k], 0);
        glBindTexture(RECT, tb); combine(); glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);          /* 2: dock bar: colour (unit 0) + alpha mask (unit 1) */
        glActiveTexture(GL_TEXTURE1_ARB); glBindTexture(RECT, tm); glEnable(RECT); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        glActiveTexture(GL_TEXTURE0_ARB); quad2(tops[k], 1);
        glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
        printf("update %d top %3d:", k, tops[k]);
        for (r = 0; r < 6; r++) { unsigned char *q = rb + ((size_t)(H - 1 - rows[r]) * W + 250) * 4; printf("  row%3d %3d,%3d,%3d", rows[r], q[0], q[1], q[2]);
            if (k > 0 && rows[r] >= tops[k] && rows[r] >= tops[k - 1] && (abs((int)q[0] - (int)prev[k - 1][r][0]) > 4 || abs((int)q[1] - (int)prev[k - 1][r][1]) > 4 || abs((int)q[2] - (int)prev[k - 1][r][2]) > 4)) { nbad++; printf("!"); }
            prev[k][r][0] = q[0]; prev[k][r][1] = q[1]; prev[k][r][2] = q[2]; }
        printf("\n");
    }
    printf("%d row sample(s) changed between updates that both cover the row -> %s\n", nbad, nbad ? "ACCUMULATES" : "idempotent");
    return nbad != 0;
}
