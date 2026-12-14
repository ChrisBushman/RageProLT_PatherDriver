/* tools/ragegl/qe_types.c - replays the QE compositor's per-layer GL sequence (CGXGLAccelCompositeLayer decompile) for each layer type and pass on the Rage (off-screen), and compares the
 * result with the exact expected maths.  Texture: GL_TEXTURE_RECTANGLE (0x84f5), BGRA, 8_8_8_8_REV (32 bpp) or 1_5_5_5_REV (16 bpp), internal GL_RGBA (alpha layer) or GL_RGB.
 * Env (unit 0): COMBINE, RGB = MODULATE(PREVIOUS, TEXTURE), alpha = MODULATE(PREVIOUS, src1) with src1 = TEXTURE (type 10, pass 0) or CONSTANT (every other case, and pass 1); env colour white.
 * Blend ONE / ONE_MINUS_SRC_ALPHA, colour = glColor4ub(op,op,op,op).  Build: cc -o qe_types qe_types.c -framework ApplicationServices -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#define W 192
#define H 160
#define TW 64
#define TH 64
static unsigned int tex32[TW * TH]; static unsigned short tex16[TW * TH];
static const int BA[4] = { 0, 85, 170, 255 };               /* texel alpha per 16-px band */
static const int CR = 200, CG = 100, CB = 50;                /* straight colour of the content */
static int nfail, FILT = 0x2600;
static void env(int src1_texture, int opacity_pass)
{
    static const float white[4] = { 1, 1, 1, 1 };
    (void)opacity_pass;
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, 0x8570);
    glTexEnvi(GL_TEXTURE_ENV, 0x8571, 0x2100); glTexEnvi(GL_TEXTURE_ENV, 0x8572, 0x2100);
    glTexEnvi(GL_TEXTURE_ENV, 0x8580, 0x8578); glTexEnvi(GL_TEXTURE_ENV, 0x8588, 0x8578);
    glTexEnvi(GL_TEXTURE_ENV, 0x8581, 0x1702); glTexEnvi(GL_TEXTURE_ENV, 0x8589, src1_texture ? 0x1702 : 0x8576);
    glTexEnvi(GL_TEXTURE_ENV, 0x8590, 0x300); glTexEnvi(GL_TEXTURE_ENV, 0x8598, 0x302); glTexEnvi(GL_TEXTURE_ENV, 0x8591, 0x300); glTexEnvi(GL_TEXTURE_ENV, 0x8599, 0x302);
    glTexEnvfv(GL_TEXTURE_ENV, 0x2201, white);
}
/* one case: bpp 32/16, internal alpha (0/1), garbage-alpha (texture alpha set to 0 everywhere while the layer is declared no-alpha), op 0..255, blend on/off, src1 = texture/constant,
 * expect: 0 = texel alpha takes part, 1 = alpha is the opacity only */
static void run(const char *name, int bpp, int ialpha, int zero_alpha, int op, int blend, int src1tex)
{
    unsigned char mem[W * H * 4], rb[W * H * 4]; CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADisplayMask, (CGLPixelFormatAttribute)1, (CGLPixelFormatAttribute)0 };
    CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long np = 0; GLuint tx; int x, y, b, bad = 0;
    CGLChoosePixelFormat(at, &pf, &np); CGLCreateContext(pf, NULL, &ctx); CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
    for (y = 0; y < TH; y++) for (x = 0; x < TW; x++) {
        int a = zero_alpha ? 0 : BA[x / 16], pr = ialpha ? CR * a / 255 : CR, pg = ialpha ? CG * a / 255 : CG, pb = ialpha ? CB * a / 255 : CB;   /* alpha layers are premultiplied */
        if (bpp == 32) tex32[y * TW + x] = ((unsigned)a << 24) | ((unsigned)pr << 16) | ((unsigned)pg << 8) | (unsigned)pb;
        else tex16[y * TW + x] = (unsigned short)(((a >= 128 ? 1u : 0u) << 15) | ((unsigned)(pr >> 3) << 10) | ((unsigned)(pg >> 3) << 5) | (unsigned)(pb >> 3)); }
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, 0, H, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glDisable(GL_DEPTH_TEST); glDisable(GL_LIGHTING); glClearColor(0.f, 0.f, 1.f, 1.f); glClear(GL_COLOR_BUFFER_BIT);
    glGenTextures(1, &tx); glBindTexture(0x84f5, tx); glPixelStorei(GL_UNPACK_ALIGNMENT, 1); glPixelStorei(0x0cf2, TW);
    glTexParameteri(0x84f5, GL_TEXTURE_MIN_FILTER, FILT); glTexParameteri(0x84f5, GL_TEXTURE_MAG_FILTER, FILT); glTexParameteri(0x84f5, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(0x84f5, GL_TEXTURE_WRAP_T, GL_CLAMP);
    glTexImage2D(0x84f5, 0, ialpha ? GL_RGBA : GL_RGB, TW, TH, 0, 0x80e1, bpp == 32 ? 0x8367 : 0x8366, bpp == 32 ? (void *)tex32 : (void *)tex16);
    glEnable(0x84f5); env(src1tex, 0);
    glBlendFunc(1, 0x303); glColorMask(1, 1, 1, 1); if (blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    glColor4ub((GLubyte)op, (GLubyte)op, (GLubyte)op, (GLubyte)op);
    glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(32, 32); glTexCoord2f(TW, 0); glVertex2f(32 + TW, 32); glTexCoord2f(TW, TH); glVertex2f(32 + TW, 32 + TH); glTexCoord2f(0, TH); glVertex2f(32, 32 + TH); glEnd();
    glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    printf("%-44s", name);
    for (b = 0; b < 4; b++) {
        int px = 32 + 8 + b * 16, py = 32 + 32; unsigned char *q = rb + ((size_t)py * W + px) * 4; int a = zero_alpha ? 0 : BA[b], tr, tg, tb, texa, A, er, eg, eb;
        tr = ialpha ? CR * a / 255 : CR; tg = ialpha ? CG * a / 255 : CG; tb = ialpha ? CB * a / 255 : CB;
        texa = ialpha ? a : 255;
        A = src1tex ? texa * op / 255 : op;                                    /* fragment alpha */
        if (!blend) { er = tr * op / 255; eg = tg * op / 255; eb = tb * op / 255; }
        else { er = tr * op / 255 + 0 * (255 - A) / 255; eg = tg * op / 255 + 0 * (255 - A) / 255; eb = tb * op / 255 + 255 * 0 / 255 + 255 * (255 - A) / 255 * 0 / 255;
               eb = tb * op / 255 + 255 * (255 - A) / 255; }                   /* destination is (0,0,255) */
        printf(" [%3d,%3d,%3d|exp %3d,%3d,%3d]", q[0], q[1], q[2], er, eg, eb);
        if (abs(q[0] - er) > 20 || abs(q[1] - eg) > 20 || abs(q[2] - eb) > 20) bad = 1;
    }
    printf("  %s\n", bad ? "MISMATCH" : "ok"); if (bad) nfail++;
    CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); CGLDestroyPixelFormat(pf);
}
int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "linear")) FILT = 0x2601;
    printf("filter 0x%x\n", FILT); puts("bands: texel alpha 0 / 85 / 170 / 255; content (200,100,50) premultiplied for alpha layers; destination (0,0,255)");
    run("T10 32bpp RGBA pass0 op255 blend src1=TEX",   32, 1, 0, 255, 1, 1);
    run("T10 32bpp RGBA pass0 op128 blend src1=TEX",   32, 1, 0, 128, 1, 1);
    run("T10 32bpp RGBA pass1 op255 noblend src1=CONST", 32, 1, 0, 255, 0, 0);
    run("T10 32bpp RGBA pass1 op128 blend  src1=CONST",  32, 1, 0, 128, 1, 0);
    run("T10 32bpp RGBA pass1 op128 blend CONST, tex a=0", 32, 1, 1, 128, 1, 0);
    run("T0c 32bpp RGB  op255 noblend CONST, tex a=0", 32, 0, 1, 255, 0, 0);
    run("T0c 32bpp RGB  op128 blend  CONST, tex a=0",  32, 0, 1, 128, 1, 0);
    run("T04 16bpp RGB  op255 noblend CONST, tex a=0", 16, 0, 1, 255, 0, 0);
    run("T04 16bpp RGB  op128 blend  CONST, tex a=0",  16, 0, 1, 128, 1, 0);
    run("T06 16bpp RGBA pass0 op255 blend CONST",      16, 1, 0, 255, 1, 0);
    run("T06 16bpp RGBA pass0 op255 blend src1=TEX",   16, 1, 0, 255, 1, 1);
    printf("%d mismatching case(s)\n", nfail);
    return nfail != 0;
}
