/* tools/ragegl/gl_caps.c - what the Rage renderer exposes to an OpenGL 1.1-style client (GL_EXTENSIONS, limits, buffer depths) and whether the features a fixed-function
 * port of a palette-index renderer would use are really implemented (paletted textures, shared palette, polygon stipple, alpha test, stencil, multitexture).
 * Off-screen accelerated context on the Rage display, like cgl_offscreen.  Run in the GUI session.  Reads only; draws nothing that matters.
 * Build: cc -o gl_caps gl_caps.c -framework ApplicationServices -framework OpenGL */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>

#define GL_SHARED_TEXTURE_PALETTE_EXT 0x81FB
#define GL_COLOR_INDEX8_EXT           0x80E5
#define GL_TEXTURE_INDEX_SIZE_EXT     0x80ED
typedef void (*ctab_fn)(GLenum, GLenum, GLsizei, GLenum, GLenum, const GLvoid *);

static int has(const char *ext, const char *name)
{
    const char *p = ext; size_t n = strlen(name);
    while ((p = strstr(p, name)) != NULL) { if ((p == ext || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0)) return 1; p += n; }
    return 0;
}
static const char *err(GLenum e) { return e == 0 ? "no error" : e == GL_INVALID_ENUM ? "INVALID_ENUM" : e == GL_INVALID_VALUE ? "INVALID_VALUE" : e == GL_INVALID_OPERATION ? "INVALID_OPERATION" : "other error"; }

int main(void)
{
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int W = 64, H = 64, found = 0;
    unsigned char *mem; const char *ext, *p; GLint v = 0, units = 0; unsigned k;
    CGGetActiveDisplayList(8, ids, &n);
    for (i = 0; i < n && !found; i++) {
        CGOpenGLDisplayMask mask = CGDisplayIDToOpenGLDisplayMask(ids[i]);
        CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADepthSize, (CGLPixelFormatAttribute)16,
                                         kCGLPFAStencilSize, (CGLPixelFormatAttribute)8, kCGLPFADisplayMask, (CGLPixelFormatAttribute)mask, (CGLPixelFormatAttribute)0 };
        if (CGLChoosePixelFormat(at, &pf, &npix) || !pf) { pf = 0; continue; }
        if (CGLCreateContext(pf, NULL, &ctx) || !ctx) continue;
        mem = calloc((size_t)W * H, 4);
        CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
        if (strstr((const char *)glGetString(GL_RENDERER), "Rage")) { found = 1; break; }
        CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); ctx = 0; free(mem);
    }
    if (!found) { printf("no Rage accelerated context (renderer was not the Rage's)\n"); return 2; }
    ext = (const char *)glGetString(GL_EXTENSIONS);
    printf("GL_RENDERER: %s\nGL_VERSION: %s\nGL_VENDOR: %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION), glGetString(GL_VENDOR));
    printf("GL_EXTENSIONS:\n"); for (p = ext; *p; ) { const char *e = strchr(p, ' '); int len = e ? (int)(e - p) : (int)strlen(p); printf("  %.*s\n", len, p); if (!e) break; p = e + 1; }
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &v); printf("GL_MAX_TEXTURE_SIZE %d\n", (int)v);
    glGetIntegerv(GL_DEPTH_BITS, &v); printf("GL_DEPTH_BITS %d\n", (int)v);
    glGetIntegerv(GL_STENCIL_BITS, &v); printf("GL_STENCIL_BITS %d\n", (int)v);
    glGetIntegerv(0x84E2 /* GL_MAX_TEXTURE_UNITS_ARB */, &units); glGetError(); printf("GL_MAX_TEXTURE_UNITS_ARB %d\n", (int)units);
    printf("--- named features in the extension string\n");
    { static const char *names[] = { "GL_EXT_paletted_texture", "GL_EXT_shared_texture_palette", "GL_ARB_multitexture", "GL_EXT_texture_env_combine", "GL_ARB_texture_env_combine",
                                     "GL_ARB_texture_env_add", "GL_EXT_blend_color", "GL_EXT_blend_subtract", "GL_EXT_texture_rectangle", "GL_APPLE_client_storage", "GL_EXT_bgra",
                                     "GL_APPLE_packed_pixels", "GL_ARB_texture_non_power_of_two", "GL_EXT_secondary_color", "GL_ARB_point_sprite", "GL_APPLE_texture_range", "GL_EXT_stencil_wrap",
                                     "GL_ARB_texture_border_clamp", "GL_SGIS_generate_mipmap" };
      for (k = 0; k < sizeof names / sizeof names[0]; k++) printf("  %-34s %s\n", names[k], has(ext, names[k]) ? "yes" : "no"); }
    printf("--- functional checks (a feature that is listed may still fail)\n");
    glGetError();
    { ctab_fn ctab = 0; GLenum e; unsigned char pal[256 * 3]; unsigned j;
      for (j = 0; j < 256; j++) { pal[3 * j] = (unsigned char)j; pal[3 * j + 1] = (unsigned char)(255 - j); pal[3 * j + 2] = 0; }
      /* The entry point is not exported by name in OpenGL.framework on Panther: look for glColorTableEXT through the dynamic loader. */
      ctab = (ctab_fn)dlsym(RTLD_DEFAULT, "glColorTableEXT");
      printf("  glColorTableEXT entry point: %s\n", ctab ? "found" : "not found");
      glEnable(GL_SHARED_TEXTURE_PALETTE_EXT); e = glGetError(); printf("  glEnable(GL_SHARED_TEXTURE_PALETTE_EXT): %s\n", err(e)); glDisable(GL_SHARED_TEXTURE_PALETTE_EXT); glGetError();
      if (ctab) { ctab(GL_SHARED_TEXTURE_PALETTE_EXT, GL_RGB8, 256, GL_RGB, GL_UNSIGNED_BYTE, pal); e = glGetError(); printf("  glColorTableEXT(SHARED, RGB8, 256): %s\n", err(e)); } }
    { GLint ok; glEnable(GL_POLYGON_STIPPLE); ok = glGetError() == 0; glDisable(GL_POLYGON_STIPPLE); printf("  GL_POLYGON_STIPPLE enable: %s\n", ok ? "no error" : "error"); glGetError(); }
    { glEnable(GL_ALPHA_TEST); glAlphaFunc(GL_GREATER, 0.0f); printf("  alpha test enable + func: %s\n", err(glGetError())); glDisable(GL_ALPHA_TEST); }
    { glEnable(GL_STENCIL_TEST); glStencilFunc(GL_EQUAL, 1, 0xff); glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE); printf("  stencil test enable + func/op: %s\n", err(glGetError())); glDisable(GL_STENCIL_TEST); }
    { glEnable(GL_SCISSOR_TEST); glScissor(1, 1, 10, 10); printf("  scissor: %s\n", err(glGetError())); glDisable(GL_SCISSOR_TEST); }
    CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); CGLDestroyPixelFormat(pf);
    return 0;
}
