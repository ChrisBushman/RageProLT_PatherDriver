/* tools/ragegl/ci_pal_fmt_test.c - colour-index textures with every palette internal format an app can name (generic and sized), from RGB / RGBA / BGRA data, as the
 * texture's own or the shared table, with 64 entries and with a short table of 16.
 * Each case draws one 64x64 CI8 texture 1:1 and checks every cell that names an entry, then REPLACES the table (inverted colours) and draws and checks again.
 * Build: cc -O2 -o ci_pal_fmt_test ci_pal_fmt_test.c -framework ApplicationServices -framework OpenGL ; usage: ci_pal_fmt_test [case]  (run everything in ONE process: on the test machine quick successive launches can stall connecting to the window server); exit 0 = all right */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
typedef void (*ctab_fn)(GLenum, GLenum, GLsizei, GLenum, GLenum, const GLvoid *);
#define W 640
#define H 480
static const struct { GLenum v; const char *n; int alpha; } ifmt[] = {
    { 0x1907, "RGB", 0 }, { 0x8051, "RGB8", 0 }, { 3, "3", 0 }, { 0x804F, "RGB4", 0 }, { 0x8050, "RGB5", 0 }, { 0x2A10, "R3_G3_B2", 0 },
    { 0x1908, "RGBA", 1 }, { 0x8058, "RGBA8", 1 }, { 4, "4", 1 }, { 0x8056, "RGBA4", 1 }, { 0x8057, "RGB5_A1", 1 },
    { 0x8052, "RGB10", 0 }, { 0x8053, "RGB12", 0 }, { 0x8054, "RGB16", 0 }, { 0x8055, "RGBA2", 1 }, { 0x8059, "RGB10_A2", 1 }, { 0x805A, "RGBA12", 1 }, { 0x805B, "RGBA16", 1 },
    { 0x1909, "LUM", 2 }, { 1, "1", 2 }, { 0x8040, "LUM8", 2 }, { 0x190A, "LUM_A", 2 }, { 2, "2", 2 }, { 0x8045, "LUM8_A8", 2 }, { 0x8049, "INTENS", 2 }, { 0x804B, "INTENS8", 2 }, { 0x1906, "ALPHA", 3 }, { 0x803C, "ALPHA8", 3 } };
static const struct { GLenum v; const char *n; int bpp; } dfmt[] = { { 0x1907, "rgb", 3 }, { 0x1908, "rgba", 4 }, { 0x80E1, "bgra", 4 } };
static void colour(int i, int pass, unsigned char *r, unsigned char *g, unsigned char *b)
{
    *r = (i & 1) ? 255 : 0; *g = (i & 2) ? 255 : 0; *b = (i & 4) ? 255 : 0; if (i & 8) { *r = 255 - *r; *g = 255 - *g; }
    if (pass) { *r = 255 - *r; *g = 255 - *g; *b = 255 - *b; }
}
int main(int argc, char **argv)
{
    CGDirectDisplayID ids[8]; CGDisplayCount nd = 0, di; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int found = 0, fails = 0, cases = 0, a, b, sh, i, x, y, q, n;
    static unsigned char mem[W * H * 4], rb[W * H * 4], tex[64 * 64], pal[1024]; ctab_fn ctab;
    setvbuf(stdout, 0, _IONBF, 0);
    CGGetActiveDisplayList(8, ids, &nd);
    for (di = 0; di < nd && !found; di++) {
        CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADisplayMask, (CGLPixelFormatAttribute)CGDisplayIDToOpenGLDisplayMask(ids[di]), (CGLPixelFormatAttribute)0 };
        if (CGLChoosePixelFormat(at, &pf, &npix) || !pf) { pf = 0; continue; }
        if (CGLCreateContext(pf, NULL, &ctx) || !ctx) continue;
        CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
        if (strstr((const char *)glGetString(GL_RENDERER), "Rage")) found = 1; else { CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); }
    }
    if (!found) { printf("no Rage context\n"); return 2; }
    ctab = (ctab_fn)dlsym(RTLD_DEFAULT, "glColorTableEXT");
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glDisable(GL_DITHER);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); glEnable(GL_TEXTURE_2D);
    for (y = 0; y < 64; y++) for (x = 0; x < 64; x++) tex[y * 64 + x] = (unsigned char)((x >> 3) + (y >> 3) * 8);
    if (argc <= 1) {                     /* no table at all, run FIRST, before any shared table exists (the driver falls back to the shared table even while it is disabled): must not crash; drawn white */
        GLuint t; unsigned char *p;
        glDisable(0x81FB); glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        for (i = 0; i < 8; i++) { glTexImage2D(GL_TEXTURE_2D, 0, 0x80E5, 64, 64, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, tex); glClearColor(0.5f, 0.5f, 0.5f, 1); glClear(GL_COLOR_BUFFER_BIT);
            glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2i(0, 0); glTexCoord2f(1, 0); glVertex2i(64, 0); glTexCoord2f(1, 1); glVertex2i(64, 64); glTexCoord2f(0, 1); glVertex2i(0, 64); glEnd(); glFinish(); }
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb); p = rb + ((size_t)(H - 1 - 30) * W + 30) * 4; cases++;
        if (p[0] < 247 || p[1] < 247 || p[2] < 247) { fails++; printf("no table: got %d %d %d\n", p[0], p[1], p[2]); }
        glDeleteTextures(1, &t);
    }
    for (n = 64; n >= 16; n /= 4) for (sh = 0; sh < 2; sh++) for (a = 0; a < (int)(sizeof ifmt / sizeof ifmt[0]); a++) for (b = 0; b < 3; b++) {
        GLuint t; GLenum target = sh ? 0x81FB : GL_TEXTURE_2D; int bad = 0, first = -1, c = cases++, pass; unsigned char got[3];
        if (argc > 1 && atoi(argv[1]) != c) continue;
        if (sh) glEnable(0x81FB); else glDisable(0x81FB);
        glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        for (pass = 0; pass < 2 && !bad; pass++) {
            for (i = 0; i < n; i++) {                /* values that survive the coarsest format tested (R3_G3_B2: two levels of blue) */
                unsigned char r, g, bl, *p = pal + i * dfmt[b].bpp;
                colour(i, pass, &r, &g, &bl);
                p[0] = dfmt[b].v == 0x80E1 ? bl : r; p[1] = g; p[2] = dfmt[b].v == 0x80E1 ? r : bl; if (dfmt[b].bpp == 4) p[3] = 255;
            }
            ctab(target, ifmt[a].v, n, dfmt[b].v, GL_UNSIGNED_BYTE, pal);
            if (glGetError()) { bad = -1; break; }
            if (!pass) glTexImage2D(GL_TEXTURE_2D, 0, 0x80E5, 64, 64, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, tex);
            glClearColor(0.5f, 0.5f, 0.5f, 1); glClear(GL_COLOR_BUFFER_BIT);
            glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2i(0, 0); glTexCoord2f(1, 0); glVertex2i(64, 0); glTexCoord2f(1, 1); glVertex2i(64, 64); glTexCoord2f(0, 1); glVertex2i(0, 64); glEnd();
            glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
            for (q = 0; q < n; q++) {
                const unsigned char *p = rb + ((size_t)(H - 1 - ((q / 8) * 8 + 4)) * W + (q % 8) * 8 + 4) * 4;
                unsigned char r, g, bl; colour(q, pass, &r, &g, &bl);
                if (ifmt[a].alpha == 2) g = bl = r;                     /* luminance / intensity take the red component */
                if (ifmt[a].alpha == 3) r = g = bl = 255;               /* an alpha table leaves the (white) fragment colour */
                if (abs(p[0] - r) > 8 || abs(p[1] - g) > 8 || abs(p[2] - bl) > 8) { bad++; if (first < 0) { first = q; memcpy(got, p, 3); } }
            }
        }
        if (bad) { fails++; printf("case %3d %2d entries %-6s %-8s from %-4s: ", c, n, sh ? "shared" : "own", ifmt[a].n, dfmt[b].n);
            if (bad < 0) printf("table refused by GL\n"); else printf("FAIL draw %d, %d cells, first %d got %d %d %d\n", pass, bad, first, got[0], got[1], got[2]); }
        glDeleteTextures(1, &t);
    }
    if (argc <= 1) {                     /* cube map and 3D texture with a colour index (the driver shades these on the CPU); then a table change */
        typedef void (*t3_fn)(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const GLvoid *);
        t3_fn t3 = (t3_fn)dlsym(RTLD_DEFAULT, "glTexImage3D"); static unsigned char idx[16 * 16 * 16]; int kind, pass, f;
        for (i = 0; i < (int)sizeof idx; i++) idx[i] = 5;
        glDisable(GL_TEXTURE_2D); glEnable(0x81FB);
        /* Panther's GLEngine converts a colour-index 3D upload (depth > 1 or zoffset > 0) into the RED channel of index -> RGBA pixel mapping, whose default map is all zero.
         * An identity I_TO_R map keeps the indices; set it so that the driver's 3D path is checked with real ones. */
        { static GLfloat id_map[256]; for (i = 0; i < 256; i++) id_map[i] = (GLfloat)i / 255.0f; glPixelMapfv(GL_PIXEL_MAP_I_TO_R, 256, id_map); }
        for (kind = 0; kind < 2; kind++) {
            GLenum tg = kind ? 0x806F : 0x8513; GLuint t; GLenum err;
            glGenTextures(1, &t); glBindTexture(tg, t); glTexParameteri(tg, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(tg, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            for (pass = 0; pass < 2; pass++) {
                unsigned char *p; unsigned char want[3] = { 0, 0, 0 }; want[pass] = 255;
                memset(pal, 0, sizeof pal); pal[5 * 3 + pass] = 255;
                ctab(0x81FB, 0x8051, 64, 0x1907, GL_UNSIGNED_BYTE, pal);
                if (!pass) { if (kind) t3(tg, 0, 0x80E5, 16, 16, 16, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx); else for (f = 0; f < 6; f++) glTexImage2D(0x8515 + f, 0, 0x80E5, 16, 16, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx); }
                if ((err = glGetError())) { printf("%s: refused by GL (0x%x)\n", kind ? "3D" : "cube", err); break; }
                glEnable(tg); glClearColor(0.5f, 0.5f, 0.5f, 1); glClear(GL_COLOR_BUFFER_BIT);
                glBegin(GL_QUADS); glTexCoord3f(1, 0.1f, 0.1f); glVertex2i(0, 0); glTexCoord3f(1, 0.1f, 0.1f); glVertex2i(64, 0); glTexCoord3f(1, 0.1f, 0.1f); glVertex2i(64, 64); glTexCoord3f(1, 0.1f, 0.1f); glVertex2i(0, 64); glEnd();
                glFinish(); glDisable(tg); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb); p = rb + ((size_t)(H - 1 - 30) * W + 30) * 4; cases++;
                if (abs(p[0] - want[0]) > 8 || abs(p[1] - want[1]) > 8 || abs(p[2] - want[2]) > 8) { fails++; printf("%s table %d: got %d %d %d\n", kind ? "3D" : "cube", pass, p[0], p[1], p[2]); }
            }
            glDeleteTextures(1, &t);
        }
    }
    printf("ci_pal_fmt_test: %d cases, ", cases);
    printf("%d failed\n", fails);
    return fails != 0;
}
