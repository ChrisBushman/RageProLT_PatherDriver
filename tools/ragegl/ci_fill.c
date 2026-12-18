/* tools/ragegl/ci_fill.c - cost of discarded texels: same quads, texture opaque / half transparent / all transparent. (derived from ci_mix.c) (docs: Alpine Adventures, full-screen redraw): NQ sprites of SZxSZ px per frame, the shared palette changed
 * every `run` sprites (round-robin over NP palettes), index 0 transparent.  Variants: ci8 (shared palette + alpha test, native chroma key), ci8own (one texture object per palette),
 * rgba4 (GL_RGBA4 texture, alpha test, no palettes), rgb565 (opaque, no test: fill-rate floor).  usage: ci_mix [NQ] [SZ] [run] [NP] [frames]
 * Build: cc -O2 -o ci_mix ci_mix.c -framework ApplicationServices -framework OpenGL ; run in the GUI session. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <sys/time.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#define GL_COLOR_INDEX8_EXT 0x80E5
#define GL_SHARED_TEXTURE_PALETTE_EXT 0x81FB
typedef void (*ctab_fn)(GLenum, GLenum, GLsizei, GLenum, GLenum, const GLvoid *);
static ctab_fn ctab; static int W = 640, H = 480; static unsigned char *mem;
static double now_ms(void) { struct timeval tv; gettimeofday(&tv, 0); return tv.tv_sec * 1000.0 + tv.tv_usec / 1000.0; }
static void tparams(void) { glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP); }
static int NQ = 2000, SZ = 46, FR = 15;
static double run(int test, int frames)
{
    int f, q; double t0 = 0; float tc = SZ / 64.0f;
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glEnable(GL_TEXTURE_2D); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    if (test) { glEnable(GL_ALPHA_TEST); glAlphaFunc(GL_GREATER, 0.0f); } else glDisable(GL_ALPHA_TEST);
    for (f = -2; f < frames; f++) {
        if (f == 0) { glFinish(); t0 = now_ms(); }
        glClear(GL_COLOR_BUFFER_BIT);
        for (q = 0; q < NQ; q++) {
            float x = (float)((q * 37) % (W - SZ)), y = (float)((q * 53) % (H - SZ));
            glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(x, y); glTexCoord2f(tc, 0); glVertex2f(x + SZ, y); glTexCoord2f(tc, tc); glVertex2f(x + SZ, y + SZ); glTexCoord2f(0, tc); glVertex2f(x, y + SZ); glEnd();
        }
        glFlush();
    }
    glFinish(); return (now_ms() - t0) / frames;
}
int main(int argc, char **argv)
{
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int found = 0, j, v; GLuint t;
    unsigned short a4[64 * 64]; unsigned char idx[64 * 64], pal[1024];
    if (argc > 1) NQ = atoi(argv[1]); if (argc > 2) SZ = atoi(argv[2]); if (argc > 3) FR = atoi(argv[3]);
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
    ctab = (ctab_fn)dlsym(RTLD_DEFAULT, "glColorTableEXT"); glViewport(0, 0, W, H); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (j = 0; j < 256; j++) { pal[4*j] = (unsigned char)(j*3); pal[4*j+1] = (unsigned char)(255-j); pal[4*j+2] = (unsigned char)j; pal[4*j+3] = j ? 255 : 0; }
    printf("%d quads of %dx%d (%d px, %.2f Mpx/frame), %d frames; ms/frame\n", NQ, SZ, SZ, SZ * SZ, NQ * (double)SZ * SZ / 1e6, FR);
    printf("%-34s %9s %9s %9s\n", "", "opaque", "half", "all-transp");
    for (v = 0; v < 3; v++) {   /* 0 = RGBA4 + alpha test, 1 = CI8 (native key) + alpha test, 2 = RGBA4 opaque texture, NO alpha test (write every texel) */
        double r[3]; int k;
        for (k = 0; k < 3; k++) {   /* texel coverage: 0 opaque, 1 left half transparent, 2 all transparent */
            glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); tparams();
            for (j = 0; j < 64 * 64; j++) { int x = j % 64, transp = (k == 2) || (k == 1 && x < 32); a4[j] = transp ? 0x0f00 : 0xf00f; if (v == 2) a4[j] = 0xf00f; idx[j] = transp ? 0 : (unsigned char)(1 + (j & 127)); }
            if (v == 1) { ctab(GL_TEXTURE_2D, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, pal); glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, 64, 64, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx); }
            else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA4, 64, 64, 0, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, a4);
            r[k] = run(v != 2, FR);
        }
        printf("%-34s %9.2f %9.2f %9.2f\n", v == 0 ? "RGBA4 + alpha test" : v == 1 ? "CI8 + chroma key (alpha test)" : "RGBA4, all texels opaque, no test", r[0], r[1], r[2]); fflush(stdout);
    }
    return 0;
}
