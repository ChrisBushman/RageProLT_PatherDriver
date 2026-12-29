/* tools/ragegl/ci_merge_test.c - colour-index draws that change texture inside one submit (RAGE_FBIT_TEXSTREAM) and reuse the palette left in the texture cache.
 *
 * Every quad is an 8x8 cell drawn 1:1; after each frame EVERY quad's centre is compared with the colour its texture and palette had WHEN IT WAS DRAWN.  Cases: shared palette,
 * several textures; textures with two different own palettes; 32-bit textured and flat quads in between; a texture deleted (and its memory reused) with quads still queued;
 * glTexSubImage2D on a texture with queued quads; the shared palette changed mid-frame; more textures than video memory (eviction with quads queued).
 * Build: cc -O2 -o ci_merge_test ci_merge_test.c -framework ApplicationServices -framework OpenGL ; run in the GUI session.  usage: ci_merge_test [frames]; exit 0 = all right */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#define GL_COLOR_INDEX8_EXT 0x80E5
#define GL_SHARED_TEXTURE_PALETTE_EXT 0x81FB
typedef void (*ctab_fn)(GLenum, GLenum, GLsizei, GLenum, GLenum, const GLvoid *);
static ctab_fn ctab; static int W = 640, H = 480; static unsigned char *mem, *rb;
#define MAXQ 1200
static struct { int x, y; unsigned char c[3]; } want[MAXQ]; static int nq;
static void col_of(int set, int i, unsigned char *c) { c[0] = (unsigned char)((i & 15) * 17); c[1] = (unsigned char)(((i >> 4) & 15) * 17); c[2] = 0; if (set) { unsigned char t = c[0]; c[0] = c[1]; c[1] = t; c[2] = 255; } }
static int val_of(int seed, int cx, int cy) { return (cx * 7 + cy * 13 + seed * 31) & 255; }
static void palette(GLenum target, int set) { unsigned char p[1024]; int i; for (i = 0; i < 256; i++) { col_of(set, i, p + i * 4); p[i * 4 + 3] = 255; } ctab(target, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, p); }
static void fill(unsigned char *t, int n, int seed) { int x, y; for (y = 0; y < n; y++) for (x = 0; x < n; x++) t[y * n + x] = (unsigned char)val_of(seed, x >> 3, y >> 3); }
static GLuint tex_new(int n, int seed, int ownpal)
{
    static unsigned char t[256 * 256]; GLuint id; fill(t, n, seed);
    glGenTextures(1, &id); glBindTexture(GL_TEXTURE_2D, id); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    if (ownpal >= 0) palette(GL_TEXTURE_2D, ownpal);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, n, n, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, t);
    return id;
}
static void quad_at(int q, float u0, float v0, float du) {
    int cols = W / 10, x = (q % cols) * 10 + 1, y = (q / cols) * 10 + 1;
    glBegin(GL_QUADS); glTexCoord2f(u0, v0); glVertex2i(x, y); glTexCoord2f(u0 + du, v0); glVertex2i(x + 8, y); glTexCoord2f(u0 + du, v0 + du); glVertex2i(x + 8, y + 8); glTexCoord2f(u0, v0 + du); glVertex2i(x, y + 8); glEnd();
    want[q].x = x + 4; want[q].y = y + 4;
}
/* one quad from cell (cx,cy) of the bound n x n CI texture filled with `seed`, seen through palette `set` */
static void ci_quad(int n, int seed, int set, int cx, int cy) { if (nq >= MAXQ) return; quad_at(nq, cx * 8.0f / n, cy * 8.0f / n, 8.0f / n); col_of(set, val_of(seed, cx, cy), want[nq].c); nq++; }
static void begin(void) { nq = 0; glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); glColor3f(1, 1, 1); }
static int verify_frame(const char *name, int frame)
{
    int q, bad = 0, first = -1; glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    for (q = 0; q < nq; q++) {
        const unsigned char *p = rb + ((size_t)(H - 1 - want[q].y) * W + want[q].x) * 4; int k;
        for (k = 0; k < 3; k++) if (abs((int)p[k] - (int)want[q].c[k]) > 8) break;
        if (k < 3) { bad++; if (first < 0) first = q; }
    }
    if (bad) { const unsigned char *p = rb + ((size_t)(H - 1 - want[first].y) * W + want[first].x) * 4;
        printf("FAIL %s frame %d: %d of %d quads wrong, first %d got %d %d %d want %d %d %d\n", name, frame, bad, nq, first, p[0], p[1], p[2], want[first].c[0], want[first].c[1], want[first].c[2]); }
    return bad != 0;
}
int main(int argc, char **argv)
{
    CGDirectDisplayID ids[8]; CGDisplayCount nd = 0, di; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int found = 0, fails = 0, f, i, frames = argc > 1 ? atoi(argv[1]) : 8;
    setvbuf(stdout, 0, _IONBF, 0);
    mem = calloc((size_t)W * H, 4); rb = malloc((size_t)W * H * 4);
    CGGetActiveDisplayList(8, ids, &nd);
    for (di = 0; di < nd && !found; di++) {
        CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADepthSize, (CGLPixelFormatAttribute)16, kCGLPFADisplayMask, (CGLPixelFormatAttribute)CGDisplayIDToOpenGLDisplayMask(ids[di]), (CGLPixelFormatAttribute)0 };
        if (CGLChoosePixelFormat(at, &pf, &npix) || !pf) { pf = 0; continue; }
        if (CGLCreateContext(pf, NULL, &ctx) || !ctx) continue;
        CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
        if (strstr((const char *)glGetString(GL_RENDERER), "Rage")) found = 1; else { CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); }
    }
    if (!found) { printf("no Rage context\n"); return 2; }
    ctab = (ctab_fn)dlsym(RTLD_DEFAULT, "glColorTableEXT"); if (!ctab) { printf("no glColorTableEXT\n"); return 1; }
    printf("renderer: %s\n", glGetString(GL_RENDERER));
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glDisable(GL_DITHER);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); glEnable(GL_TEXTURE_2D);
    for (f = 0; f < frames; f++) {
        GLuint t[6], a, b, rgba; static unsigned char white[64 * 64 * 4];
        /* 1: shared palette, six textures, changing every quad */
        glEnable(GL_SHARED_TEXTURE_PALETTE_EXT); palette(GL_SHARED_TEXTURE_PALETTE_EXT, 0);
        for (i = 0; i < 6; i++) t[i] = tex_new(64, i + f, -1);
        begin(); for (i = 0; i < 900; i++) { int k = (i * 5 + i / 7) % 6; glBindTexture(GL_TEXTURE_2D, t[k]); ci_quad(64, k + f, 0, i % 8, (i / 8) % 8); }
        fails += verify_frame("shared palette", f);
        /* 2: two own palettes, interleaved */
        glDisable(GL_SHARED_TEXTURE_PALETTE_EXT); a = tex_new(64, 1, 0); b = tex_new(64, 2, 1);
        begin(); for (i = 0; i < 400; i++) { int k = (i / 3) & 1; glBindTexture(GL_TEXTURE_2D, k ? b : a); ci_quad(64, k ? 2 : 1, k, i % 8, (i / 8) % 8); }
        fails += verify_frame("own palettes", f);
        /* 3: another texel format and untextured quads in between */
        memset(white, 255, sizeof white); glGenTextures(1, &rgba); glBindTexture(GL_TEXTURE_2D, rgba); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
        glEnable(GL_SHARED_TEXTURE_PALETTE_EXT);
        begin(); for (i = 0; i < 300; i++) {
            if (i % 10 == 4) { glBindTexture(GL_TEXTURE_2D, rgba); quad_at(nq, 0, 0, 0.125f); want[nq].c[0] = want[nq].c[1] = want[nq].c[2] = 255; nq++; }
            else if (i % 10 == 7) { glDisable(GL_TEXTURE_2D); glColor3f(0, 0, 1); quad_at(nq, 0, 0, 0); want[nq].c[0] = want[nq].c[1] = 0; want[nq].c[2] = 255; nq++; glColor3f(1, 1, 1); glEnable(GL_TEXTURE_2D); }
            else { int k = i % 3; glBindTexture(GL_TEXTURE_2D, t[k]); ci_quad(64, k + f, 0, i % 8, (i / 8) % 8); } }
        fails += verify_frame("mixed formats", f);
        /* 4: delete a texture with quads queued, reuse its memory at once */
        begin(); for (i = 0; i < 100; i++) { glBindTexture(GL_TEXTURE_2D, t[i % 3]); ci_quad(64, i % 3 + f, 0, i % 8, (i / 8) % 8); }
        glDeleteTextures(1, &t[1]); t[1] = tex_new(64, 100 + f, -1);
        for (i = 0; i < 100; i++) { int k = i % 3; glBindTexture(GL_TEXTURE_2D, t[k]); ci_quad(64, k == 1 ? 100 + f : k + f, 0, i % 8, (i / 8) % 8); }
        fails += verify_frame("delete while queued", f);
        /* 5: overwrite a texture that has quads queued */
        begin(); for (i = 0; i < 100; i++) { glBindTexture(GL_TEXTURE_2D, t[i % 3 == 1 ? 3 : i % 3]); ci_quad(64, (i % 3 == 1 ? 3 : i % 3) + f, 0, i % 8, (i / 8) % 8); }
        { static unsigned char s[64 * 64]; fill(s, 64, 200 + f); glBindTexture(GL_TEXTURE_2D, t[0]); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, 64, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, s); }
        for (i = 0; i < 100; i++) { glBindTexture(GL_TEXTURE_2D, t[0]); ci_quad(64, 200 + f, 0, i % 8, (i / 8) % 8); }
        fails += verify_frame("subimage while queued", f);
        /* 6: shared palette changed mid-frame */
        begin(); for (i = 0; i < 100; i++) { glBindTexture(GL_TEXTURE_2D, t[2 + i % 3]); ci_quad(64, 2 + i % 3 + f, 0, i % 8, (i / 8) % 8); }
        palette(GL_SHARED_TEXTURE_PALETTE_EXT, 1);
        for (i = 0; i < 100; i++) { glBindTexture(GL_TEXTURE_2D, t[2 + i % 3]); ci_quad(64, 2 + i % 3 + f, 1, i % 8, (i / 8) % 8); }
        fails += verify_frame("palette change while queued", f);
        for (i = 0; i < 6; i++) glDeleteTextures(1, &t[i]);
        glDeleteTextures(1, &a); glDeleteTextures(1, &b); glDeleteTextures(1, &rgba);
        /* 7: more textures than video memory */
        if (f < 3) {
            static GLuint big[160]; palette(GL_SHARED_TEXTURE_PALETTE_EXT, 0);
            for (i = 0; i < 160; i++) big[i] = tex_new(256, i, -1);
            begin(); for (i = 0; i < 640; i++) { int k = (i < 320 ? i / 2 : (i * 37) % 160); glBindTexture(GL_TEXTURE_2D, big[k]); ci_quad(256, k, 0, i % 32, (i / 32) % 32); }
            fails += verify_frame("more textures than memory", f);
            glDeleteTextures(160, big);
        }
    }
    printf("ci_merge_test: %d frames, %d failed checks, glError 0x%x\n", frames, fails, glGetError());
    return fails != 0;
}
