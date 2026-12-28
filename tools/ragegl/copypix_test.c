/* tools/ragegl/copypix_test.c - glCopyPixels(GL_COLOR) inside one drawable, overlapping and not, every direction, plus the edge cases.
 *
 * glCopyPixels used to read the source rows to memory pixel by pixel and write them back through a float loop (about 1.5 s for a full-screen scroll).  The driver now
 * moves the pixels with the 2D engine inside VRAM (kext selector RAGE_GL_COPY_TARGET); the engine must walk in the direction that keeps an overlapping copy correct.
 * Fills the window with per-pixel noise (glDrawPixels), reads it back as the reference, then for each case copies a rectangle with glCopyPixels and compares the whole
 * window with the reference modified by the same copy done in memory.  Also reports the time of a 700x500 copy.
 * Build: cc -O2 -o copypix_test copypix_test.c -framework ApplicationServices -framework OpenGL ; run in the GUI session.  usage: copypix_test */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
static int W = 800, H = 600; static unsigned char *mem;
static double now(void) { struct timeval t; gettimeofday(&t, 0); return t.tv_sec + t.tv_usec * 1e-6; }
int main(void)
{
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int found = 0, fail = 0, cases = 0, k;
    unsigned char *noise, *ref, *got, *exp; double t0, t1;
    /* x, y (GL, y up) of the source, size, destination: down/up/left/right/diagonal overlaps, disjoint, edge-touching, partly outside (falls back), zero offset */
    static const int C[][6] = {
        { 100, 100, 300, 200, 100, 120 }, { 100, 100, 300, 200, 100, 80 }, { 100, 100, 300, 200, 130, 100 }, { 100, 100, 300, 200, 70, 100 },
        { 100, 100, 300, 200, 120, 130 }, { 100, 100, 300, 200, 80, 70 }, { 100, 100, 300, 200, 130, 70 }, { 100, 100, 300, 200, 70, 130 },
        { 0, 0, 400, 300, 400, 300 }, { 400, 300, 400, 300, 0, 0 }, { 0, 0, 800, 599, 0, 1 }, { 0, 1, 800, 599, 0, 0 }, { 0, 0, 799, 600, 1, 0 }, { 1, 0, 799, 600, 0, 0 },
        { 10, 10, 1, 1, 500, 400 }, { 10, 10, 777, 3, 12, 400 }, { 33, 17, 5, 500, 200, 20 }, { 100, 100, 200, 200, 100, 100 },
        { 700, 500, 200, 200, 650, 450 }, { 50, 50, 100, 100, -20, 30 }, { 50, 50, 100, 100, 30, -20 }, { 0, 0, 300, 300, 600, 400 } };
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
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, 0, H, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_SCISSOR_TEST); glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(GL_PACK_ALIGNMENT, 1);
    noise = malloc((size_t)W * H * 4); ref = malloc((size_t)W * H * 4); got = malloc((size_t)W * H * 4); exp = malloc((size_t)W * H * 4);
    srand(12345); for (k = 0; k < W * H * 4; k++) noise[k] = (unsigned char)(rand() >> 7);
    for (k = 0; k < (int)(sizeof C / sizeof C[0]); k++) {
        int sx = C[k][0], sy = C[k][1], w = C[k][2], h = C[k][3], dx = C[k][4], dy = C[k][5], x, y, bad = 0, firstx = -1, firsty = -1;
        glRasterPos2i(0, 0); glDrawPixels(W, H, GL_RGBA, GL_UNSIGNED_BYTE, noise); glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, ref);
        memcpy(exp, ref, (size_t)W * H * 4);
        for (y = 0; y < h; y++) for (x = 0; x < w; x++) {      /* memory model (reads the reference, so overlap is by-value); anything outside the window is skipped, as GL does */
            int s_x = sx + x, s_y = sy + y, d_x = dx + x, d_y = dy + y;
            if (s_x < 0 || s_y < 0 || s_x >= W || s_y >= H || d_x < 0 || d_y < 0 || d_x >= W || d_y >= H) continue;
            memcpy(exp + ((size_t)d_y * W + d_x) * 4, ref + ((size_t)s_y * W + s_x) * 4, 4);
        }
        glRasterPos2i(dx < 0 ? 0 : dx, dy < 0 ? 0 : dy);
        glCopyPixels(sx, sy, w, h, GL_COLOR); glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, got);
        if (dx < 0 || dy < 0) { printf("case %2d (%d,%d %dx%d -> %d,%d): negative destination, not checked\n", k, sx, sy, w, h, dx, dy); continue; }
        for (y = 0; y < H; y++) for (x = 0; x < W; x++) if (memcmp(got + ((size_t)y * W + x) * 4, exp + ((size_t)y * W + x) * 4, 4)) { if (!bad) { firstx = x; firsty = y; } bad++; }
        cases++; if (bad) fail++;
        printf("case %2d (%d,%d %dx%d -> %d,%d): %s%s", k, sx, sy, w, h, dx, dy, bad ? "FAIL " : "ok", bad ? "" : "\n");
        if (bad) printf("%d pixels differ, first at (%d,%d)\n", bad, firstx, firsty);
    }
    glRasterPos2i(0, 0); glDrawPixels(W, H, GL_RGBA, GL_UNSIGNED_BYTE, noise); glFinish();
    glRasterPos2i(0, 20); t0 = now(); for (k = 0; k < 5; k++) glCopyPixels(0, 0, 700, 500, GL_COLOR); glFinish(); t1 = now();
    printf("700x500 copy: %.1f ms each\n", (t1 - t0) * 200.0);
    printf("%s: %d cases, %d failed\n", fail ? "FAIL" : "PASS", cases, fail);
    return fail != 0;
}
