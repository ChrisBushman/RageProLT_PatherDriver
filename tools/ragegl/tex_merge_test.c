/* tools/ragegl/tex_merge_test.c - direct-colour draws that change texture from quad to quad; every quad is checked at 16 points.
 * Build and run as ci_merge_test.  usage: tex_merge_test [frames]; exit 0 = all right */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
static int W = 640, H = 480; static unsigned char *mem, *rb;
#define MAXQ 1200
#define NT 6
static struct { int x, y, n, set; } want[MAXQ]; static int nq;
/* texture `set`: a 4x4 grid of cells; only values that survive 4 bits a channel */
static void col(int set, int cx, int cy, unsigned char *c) { c[0] = (unsigned char)(((set * 5 + cx * 3) & 15) * 17); c[1] = (unsigned char)(((set * 3 + cy * 5 + 1) & 15) * 17); c[2] = (unsigned char)(((set * 7 + cx + cy) & 15) * 17); }
static GLuint tex_new(int n, int set, GLint ifmt, GLint filt)
{
    static unsigned char t[256 * 256 * 4]; GLuint id; int x, y;
    for (y = 0; y < n; y++) for (x = 0; x < n; x++) { unsigned char *p = t + (y * n + x) * 4; col(set, x * 4 / n, y * 4 / n, p); p[3] = 255; }
    glGenTextures(1, &id); glBindTexture(GL_TEXTURE_2D, id); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filt); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filt);
    glTexImage2D(GL_TEXTURE_2D, 0, ifmt, n, n, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
    return id;
}
static void quad(int x, int y, int size, int set)
{
    glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2i(x, y); glTexCoord2f(1, 0); glVertex2i(x + size, y); glTexCoord2f(1, 1); glVertex2i(x + size, y + size); glTexCoord2f(0, 1); glVertex2i(x, y + size); glEnd();
    if (nq < MAXQ) { want[nq].x = x; want[nq].y = y; want[nq].n = size; want[nq].set = set; nq++; }
}
static void begin(void) { nq = 0; glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); glColor3f(1, 1, 1); }
static int check_frame(const char *name, int frame)
{
    int q, cx, cy, bad = 0, pts = 0; char msg[160]; msg[0] = 0; glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    for (q = 0; q < nq; q++) for (cy = 0; cy < 4; cy++) for (cx = 0; cx < 4; cx++) {
        int x = want[q].x + (2 * cx + 1) * want[q].n / 8, y = want[q].y + (2 * cy + 1) * want[q].n / 8, k; unsigned char c[3];
        const unsigned char *p = rb + ((size_t)(H - 1 - y) * W + x) * 4; col(want[q].set, cx, cy, c); pts++;
        for (k = 0; k < 3; k++) if (abs((int)p[k] - (int)c[k]) > 8) break;
        if (k < 3) { if (!bad) snprintf(msg, sizeof msg, "first quad %d (tex %d) cell %d,%d got %d %d %d want %d %d %d", q, want[q].set, cx, cy, p[0], p[1], p[2], c[0], c[1], c[2]); bad++; }
    }
    if (bad) printf("FAIL %s frame %d: %d of %d points wrong; %s\n", name, frame, bad, pts, msg);
    return bad != 0;
}
int main(int argc, char **argv)
{
    CGDirectDisplayID ids[8]; CGDisplayCount nd = 0, di; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int found = 0, fails = 0, f, i, m, fm, frames = argc > 1 ? atoi(argv[1]) : 8;
    static const struct { GLint ifmt; const char *name; } F[] = { { GL_RGB5, "rgb5" }, { GL_RGB5_A1, "rgb5a1" }, { GL_RGBA4, "rgba4" }, { GL_RGBA8, "rgba8" }, { GL_RGB8, "rgb8" } };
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
    printf("renderer: %s\n", glGetString(GL_RENDERER));
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glDisable(GL_DITHER);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); glEnable(GL_TEXTURE_2D);
    for (fm = 0; fm < 5; fm++) for (m = 0; m < 2; m++) {
        GLint filt = m ? GL_LINEAR : GL_NEAREST; GLuint t[NT], s[NT]; char name[64]; int ff = fails;
        for (i = 0; i < NT; i++) { t[i] = tex_new(64, i, F[fm].ifmt, filt); s[i] = tex_new(i & 1 ? 32 : 128, i, F[fm].ifmt, filt); }
        for (f = 0; f < frames; f++) {
            /* 1: small quads, another texture every quad */
            begin(); for (i = 0; i < 1000; i++) { int k = (i * 5 + i / 7 + f) % NT; glBindTexture(GL_TEXTURE_2D, t[k]); quad((i % 40) * 16, (i / 40) * 16, 16, k); }
            snprintf(name, sizeof name, "%s %s small", F[fm].name, m ? "linear" : "nearest"); fails += check_frame(name, f);
            /* 2: large quads, so the engine is still drawing one when the next offset arrives */
            begin(); for (i = 0; i < 24; i++) { int k = (i + f) % NT; glBindTexture(GL_TEXTURE_2D, t[k]); quad((i % 6) * 104, (i / 6) * 112, 104, k); }
            snprintf(name, sizeof name, "%s %s large", F[fm].name, m ? "linear" : "nearest"); fails += check_frame(name, f);
            /* 3: one large, then a few tiny ones of other textures */
            begin(); for (i = 0; i < 24; i++) { int k = (i + f) % NT, j, x = (i % 6) * 104, y = (i / 6) * 112; glBindTexture(GL_TEXTURE_2D, t[k]); quad(x, y, 80, k);
                for (j = 0; j < 4; j++) { glBindTexture(GL_TEXTURE_2D, t[(k + 1 + j) % NT]); quad(x + 84, y + j * 20, 16, (k + 1 + j) % NT); } }
            snprintf(name, sizeof name, "%s %s mixed", F[fm].name, m ? "linear" : "nearest"); fails += check_frame(name, f);
            /* 4: textures of different sizes */
            begin(); for (i = 0; i < 300; i++) { int k = (i * 5 + i / 7 + f) % NT; glBindTexture(GL_TEXTURE_2D, s[k]); quad((i % 20) * 32, (i / 20) * 32, 32, k); }
            snprintf(name, sizeof name, "%s %s sizes", F[fm].name, m ? "linear" : "nearest"); fails += check_frame(name, f);
        }
        printf("%s %s: %s\n", F[fm].name, m ? "linear" : "nearest", fails == ff ? "ok" : "FAILED");
        glDeleteTextures(NT, t); glDeleteTextures(NT, s);
    }
    printf("tex_merge_test: %d frames, %d failed checks, glError 0x%x\n", frames, fails, glGetError());
    return fails != 0;
}
