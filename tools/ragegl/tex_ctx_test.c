/* tools/ragegl/tex_ctx_test.c - textures of a batch that is still unsent while (a) another context of the process submits, (b) VRAM runs out, (c) the application rewrites them.
 * Every quad must show the colour its texture had when it was drawn.  Run with RAGE_AB=1; draws the same sequence with RAGE_JOIN=0 and 1.  Arguments: other (0/1) update (0/1)
 * pressure (number of 256x256 textures the second context uploads per round) mode (1: the display depth changes before every round).  exit 0 = no wrong quad */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
static const int W = 640, H = 480;
#define NT 20
#define CELL 64
static unsigned char px[256 * 256 * 4];
static void fill(int r, int g, int b) { int i; for (i = 0; i < 256 * 256; i++) { px[4 * i] = r; px[4 * i + 1] = g; px[4 * i + 2] = b; px[4 * i + 3] = 255; } }
static void colour(int k, int c[3]) { c[0] = 40 + (k % 6) * 40; c[1] = 40 + (k / 6 % 6) * 40; c[2] = 40 + (k / 36 % 6) * 40; }
static void params(void) { glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST); }
static void quad(GLuint t, int cell)
{
    int x = (cell % 10) * CELL, y = (cell / 10) * CELL, w = CELL - 2;
    glBindTexture(GL_TEXTURE_2D, t); glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2i(x, y); glTexCoord2f(1, 0); glVertex2i(x + w, y); glTexCoord2f(1, 1); glVertex2i(x + w, y + w); glTexCoord2f(0, 1); glVertex2i(x, y + w); glEnd();
}
static void setup(void) { glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glDisable(GL_DITHER); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); glEnable(GL_TEXTURE_2D); glColor3f(1, 1, 1); }
int main(int argc, char **argv)
{
    int other = argc > 1 ? atoi(argv[1]) : 1, update = argc > 2 ? atoi(argv[2]) : 1, press = argc > 3 ? atoi(argv[3]) : 40, mode = argc > 4 ? atoi(argv[4]) : 0;
    CGDirectDisplayID ids[8]; CGDisplayCount nd = 0, di; CGLPixelFormatObj pf = 0; CGLContextObj A = 0, B = 0; long npix = 0;
    unsigned char *ma = calloc((size_t)W * H, 4), *mb = calloc((size_t)W * H, 4), *rb = malloc((size_t)W * H * 4); int join, total = 0;
    setvbuf(stdout, 0, _IONBF, 0);
    CGGetActiveDisplayList(8, ids, &nd);
    for (di = 0; di < nd && !A; di++) {
        CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADepthSize, (CGLPixelFormatAttribute)16, kCGLPFADisplayMask, (CGLPixelFormatAttribute)CGDisplayIDToOpenGLDisplayMask(ids[di]), (CGLPixelFormatAttribute)0 };
        if (CGLChoosePixelFormat(at, &pf, &npix) || !pf) { pf = 0; continue; }
        if (CGLCreateContext(pf, NULL, &A) || !A) { A = 0; continue; }
        CGLSetOffScreen(A, W, H, W * 4, ma); CGLSetCurrentContext(A);
        if (!strstr((const char *)glGetString(GL_RENDERER), "Rage")) { CGLSetCurrentContext(NULL); CGLDestroyContext(A); A = 0; continue; }
        if (CGLCreateContext(pf, NULL, &B) || !B) { printf("no second context\n"); return 2; }
        CGLSetOffScreen(B, W, H, W * 4, mb);
    }
    if (!A) { printf("no Rage context\n"); return 2; }
    for (join = 0; join < 2; join++) {
        GLuint ta[NT], tb[128]; int ver[NT], want[70][3], i, round, wrong = 0, white = 0;
        setenv("RAGE_JOIN", join ? "1" : "0", 1);
        CGLSetCurrentContext(A); setup(); glGenTextures(NT, ta);
        for (i = 0; i < NT; i++) { int c[3]; ver[i] = i; colour(i, c); fill(c[0], c[1], c[2]); glBindTexture(GL_TEXTURE_2D, ta[i]); params(); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB5, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, px); }
        CGLSetCurrentContext(B); setup(); glGenTextures(press, tb);
        for (round = 0; round < 8; round++) {
            int cell = 0, k;
            if (mode) { boolean_t exact; CGDisplaySwitchToMode(ids[0], CGDisplayBestModeForParameters(ids[0], (round & 1) ? 32 : 16, CGDisplayPixelsWide(ids[0]), CGDisplayPixelsHigh(ids[0]), &exact)); sleep(3); }
            CGLSetCurrentContext(A); glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
            for (k = 0; k < NT; k++, cell++) { quad(ta[k], cell); colour(ver[k], want[cell]); }      /* left unsent */
            if (other) {
                CGLSetCurrentContext(B); glClear(GL_COLOR_BUFFER_BIT);
                for (i = 0; i < press; i++) { fill(255, 255, 255); glBindTexture(GL_TEXTURE_2D, tb[i]); params(); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB5, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, px); quad(tb[i], i % 70); }
                glFlush(); CGLSetCurrentContext(A);
            }
            if (mode) { CGLSetCurrentContext(B); quad(tb[0], 0); glFlush(); CGLSetCurrentContext(A); }      /* B draws for the first time since the switch */
            if (update) for (k = 0; k < NT; k += 2) { int c[3]; ver[k] += 7; colour(ver[k], c); fill(c[0], c[1], c[2]); glBindTexture(GL_TEXTURE_2D, ta[k]); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 256, GL_RGBA, GL_UNSIGNED_BYTE, px); }
            for (k = 0; k < NT; k++, cell++) { quad(ta[k], cell); colour(ver[k], want[cell]); }
            glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
            for (k = 0; k < cell; k++) {
                const unsigned char *p = rb + 4 * ((H - 1 - ((k / 10) * CELL + 30)) * W + (k % 10) * CELL + 30); int c, bad = 0;
                for (c = 0; c < 3; c++) if (abs((int)p[c] - want[k][c]) > 12) bad = 1;
                if (bad) { wrong++; if (p[0] > 240 && p[1] > 240 && p[2] > 240) white++; }
            }
        }
        printf("  RAGE_JOIN=%d other=%d update=%d pressure=%d mode=%d: %d of 320 quads wrong (%d white)\n", join, other, update, press, mode, wrong, white); total += wrong;
        CGLSetCurrentContext(A); glDeleteTextures(NT, ta); glFinish(); CGLSetCurrentContext(B); glDeleteTextures(press, tb); glFinish();
    }
    return total ? 1 : 0;
}
