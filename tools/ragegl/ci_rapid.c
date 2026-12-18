/* tools/ragegl/ci_rapid.c - shared palette changed before every run of spri (docs: Alpine Adventures, full-screen redraw): NQ sprites of SZxSZ px per frame, the shared palette changed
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
/* ci_rapid: correctness of a shared-palette change before EVERY run of sprites.  Non-overlapping 8x8 quads, index 5 everywhere (opaque), palette k colour for index 5 = unique;
 * pixel centre of each quad must match the palette that was current when it was drawn.  usage: ci_rapid [run] [rounds] */
int main(int argc, char **argv)
{
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int found = 0, j, q, round, bad = 0, total = 0, RUN = 3, ROUNDS = 5; GLuint t; unsigned char idx[64 * 64], pal[1024];
    if (argc > 1) RUN = atoi(argv[1]); if (argc > 2) ROUNDS = atoi(argv[2]); if (RUN < 1) RUN = 1;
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
    memset(idx, 5, sizeof idx);
    glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); tparams(); glEnable(GL_SHARED_TEXTURE_PALETTE_EXT);
    memset(pal, 255, sizeof pal); ctab(GL_SHARED_TEXTURE_PALETTE_EXT, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, pal);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, 64, 64, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx);
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glEnable(GL_TEXTURE_2D); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    for (round = 0; round < ROUNDS; round++) {
        int NQ = (W / 10) * (H / 10 - 1); unsigned char *rb = malloc((size_t)W * H * 4);
        glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
        for (q = 0; q < NQ; q++) {
            float x = (float)((q % (W / 10)) * 10 + 1), y = (float)((q / (W / 10)) * 10 + 1);
            if (q % RUN == 0) { int k = (q / RUN + round * 7) % 200; memset(pal, 255, sizeof pal); for (j = 0; j < 256; j++) { pal[4*j] = (unsigned char)(k + 20); pal[4*j+1] = (unsigned char)(255 - k); pal[4*j+2] = (unsigned char)(j == 5 ? 200 : 0); pal[4*j+3] = 255; } ctab(GL_SHARED_TEXTURE_PALETTE_EXT, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, pal); }
            glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(x, y); glTexCoord2f(0.125f, 0); glVertex2f(x + 8, y); glTexCoord2f(0.125f, 0.125f); glVertex2f(x + 8, y + 8); glTexCoord2f(0, 0.125f); glVertex2f(x, y + 8); glEnd();
        }
        glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
        for (q = 0; q < NQ; q++) {
            int px = (q % (W / 10)) * 10 + 5, py = H - 1 - ((q / (W / 10)) * 10 + 5), k = (q / RUN + round * 7) % 200; const unsigned char *p = rb + ((size_t)py * W + px) * 4;
            total++; if (abs(p[0] - (k + 20)) > 9 || abs(p[1] - (255 - k)) > 9 || abs(p[2] - 200) > 9) { if (bad < 5) printf("  quad %d expected %02x%02x%02x got %02x%02x%02x\n", q, k + 20, 255 - k, 200, p[0], p[1], p[2]); bad++; }
        }
        free(rb);
    }
    printf("%s: run %d, %d quads checked, %d wrong\n", bad ? "FAIL" : "PASS", RUN, total, bad);
    return bad != 0;
}
