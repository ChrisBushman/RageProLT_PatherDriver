/* tools/ragegl/alpha_ramp_cgl.c - how many distinct alpha levels survive a blended alpha ramp on the Rage renderer (issue: Boss Rally car shadow is banded on the G4).
 * Off-screen 32 bpp drawable (so the framebuffer depth is not a variable).  Grey background (128), white RGBA texel row 256x1 with alpha = x, drawn 1:1 with GL_NEAREST,
 * blend SRC_ALPHA / ONE_MINUS_SRC_ALPHA: ideal result grey 128 + x*127/255 = 256 distinct-ish steps.  Variants: texture RGBA8 uploaded as GL_RGBA/GL_UNSIGNED_BYTE (what BRGL does for
 * alpha-only game textures), GL_UNSIGNED_INT_8_8_8_8, and vertex-alpha Gouraud ramp with no texture.  Prints the number of distinct output values per variant.
 * Variants (argv[1], default "120" = a 16-bit-stored texture first, then the two 8-bit-alpha ones into the same texture object: guards the sticky texel-format bug as well as the alpha precision).
 * Build: cc -o alpha_ramp_cgl alpha_ramp_cgl.c -framework ApplicationServices -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#define W 256
#define H 8
#define TH 4          /* texture rows: a 1-row texture is a degenerate case for some drivers */
static unsigned char mem[W * H * 4], rb[W * H * 4];
static int fails;
static int distinct(const unsigned char *row, int ch, int *minv, int *maxv)
{
    int seen[256] = { 0 }, n = 0, x; *minv = 255; *maxv = 0;
    for (x = 0; x < W; x++) { int v = row[x * 4 + ch]; if (!seen[v]) { seen[v] = 1; n++; } if (v < *minv) *minv = v; if (v > *maxv) *maxv = v; }
    return n;
}
static int g_levels;
static void report(const char *name)
{
    int mn, mx, n; glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    n = distinct(rb + (H / 2) * W * 4, 0, &mn, &mx);
    printf("%-46s distinct red values %3d  (range %3d..%3d)  samples x=0,64,128,192,255: %d %d %d %d %d\n", name, n, mn, mx,
           rb[(H / 2) * W * 4 + 0], rb[(H / 2) * W * 4 + 64 * 4], rb[(H / 2) * W * 4 + 128 * 4], rb[(H / 2) * W * 4 + 192 * 4], rb[(H / 2) * W * 4 + 255 * 4]);
    g_levels = n; fflush(stdout);
}
static void quad(void) { glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(0, 0); glTexCoord2f(1, 0); glVertex2f(W, 0); glTexCoord2f(1, 1); glVertex2f(W, H); glTexCoord2f(0, 1); glVertex2f(0, H); glEnd(); }
int main(int argc, char **argv)
{
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i; CGOpenGLDisplayMask mask = 0; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; CGLError e; GLuint tex;
    static unsigned char texel[W * 4 * TH]; static unsigned int texel32[W * TH]; int y; int x, v;
    CGGetActiveDisplayList(8, ids, &n);
    for (i = 0; i < n; i++) if ((int)CGDisplayBounds(ids[i]).size.width == 640 && (int)CGDisplayBounds(ids[i]).size.height == 480) mask = CGDisplayIDToOpenGLDisplayMask(ids[i]);
    if (!mask) { printf("no 640x480 Rage display\n"); return 2; }
    { CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADepthSize, (CGLPixelFormatAttribute)16, kCGLPFADisplayMask, (CGLPixelFormatAttribute)mask, (CGLPixelFormatAttribute)0 };
      e = CGLChoosePixelFormat(at, &pf, &npix); }
    if (e || !pf) { printf("pixel format error %d\n", (int)e); return 1; }
    if (CGLCreateContext(pf, NULL, &ctx) || CGLSetOffScreen(ctx, W, H, W * 4, mem)) { printf("context error\n"); return 1; }
    CGLSetCurrentContext(ctx);
    printf("GL_RENDERER: %s\n", glGetString(GL_RENDERER));
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, 0, H, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glDisable(GL_DEPTH_TEST); glDisable(GL_DITHER); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    for (y = 0; y < TH; y++) for (x = 0; x < W; x++) { unsigned char *t = texel + (y * W + x) * 4; t[0] = t[1] = t[2] = 255; t[3] = (unsigned char)x; texel32[y * W + x] = 0xffffff00u | (unsigned)x; }
    /* variant 1: vertex alpha ramp, no texture */
    glDisable(GL_TEXTURE_2D); glClearColor(0.5f, 0.5f, 0.5f, 1); glClear(GL_COLOR_BUFFER_BIT);
    glBegin(GL_QUADS); glColor4f(1, 1, 1, 0); glVertex2f(0, 0); glColor4f(1, 1, 1, 1); glVertex2f(W, 0); glColor4f(1, 1, 1, 1); glVertex2f(W, H); glColor4f(1, 1, 1, 0); glVertex2f(0, H); glEnd();
    report("vertex alpha ramp (no texture)");
    { const char *seq = argc > 1 ? argv[1] : "120"; int si; for (si = 0; seq[si]; si++) { v = seq[si] - '0';   /* optional argv[1]: variant digits to run in that order, e.g. "2" or "020" */
        glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        if (v == 0) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, TH, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
        else if (v == 1) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, W, TH, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
        else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, TH, 0, GL_RGBA, GL_UNSIGNED_INT_8_8_8_8, texel32);
        glEnable(GL_TEXTURE_2D); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE); glColor4f(1, 1, 1, 1);
        glClearColor(0.5f, 0.5f, 0.5f, 1); glClear(GL_COLOR_BUFFER_BIT); quad();
        report(v == 0 ? "texture GL_RGBA8 / UNSIGNED_BYTE (BRGL)" : v == 1 ? "texture GL_RGBA / UNSIGNED_BYTE" : "texture GL_RGBA8 / UNSIGNED_INT_8_8_8_8");
        if (v != 1) { printf("%s variant %d keeps >= 100 alpha levels (8-bit alpha stored as ARGB8888)\n", g_levels >= 100 ? "PASS" : "FAIL", v); if (g_levels < 100) fails++; }
        glDeleteTextures(1, &tex);
    } }
    CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); CGLDestroyPixelFormat(pf);
    printf("%s (%d failure%s)\n", fails ? "FAILED" : "ALL PASSED", fails, fails == 1 ? "" : "s");
    return fails != 0;
}
