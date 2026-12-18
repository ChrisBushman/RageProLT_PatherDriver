/* tools/ragegl/ci_bench.c - E3: cost of drawing many small textured sprite quads through the real GL stack (off-screen accelerated context on the Rage), as a palette-index
 * sprite renderer would: N quads of 16x16 pixels per frame, split into K batches (one texture object per batch = one palette per batch for colour-index textures).
 * Formats: ci8 (GL_COLOR_INDEX8_EXT, own palette per texture object), 1555 (GL_RGB5_A1, alpha test), 565.  Prints ms/frame and us/quad (draws + glFinish; no read-back).
 * usage: ci_bench [N] [frames]       Build: cc -o ci_bench ci_bench.c -framework ApplicationServices -framework OpenGL ; run in the GUI session. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <sys/time.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>

#define GL_COLOR_INDEX8_EXT 0x80E5
typedef void (*ctab_fn)(GLenum, GLenum, GLsizei, GLenum, GLenum, const GLvoid *);
static ctab_fn ctab;
static double now_ms(void) { struct timeval tv; gettimeofday(&tv, 0); return tv.tv_sec * 1000.0 + tv.tv_usec / 1000.0; }

#define TS 64                                   /* texture size: 64x64 (a sprite sheet cell); sprites sample a 16x16 piece */
static GLuint texs[128];

static void mk_textures(const char *fmt, int K)
{
    int k, i; unsigned char idx[TS * TS], pal[768]; unsigned short px[TS * TS];
    for (i = 0; i < TS * TS; i++) { idx[i] = (unsigned char)(1 + (i * 7) % 250); px[i] = (unsigned short)(0x8000 | (i * 2654435761u >> 17)); }
    glGenTextures(K, texs); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (k = 0; k < K; k++) {
        glBindTexture(GL_TEXTURE_2D, texs[k]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
        if (!strcmp(fmt, "ci8")) {
            for (i = 0; i < 256; i++) { pal[3 * i] = (unsigned char)(i + k * 3); pal[3 * i + 1] = (unsigned char)(255 - i); pal[3 * i + 2] = (unsigned char)(k * 4); }
            ctab(GL_TEXTURE_2D, GL_RGB8, 256, GL_RGB, GL_UNSIGNED_BYTE, pal);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, TS, TS, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx);
        } else if (!strcmp(fmt, "1555")) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB5_A1, TS, TS, 0, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, px);
        else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB5, TS, TS, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, px);
    }
}
static double run(int N, int K, int frames)
{
    const float SZ = getenv("CIB_SZ") ? (float)atoi(getenv("CIB_SZ")) : 16.0f, TC = SZ / 64.0f;
    int f, k, q, per = N / K; double t0;
    if (getenv("CIB_FLAT")) glDisable(GL_TEXTURE_2D); else glEnable(GL_TEXTURE_2D); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, 640, 480, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    for (f = -2; f < frames; f++) {                       /* two warm-up frames: uploads, seeds */
        if (f == 0) { glFinish(); t0 = now_ms(); }
        glClear(GL_COLOR_BUFFER_BIT);
        for (k = 0; k < K; k++) {
            glBindTexture(GL_TEXTURE_2D, texs[k]);
            glBegin(GL_QUADS);
            for (q = 0; q < per; q++) { float x = (float)((q * 19 + k * 7) % 620), y = (float)((q * 13 + k * 5) % 460);
                glTexCoord2f(0, 0); glVertex2f(x, y); glTexCoord2f(TC, 0); glVertex2f(x + SZ, y); glTexCoord2f(TC, TC); glVertex2f(x + SZ, y + SZ); glTexCoord2f(0, TC); glVertex2f(x, y + SZ); }
            glEnd();
        }
        glFlush();
    }
    glFinish();
    return (now_ms() - t0) / frames;
}
int main(int argc, char **argv)
{
    int N = argc > 1 ? atoi(argv[1]) : 1000, frames = argc > 2 ? atoi(argv[2]) : 20, W = 640, H = 480, found = 0, a, ki;
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; unsigned char *mem;
    static const char *fmts[] = { "ci8", "1555", "565" }; static const int Ks[] = { 1, 8, 32, 64 };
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
    glViewport(0, 0, W, H); glClearColor(0, 0, 0, 1);
    printf("N = %d sprites (16x16) per frame, %d frames; ms/frame (us/quad)\n", N, frames);
    for (a = 0; a < 3; a++) {
        printf("%-5s", fmts[a]);
        for (ki = 0; ki < 4; ki++) {
            double ms; int K = Ks[ki];
            mk_textures(fmts[a], K); ms = run(N, K, frames); printf("   K=%-2d %7.2f (%5.1f)", K, ms, ms * 1000.0 / N); fflush(stdout);
            glDeleteTextures(K, texs);
        }
        printf("\n");
    }
    CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); CGLDestroyPixelFormat(pf);
    return 0;
}
