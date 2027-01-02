/* tools/ragegl/big_stream_test.c - command streams from a few hundred bytes to more than both kernel command buffers: every quad checked.
 * Build: cc -O2 -o big_stream_test big_stream_test.c -framework ApplicationServices -framework OpenGL */
#include <unistd.h>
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
/* draw M quads (4x4 cells on a 5-pixel grid, up to 19200 per screen) in calls of 1000, `passes` times over; returns wrong quads */
static int batch(int M, int passes, int *first)
{
    static float va[19200 * 16]; static int ux[19200], uy[19200]; unsigned char *rb = malloc((size_t)W * H * 4); int q, p, bad = 0, cols = W / 5;
    *first = -1; glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_TEXTURE_COORD_ARRAY); glVertexPointer(2, GL_FLOAT, 16, va); glTexCoordPointer(2, GL_FLOAT, 16, va + 2);
    for (p = 0; p < passes; p++) {
        for (q = 0; q < M; q++) {
            float x0 = (float)((q % cols) * 5), y0 = (float)((q / cols) * 5), x1 = x0 + 4, y1 = y0 + 4, u0, v0, u1, v1; int k = p * 5 + q;
            ux[q] = ((k * 37) % (P / 8 - 2) + 1) * 8; uy[q] = ((k * 91) % (P / 8 - 2) + 1) * 8;    /* every pass draws different texels: the last one must show */
            u0 = (float)ux[q] / P; v0 = (float)uy[q] / P; u1 = (float)(ux[q] + 4) / P; v1 = (float)(uy[q] + 4) / P;
            { float v[16] = { x0, y0, u0, v0, x1, y0, u1, v0, x1, y1, u1, v1, x0, y1, u0, v1 }; memcpy(va + q * 16, v, sizeof v); }
        }
        for (q = 0; q < M; q += 1000) glDrawArrays(GL_QUADS, q * 4, (M - q < 1000 ? M - q : 1000) * 4);
    }
    glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    for (q = 0; q < M; q++) {
        const unsigned char *px = rb + ((size_t)(H - 1 - ((q / cols) * 5 + 2)) * W + (q % cols) * 5 + 2) * 4; unsigned char ex[3]; col_of(cell_val(ux[q], uy[q]), ex);
        if (abs(px[0] - ex[0]) > 9 || abs(px[1] - ex[1]) > 9 || abs(px[2] - ex[2]) > 9) { bad++; if (*first < 0) *first = q; }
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
    ci8 = 1; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
    ctab(GL_SHARED_TEXTURE_PALETTE_EXT, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, pal); glEnable(GL_SHARED_TEXTURE_PALETTE_EXT);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, P, P, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, pix); glEnable(GL_TEXTURE_2D);
    {   static const int Ms[11][2] = { {4,1}, {24,1}, {60,1}, {300,1}, {2000,1}, {7000,1}, {13000,1}, {19200,1}, {19200,2}, {19200,3}, {19200,8} };
        for (mi = 0; mi < 11; mi++) {
            int first, bad; printf("M=%d x%d ... ", Ms[mi][0], Ms[mi][1]); fflush(stdout); sync();
            bad = batch(Ms[mi][0], Ms[mi][1], &first); cases++;
            if (bad) { fail++; printf("FAIL: %d wrong, first %d\n", bad, first); } else printf("ok\n");
            fflush(stdout);
            if (bad) break;
        }
    }
    (void)ai;
    printf("%s: %d cases, %d failed\n", fail ? "FAIL" : "PASS", cases, fail);
    return fail != 0;
}
