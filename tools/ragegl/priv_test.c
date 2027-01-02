/* tools/ragegl/priv_test.c - the private triangle path against ordinary GL drawing, after each kind of state change made with no GL draw in between.  exit 0 = all identical */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include "rage_priv.h"
static int W = 640, H = 480; static unsigned char *mem, *rb;
typedef struct { float x, y, z, rhw; unsigned int argb, pad; float u, v; } V;
typedef int (*fan_fn)(const V *, int, const float *, const int *);
static const float XF[4] = { 1, 0, 1, 0 }; static int CLIP[4] = { 0, 0, 640, 480 }; static float OFF_X, OFF_Y;
static int fell; static fan_fn fan; static GLuint T1, T2, T3; static unsigned char img[64 * 64 * 4];
static void image(int k, int n) { int x, y; for (y = 0; y < n; y++) for (x = 0; x < n; x++) { unsigned char *p = img + 4 * (y * n + x); int c = ((x / 8) ^ (y / 8)) & 1; p[0] = k == 0 ? 255 : (k == 1 ? 40 : x * 4); p[1] = c ? 220 : 30; p[2] = k == 1 ? 255 : y * 4; p[3] = c ? 255 : 60; } }
static int ONLY = -1; static const rage_priv2 *v2; static float UV = 1.6f;
/* The same fan through version 2: the caller converts to the chip's formats, as an application would ahead of time.  Only for a clip rectangle that is the whole window. */
static int fan2(const V *v, int n)
{
    rage_target t; float m[4], in[4]; rage_pos p[4]; const rage_pos *pp[4]; rage_st st[4]; int i, inside = 1;
    if (!v2->target(&t) || !v2->tex_map(m, in)) return 0;
    for (i = 0; i < n; i++) { p[i].xy = rage_pos_xy(t.ox + v[i].x, t.oy - v[i].y); p[i].z = rage_pos_z(v[i].z); p[i].argb = v[i].argb; p[i].w = v[i].rhw; pp[i] = &p[i];
        st[i].s = v[i].u * m[0] + m[1]; st[i].t = v[i].v * m[2] + m[3]; if (st[i].s < 0.0f || st[i].s > 1.0f || st[i].t < 0.0f || st[i].t > 1.0f) inside = 0; }
    if (inside) for (i = 0; i < n; i++) { st[i].s = st[i].s * in[0] + in[1]; st[i].t = st[i].t * in[2] + in[3]; }
    return v2->fan(pp, st, n);
}
static void quads(int gl, float dz)
{
    int q, i;
    for (q = 0; q < 24; q++) {
        V v[4];
        if (ONLY >= 0 && q != ONLY) continue;
        float x = 20.125f + (q % 6) * 100, y = 20.125f + (q / 6) * 110   /* off the quarter-pixel boundaries: GLEngine's float transform returns 520 as 519.99 */, w = 90, h = 100;
        x += OFF_X; y += OFF_Y; w += 0; 
        for (i = 0; i < 4; i++) { int r = i == 1 || i == 2, t = i >= 2; v[i].x = x + r * w; v[i].y = y + t * h; v[i].z = 0.2f + 0.02f * q + dz; v[i].rhw = 1.0f / (1.0f + 0.3f * t);
            v[i].argb = 0xc0000000u | ((r ? 255u : 90u) << 16) | ((t ? 255u : 90u) << 8) | (q * 10u); v[i].pad = 0; v[i].u = r * UV; v[i].v = t * UV; }
        if (gl) { glBegin(GL_TRIANGLE_FAN); for (i = 0; i < 4; i++) { float wc = 1.0f / v[i].rhw; glColor4ub((v[i].argb >> 16) & 255, (v[i].argb >> 8) & 255, v[i].argb & 255, v[i].argb >> 24); glTexCoord2f(v[i].u, v[i].v); glVertex4f(v[i].x * wc, v[i].y * wc, v[i].z * wc, wc); } glEnd(); }
        else if (!(v2 && CLIP[0] == 0 && CLIP[1] == 0 && CLIP[2] == W && CLIP[3] == H ? fan2(v, 4) : fan(v, 4, XF, CLIP))) { fell++; ONLY = q; quads(1, dz); ONLY = -1; }      /* handed back: the caller draws it with GL, as an application would */
    }
}
/* Against GL (all cases but the window-edge ones): a private pixel is wrong when GL's picture has nothing within 16 levels of it within one pixel.  Exact equality is not
 * expected there: fans reuse vertex slots (at most one colour step). */
static int stray(const unsigned char *p, const unsigned char *gl, int px, int W_, int H_)
{
    int x = px % W_, y = px / W_, dx, dy, k;
    for (dy = -1; dy <= 1; dy++) for (dx = -1; dx <= 1; dx++) {
        const unsigned char *q;
        if (x + dx < 0 || x + dx >= W_ || y + dy < 0 || y + dy >= H_) continue;
        q = gl + 4 * (px + dy * W_ + dx);
        for (k = 0; k < 3; k++) if (abs((int)p[4 * px + k] - (int)q[k]) > 16) break;
        if (k == 3) return 0;
    }
    return 1;
}
static int unclipped(const unsigned char *a, int sx, int sy);
static void base_state(void)
{
    glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, T1); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE); glDisable(GL_BLEND); glDisable(GL_ALPHA_TEST); glDisable(GL_DEPTH_TEST); glDepthMask(GL_TRUE); glDepthFunc(GL_LESS);
    glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1); glDisable(GL_CULL_FACE); glShadeModel(GL_SMOOTH); glBlendFunc(GL_ONE, GL_ZERO);
}
static void change(int c)
{
    switch (c) {
    case 0: break;
    case 1: glBindTexture(GL_TEXTURE_2D, T2); break;
    case 2: image(2, 64); glBindTexture(GL_TEXTURE_2D, T3); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA4, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, img); break;
    case 3: image(1, 64); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, img); break;
    case 4: image(2, 32); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA4, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, img); break;
    case 5: glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); break;
    case 6: glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); break;
    case 7: glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP); break;
    case 8: glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); break;
    case 9: glEnable(GL_ALPHA_TEST); glAlphaFunc(GL_GREATER, 0.5f); break;
    case 10: glEnable(GL_DEPTH_TEST); glDepthFunc(GL_GREATER); break;
    case 11: glEnable(GL_DEPTH_TEST); glDepthFunc(GL_ALWAYS); glDepthMask(GL_FALSE); break;
    case 12: glEnable(GL_SCISSOR_TEST); glScissor(50, 40, 300, 250); break;
    case 13: glColorMask(1, 0, 1, 1); break;
    case 14: glDisable(GL_TEXTURE_2D); break;
    case 15: glShadeModel(GL_FLAT); break;
    }
}
static const char *NAME[] = { "none", "bind another texture", "create+upload new texture", "TexSubImage", "TexImage new size", "filter", "tex env", "wrap", "blend", "alpha test", "depth func", "depth mask", "scissor", "colour mask", "texture off", "flat shading (falls back)", "over left+bottom edges", "over right+top edges" };
static void textures(void)
{
    int k; GLuint *t[2]; t[0] = &T1; t[1] = &T2;
    for (k = 0; k < 2; k++) { glGenTextures(1, t[k]); glBindTexture(GL_TEXTURE_2D, *t[k]); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST); image(k, 64); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA4, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, img); }
    glGenTextures(1, &T3); glBindTexture(GL_TEXTURE_2D, T3); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}
/* The window-edge cases have their own reference: the same fans drawn a whole number of pixels further in, where nothing clips them (unclipped drawing is identical at any
 * position).  Counts here are for one pass; nl adds both.  The chip's scissor clipping is not exact (its interpolators start out of sight): 5165 and 2554 pixels differ by 1-2 levels, and 387 and 1047 by more, of about
 * 200000 drawn.  GL's software clipping is further from the same reference (16797 and 23242 pixels off by over 2 levels).  So: wrong = more than 16 levels off, and the case fails
 * above 1000 such pixels over the two passes, about 0.25% (measured 774 and 58; released 0.16, textures 3 pixels off at the bottom edge, gave 49700 and 13548). */
static int unclipped(const unsigned char *a, int sx, int sy)
{
    unsigned char *r = malloc((size_t)W * H * 4); int x, y, k, bad = 0;
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); OFF_X += sx; OFF_Y += sy; quads(0, 0); OFF_X -= sx; OFF_Y -= sy; glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, r);
    for (y = 0; y < H; y++) for (x = 0; x < W; x++) {
        if (x + sx < 0 || x + sx >= W || y + sy < 0 || y + sy >= H) continue;
        for (k = 0; k < 3; k++) if (abs((int)a[4 * (y * W + x) + k] - (int)r[4 * ((y + sy) * W + x + sx) + k]) > 16) { bad++; break; }
    }
    free(r); return bad;
}
int main(void)
{
    CGDirectDisplayID ids[8]; CGDisplayCount nd = 0, di; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; int found = 0, i, c, poke, fails = 0; unsigned char *a; const char *e;
    setvbuf(stdout, 0, _IONBF, 0);
    mem = calloc((size_t)W * H, 4); rb = malloc((size_t)W * H * 4); a = malloc((size_t)W * H * 4);
    CGGetActiveDisplayList(8, ids, &nd);
    for (di = 0; di < nd && !found; di++) {
        CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADepthSize, (CGLPixelFormatAttribute)16, kCGLPFADisplayMask, (CGLPixelFormatAttribute)CGDisplayIDToOpenGLDisplayMask(ids[di]), (CGLPixelFormatAttribute)0 };
        if (CGLChoosePixelFormat(at, &pf, &npix) || !pf) { pf = 0; continue; }
        if (CGLCreateContext(pf, NULL, &ctx) || !ctx) continue;
        CGLSetOffScreen(ctx, W, H, W * 4, mem); CGLSetCurrentContext(ctx);
        if (strstr((const char *)glGetString(GL_RENDERER), "Rage")) found = 1; else { CGLSetCurrentContext(NULL); CGLDestroyContext(ctx); }
    }
    if (!found) { printf("no Rage context\n"); return 2; }
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, 0, H, 0, -1); glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glDisable(GL_DITHER);
    e = getenv("RAGE_PRIV"); if (!e) { printf("no private path offered\n"); return 2; }
    fan = (fan_fn)(unsigned long)strtoul(e, 0, 10);
    if (getenv("PRIV_UV")) UV = (float)atof(getenv("PRIV_UV"));
    if (getenv("PRIV_V2")) { e = getenv("RAGE_PRIV2"); if (!e) { printf("no version 2 offered\n"); return 2; } v2 = (const rage_priv2 *)(unsigned long)strtoul(e, 0, 10); if (v2->version != RAGE_PRIV2_VERSION) return 2; }
    printf("%-28s %14s %22s\n", "state change", "wrong pixels", "after empty Begin/End");
    for (c = 0; c < 18; c++) {
        int n[2], nb = 0, nf = 0, big, lost, nl = 0;
        for (poke = 0; poke < 2; poke++) {
            int px, bad = 0; big = 0; lost = 0; fell = 0;
            textures(); base_state(); glClearColor(0, 0, 0, 1); glClearDepth(0.5); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            quads(1, 0); if (c == 3 || c == 4) glBindTexture(GL_TEXTURE_2D, T1); glFinish();
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            CLIP[0] = CLIP[1] = 0; CLIP[2] = W; CLIP[3] = H; OFF_X = OFF_Y = 0; change(c < 16 ? c : 0);
            if (c == 12) { CLIP[0] = 50; CLIP[1] = 40; CLIP[2] = 350; CLIP[3] = 290; }
            if (c == 16) { OFF_X = -37; OFF_Y = -31; } if (c == 17) { OFF_X = 61; OFF_Y = 57; }        /* quads crossing the left/bottom and right/top edges */
            if (c == 12) glDisable(GL_SCISSOR_TEST);      /* the private path must keep to clip[] by itself, and the clears must reach the whole target or a spill hides in both pictures */
            if (poke) { glBegin(GL_TRIANGLES); glEnd(); }
            quads(0, 0); glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, a);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); if (c == 12) glEnable(GL_SCISSOR_TEST); quads(1, 0); glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
            for (px = 0; px < W * H; px++) if (memcmp(a + 4 * px, rb + 4 * px, 3)) { int k, m = 0; bad++; for (k = 0; k < 3; k++) { int d = abs((int)a[4*px+k] - (int)rb[4*px+k]); if (d > m) m = d; } if (m > 9) { big++; if (c < 16) lost += stray(a, rb, px, W, H); } }
            if (c >= 16) lost = unclipped(a, c == 16 ? 40 : -64, c == 16 ? 32 : -64);
            if (!poke && c == 17) { FILE *f = fopen("c.rgba", "wb"); fwrite(a, 4, (size_t)W * H, f); fclose(f); f = fopen("d.rgba", "wb"); fwrite(rb, 4, (size_t)W * H, f); fclose(f); }
            if (!poke && c == 16) { FILE *f = fopen("a.rgba", "wb"); fwrite(a, 4, (size_t)W * H, f); fclose(f); f = fopen("b.rgba", "wb"); fwrite(rb, 4, (size_t)W * H, f); fclose(f); }
            n[poke] = bad; nb = big; nl += lost; nf = fell; glDeleteTextures(1, &T1); glDeleteTextures(1, &T2); glDeleteTextures(1, &T3);
        }
        printf("%-28s %14d %22d   (beyond one colour step %d, wrong %d, fans handed back %d)\n", NAME[c], n[0], n[1], nb, nl, nf); fails += c < 16 ? nl != 0 : nl > 1000;
    }
    printf("priv_test: %d of 18 cases differ, glError 0x%x\n", fails, glGetError());
    return fails != 0;
}
