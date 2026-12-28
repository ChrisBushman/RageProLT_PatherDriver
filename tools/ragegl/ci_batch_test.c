/* tools/ragegl/ci_batch_test.c - a colour-index (CI8) draw run longer than one kernel submit chunk must draw every primitive.
 *
 * rgb_flush_ex splits a batch into chunks of at most 8000 register pairs.  The kext runs the CI8 palette seed draw (itself a textured quad that rewrites the texture size / pitch /
 * scale / offset registers) before EVERY chunk, but only the first chunk carries the state block, so every later chunk sampled with the seed's setup: in one glBegin/glEnd (or one
 * glDrawArrays) of 8x8 textured quads, quad 182 onward came out black (never drawn) -- RGBA and flat-colour quads of the same register-pair count were fine.  A texture atlas engine
 * (OpenRCT2 GL11, 1024x1024 CI8 pages) loses large parts of the picture to it.
 *
 * Draws M quads (M up to 1500, 1:1 8x8 cells of a 1024x1024 CI8 page, shared palette) in ONE glBegin/glEnd and ONE glDrawArrays, then checks the centre of EVERY quad.  Also RGBA8 (control).
 * Build: cc -O2 -o ci_batch_test ci_batch_test.c -framework ApplicationServices -framework OpenGL ; run in the GUI session.  usage: ci_batch_test */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#define GL_COLOR_INDEX8_EXT 0x80E5
#define GL_SHARED_TEXTURE_PALETTE_EXT 0x81FB
typedef void (*ctab_fn)(GLenum, GLenum, GLsizei, GLenum, GLenum, const GLvoid *);
static ctab_fn ctab; static int W = 800, H = 600; static unsigned char *mem;
static void col_of(int i, unsigned char *c) { c[0] = (unsigned char)((i & 15) * 17); c[1] = (unsigned char)(((i >> 4) & 15) * 17); c[2] = 0; }
#define P 1024
static int cell_val(int sx, int sy) { return ((sx >> 3) * 7 + (sy >> 3) * 13) & 255; }
/* draw M quads; returns the number of wrong quads, *first = index of the first one */
static int batch(int M, int arrays, int *first)
{
    static float va[1500 * 16]; static int sx[1500], sy[1500], ux[1500], uy[1500]; unsigned char *rb = malloc((size_t)W * H * 4); int q, bad = 0, cols = W / 10;
    *first = -1; glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    for (q = 0; q < M; q++) { sx[q] = (q % cols) * 10 + 1; sy[q] = (q / cols) * 10 + 1; ux[q] = ((q * 37) % (P / 8 - 2) + 1) * 8; uy[q] = ((q * 91) % (P / 8 - 2) + 1) * 8; }
    if (!arrays) glBegin(GL_QUADS);
    for (q = 0; q < M; q++) {
        float u0 = (float)ux[q] / P, v0 = (float)uy[q] / P, u1 = (float)(ux[q] + 8) / P, v1 = (float)(uy[q] + 8) / P, x0 = (float)sx[q], y0 = (float)sy[q], x1 = x0 + 8, y1 = y0 + 8;
        float v[16] = { x0, y0, u0, v0, x1, y0, u1, v0, x1, y1, u1, v1, x0, y1, u0, v1 }; int k;
        if (!arrays) { for (k = 0; k < 4; k++) { glTexCoord2f(v[k * 4 + 2], v[k * 4 + 3]); glVertex2f(v[k * 4], v[k * 4 + 1]); } }
        else memcpy(va + q * 16, v, sizeof v);
    }
    if (!arrays) glEnd();
    else { glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_TEXTURE_COORD_ARRAY); glVertexPointer(2, GL_FLOAT, 16, va); glTexCoordPointer(2, GL_FLOAT, 16, va + 2); glDrawArrays(GL_QUADS, 0, M * 4); glDisableClientState(GL_VERTEX_ARRAY); glDisableClientState(GL_TEXTURE_COORD_ARRAY); }
    glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    for (q = 0; q < M; q++) {
        const unsigned char *p = rb + ((size_t)(H - 1 - (sy[q] + 4)) * W + sx[q] + 4) * 4; unsigned char ex[3]; col_of(cell_val(ux[q], uy[q]), ex);
        if (abs(p[0] - ex[0]) > 9 || abs(p[1] - ex[1]) > 9 || abs(p[2] - ex[2]) > 9) { bad++; if (*first < 0) *first = q; }
    }
    free(rb); return bad;
}
int main(void)
{
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int found = 0, fail = 0, cases = 0, ci8, ai, mi;
    static const int Ms[4] = { 150, 183, 400, 1500 };
    unsigned char *pix, pal[1024]; GLuint t; int x, y;
    CGGetActiveDisplayList(8, ids, &n);
    for (i = 0; i < n && !found; i++) {
        CGOpenGLDisplayMask mask = CGDisplayIDToOpenGLDisplayMask(ids[i]);
        CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADepthSize, (CGLPixelFormatAttribute)16, kCGLPFADisplayMask, (CGLPixelFormatAttribute)mask, (CGLPixelFormatAttribute)0 };
        if (CGLChoosePixelFormat(at, &pf, &npix) || !pf) { pf = 0; continue; }
        if (CGLCreateContext(pf, NULL, &ctx) || !ctx) continue;
        mem = calloc((size_t)W * H, 4); CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
        if (strstr((const char *)glGetString(GL_RENDERER), "Rage")) found = 1; else { CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); free(mem); }
    }
    if (!found) { printf("no Rage context\n"); return 2; }
    ctab = (ctab_fn)dlsym(RTLD_DEFAULT, "glColorTableEXT");
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    pix = malloc((size_t)P * P);
    for (y = 0; y < P; y++) for (x = 0; x < P; x++) pix[y * P + x] = (unsigned char)cell_val(x, y);
    for (i = 0; i < 256; i++) { unsigned char c[3]; col_of((int)i, c); pal[4 * i] = c[0]; pal[4 * i + 1] = c[1]; pal[4 * i + 2] = c[2]; pal[4 * i + 3] = 255; }
    for (ci8 = 1; ci8 >= 0; ci8--) {
        glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
        if (ci8) { ctab(GL_SHARED_TEXTURE_PALETTE_EXT, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, pal); glEnable(GL_SHARED_TEXTURE_PALETTE_EXT); glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, P, P, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, pix); }
        else { unsigned char *r4 = malloc((size_t)P * P * 4); for (i = 0; i < (CGDisplayCount)(P * P); i++) { unsigned char c[3]; col_of(pix[i], c); r4[4 * i] = c[0]; r4[4 * i + 1] = c[1]; r4[4 * i + 2] = c[2]; r4[4 * i + 3] = 255; }
               glDisable(GL_SHARED_TEXTURE_PALETTE_EXT); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, P, P, 0, GL_RGBA, GL_UNSIGNED_BYTE, r4); free(r4); }
        glEnable(GL_TEXTURE_2D);
        for (ai = 0; ai < 2; ai++) for (mi = 0; mi < 4; mi++) {
            int first, bad = batch(Ms[mi], ai, &first); cases++;
            if (bad) { fail++; printf("  FAIL %s %s M=%d quads: %d wrong, first bad quad %d\n", ci8 ? "CI8 " : "RGBA", ai ? "glDrawArrays" : "glBegin/End ", Ms[mi], bad, first); }
        }
        glDeleteTextures(1, &t);
    }
    printf("%s: %d cases, %d failed\n", fail ? "FAIL" : "PASS", cases, fail);
    return fail != 0;
}
