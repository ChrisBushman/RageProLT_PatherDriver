/* tools/ragegl/ci_mix.c - replay of a measured OpenRCT2 frame mix (docs: Alpine Adventures, full-screen redraw): NQ sprites of SZxSZ px per frame, the shared palette changed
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
static unsigned char pals[64][1024];
static void tparams(void) { glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP); }
static int NQ = 5540, SZ = 46, RUN = 3, NP = 24, FR = 20;
static double frame(int mode, GLuint *tex, int frames)
{
    int f, q; double t0 = 0; float tc = SZ / 64.0f;
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glEnable(GL_TEXTURE_2D); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    if (mode == 3) glDisable(GL_ALPHA_TEST); else { glEnable(GL_ALPHA_TEST); glAlphaFunc(GL_GREATER, 0.0f); }
    for (f = -2; f < frames; f++) {
        if (f == 0) { glFinish(); t0 = now_ms(); }
        glClear(GL_COLOR_BUFFER_BIT);
        for (q = 0; q < NQ; q++) {
            float x = (float)((q * 37) % (W - SZ)), y = (float)((q * 53) % (H - SZ));
            if (q % RUN == 0) {
                int k = (q / RUN) % NP;
                if (mode == 0) { glBegin(GL_POINTS); glEnd(); ctab(GL_SHARED_TEXTURE_PALETTE_EXT, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, pals[k]); }
                else if (mode == 1) glBindTexture(GL_TEXTURE_2D, tex[k]);
            }
            glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(x, y); glTexCoord2f(tc, 0); glVertex2f(x + SZ, y); glTexCoord2f(tc, tc); glVertex2f(x + SZ, y + SZ); glTexCoord2f(0, tc); glVertex2f(x, y + SZ); glEnd();
        }
        glFlush();
    }
    glFinish(); return (now_ms() - t0) / frames;
}
int main(int argc, char **argv)
{
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int found = 0, k, j; unsigned char idx[64 * 64], rgba[64 * 64 * 4]; unsigned short b4[64 * 64], b565[64 * 64]; GLuint tex[64], t;
    if (argc > 1) NQ = atoi(argv[1]); if (argc > 2) SZ = atoi(argv[2]); if (argc > 3) RUN = atoi(argv[3]); if (argc > 4) NP = atoi(argv[4]); if (argc > 5) FR = atoi(argv[5]);
    if (NP > 64) NP = 64; if (RUN < 1) RUN = 1;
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
    for (k = 0; k < 64; k++) for (j = 0; j < 256; j++) { pals[k][4*j] = (unsigned char)(j * 3 + k * 7); pals[k][4*j+1] = (unsigned char)(255 - j + k); pals[k][4*j+2] = (unsigned char)(j ^ (k * 11)); pals[k][4*j+3] = j ? 255 : 0; }
    for (j = 0; j < 64 * 64; j++) { int x = j % 64, y = j / 64; idx[j] = (unsigned char)(((x - 8) * (x - 8) + (y - 8) * (y - 8) < 600 && x > 4 && y > 4) ? 1 + ((x + y) & 15) * 15 : 0); }
    for (j = 0; j < 64 * 64; j++) { memcpy(rgba + 4 * j, pals[0] + 4 * idx[j], 4); b4[j] = (unsigned short)(((rgba[4*j] >> 4) << 12) | ((rgba[4*j+1] >> 4) << 8) | ((rgba[4*j+2] >> 4) << 4) | (rgba[4*j+3] >> 4)); b565[j] = (unsigned short)(((rgba[4*j] >> 3) << 11) | ((rgba[4*j+1] >> 2) << 5) | (rgba[4*j+2] >> 3)); }
    printf("replay: %d sprites of %dx%d (%d px, %.1f Mpx/frame), palette change every %d sprites over %d palettes, %d frames\n", NQ, SZ, SZ, SZ * SZ, NQ * (double)SZ * SZ / 1e6, RUN, NP, FR);
    glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); tparams(); glEnable(GL_SHARED_TEXTURE_PALETTE_EXT);
    ctab(GL_SHARED_TEXTURE_PALETTE_EXT, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, pals[0]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, 64, 64, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx);
    printf("ci8 shared palette + alpha test : %7.2f ms/frame\n", frame(0, tex, FR)); fflush(stdout);
    glDisable(GL_SHARED_TEXTURE_PALETTE_EXT);
    for (k = 0; k < NP; k++) { glGenTextures(1, &tex[k]); glBindTexture(GL_TEXTURE_2D, tex[k]); tparams(); ctab(GL_TEXTURE_2D, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, pals[k]); glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, 64, 64, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx); }
    printf("ci8 texture per palette        : %7.2f ms/frame\n", frame(1, tex, FR)); fflush(stdout);
    glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); tparams(); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA4, 64, 64, 0, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, b4);
    printf("rgba4 + alpha test (no palette): %7.2f ms/frame\n", frame(2, tex, FR)); fflush(stdout);
    glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); tparams(); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB5, 64, 64, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, b565);
    printf("rgb565 opaque, no test         : %7.2f ms/frame\n", frame(3, tex, FR));
    return 0;
}
