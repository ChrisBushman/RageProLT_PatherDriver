/* tools/ragegl/qe_edge.c - exact pixel coverage of rectangle quads under QE's real per-update projection (CGXGLAccelAccess): glViewport(0,0,w,h), glOrtho(bx, bx+w, by+h, by) with the
 * surface bounds (bx,by,w,h) of a real update, quads at the update's real region rectangles (global coordinates), solid colour or rectangle-texture, then every pixel is checked:
 * inside the rectangle must be the drawn colour, the pixel just outside every edge must not be.  Build: cc -o qe_edge qe_edge.c -framework ApplicationServices -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#define RECT 0x84f5
#define DW 1024
#define DH 256
static unsigned char mem[DW * DH * 4], rb[DW * DH * 4]; static unsigned short tex[64 * 64];
typedef struct { int x, y, w, h; } R;
static int run(const char *name, int bx, int by, int bw, int bh, const R *r, int n, int textured)
{
    int i, x, y, bad = 0, k;
    glViewport(0, 0, bw, bh); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(bx, bx + bw, by + bh, by, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glDisable(GL_BLEND); glClearColor(0.f, 0.f, 0.f, 1.f); glClear(GL_COLOR_BUFFER_BIT);
    if (textured) { glEnable(RECT); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); } else glDisable(RECT);
    glColor4ub(255, 255, 255, 255);
    for (i = 0; i < n; i++) {
        glBegin(GL_QUADS);
        if (textured) glTexCoord2f(0, 0);
        glVertex2f(r[i].x, r[i].y);
        if (textured) glTexCoord2f(64, 0);
        glVertex2f(r[i].x + r[i].w, r[i].y);
        if (textured) glTexCoord2f(64, 64);
        glVertex2f(r[i].x + r[i].w, r[i].y + r[i].h);
        if (textured) glTexCoord2f(0, 64);
        glVertex2f(r[i].x, r[i].y + r[i].h);
        glEnd();
    }
    glFinish(); glReadPixels(0, 0, DW, DH, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    for (i = 0; i < n; i++) {
        int in_bad = 0, out_bad = 0, lx = 0, rx = 0, ty = 0, by_ = 0;
        for (y = r[i].y; y < r[i].y + r[i].h; y++) for (x = r[i].x; x < r[i].x + r[i].w; x++) {
            int gy = DH - 1 - (y - by), px = x - bx; unsigned char *q = rb + ((size_t)gy * DW + px) * 4;    /* GL row 0 is the bottom of the target; the target is bh rows tall at its bottom */
            gy = bh - 1 - (y - by); q = rb + ((size_t)gy * DW + px) * 4;
            if (q[0] < 128 && q[1] < 128 && q[2] < 128) { in_bad++; if (x == r[i].x) lx++; if (x == r[i].x + r[i].w - 1) rx++; if (y == r[i].y) ty++; if (y == r[i].y + r[i].h - 1) by_++; } }
        for (k = 0; k < 2; k++) for (y = r[i].y; y < r[i].y + r[i].h; y++) { int x2 = k ? r[i].x + r[i].w : r[i].x - 1; int px = x2 - bx, gy = bh - 1 - (y - by); unsigned char *q;
            if (px < 0 || px >= bw) continue; q = rb + ((size_t)gy * DW + px) * 4; if (q[0] > 127) out_bad++; }
        for (k = 0; k < 2; k++) for (x = r[i].x; x < r[i].x + r[i].w; x++) { int y2 = k ? r[i].y + r[i].h : r[i].y - 1; int px = x - bx, gy = bh - 1 - (y2 - by); unsigned char *q;
            if (y2 < by || y2 >= by + bh) continue; q = rb + ((size_t)gy * DW + px) * 4; if (q[0] > 127) out_bad++; }
        if (in_bad || out_bad) { bad++; printf("  %s rect (%d,%d,%d,%d): %d inside pixels missing (left col %d, right col %d, top row %d, bottom row %d), %d pixels drawn just outside\n", name, r[i].x, r[i].y, r[i].w, r[i].h, in_bad, lx, rx, ty, by_, out_bad); }
    }
    printf("%s: bounds (%d,%d,%d,%d) %d rects, %d with wrong coverage\n", name, bx, by, bw, bh, n, bad);
    return bad;
}
int main(void)
{
    CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADisplayMask, (CGLPixelFormatAttribute)1, (CGLPixelFormatAttribute)0 };
    CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long np = 0; int i, bad = 0; GLuint t;
    static const R u3[] = { {589,614,56,19}, {709,614,56,19}, {663,636,127,1}, {554,637,236,1}, {554,638,252,2}, {540,640,266,10}, {540,650,363,4}, {445,654,458,2}, {445,656,467,4}, {437,660,475,18}, {437,678,551,6}, {366,684,622,15}, {366,699,652,64} };
    for (i = 0; i < 64 * 64; i++) tex[i] = 0xffff;
    CGLChoosePixelFormat(at, &pf, &np); CGLCreateContext(pf, NULL, &ctx); CGLSetOffScreen(ctx, DW, DH, DW * 4, mem); CGLSetCurrentContext(ctx);
    glDisable(GL_DEPTH_TEST); glDisable(GL_LIGHTING);
    glGenTextures(1, &t); glBindTexture(RECT, t); glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(0x0cf2, 64);
    glTexParameteri(RECT, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(RECT, GL_TEXTURE_MAG_FILTER, GL_NEAREST); glTexParameteri(RECT, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(RECT, GL_TEXTURE_WRAP_T, GL_CLAMP);
    glTexImage2D(RECT, 0, GL_RGB, 64, 64, 0, 0x80e1, 0x8366, tex);
    bad += run("flat   ", 366, 614, 652, 150, u3, (int)(sizeof u3 / sizeof u3[0]), 0);
    bad += run("textured", 366, 614, 652, 150, u3, (int)(sizeof u3 / sizeof u3[0]), 1);
    printf("%d rect(s) with wrong coverage\n", bad);
    return bad != 0;
}
