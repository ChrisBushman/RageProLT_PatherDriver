/* tools/ragegl/qe_cycle.c - texture lifetime replay: many frames, each creating a fresh pair of same-sized rectangle textures (colour map + alpha mask) with frame-unique contents,
 * drawing a quad and checking the pixel; optionally deleting them (mode "del"), re-filling the same textures with glTexSubImage2D ("sub"), or filling the client-storage buffer in place ("cs").
 * Catches a freed texture slot / VRAM block that still holds the previous frame's pixels (stale or aliased texture contents).  Build: cc -o qe_cycle qe_cycle.c -framework OpenGL -framework ApplicationServices */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
extern void glActiveTexture(GLenum); extern void glMultiTexCoord2f(GLenum, GLfloat, GLfloat);
#define W 192
#define H 160
#define TW 128
#define TH 64
#define RECT 0x84f5
static unsigned short col[TW * TH]; static unsigned char msk[TW * TH]; static unsigned short csc[8][TW * TH]; static unsigned char csm[8][TW * TH];
int main(int argc, char **argv)
{
    int soft = argc > 1 && !strcmp(argv[1], "soft"), del = argc > 2 && !strcmp(argv[2], "del"), sub = argc > 2 && !strcmp(argv[2], "sub"), cs = argc > 2 && !strcmp(argv[2], "cs"), f, i, bad = 0;
    CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long np = 0; unsigned char *mem = calloc(W * H, 4), *rb = calloc(W * H, 4); GLuint tx[2] = { 0, 0 };
    CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADisplayMask, (CGLPixelFormatAttribute)1, (CGLPixelFormatAttribute)0 };
    CGLPixelFormatAttribute as[] = { kCGLPFAOffScreen, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFARendererID, (CGLPixelFormatAttribute)0x00020200, (CGLPixelFormatAttribute)0 };
    if (CGLChoosePixelFormat(soft ? as : at, &pf, &np) || !pf) { printf("pf error\n"); return 1; }
    CGLCreateContext(pf, NULL, &ctx); CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
    printf("renderer: %s mode %s\n", glGetString(GL_RENDERER), argc > 2 ? argv[2] : "new");
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, 0, H, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glDisable(GL_DEPTH_TEST); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (f = 0; f < 12; f++) {
        unsigned r5 = (unsigned)(f * 2 + 3) & 31, g5 = (unsigned)(31 - f * 2) & 31, expect_r, expect_g;
        for (i = 0; i < TW * TH; i++) { col[i] = (unsigned short)((1u << 15) | (r5 << 10) | (g5 << 5) | 8u); msk[i] = 255; }
        if (cs) { memcpy(csc[f & 7], col, sizeof col); memcpy(csm[f & 7], msk, sizeof msk); }
        if (!tx[0] || del) { glGenTextures(2, tx); }
        glActiveTexture(0x84c0); glBindTexture(RECT, tx[0]); glTexParameteri(RECT, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(RECT, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(RECT, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(RECT, GL_TEXTURE_WRAP_T, GL_CLAMP);
        if (sub && f > 0) glTexSubImage2D(RECT, 0, 0, 0, TW, TH, 0x80e1, 0x8366, col); else glTexImage2D(RECT, 0, GL_RGB, TW, TH, 0, 0x80e1, 0x8366, cs ? (void *)csc[f & 7] : (void *)col);
        glEnable(RECT);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        glActiveTexture(0x84c1); glBindTexture(RECT, tx[1]); glTexParameteri(RECT, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(RECT, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(RECT, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(RECT, GL_TEXTURE_WRAP_T, GL_CLAMP);
        if (sub && f > 0) glTexSubImage2D(RECT, 0, 0, 0, TW, TH, GL_ALPHA, GL_UNSIGNED_BYTE, msk); else glTexImage2D(RECT, 0, GL_ALPHA, TW, TH, 0, GL_ALPHA, GL_UNSIGNED_BYTE, cs ? (void *)csm[f & 7] : (void *)msk);
        glEnable(RECT); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        glDisable(GL_BLEND); glColor4ub(255, 255, 255, 255); glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
        glBegin(GL_QUADS);
        glMultiTexCoord2f(0x84c0, 0, 0); glMultiTexCoord2f(0x84c1, 0, 0); glVertex2f(32, 20);
        glMultiTexCoord2f(0x84c0, TW, 0); glMultiTexCoord2f(0x84c1, TW, 0); glVertex2f(32 + TW, 20);
        glMultiTexCoord2f(0x84c0, TW, TH); glMultiTexCoord2f(0x84c1, TW, TH); glVertex2f(32 + TW, 20 + TH);
        glMultiTexCoord2f(0x84c0, 0, TH); glMultiTexCoord2f(0x84c1, 0, TH); glVertex2f(32, 20 + TH);
        glEnd(); glFinish();
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
        { unsigned char *q = rb + ((size_t)(20 + TH / 2) * W + 32 + TW / 2) * 4; expect_r = (r5 << 3) | (r5 >> 2); expect_g = (g5 << 3) | (g5 >> 2);
          int ok = (abs((int)q[0] - (int)expect_r) < 20) && (abs((int)q[1] - (int)expect_g) < 20); if (!ok) bad++;
          printf("frame %2d expect r%3u g%3u  got r%3u g%3u  %s\n", f, expect_r, expect_g, q[0], q[1], ok ? "ok" : "STALE/WRONG"); }
        if (del) { glActiveTexture(0x84c0); glBindTexture(RECT, 0); glActiveTexture(0x84c1); glBindTexture(RECT, 0); glDeleteTextures(2, tx); tx[0] = tx[1] = 0; }
    }
    printf("%d bad frames\n", bad); return bad != 0;
}
