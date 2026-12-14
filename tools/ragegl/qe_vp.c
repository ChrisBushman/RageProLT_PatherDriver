/* tools/ragegl/qe_vp.c - sub-viewport draws: glViewport(vx,vy,vw,vh) + glOrtho(0,vw,0,vh) + a full-viewport quad (flat, and textured), optionally with a scissor, as a compositor draws a partial update.
 * Prints the bounding box of the drawn pixels; it must be (vx..vx+vw-1, vy..vy+vh-1) (GL y-up).  Build: cc -o qe_vp qe_vp.c -framework ApplicationServices -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#define W 256
#define H 192
static unsigned char tex8[16 * 16 * 4];
int main(int argc, char **argv)
{
    int soft = argc > 1 && !strcmp(argv[1], "soft"), k, t;
    CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long np = 0; unsigned char *mem = calloc(W * H, 4), *rb = calloc(W * H, 4);
    CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADisplayMask, (CGLPixelFormatAttribute)1, (CGLPixelFormatAttribute)0 };
    CGLPixelFormatAttribute as[] = { kCGLPFAOffScreen, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFARendererID, (CGLPixelFormatAttribute)0x00020200, (CGLPixelFormatAttribute)0 };
    static const int vps[][4] = { { 0, 0, 256, 192 }, { 100, 50, 64, 32 }, { 30, 120, 92, 20 }, { 160, 8, 90, 40 } };
    if (CGLChoosePixelFormat(soft ? as : at, &pf, &np) || !pf) { printf("pf error\n"); return 1; }
    CGLCreateContext(pf, NULL, &ctx); CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
    printf("renderer: %s\n", glGetString(GL_RENDERER));
    memset(tex8, 255, sizeof tex8);
    for (t = 0; t < 3; t++) for (k = 0; k < 4; k++) {   /* t: 0 flat, 1 flat+scissor (scissor = the viewport), 2 textured */
        int vx = vps[k][0], vy = vps[k][1], vw = vps[k][2], vh = vps[k][3], x, y, x0 = 9999, y0 = 9999, x1 = -1, y1 = -1; GLuint tx = 0;
        glDisable(GL_SCISSOR_TEST); glViewport(0, 0, W, H); glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT);
        if (t == 1) { glEnable(GL_SCISSOR_TEST); glScissor(vx, vy, vw, vh); }
        glViewport(vx, vy, vw, vh); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, vw, 0, vh, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
        glDisable(GL_TEXTURE_2D);
        if (t == 2) { glGenTextures(1, &tx); glBindTexture(GL_TEXTURE_2D, tx); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex8); glEnable(GL_TEXTURE_2D); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); }
        glColor4ub(255, 0, 0, 255);
        glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(0, 0); glTexCoord2f(1, 0); glVertex2f(vw, 0); glTexCoord2f(1, 1); glVertex2f(vw, vh); glTexCoord2f(0, 1); glVertex2f(0, vh); glEnd();
        glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
        for (y = 0; y < H; y++) for (x = 0; x < W; x++) { unsigned char *q = rb + ((size_t)y * W + x) * 4; if (q[2] < 128) { if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; } }
        printf("%s vp(%d,%d,%d,%d): drawn bbox x %d..%d y %d..%d  %s\n", t == 0 ? "flat   " : t == 1 ? "scissor" : "textur ", vx, vy, vw, vh, x0, x1, y0, y1,
               (x0 == vx && x1 == vx + vw - 1 && y0 == vy && y1 == vy + vh - 1) ? "ok" : "WRONG PLACE");
        if (tx) glDeleteTextures(1, &tx);
    }
    return 0;
}
