/* ci_miss: cost of a texture miss. T CI8 textures (SZxSZ) drawn round-robin, one 16x16 quad each, shared palette; ms per bind.
 * usage: ci_miss [T] [rounds] [SZ] */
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
static double now_ms(void) { struct timeval tv; gettimeofday(&tv, 0); return tv.tv_sec * 1000.0 + tv.tv_usec / 1000.0; }
int main(int argc, char **argv)
{
    int T = argc > 1 ? atoi(argv[1]) : 20, rounds = argc > 2 ? atoi(argv[2]) : 10, SZ = argc > 3 ? atoi(argv[3]) : 256, W = 640, H = 480, found = 0, i, r;
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, d; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; unsigned char *mem, *idx, pal[1024]; GLuint *tex; ctab_fn ctab; double t0;
    CGGetActiveDisplayList(8, ids, &n);
    for (d = 0; d < n && !found; d++) {
        CGOpenGLDisplayMask mask = CGDisplayIDToOpenGLDisplayMask(ids[d]);
        CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADisplayMask, (CGLPixelFormatAttribute)mask, (CGLPixelFormatAttribute)0 };
        if (CGLChoosePixelFormat(at, &pf, &npix) || !pf) { pf = 0; continue; }
        if (CGLCreateContext(pf, NULL, &ctx) || !ctx) continue;
        mem = calloc((size_t)W * H, 4); CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
        if (strstr((const char *)glGetString(GL_RENDERER), "Rage")) found = 1; else { CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); free(mem); }
    }
    if (!found) { printf("no Rage context\n"); return 2; }
    ctab = (ctab_fn)dlsym(RTLD_DEFAULT, "glColorTableEXT");
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glEnable(GL_TEXTURE_2D); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    for (i = 0; i < 256; i++) { pal[4*i] = i; pal[4*i+1] = 255 - i; pal[4*i+2] = 128; pal[4*i+3] = i ? 255 : 0; }
    glEnable(GL_SHARED_TEXTURE_PALETTE_EXT); ctab(GL_SHARED_TEXTURE_PALETTE_EXT, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, pal);
    idx = malloc((size_t)SZ * SZ); for (i = 0; i < SZ * SZ; i++) idx[i] = (unsigned char)(1 + (i * 7) % 250);
    tex = malloc(sizeof(GLuint) * T); glGenTextures(T, tex); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    t0 = now_ms();
    for (i = 0; i < T; i++) {
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, SZ, SZ, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx);
    }
    glFinish(); printf("T=%d SZ=%d: create %d textures %.1f ms\n", T, SZ, T, now_ms() - t0);
    for (r = -2; r < rounds; r++) {
        if (r == 0) { glFinish(); t0 = now_ms(); }
        for (i = 0; i < T; i++) {
            float x = (float)((i * 19) % 600), y = (float)((i * 13) % 440);
            glBindTexture(GL_TEXTURE_2D, tex[i]);
            glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(x, y); glTexCoord2f(.0625f, 0); glVertex2f(x + 16, y); glTexCoord2f(.0625f, .0625f); glVertex2f(x + 16, y + 16); glTexCoord2f(0, .0625f); glVertex2f(x, y + 16); glEnd();
        }
        glFlush();
    }
    glFinish();
    { double ms = now_ms() - t0; printf("  %d rounds: %.1f ms total, %.3f ms per bind+quad\n", rounds, ms, ms / ((double)rounds * T)); }
    return 0;
}
