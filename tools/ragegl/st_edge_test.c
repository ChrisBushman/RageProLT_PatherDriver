/* tools/ragegl/st_edge_test.c - texel-exact sampling of sub-rectangle draws, including the ends of the texture (regression test for the S/T inset).
 *
 * The driver used to remap every in-range texcoord to u' = u*(w-1)/w + 0.5/w.  That moves the sample by (0.5 - u) texels (onto a texel boundary at both ends
 * of the texture); with the chip's ~-1 LSB (2^-16) interpolation bias the last N^2/65536 texels (1 @256, 4 @512, 16 @1024) of a 1:1 sub-rectangle draw
 * fetched the previous texel, and magnified draws at the ends were off by up to half a texel.  Texture atlases (OpenRCT2's GL11 engine) hit it.
 *
 * For N = 256, 512, 1024 and both RGBA8 and CI8 (shared palette) textures, each texel's colour encodes its own x (or y).  16-texel spans are drawn with
 * GL_NEAREST, texcoords inside [0,1], at 1x and 2x magnification at the left, middle and right (or top/middle/bottom) of the texture, and EVERY pixel is
 * checked against the texel it must show.  Also: a whole texture (64 @4x, 128 @2x, 256 @1x; REPEAT and CLAMP_TO_EDGE) must show texel 0 in its first pixel column/row and texel N-1 in the
 * last (the REPEAT wrap-around line the inset was originally added to prevent).
 * Build: cc -O2 -o st_edge_test st_edge_test.c -framework ApplicationServices -framework OpenGL ; run in the GUI session.  usage: st_edge_test [-v] */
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
static ctab_fn ctab; static int W = 800, H = 600, verbose; static unsigned char *mem;

/* nibble encoding: 17 steps per channel survive 565 / 4444 texel storage */
static void enc(int v, unsigned char *c) { c[0] = (unsigned char)((v & 15) * 17); c[1] = (unsigned char)(((v >> 4) & 15) * 17); c[2] = (unsigned char)(((v >> 8) & 15) * 17); }
static int dec(const unsigned char *p) { return ((p[0] + 8) / 17) | (((p[1] + 8) / 17) << 4) | (((p[2] + 8) / 17) << 8); }

static GLuint make_tex(int N, int ci8, int axis)
{
    GLuint t; int x, y; unsigned char *pix = malloc((size_t)N * N * (ci8 ? 1 : 4));
    for (y = 0; y < N; y++) for (x = 0; x < N; x++) {
        int v = axis == 0 ? x : y;
        if (ci8) pix[y * N + x] = (unsigned char)(v & 255);
        else { unsigned char *d = pix + ((size_t)y * N + x) * 4; enc(v, d); d[3] = 255; }
    }
    glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (ci8) {
        unsigned char pal[1024]; int i;
        for (i = 0; i < 256; i++) { unsigned char c[3]; enc(i, c); pal[4*i] = c[0]; pal[4*i+1] = c[1]; pal[4*i+2] = c[2]; pal[4*i+3] = 255; }
        ctab(GL_SHARED_TEXTURE_PALETTE_EXT, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, pal); glEnable(GL_SHARED_TEXTURE_PALETTE_EXT);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, N, N, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, pix);
    } else {
        glDisable(GL_SHARED_TEXTURE_PALETTE_EXT);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, N, N, 0, GL_RGBA, GL_UNSIGNED_BYTE, pix);
    }
    free(pix); return t;
}
/* draw texels [a, a+span) of the axis at `mag` x magnification (the other axis: one texel at N/2) and count pixels showing the wrong texel */
static int span_wrong(int N, int ci8, int axis, int a, int span, int mag)
{
    int w = axis == 0 ? span : 1, h = axis == 0 ? 1 : span, x0 = axis == 0 ? a : N / 2, y0 = axis == 0 ? N / 2 : a, pw = w * mag, ph = h * mag, px, py, bad = 0;
    unsigned char *rb = malloc((size_t)pw * ph * 4);
    glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_QUADS);
    glTexCoord2f((float)x0 / N, (float)y0 / N); glVertex2f(100, 100); glTexCoord2f((float)(x0 + w) / N, (float)y0 / N); glVertex2f(100 + pw, 100);
    glTexCoord2f((float)(x0 + w) / N, (float)(y0 + h) / N); glVertex2f(100 + pw, 100 + ph); glTexCoord2f((float)x0 / N, (float)(y0 + h) / N); glVertex2f(100, 100 + ph);
    glEnd();
    glFinish(); glReadPixels(100, H - 100 - ph, pw, ph, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    for (py = 0; py < ph; py++) for (px = 0; px < pw; px++) {
        int got = dec(rb + ((size_t)(ph - 1 - py) * pw + px) * 4), want = axis == 0 ? x0 + px / mag : y0 + py / mag;
        if (ci8) want &= 255; else want &= 4095;
        if (got != want) bad++;
    }
    free(rb); return bad;
}
/* whole NxN texture drawn at M x magnification with the given wrap mode: first/last pixel column (axis 0) or row (axis 1) must be texel 0 / texel N-1 */
static int wrap_line_wrong(int N, int M, int wrap, int ci8, int axis)
{
    const int S = N * M; int i, bad = 0; unsigned char *rb = malloc((size_t)S * S * 4); GLuint t = make_tex(N, ci8, axis);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
    glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(100, 100); glTexCoord2f(1, 0); glVertex2f(100 + S, 100); glTexCoord2f(1, 1); glVertex2f(100 + S, 100 + S); glTexCoord2f(0, 1); glVertex2f(100, 100 + S); glEnd();
    glFinish(); glReadPixels(100, H - 100 - S, S, S, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    for (i = 0; i < S; i++) {
        int c0 = axis == 0 ? dec(rb + ((size_t)(S - 1 - i) * S + 0) * 4) : dec(rb + ((size_t)(S - 1) * S + i) * 4), c1 = axis == 0 ? dec(rb + ((size_t)(S - 1 - i) * S + S - 1) * 4) : dec(rb + (size_t)i * 4);
        int w1 = (N - 1) & (ci8 ? 255 : 4095);
        if (c0 != 0 || c1 != w1) bad++;
    }
    glDeleteTextures(1, &t); free(rb); return bad;
}
int main(int argc, char **argv)
{
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int found = 0, fail = 0, cases = 0, N, ci8, axis, mag, k;
    static const int sizes[3] = { 256, 512, 1024 };
    if (argc > 1 && !strcmp(argv[1], "-v")) verbose = 1;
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
    glEnable(GL_TEXTURE_2D); glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    for (ci8 = 0; ci8 < 2; ci8++) for (k = 0; k < 3; k++) {
        N = sizes[k];
        for (axis = 0; axis < 2; axis++) {
            GLuint t = make_tex(N, ci8, axis); int pos[3]; pos[0] = 0; pos[1] = N / 2 - 8; pos[2] = N - 16;
            for (mag = 1; mag <= 2; mag++) { int p; for (p = 0; p < 3; p++) {
                int bad = span_wrong(N, ci8, axis, pos[p], 16, mag); cases++;
                if (bad) { fail++; printf("  FAIL %s %dx%d %c-axis mag %d at texel %d: %d of %d pixels show the wrong texel\n", ci8 ? "CI8 " : "RGBA", N, N, axis ? 'v' : 'u', mag, pos[p], bad, 16 * mag); }
                else if (verbose) printf("  ok   %s %dx%d %c-axis mag %d at texel %d\n", ci8 ? "CI8 " : "RGBA", N, N, axis ? 'v' : 'u', mag, pos[p]);
            } }
            glDeleteTextures(1, &t);
        }
    }
    for (ci8 = 0; ci8 < 2; ci8++) for (axis = 0; axis < 2; axis++) { int wi, ci;
        static const int wraps[2] = { 0x2901 /* GL_REPEAT */, 0x812F /* GL_CLAMP_TO_EDGE */ }, ns[3] = { 64, 128, 256 }, ms[3] = { 4, 2, 1 };
        for (wi = 0; wi < 2; wi++) for (ci = 0; ci < 3; ci++) {
            int bad = wrap_line_wrong(ns[ci], ms[ci], wraps[wi], ci8, axis); cases++;
            if (bad) { fail++; printf("  FAIL %s whole %dx%d texture at %dx, %s, %c-axis: %d edge pixels wrong\n", ci8 ? "CI8 " : "RGBA", ns[ci], ns[ci], ms[ci], wi ? "CLAMP_TO_EDGE" : "REPEAT", axis ? 'v' : 'u', bad); }
            else if (verbose) printf("  ok   %s whole %dx%d at %dx %s %c-axis edges\n", ci8 ? "CI8 " : "RGBA", ns[ci], ns[ci], ms[ci], wi ? "CLAMP_TO_EDGE" : "REPEAT", axis ? 'v' : 'u');
        }
    }
    printf("%s: %d cases, %d failed\n", fail ? "FAIL" : "PASS", cases, fail);
    return fail != 0;
}
