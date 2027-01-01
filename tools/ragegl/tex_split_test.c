/* tools/ragegl/tex_split_test.c - a batch that names many textures loses them to another context's big surface, and they no longer all fit at once.  Every quad must still show
 * its texture.  Run with RAGE_AB=1; draws the same sequence with RAGE_JOIN=0 and 1.  Arguments: textures (default 24) width height of the second context (default 1024 1024).
 * exit 0 = no wrong quad */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
static const int W = 640, H = 480;
#define MAXT 35
#define CELL 64
static unsigned char px[256 * 256 * 4];
static void fill(const int *c) { int i; for (i = 0; i < 256 * 256; i++) { px[4 * i] = c[0]; px[4 * i + 1] = c[1]; px[4 * i + 2] = c[2]; px[4 * i + 3] = 255; } }
static void colour(int k, int c[3]) { c[0] = 40 + (k % 6) * 30; c[1] = 40 + (k / 6 % 6) * 30; c[2] = 40 + (k % 3) * 60; }
static void quad(GLuint t, int cell)
{
    int x = (cell % 10) * CELL, y = (cell / 10) * CELL, w = CELL - 2;
    glBindTexture(GL_TEXTURE_2D, t); glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2i(x, y); glTexCoord2f(1, 0); glVertex2i(x + w, y); glTexCoord2f(1, 1); glVertex2i(x + w, y + w); glTexCoord2f(0, 1); glVertex2i(x, y + w); glEnd();
}
static void setup(int w, int h) { glViewport(0, 0, w, h); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, w, h, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glDisable(GL_DITHER); glColor3f(1, 1, 1); }
int main(int argc, char **argv)
{
    int nt = argc > 1 ? atoi(argv[1]) : 24, bw = argc > 2 ? atoi(argv[2]) : 1024, bh = argc > 3 ? atoi(argv[3]) : 1024;
    CGDirectDisplayID ids[8]; CGDisplayCount nd = 0, di; CGLPixelFormatObj pf = 0; CGLContextObj A = 0, B = 0; long npix = 0;
    unsigned char *ma = calloc((size_t)W * H, 4), *mb = calloc((size_t)bw * bh, 4), *rb = malloc((size_t)W * H * 4); int join, total = 0;
    if (nt < 1 || nt > MAXT) return 2;
    setvbuf(stdout, 0, _IONBF, 0);
    CGGetActiveDisplayList(8, ids, &nd);
    for (di = 0; di < nd && !A; di++) {
        CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADepthSize, (CGLPixelFormatAttribute)16, kCGLPFADisplayMask, (CGLPixelFormatAttribute)CGDisplayIDToOpenGLDisplayMask(ids[di]), (CGLPixelFormatAttribute)0 };
        if (CGLChoosePixelFormat(at, &pf, &npix) || !pf) { pf = 0; continue; }
        if (CGLCreateContext(pf, NULL, &A) || !A) { A = 0; continue; }
        CGLSetOffScreen(A, W, H, W * 4, ma); CGLSetCurrentContext(A);
        if (!strstr((const char *)glGetString(GL_RENDERER), "Rage")) { CGLSetCurrentContext(NULL); CGLDestroyContext(A); A = 0; continue; }
    }
    if (!A) { printf("no Rage context\n"); return 2; }
    for (join = 0; join < 2; join++) {
        GLuint ta[MAXT]; int want[MAXT][3], i, k, round, wrong = 0, white = 0;
        setenv("RAGE_JOIN", join ? "1" : "0", 1);
        CGLSetCurrentContext(A); setup(W, H); glEnable(GL_TEXTURE_2D); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); glGenTextures(nt, ta);
        for (i = 0; i < nt; i++) { colour(i, want[i]); fill(want[i]); glBindTexture(GL_TEXTURE_2D, ta[i]); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB5, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, px); }
        for (round = 0; round < 4; round++) {
            glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
            for (k = 0; k < nt; k++) quad(ta[k], k);                     /* left unsent */
            if (CGLCreateContext(pf, NULL, &B) || !B) { printf("no second context\n"); return 2; }
            CGLSetOffScreen(B, bw, bh, bw * 4, mb); CGLSetCurrentContext(B); setup(bw, bh); glClear(GL_COLOR_BUFFER_BIT); glBegin(GL_TRIANGLES); glVertex2i(0, 0); glVertex2i(64, 0); glVertex2i(0, 64); glEnd(); glFlush();
            CGLSetCurrentContext(A); glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
            CGLDestroyContext(B); B = 0;
            for (k = 0; k < nt; k++) {
                const unsigned char *p = rb + 4 * ((H - 1 - ((k / 10) * CELL + 30)) * W + (k % 10) * CELL + 30); int c, bad = 0;
                for (c = 0; c < 3; c++) if (abs((int)p[c] - want[k][c]) > 12) bad = 1;
                if (bad) { wrong++; if (p[0] > 240 && p[1] > 240 && p[2] > 240) white++; }
            }
        }
        printf("  tex_split RAGE_JOIN=%d textures=%d other=%dx%d: %d of %d quads wrong (%d white)\n", join, nt, bw, bh, wrong, nt * 4, white); total += wrong;
        glDeleteTextures(nt, ta); glFinish();
    }
    return total ? 1 : 0;
}
