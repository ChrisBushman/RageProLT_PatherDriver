/* tools/ragegl/tex_ifmt.c - upload the same BGRA / UNSIGNED_SHORT_1_5_5_5_REV image (alpha bit clear) under different INTERNAL formats and draw a quad with each, so the
 * driver's state dump (marker /Library/RageProLT/texlog-state -> /var/tmp/rage-state.log) can be diffed to find where GLEngine keeps the internal format.
 * Build: cc -o tex_ifmt tex_ifmt.c -framework ApplicationServices -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#ifndef GL_UNSIGNED_SHORT_1_5_5_5_REV
#define GL_UNSIGNED_SHORT_1_5_5_5_REV 0x8366
#endif
int main(void)
{
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i; CGOpenGLDisplayMask mask = 0; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0;
    static const GLint ifmt[] = { 0x8050 /*RGB5*/, 0x8057 /*RGB5_A1*/, 0x1907 /*RGB*/, 0x1908 /*RGBA*/, 0x8056 /*RGBA4*/ };
    int W = 64, H = 64, k; unsigned char *mem = calloc((size_t)W * H, 4); unsigned short tex[16 * 16];
    CGGetActiveDisplayList(8, ids, &n);
    for (i = 0; i < n; i++) if ((int)CGDisplayBounds(ids[i]).origin.x == 0 && (int)CGDisplayBounds(ids[i]).origin.y == 0) mask = CGDisplayIDToOpenGLDisplayMask(ids[i]);
    { CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADepthSize, (CGLPixelFormatAttribute)16, kCGLPFADisplayMask, (CGLPixelFormatAttribute)mask, (CGLPixelFormatAttribute)0 };
      if (CGLChoosePixelFormat(at, &pf, &npix) || !pf || CGLCreateContext(pf, NULL, &ctx) || CGLSetOffScreen(ctx, W, H, W * 4, mem)) { printf("context failed\n"); return 1; } }
    CGLSetCurrentContext(ctx); printf("GL_RENDERER: %s\n", glGetString(GL_RENDERER));
    for (i = 0; i < 16 * 16; i++) tex[i] = (unsigned short)(0x2217);      /* big-endian host: bit 15 clear, blue-ish colour */
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, 0, H, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glEnable(GL_TEXTURE_2D);
    for (k = 0; k < (int)(sizeof ifmt / sizeof ifmt[0]); k++) {
        GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, ifmt[k], 16, 16, 0, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, tex);
        glClearColor(1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
        glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(0, 0); glTexCoord2f(1, 0); glVertex2f(64, 0); glTexCoord2f(1, 1); glVertex2f(64, 64); glTexCoord2f(0, 1); glVertex2f(0, 64); glEnd();
        glFinish(); { unsigned char *q = mem + ((size_t)32 * W + 32) * 4; printf("internal 0x%04x: pixel(32,32) bytes %02x %02x %02x %02x\n", ifmt[k], q[0], q[1], q[2], q[3]); }
        glDeleteTextures(1, &t);
    }
    CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); return 0;
}
