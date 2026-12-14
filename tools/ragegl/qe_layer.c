/* tools/ragegl/qe_layer.c - replays the QE compositor's per-layer GL sequence (CGXGLAccelCompositeLayer, recovered from the CoreGraphics decompile) in an off-screen
 * context, on the Rage ("rage") or on Apple's generic software renderer ("soft"), and prints/dumps pixels so the two can be diffed.
 * Sequence: unit0 = RGB colour map (BGRA/1_5_5_5_REV, internal GL_RGB), GL_COMBINE modulate PREVIOUS x TEXTURE; unit1 = GL_ALPHA mask, GL_MODULATE; blend ONE/ONE_MINUS_SRC_ALPHA;
 * glColor = opacity.  Build: cc -o qe_layer qe_layer.c -framework ApplicationServices -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#ifndef GL_TEXTURE0_ARB
#define GL_TEXTURE0_ARB 0x84c0
#define GL_TEXTURE1_ARB 0x84c1
#endif
extern void glActiveTexture(GLenum); extern void glMultiTexCoord2f(GLenum, GLfloat, GLfloat);
#define W 192
#define H 160
#define TSMAX 256
static float v_s, v_t;
static int OPQ = 0, A0 = 0, BIG = 0, AL0 = 0, TW = 128, TH = 128, OPA = 255, TGT = 0x0de1;   /* TGT 0x84f5 = GL_TEXTURE_RECTANGLE_EXT (what QE uses) */
static unsigned short csrgb[TSMAX * TSMAX]; static unsigned char csmask[TSMAX * TSMAX]; static unsigned short rgbmap[TSMAX * TSMAX]; static unsigned char mask[TSMAX * TSMAX];
static void combine(int unit_alpha_src_texture)
{
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, 0x8570);
    glTexEnvi(GL_TEXTURE_ENV, 0x8571, GL_MODULATE); glTexEnvi(GL_TEXTURE_ENV, 0x8572, GL_MODULATE);
    glTexEnvi(GL_TEXTURE_ENV, 0x8580, 0x8578); glTexEnvi(GL_TEXTURE_ENV, 0x8588, 0x8578);
    glTexEnvi(GL_TEXTURE_ENV, 0x8581, GL_TEXTURE); glTexEnvi(GL_TEXTURE_ENV, 0x8589, unit_alpha_src_texture ? GL_TEXTURE : 0x8576);
    glTexEnvi(GL_TEXTURE_ENV, 0x8590, 0x300); glTexEnvi(GL_TEXTURE_ENV, 0x8598, 0x302); glTexEnvi(GL_TEXTURE_ENV, 0x8591, 0x300); glTexEnvi(GL_TEXTURE_ENV, 0x8599, 0x302);
}
int main(int argc, char **argv)
{
    if (argc > 4) { TW = atoi(argv[4]); TH = atoi(argv[5]); } if (argc > 6) OPA = atoi(argv[6]); if (argc > 7 && !strcmp(argv[7], "rect")) TGT = 0x84f5; if (argc > 8 && !strcmp(argv[8], "alpha0")) AL0 = 1; if (argc > 9) BIG = atoi(argv[9]); if (argc > 10 && !strcmp(argv[10], "opaque")) OPQ = 1; if (argc > 11 && !strcmp(argv[11], "a0")) A0 = 1;   /* opaque: QE's blend-disabled pass (opacity 255, no alpha layer); a0: colour-map alpha bit 0 */
    int soft = argc > 1 && !strcmp(argv[1], "soft"), i, x, y, two = !(argc > 2 && !strcmp(argv[2], "one")), sub = argc > 3 && !strcmp(argv[3], "sub"), cs = argc > 3 && !strcmp(argv[3], "cs");
    static unsigned short zero16[TSMAX * TSMAX]; static unsigned char zero8[TSMAX * TSMAX];
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, d; CGOpenGLDisplayMask dm = 0; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long np = 0;
    unsigned char *mem = calloc(W * H, 4), *rb = calloc(W * H, 4); CGLError e;
    dm = 1;   /* the Rage is display bit 0 (no CoreGraphics call: it can hang over ssh) */
    if (soft) { CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFARendererID, (CGLPixelFormatAttribute)0x00020200, (CGLPixelFormatAttribute)0 }; e = CGLChoosePixelFormat(at, &pf, &np); }
    else { CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADisplayMask, (CGLPixelFormatAttribute)dm, (CGLPixelFormatAttribute)0 }; e = CGLChoosePixelFormat(at, &pf, &np); }
    if (e || !pf) { printf("pf error %d\n", (int)e); return 1; }
    CGLCreateContext(pf, NULL, &ctx); CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
    printf("renderer: %s\n", glGetString(GL_RENDERER));
    for (y = 0; y < TH; y++) for (x = 0; x < TW; x++) {   /* colour map: a gradient (x -> red, y -> green), 1_5_5_5_REV; mask: transparent left strip, ramp in the middle, opaque right */
        unsigned r = (unsigned)x * 31 / (TW > 1 ? TW - 1 : 1), g = (unsigned)y * 31 / (TH > 1 ? TH - 1 : 1), b = 12; rgbmap[y * TW + x] = (unsigned short)((A0 ? 0u : (1u << 15)) | (r << 10) | (g << 5) | b);
        mask[y * TW + x] = (unsigned char)(x * 4 < TW ? 0 : (x * 4 > TW * 3 ? 255 : (x * 4 - TW) * 255 / (TW * 2))); }
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, 0, H, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glClearColor(0.f, 0.f, 1.f, 1.f); glClear(GL_COLOR_BUFFER_BIT);
    if (BIG) { glEnable(GL_SCISSOR_TEST); glScissor(32, 16, 128, 128); }
    glDisable(GL_DEPTH_TEST); glDisable(GL_LIGHTING);
    { GLuint tx[2]; glGenTextures(2, tx);
      glActiveTexture(GL_TEXTURE0_ARB); glBindTexture(TGT, tx[0]); glPixelStorei(GL_UNPACK_ALIGNMENT, 1); if (cs) glPixelStorei(0x85b2, 1);
      glTexParameteri(TGT, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(TGT, GL_TEXTURE_MAG_FILTER, GL_LINEAR); glTexParameteri(TGT, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(TGT, GL_TEXTURE_WRAP_T, GL_CLAMP);
      if (AL0) glTexImage2D(TGT, 0, GL_ALPHA, TW, TH, 0, GL_ALPHA, GL_UNSIGNED_BYTE, mask); else glTexImage2D(TGT, 0, GL_RGB, TW, TH, 0, 0x80e1, 0x8366, sub ? (void *)zero16 : (void *)rgbmap);
      if (cs && !AL0) { glTexImage2D(TGT, 0, GL_RGB, TW, TH, 0, 0x80e1, 0x8366, csrgb); memcpy(csrgb, rgbmap, sizeof rgbmap); }
      if (sub) glTexSubImage2D(TGT, 0, 0, 0, TW, TH, 0x80e1, 0x8366, rgbmap);
      glEnable(TGT); combine(1);
      if (two) {
        glActiveTexture(GL_TEXTURE1_ARB); glBindTexture(TGT, tx[1]);
        glTexParameteri(TGT, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(TGT, GL_TEXTURE_MAG_FILTER, GL_LINEAR); glTexParameteri(TGT, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(TGT, GL_TEXTURE_WRAP_T, GL_CLAMP);
        glTexImage2D(TGT, 0, GL_ALPHA, TW, TH, 0, GL_ALPHA, GL_UNSIGNED_BYTE, sub ? (void *)zero8 : (void *)mask);
        if (cs) { glTexImage2D(TGT, 0, GL_ALPHA, TW, TH, 0, GL_ALPHA, GL_UNSIGNED_BYTE, csmask); memcpy(csmask, mask, sizeof mask); }
        if (sub) glTexSubImage2D(TGT, 0, 0, 0, TW, TH, GL_ALPHA, GL_UNSIGNED_BYTE, mask);
        glEnable(TGT); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE); }
      if (OPQ) glDisable(GL_BLEND); else glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA); glColor4ub(OPA, OPA, OPA, OPA);
      glBegin(GL_QUADS);
      { static const float v[4][4] = { {0,0,0,0}, {1,0,1,0}, {1,1,1,1}, {0,1,0,1} }; for (i = 0; i < 4; i++) {
          { float cs_ = TGT == 0x84f5 ? (float)TW : 1.f, ct_ = TGT == 0x84f5 ? (float)TH : 1.f; if (BIG) { v_s = (v[i][2] * (float)(2 * BIG + 1) - BIG); v_t = (v[i][3] * (float)(2 * BIG + 1) - BIG); } else { v_s = v[i][2]; v_t = v[i][3]; } glMultiTexCoord2f(GL_TEXTURE0_ARB, v_s * cs_, v_t * ct_); if (two) glMultiTexCoord2f(GL_TEXTURE1_ARB, v_s * cs_, v_t * ct_); } if (BIG) glVertex2f(32 + 128.f * (v[i][0] * (float)(2 * BIG + 1) - BIG), 16 + 128.f * (v[i][1] * (float)(2 * BIG + 1) - BIG) / 1.f); else glVertex2f(32 + v[i][0] * 128, 16 + v[i][1] * 128); } }
      glEnd(); glFinish(); }
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    for (i = 0; i < 9; i++) { int px = 32 + 4 + i * 15, py = 16 + 64; unsigned char *q = rb + ((size_t)py * W + px) * 4;
        printf("x=%3d  rgb %02x %02x %02x\n", px, q[0], q[1], q[2]); }
    printf("GL error 0x%x\n", (unsigned)glGetError());
    return 0;
}
