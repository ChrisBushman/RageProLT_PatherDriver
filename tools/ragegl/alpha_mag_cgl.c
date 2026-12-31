/* tools/ragegl/alpha_mag_cgl.c - is a MAGNIFIED, alpha-blended, GL_LINEAR soft-alpha texture smooth?  The chip does not bilinear-filter texel alpha (docs/re-notes/win98-mipmap.md), so the
 * driver binds a software-upsampled copy of such a texture (gld_texture.c tex_variant).  16x2 RGBA8 texture, white, alpha = 17*x, drawn 16x magnified over grey into a 256x8 off-screen
 * drawable with SRC_ALPHA / ONE_MINUS_SRC_ALPHA.  argv[1]: l = GL_LINEAR (default, must be smooth: >= 48 distinct levels, i.e. 4x the 16 texel steps), n = GL_NEAREST (must stay stepped: 16 levels), h = GL_LINEAR with a hard
 * 0/255 alpha mask (must stay unfiltered: 2 levels, i.e. the variant is NOT used).  Build: cc -o alpha_mag_cgl alpha_mag_cgl.c -framework ApplicationServices -framework OpenGL */
#include <stdio.h>
#include <string.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#define W 256
#define H 8
static unsigned char mem[W*H*4], rb[W*H*4];
int main(int argc, char **argv)
{
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i; CGOpenGLDisplayMask mask = 0; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long np = 0; GLuint tex; static unsigned int t32[32];
    char mode = argc > 1 ? argv[1][0] : 'l'; int x, seen[256] = {0}, d = 0, tr = 0, prev = -1, ok;
    CGGetActiveDisplayList(8, ids, &n);
    for (i = 0; i < n; i++) if ((int)CGDisplayBounds(ids[i]).size.width == 640 && (int)CGDisplayBounds(ids[i]).size.height == 480) mask = CGDisplayIDToOpenGLDisplayMask(ids[i]);
    if (!mask) { printf("no 640x480 Rage display\n"); return 2; }
    { CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADepthSize, (CGLPixelFormatAttribute)16, kCGLPFADisplayMask, (CGLPixelFormatAttribute)mask, (CGLPixelFormatAttribute)0 };
      if (CGLChoosePixelFormat(at, &pf, &np) || !pf || CGLCreateContext(pf, NULL, &ctx) || CGLSetOffScreen(ctx, W, H, W*4, mem)) { printf("FAIL setup\n"); return 1; } }
    CGLSetCurrentContext(ctx);
    glViewport(0,0,W,H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0,W,0,H,-1,1); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glDisable(GL_DEPTH_TEST); glDisable(GL_DITHER);
    for (i = 0; i < 32; i++) { unsigned a = mode == 'h' ? ((i % 16) < 8 ? 0u : 255u) : (unsigned)(17 * (i % 16)); t32[i] = 0xffffff00u | a; }
    glGenTextures(1,&tex); glBindTexture(GL_TEXTURE_2D,tex); glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,mode=='n'?GL_NEAREST:GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,mode=='n'?GL_NEAREST:GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,16,2,0,GL_RGBA,GL_UNSIGNED_INT_8_8_8_8,t32);
    glEnable(GL_TEXTURE_2D); glTexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_MODULATE); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    glClearColor(0.5f,0.5f,0.5f,1); glClear(GL_COLOR_BUFFER_BIT); glColor4f(1,1,1,1);
    glBegin(GL_QUADS); glTexCoord2f(0,0); glVertex2f(0,0); glTexCoord2f(1,0); glVertex2f(W,0); glTexCoord2f(1,1); glVertex2f(W,H); glTexCoord2f(0,1); glVertex2f(0,H); glEnd();
    glFinish(); glReadPixels(0,0,W,H,GL_RGBA,GL_UNSIGNED_BYTE,rb);
    for (x = 0; x < W; x++) { int v = rb[(H/2*W+x)*4]; if (!seen[v]) { seen[v]=1; d++; } if (prev >= 0 && v != prev) tr++; prev = v; }
    printf("mode %c: distinct %3d, transitions %3d; x=0,64,128,192,255: %d %d %d %d %d\n", mode, d, tr, rb[(H/2*W)*4], rb[(H/2*W+64)*4], rb[(H/2*W+128)*4], rb[(H/2*W+192)*4], rb[(H/2*W+255)*4]);
    ok = mode == 'l' ? d >= 48 : mode == 'n' ? d == 16 : d <= 3;
    printf("%s mode %c (%s)\n", ok ? "PASS" : "FAIL", mode, mode == 'l' ? "smooth: >= 48 levels (16 texel steps, 4x upsample)" : mode == 'n' ? "GL_NEAREST stays stepped: 16 levels" : "hard 0/255 mask stays unfiltered: <= 3 levels");
    return !ok;
}
