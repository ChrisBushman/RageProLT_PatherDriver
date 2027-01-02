/* tools/ragegl/mode_join_test.c - may texture mode / blend / filter settings change inside a batch?  Each scene alternates two settings over large textured quads and is drawn
 * three times in one process: split as usual (RAGE_XJOIN=0), joined with the register write ahead (XJOIN=1 XSYNC=1) and joined without it (XSYNC=0); pixels are compared with the
 * first.  Run with RAGE_AB=1.  usage: mode_join_test */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
enum { W = 640, H = 480 };
static unsigned char mem[W * H * 4], ref[3 * W * H * 4], got[3 * W * H * 4];
static GLuint tex[2][4];   /* [linear][image] */
static void make(void)
{
    static unsigned char t[64 * 64 * 4]; int l, i, x, y;
    for (l = 0; l < 2; l++) for (i = 0; i < 4; i++) {
        for (y = 0; y < 64; y++) for (x = 0; x < 64; x++) { unsigned char *p = t + (y * 64 + x) * 4; int c = ((x >> 2) ^ (y >> 2)) & 1;
            p[0] = (unsigned char)(c ? 0xcc : 0x22 * i); p[1] = (unsigned char)((x >> 2) * 17); p[2] = (unsigned char)((y >> 2) * 17); p[3] = (unsigned char)(c ? 255 : 0x88); }
        glGenTextures(1, &tex[l][i]); glBindTexture(GL_TEXTURE_2D, tex[l][i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, l ? GL_LINEAR : GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, l ? GL_LINEAR : GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA4, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
    }
}
static const char *scene_name[] = { "modulate/replace", "modulate/add-signed", "blend off/on", "blend add/alpha", "nearest/linear", "repeat/clamp", "modulate/decal" };
enum { NS = 7 };
static int one_image;
static void state(int sc, int b, int i)
{
    if (one_image) i = 1;
    glDisable(GL_BLEND); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE); glColor4f(0.75f, 0.5f, 1.0f, 0.75f);
    glBindTexture(GL_TEXTURE_2D, tex[sc == 4 ? b : 0][i]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, sc == 5 && b ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    if (sc == 0 && b) glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    if (sc == 1 && b) { glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_ARB); glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB, GL_ADD_SIGNED_ARB); }
    if (sc == 2 && b) { glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); }
    if (sc == 3) { glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, b ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA); }
    if (sc == 6 && b) glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);
}
static void quad(float x, float y, float w, float h)
{
    glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(x, y); glTexCoord2f(1.5f, 0); glVertex2f(x + w, y); glTexCoord2f(1.5f, 1); glVertex2f(x + w, y + h); glTexCoord2f(0, 1); glVertex2f(x, y + h); glEnd();
}
/* random small triangles, one per cell, drawn back to back (the scenes of tex_edge_test.c): the setting alternates from triangle to triangle */
static unsigned long seed;
static int rn(int n) { seed = seed * 1103515245u + 12345u; return (int)((seed >> 16) % (unsigned)n); }
static void draw(int sc, unsigned char *out)
{
    static const int cells[] = { 8, 16, 40 }; int m, cx, cy, j, nt;
    for (m = 0; m < 3; m++) {
        int cell = cells[m]; seed = 99u + cell; nt = 0;
        glClearColor(0.25f, 0.25f, 0.25f, 1); glClear(GL_COLOR_BUFFER_BIT);
        for (cy = 0; cy + cell <= H; cy += cell) for (cx = 0; cx + cell <= W && nt < 2000; cx += cell) {
            int x[3], y[3]; for (j = 0; j < 3; j++) { x[j] = cx + 1 + rn(cell - 2); y[j] = cy + 1 + rn(cell - 2); }
            state(sc, nt & 1, (nt / 2) % 4);
            glBegin(GL_TRIANGLES); for (j = 0; j < 3; j++) { glTexCoord2f(j == 1 ? 1.5f : 0, j == 2); glVertex2i(x[j], y[j]); } glEnd(); nt++;
        }
        glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, out + m * W * H * 4);
    }
}
static int differ(void) { int i, n = 0; for (i = 0; i < 3 * W * H; i++) if (memcmp(ref + 4 * i, got + 4 * i, 3)) n++; return n; }
int main(void)
{
    CGDirectDisplayID ids[8]; CGDisplayCount nd = 0, di; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int found = 0, sc, r;
    setvbuf(stdout, 0, _IONBF, 0); CGGetActiveDisplayList(8, ids, &nd);
    for (di = 0; di < nd && !found; di++) {
        CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADisplayMask, (CGLPixelFormatAttribute)CGDisplayIDToOpenGLDisplayMask(ids[di]), (CGLPixelFormatAttribute)0 };
        if (CGLChoosePixelFormat(at, &pf, &npix) || !pf) { pf = 0; continue; }
        if (CGLCreateContext(pf, NULL, &ctx) || !ctx) continue;
        CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
        if (strstr((const char *)glGetString(GL_RENDERER), "Rage")) found = 1; else { CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); }
    }
    if (!found) { printf("no Rage context\n"); return 2; }
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glDisable(GL_DITHER); glEnable(GL_TEXTURE_2D);
    make();
    for (one_image = 0; one_image < 2; one_image++) for (sc = 0; sc < NS; sc++) {
        if (!sc) printf("-- %s\n", one_image ? "one image, only the setting changes" : "image and setting change together");
        int d1, d0, again;
        setenv("RAGE_XJOIN", "0", 1); draw(sc, ref); draw(sc, got); again = differ();
        setenv("RAGE_XJOIN", "1", 1); setenv("RAGE_XSYNC", "1", 1); for (d1 = 0, r = 0; r < 3; r++) { int d; draw(sc, got); d = differ(); if (d > d1) d1 = d; }
        setenv("RAGE_XSYNC", "0", 1); for (d0 = 0, r = 0; r < 3; r++) { int d; draw(sc, got); d = differ(); if (d > d0) d0 = d; }
        {   int dn; setenv("RAGE_SYNC", "0", 1); for (dn = 0, r = 0; r < 3; r++) { int d; draw(sc, got); d = differ(); if (d > dn) dn = d; } setenv("RAGE_SYNC", "1", 1);
            printf("%-22s split-again %5d   joined+write %6d   no setting write %6d   no write at all %6d\n", scene_name[sc], again, d1, d0, dn); }
    }
    printf("glError 0x%x\n", glGetError());
    return 0;
}
