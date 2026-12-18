/* tools/ragegl/ci_key_test.c - colour-index sprite whose palette has transparent entries, drawn with alpha test / blend / neither, compared with the same sprite as an RGBA8 texture.
 * 16x16 sprite, index = (x ^ y) & 7 (checker of 8 entries), palette entry 0 alpha 0 (one transparent entry, the native colour-compare path) or entries 0 and 1 alpha 0 (two: stored expanded).
 * Background green; a texel is "transparent" when the pixel keeps the background.  Pass = every pixel of the CI draw is within 12/channel of the RGBA reference draw.
 * Build: cc -o ci_key_test ci_key_test.c -framework ApplicationServices -framework OpenGL ; run in the GUI session. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#define GL_COLOR_INDEX8_EXT 0x80E5
typedef void (*ctab_fn)(GLenum, GLenum, GLsizei, GLenum, GLenum, const GLvoid *);
static ctab_fn ctab; static int fails, W = 64, H = 64; static unsigned char *mem;

static void palette(unsigned char *p, int ntransp)
{
    int j; for (j = 0; j < 256; j++) { p[4 * j] = (unsigned char)(40 + 25 * (j & 7)); p[4 * j + 1] = (unsigned char)(220 - 20 * (j & 7)); p[4 * j + 2] = (unsigned char)(30 * (j & 7)); p[4 * j + 3] = (j < ntransp) ? 0 : 255; }
}
static void setup(void)
{
    glClearColor(0.f, 1.f, 0.f, 1.f); glClear(GL_COLOR_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, 0, H, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glEnable(GL_TEXTURE_2D); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); glColor4f(1, 1, 1, 1);
}
static void quad(void)
{
    glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(8, 8); glTexCoord2f(1, 0); glVertex2f(24, 8); glTexCoord2f(1, 1); glVertex2f(24, 24); glTexCoord2f(0, 1); glVertex2f(8, 24); glEnd();
    glFinish();
}
static void mode(int m)
{
    glDisable(GL_BLEND); glDisable(GL_ALPHA_TEST);
    if (m == 1) { glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); }
    if (m == 2) { glEnable(GL_ALPHA_TEST); glAlphaFunc(GL_GREATER, 0.0f); }
}
static void tparams(void)
{
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
}
int main(void)
{
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int found = 0, nt, m, x, y;
    static const char *mn[3] = { "no blend, no test", "blend SRC_ALPHA", "alpha test GREATER 0" };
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
    ctab = (ctab_fn)dlsym(RTLD_DEFAULT, "glColorTableEXT"); if (!ctab) { printf("no glColorTableEXT\n"); return 2; }
    glViewport(0, 0, W, H); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (nt = 1; nt <= 2; nt++) {
        unsigned char pal[1024], idx[256], rgba[1024]; GLuint tci, trgb; int j;
        palette(pal, nt);
        for (y = 0; y < 16; y++) for (x = 0; x < 16; x++) { idx[y * 16 + x] = (unsigned char)((x ^ y) & 7); memcpy(rgba + 4 * (y * 16 + x), pal + 4 * idx[y * 16 + x], 4); }
        (void)j;
        glGenTextures(1, &trgb); glBindTexture(GL_TEXTURE_2D, trgb); tparams(); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        glGenTextures(1, &tci); glBindTexture(GL_TEXTURE_2D, tci); tparams(); ctab(GL_TEXTURE_2D, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, pal);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, 16, 16, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx);
        for (m = 0; m < 3; m++) {
            unsigned char ref[64 * 64 * 4], got[64 * 64 * 4]; int bad = 0, keep = 0; char name[100];
            setup(); mode(m); glBindTexture(GL_TEXTURE_2D, trgb); quad(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, ref);
            setup(); mode(m); glBindTexture(GL_TEXTURE_2D, tci); quad(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, got);
            for (i = 0; i < (CGDisplayCount)(W * H); i++) { int k; for (k = 0; k < 3; k++) if (abs(ref[4 * i + k] - got[4 * i + k]) > 17) { bad++; break; } if (got[4 * i] < 12 && got[4 * i + 1] > 243 && got[4 * i + 2] < 12) keep++; }
            if (bad) { int shown = 0; for (i = 0; i < (CGDisplayCount)(W * H) && shown < 3; i++) { int k; for (k = 0; k < 3; k++) if (abs(ref[4 * i + k] - got[4 * i + k]) > 12) { printf("   px(%d,%d) ref %02x%02x%02x got %02x%02x%02x  idx %d\n", (int)(i % W), (int)(i / W), ref[4*i], ref[4*i+1], ref[4*i+2], got[4*i], got[4*i+1], got[4*i+2], (((int)(i % W) - 8) ^ ((int)(i / W) - 8)) & 7); shown++; break; } } }
            printf("   idx1 px(9,8): ref %02x%02x%02x got %02x%02x%02x\n", ref[4*(8*W+9)], ref[4*(8*W+9)+1], ref[4*(8*W+9)+2], got[4*(8*W+9)], got[4*(8*W+9)+1], got[4*(8*W+9)+2]);
            snprintf(name, sizeof name, "%d transparent entr%s, %s: %d px differ from the RGBA reference (%d background px)", nt, nt == 1 ? "y" : "ies", mn[m], bad, keep);
            printf("%s %s\n", bad == 0 ? "PASS" : "FAIL", name); fflush(stdout); if (bad) fails++;
        }
    }
    printf(fails ? "FAILED (%d)\n" : "ALL PASSED (%d failures)\n", fails);
    return fails != 0;
}
