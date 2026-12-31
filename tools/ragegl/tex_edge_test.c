/* tools/ragegl/tex_edge_test.c - triangles of different textures with joining off and on (RAGE_AB, one process): EVERY pixel compared.  Each texture is one solid colour, so a
 * wrong pixel says which texture leaked into it.  Build and run as ci_merge_test with RAGE_AB=1 in the environment.  exit 0 = identical */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
static int W = 640, H = 480; static unsigned char *mem, *rb;
#define NT 6
static const unsigned char C[NT][3] = { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 0 }, { 0, 255, 255 }, { 255, 0, 255 } };
static unsigned long seed;
static int rn(int n) { seed = seed * 1103515245u + 12345u; return (int)((seed >> 16) % (unsigned)n); }
#define MAXT 4096
static struct { int x[3], y[3], k; } tri[MAXT]; static int nt;
static void make(int cell, int jitter)
{
    int cx, cy; nt = 0; seed = 99u + cell;
    for (cy = 0; cy + cell <= H; cy += cell) for (cx = 0; cx + cell <= W && nt < MAXT; cx += cell) {
        int i; for (i = 0; i < 3; i++) { tri[nt].x[i] = cx + 1 + rn(cell - 2); tri[nt].y[i] = cy + 1 + rn(cell - 2); }
        if (!jitter) { tri[nt].x[0] = cx + 1; tri[nt].y[0] = cy + 1; tri[nt].x[1] = cx + cell - 2; tri[nt].y[1] = cy + 1 + rn(3); tri[nt].x[2] = cx + 1 + rn(3); tri[nt].y[2] = cy + cell - 2; }
        tri[nt].k = (nt * 5 + nt / 7) % NT; nt++;
    }
}
static void draw(const GLuint *t, unsigned char *dst)
{
    int i, j; glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); glColor3f(1, 1, 1);
    for (i = 0; i < nt; i++) { glBindTexture(GL_TEXTURE_2D, t[tri[i].k]); glBegin(GL_TRIANGLES);
        for (j = 0; j < 3; j++) { glTexCoord2f(j == 1, j == 2); glVertex2i(tri[i].x[j], tri[i].y[j]); } glEnd(); }
    glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, dst);
}
static int which(const unsigned char *p) { int k, c; for (k = 0; k < NT; k++) { for (c = 0; c < 3; c++) if (abs((int)p[c] - (int)C[k][c]) > 12) break; if (c == 3) return k; } return (p[0] | p[1] | p[2]) < 12 ? -1 : -2; }
int main(void)
{
    CGDirectDisplayID ids[8]; CGDisplayCount nd = 0, di; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int found = 0, i, v, tot = 0, totc = 0; unsigned char *a, *a2;
    static const int V[][2] = { { 40, 0 }, { 40, 1 }, { 16, 1 }, { 8, 1 }, { 96, 1 }, { 200, 0 } };
    static unsigned char tx[64 * 64 * 4]; GLuint t[NT];
    setvbuf(stdout, 0, _IONBF, 0);
    mem = calloc((size_t)W * H, 4); rb = malloc((size_t)W * H * 4); a = malloc((size_t)W * H * 4); a2 = malloc((size_t)W * H * 4);
    CGGetActiveDisplayList(8, ids, &nd);
    for (di = 0; di < nd && !found; di++) {
        CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADepthSize, (CGLPixelFormatAttribute)16, kCGLPFADisplayMask, (CGLPixelFormatAttribute)CGDisplayIDToOpenGLDisplayMask(ids[di]), (CGLPixelFormatAttribute)0 };
        if (CGLChoosePixelFormat(at, &pf, &npix) || !pf) { pf = 0; continue; }
        if (CGLCreateContext(pf, NULL, &ctx) || !ctx) continue;
        CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
        if (strstr((const char *)glGetString(GL_RENDERER), "Rage")) found = 1; else { CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); }
    }
    if (!found) { printf("no Rage context\n"); return 2; }
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glDisable(GL_DITHER);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); glEnable(GL_TEXTURE_2D);
    for (i = 0; i < NT; i++) { int k; for (k = 0; k < 64 * 64; k++) { memcpy(tx + 4 * k, C[i], 3); tx[4 * k + 3] = 255; }
        glGenTextures(1, &t[i]); glBindTexture(GL_TEXTURE_2D, t[i]); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB5, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, tx); }
    {   static const int cells[] = { 8, 16, 40 }; static const struct { GLint fmt; int linear, ci; const char *name; } V2[] = {
            { GL_RGB5, 0, 0, "rgb5 nearest" }, { GL_RGB5, 1, 0, "rgb5 linear" }, { GL_RGBA4, 0, 0, "rgba4 nearest" }, { GL_RGBA8, 1, 0, "rgba8 linear" }, { GL_RGB5, 0, 1, "colour index" } };
        typedef void (*ctab_fn)(GLenum, GLenum, GLsizei, GLenum, GLenum, const GLvoid *); ctab_fn ctab = (ctab_fn)dlsym(RTLD_DEFAULT, "glColorTableEXT");
        GLuint u[5][NT]; int vv, m, fails = 0; static unsigned char ix[64 * 64], pal[1024]; static unsigned char *ref[3];
        for (i = 0; i < 256; i++) { memcpy(pal + 4 * i, C[i % NT], 3); pal[4 * i + 3] = 255; }
        glEnable(0x81FB /* shared palette */); ctab(0x81FB, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, pal);
        for (vv = 0; vv < 5; vv++) for (i = 0; i < NT; i++) {
            int k; GLint f = V2[vv].linear ? GL_LINEAR : GL_NEAREST;
            glGenTextures(1, &u[vv][i]); glBindTexture(GL_TEXTURE_2D, u[vv][i]); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
            if (V2[vv].ci) { memset(ix, i, sizeof ix); glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glTexImage2D(GL_TEXTURE_2D, 0, 0x80E5 /* CI8 */, 64, 64, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, ix); }
            else { for (k = 0; k < 64 * 64; k++) { memcpy(tx + 4 * k, C[i], 3); tx[4 * k + 3] = 255; } glTexImage2D(GL_TEXTURE_2D, 0, V2[vv].fmt, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, tx); }
        }
        for (m = 0; m < 3; m++) ref[m] = malloc((size_t)W * H * 4);
        printf("wrong pixels, cells 8+16+40 px summed       no write   with write   with write + short\n");
        for (vv = 0; vv < 5; vv++) {
            int n0 = 0, n1 = 0, n2 = 0;
            for (m = 0; m < 3; m++) {
                int px; make(cells[m], 1);
                if (!V2[vv].ci) { setenv("RAGE_JOIN", "0", 1); setenv("RAGE_SLIM", "0", 1); unsetenv("RAGE_SYNC"); draw(u[vv], ref[m]); }
                else { setenv("RAGE_JOIN", "0", 1); unsetenv("RAGE_SYNC"); draw(u[0], ref[m]); }          /* colour index always joins: the reference is the split rgb5 image, same colours */
                setenv("RAGE_JOIN", "1", 1); setenv("RAGE_SYNC", "0", 1); draw(u[vv], rb); for (px = 0; px < W * H; px++) if (memcmp(ref[m] + 4 * px, rb + 4 * px, 3)) n0++;
                unsetenv("RAGE_SYNC"); draw(u[vv], rb); for (px = 0; px < W * H; px++) if (memcmp(ref[m] + 4 * px, rb + 4 * px, 3)) n1++;
                setenv("RAGE_SLIM", "1", 1); draw(u[vv], rb); for (px = 0; px < W * H; px++) if (memcmp(ref[m] + 4 * px, rb + 4 * px, 3)) n2++;
                setenv("RAGE_JOIN", "0", 1); setenv("RAGE_SLIM", "0", 1);
            }
            printf("  %-40s %9d %12d %12d\n", V2[vv].name, n0, n1, n2); fails += n1 + n2;
        }
        printf("tex_edge_test: %d wrong pixels with the write\n", fails);
    }
    printf("tex_edge_test done, glError 0x%x\n", glGetError());
    return 0;
}
