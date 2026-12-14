/* tools/ragegl/reclaim_stress.c - two-process texture-pressure test of the reclaim + replay path (docs/re-notes/qe-vram-reclaim-design.md 3.3) through the real GL bundle.
 * Each process makes N distinct flat-colour RGB textures (together the processes need more VRAM than exists), then for R rounds draws every texture as a full-target quad (GL_REPLACE,
 * NEAREST) and reads back the centre pixel.  Any readback that is not that texture's colour (tolerance for 5-bit channels) is a failure: a stale offset, a missed replay or a dropped batch.
 * Run two at once:  ./reclaim_stress 1 80 6 & ./reclaim_stress 2 80 6 & wait        args: id  ntextures  rounds  [textures per batch, 1..4]
 * Build: cc -o reclaim_stress reclaim_stress.c -framework ApplicationServices -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#define T 256            /* texture edge: 256x256 stored at 16 bpp = 128 KB each */
#define W 32
static unsigned char mem[W * W * 4], rb[W * W * 4], texel[T * T * 3];
static void colour(int id, int i, int *r, int *g, int *b) { *r = (id * 97 + i * 37 + 20) & 0xe0 | 0x10; *g = (id * 53 + i * 71 + 40) & 0xe0 | 0x10; *b = (id * 31 + i * 113 + 60) & 0xe0 | 0x10; }
int main(int argc, char **argv)
{
    int id = argc > 1 ? atoi(argv[1]) : 1, n = argc > 2 ? atoi(argv[2]) : 80, rounds = argc > 3 ? atoi(argv[3]) : 6, K = argc > 4 ? atoi(argv[4]) : 1, i, rd, x, bad = 0, draws = 0;
    CGDirectDisplayID ids[8]; CGDisplayCount nd = 0, k; CGOpenGLDisplayMask mask = 0; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; GLuint *tex;
    if (K < 1) K = 1; if (K > 4) K = 4;
    CGGetActiveDisplayList(8, ids, &nd);
    for (k = 0; k < nd; k++) mask = CGDisplayIDToOpenGLDisplayMask(ids[k]);
    { CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADepthSize, (CGLPixelFormatAttribute)16, kCGLPFADisplayMask, (CGLPixelFormatAttribute)mask, (CGLPixelFormatAttribute)0 };
      if (CGLChoosePixelFormat(at, &pf, &npix) || !pf) { printf("[%d] pixel format error\n", id); return 1; } }
    if (CGLCreateContext(pf, NULL, &ctx) || CGLSetOffScreen(ctx, W, W, W * 4, mem)) { printf("[%d] context error\n", id); return 1; }
    CGLSetCurrentContext(ctx);
    glViewport(0, 0, W, W); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, 0, W, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glEnable(GL_TEXTURE_2D); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    tex = (GLuint *)malloc(sizeof(GLuint) * n); glGenTextures(n, tex);
    for (i = 0; i < n; i++) {
        int r, g, b; colour(id, i, &r, &g, &b);
        for (x = 0; x < T * T; x++) { texel[x * 3] = (unsigned char)r; texel[x * 3 + 1] = (unsigned char)g; texel[x * 3 + 2] = (unsigned char)b; }
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, T, T, 0, GL_RGB, GL_UNSIGNED_BYTE, texel);
    }
    for (rd = 0; rd < rounds; rd++) {
        for (i = 0; i + K <= n; i += K) {
            int c, js[4];
            glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
            for (c = 0; c < K; c++) {                     /* K textures into K grid cells of ONE batch: several textures can be lost together */
                int j = (rd & 1) ? n - 1 - (i + c) : i + c, cx = (c & 1) * (W / 2), cy = (c >> 1) * (W / 2);
                js[c] = j; glBindTexture(GL_TEXTURE_2D, tex[j]);
                glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(cx, cy); glTexCoord2f(1, 0); glVertex2f(cx + W / 2, cy); glTexCoord2f(1, 1); glVertex2f(cx + W / 2, cy + W / 2); glTexCoord2f(0, 1); glVertex2f(cx, cy + W / 2); glEnd();
            }
            glFinish(); glReadPixels(0, 0, W, W, GL_RGBA, GL_UNSIGNED_BYTE, rb);
            for (c = 0; c < K; c++) {
                int r, g, b, d, px = ((((c >> 1) * (W / 2)) + W / 4) * W + ((c & 1) * (W / 2)) + W / 4) * 4;
                colour(id, js[c], &r, &g, &b); draws++;
                d = abs(rb[px] - r); if (abs(rb[px + 1] - g) > d) d = abs(rb[px + 1] - g); if (abs(rb[px + 2] - b) > d) d = abs(rb[px + 2] - b);
                if (d > 12) { if (bad < 10) printf("[%d] round %d tex %d (cell %d): got %d,%d,%d want %d,%d,%d\n", id, rd, js[c], c, rb[px], rb[px + 1], rb[px + 2], r, g, b); bad++; }
            }
        }
        printf("[%d] round %d done, %d bad so far\n", id, rd, bad); fflush(stdout);
    }
    printf("[%d] %s: %d draws, %d bad\n", id, bad ? "FAIL" : "PASS", draws, bad);
    CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); CGLDestroyPixelFormat(pf);
    return bad != 0;
}
