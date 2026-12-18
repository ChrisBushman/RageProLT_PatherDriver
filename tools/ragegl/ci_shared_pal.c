/* tools/ragegl/ci_shared_pal.c - does a colour-index texture draw with (a) its own palette, (b) the SHARED texture palette, (c) a shared palette changed between two draws?
 * 16x16 GL_COLOR_INDEX8_EXT texture (index = x + 16*y), drawn 1:1 into a 64x64 off-screen drawable on the Rage; pixels read back and compared with the palette (tolerance 12 per
 * channel: the chip's palette is RGB565 and the 16 bpp drawable dithers).  The question behind it: can an app pick a palette per draw (remap tables) with only standard GL?
 * Build: cc -o ci_shared_pal ci_shared_pal.c -framework ApplicationServices -framework OpenGL ; run in the GUI session. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>

#define GL_SHARED_TEXTURE_PALETTE_EXT 0x81FB
#define GL_COLOR_INDEX8_EXT           0x80E5
typedef void (*ctab_fn)(GLenum, GLenum, GLsizei, GLenum, GLenum, const GLvoid *);
static ctab_fn ctab;
static int fails, W = 64, H = 64;
static unsigned char *mem;

static void pal_make(unsigned char *pal, int which)        /* which 0: red ramp, 1: green ramp (blue falls) */
{
    int j; for (j = 0; j < 256; j++) { pal[3 * j] = which ? 0 : (unsigned char)j; pal[3 * j + 1] = which ? (unsigned char)j : 0; pal[3 * j + 2] = (unsigned char)(255 - j); }
}
static void draw(void)
{
    glClearColor(0.f, 0.f, 0.f, 1.f); glClear(GL_COLOR_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, 0, H, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glEnable(GL_TEXTURE_2D); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glColor4f(1, 1, 1, 1);
    glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(0, 0); glTexCoord2f(1, 0); glVertex2f(16, 0); glTexCoord2f(1, 1); glVertex2f(16, 16); glTexCoord2f(0, 1); glVertex2f(0, 16); glEnd();
    glFinish();
}
/* count of the 256 texels whose pixel matches palette `which` within tolerance; also fills got[] for the sample indices */
static int match(int which, unsigned char *got)
{
    unsigned char rb[64 * 64 * 4], pal[768]; int i, ok = 0;
    pal_make(pal, which); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    for (i = 0; i < 256; i++) {
        const unsigned char *q = rb + (((size_t)(i / 16) * W) + (i % 16)) * 4; int d0 = abs(q[0] - pal[3 * i]), d1 = abs(q[1] - pal[3 * i + 1]), d2 = abs(q[2] - pal[3 * i + 2]);
        if (d0 <= 12 && d1 <= 12 && d2 <= 12) ok++;
    }
    { static const int s[4] = { 0, 1, 100, 255 }; int k; for (k = 0; k < 4; k++) { const unsigned char *q = rb + (((size_t)(s[k] / 16) * W) + (s[k] % 16)) * 4; memcpy(got + 4 * k, q, 4); } }
    return ok;
}
static void show(const char *what, int which, int n, const unsigned char *g)
{
    printf("%-58s matches palette %c: %3d/256   px[0]=%02x%02x%02x px[1]=%02x%02x%02x px[100]=%02x%02x%02x px[255]=%02x%02x%02x\n", what, which ? 'B' : 'A', n,
           g[0], g[1], g[2], g[4], g[5], g[6], g[8], g[9], g[10], g[12], g[13], g[14]);
    fflush(stdout);
}
#define CHECK(name, cond) do { int ok_ = (cond); printf("%s %s\n", ok_ ? "PASS" : "FAIL", name); fflush(stdout); if (!ok_) fails++; } while (0)

int main(void)
{
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int found = 0;
    unsigned char idx[256], palA[768], palB[768], got[16]; GLuint tex = 0; int m;
    CGGetActiveDisplayList(8, ids, &n);
    for (i = 0; i < n && !found; i++) {
        CGOpenGLDisplayMask mask = CGDisplayIDToOpenGLDisplayMask(ids[i]);
        CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADepthSize, (CGLPixelFormatAttribute)16,
                                         kCGLPFADisplayMask, (CGLPixelFormatAttribute)mask, (CGLPixelFormatAttribute)0 };
        if (CGLChoosePixelFormat(at, &pf, &npix) || !pf) { pf = 0; continue; }
        if (CGLCreateContext(pf, NULL, &ctx) || !ctx) continue;
        mem = calloc((size_t)W * H, 4); CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
        if (strstr((const char *)glGetString(GL_RENDERER), "Rage")) found = 1; else { CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); free(mem); }
    }
    if (!found) { printf("no Rage context\n"); return 2; }
    ctab = (ctab_fn)dlsym(RTLD_DEFAULT, "glColorTableEXT");
    if (!ctab) { printf("no glColorTableEXT\n"); return 2; }
    for (m = 0; m < 256; m++) idx[m] = (unsigned char)m;
    pal_make(palA, 0); pal_make(palB, 1);
    glViewport(0, 0, W, H);
    glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    printf("GL_RENDERER: %s\n", glGetString(GL_RENDERER));

    /* (a) the texture's own palette (the path the driver already supports natively) */
    ctab(GL_TEXTURE_2D, GL_RGB8, 256, GL_RGB, GL_UNSIGNED_BYTE, palA);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, 16, 16, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx);
    draw(); m = match(0, got); show("(a) own palette A", 0, m, got); CHECK("(a) own palette: all 256 texels match A", m == 256);
    ctab(GL_TEXTURE_2D, GL_RGB8, 256, GL_RGB, GL_UNSIGNED_BYTE, palB);
    draw(); m = match(1, got); show("(a2) own palette changed to B, same texture", 1, m, got); CHECK("(a2) own palette changed: all match B", m == 256);

    /* (b) shared palette: a new texture with NO palette of its own, shared palette enabled */
    { GLuint t2 = 0; glGenTextures(1, &t2); glBindTexture(GL_TEXTURE_2D, t2);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
      glEnable(GL_SHARED_TEXTURE_PALETTE_EXT); ctab(GL_SHARED_TEXTURE_PALETTE_EXT, GL_RGB8, 256, GL_RGB, GL_UNSIGNED_BYTE, palA);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, 16, 16, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx);
      printf("  (b) glGetError after upload: 0x%x\n", (unsigned)glGetError());
      draw(); m = match(0, got); show("(b) shared palette A, texture without own palette", 0, m, got); CHECK("(b) shared palette A is used", m == 256);
      /* (c) shared palette changed between two draws of the same texture */
      ctab(GL_SHARED_TEXTURE_PALETTE_EXT, GL_RGB8, 256, GL_RGB, GL_UNSIGNED_BYTE, palB);
      draw(); m = match(1, got); show("(c) shared palette changed to B, same texture", 1, m, got); CHECK("(c) shared palette change takes effect without re-uploading the texture", m == 256);
      ctab(GL_SHARED_TEXTURE_PALETTE_EXT, GL_RGB8, 256, GL_RGB, GL_UNSIGNED_BYTE, palA);
      draw(); m = match(0, got); show("(c2) shared palette back to A", 0, m, got); CHECK("(c2) and back", m == 256);
      glDisable(GL_SHARED_TEXTURE_PALETTE_EXT); }
    CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); CGLDestroyPixelFormat(pf);
    printf("%s (%d failure%s)\n", fails ? "FAILED" : "ALL PASSED", fails, fails == 1 ? "" : "s");
    return fails != 0;
}
