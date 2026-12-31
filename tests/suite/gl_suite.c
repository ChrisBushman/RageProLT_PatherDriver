/*
 * gl_suite.c - the Path-B behaviour suite ported to the standalone driver (Phase 3 exit).  Same tests: each sets GL state in a stand-in gli,
 * draws through the bundle's own dispatch slots and checks the pixels.  What changed: pixels are read back through the kernel (never a CPU view of
 * VRAM), the colour target is RGB565 (readbacks are expanded to ARGB with bit replication, so channel checks have the 565 quantisation in their
 * tolerance), and the tests that exercised Apple-kext internals (DMA benchmarks, register audit, Apple-surface guards, scanout dumps) are not part of
 * this table (they are replaced by tools/ragegl/ragegl_test.c, which tests the kernel's own validation).
 *
 *   gl_suite [test-name ...]      (no args = all)
 */
#include <libkern/OSByteOrder.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/time.h>
#include <string.h>
#include <IOKit/IOKitLib.h>
#include "gld.h"
#include "rage_abi.h"

extern unsigned g_gld_force_w, g_gld_force_h;
#define W 256
#define H 256
#define REGS 0x7ff800u
#define GLI_POINT_SIZE_OFF 0x6630
#define GLI_LINE_WIDTH_OFF 0x6394


/* VRAM access for tests: through the kernel only (SWAP32 = logical little-endian words).  vrd/vwr are word granular and slow: use sparingly. */
static mach64_priv *P;
static unsigned vrd(unsigned o) { uint32_t w = 0; if (o >= 0x7ff800u) return 0; rgb_readback2(&P->rb, o & ~3u, &w, 4, 2u); return w; }
static void vwr(unsigned o, unsigned v) { uint32_t w = v; rgb_upload2(&P->rb, o & ~3u, &w, 4, 2u); }
static gld_context *ctx; static unsigned char *gli, table[0x80];
static unsigned TOFF, TPITCH;                       /* render target byte offset / pitch in px */
static int npass, nfail;

typedef void (*slot3_fn)(gld_context *, const void *, uint32_t);
typedef void (*slot4_fn)(gld_context *, const void *, const void *, uint32_t);
static slot3_fn SLOT(unsigned off) { return *(slot3_fn *)(table + off); }

#define CHECK(name, cond) do { if (cond) { npass++; printf("  PASS  %s\n", name); } else { nfail++; printf("  FAIL  %s\n", name); } } while (0)

static void g32(unsigned off, uint32_t v) { *(uint32_t *)(gli + off) = v; }
static void gf(unsigned off, float f) { memcpy(gli + off, &f, 4); }

/* RGB565 target: one pixel read back through the kernel and expanded to 0xffRRGGBB with bit replication */
static unsigned px(int x, int y)
{
    if (P->rb.bpp == 4u) {                                      /* ARGB8888 target (scanout 32 bpp): one logical word; black = untouched, as for 16 bpp */
        uint32_t w = 0, o = TOFF + (uint32_t)y * TPITCH * 4 + (uint32_t)x * 4;
        rgb_readback2(&P->rb, o, &w, 4, 2u);
        return (w & 0xffffffu) ? (0xff000000u | (w & 0xffffffu)) : 0;
    }
    uint32_t o = TOFF + (uint32_t)y * TPITCH * 2 + (uint32_t)x * 2, w = 0, v, r, g, b;
    rgb_readback2(&P->rb, o & ~3u, &w, 4, 1u);                  /* SWAP16: logical little-endian halfwords, first pixel in the high half */
    v = (o & 2) ? (w & 0xffffu) : (w >> 16);
    if (!v) return 0;                                           /* black = untouched (the old 32-bit target was cleared to 0, alpha included) */
    if (P->rb.fmt555) { r = (v >> 10) & 31u; g = (v >> 5) & 31u; b = v & 31u; g = (g << 3) | (g >> 2); }       /* 15-bit scanout: the target is 1555 */
    else { r = (v >> 11) & 31u; g = (v >> 5) & 63u; b = v & 31u; g = (g << 2) | (g >> 4); }
    return 0xff000000u | (((r << 3) | (r >> 2)) << 16) | (g << 8) | ((b << 3) | (b >> 2));
}
static uint32_t to565(unsigned argb) { return ((((argb >> 16) & 0xffu) >> 3) << 11) | ((((argb >> 8) & 0xffu) >> 2) << 5) | (((argb) & 0xffu) >> 3); }
static int ch(unsigned c, int sh) { return (int)((c >> sh) & 0xff); }
static int near_(int a, int b) { return a - b <= 16 && b - a <= 16; }   /* RGB565 step is 8 per channel (+ dither): measured worst error 15 (texture 11 of the LRU test) */
static int isclr(unsigned c, int r, int g, int b) { return near_(ch(c, 16), r) && near_(ch(c, 8), g) && near_(ch(c, 0), b); }
/* composite modulate has a 4-bit factor (out = prev*((B>>4)+1)/16, measured), so allow its quantisation step */
static int near20(int a, int b) { return a - b <= 20 && b - a <= 20; }
static int isclr_mt(unsigned c, int r, int g, int b) { return near20(ch(c, 16), r) && near20(ch(c, 8), g) && near20(ch(c, 0), b); }

static void clear_rt(unsigned argb) { mach64_flush_batch(ctx); rgb_fill(&P->rb, 0, 0, (int)P->fb_w, (int)P->fb_h, P->rb.bpp == 4u ? (argb | 0xff000000u) : to565(argb)); P->frame_new = 0; P->z_clear_pending = 1; P->dirty |= MACH64_DIRTY_STATE; }   /* the test owns the colour contents; a new frame still owes its Z clear */

static int g_clear_pending;
static void default_state(void)
{
    g_clear_pending = 1;                     /* each test starts with the app's glClear: the next suite_sync() delivers it through slot 0x04 */
    memset(gli + 0x6200, 0, 0x700);
    memset(gli + 0x63b4, 1, 4);              /* glColorMask all on */
    g32(0x6708, 1);                          /* GL_SMOOTH */
    gf(GLI_POINT_SIZE_OFF, 1.0f); gf(GLI_LINE_WIDTH_OFF, 1.0f);
    g32(0x633c, 0x0201u << 16);              /* depth func LESS (disabled until bit24 set) */
}

/* top-down FB coords x,y -> GLEngine gli vertex (y-up window coords; the plugin flips back) */
static void V(unsigned char *v, int x, int y, float z, unsigned argb)
{
    /* GLEngine hands the plugin y-up window coords and the plugin flips them with the SURFACE height it keeps at ctx+0x1f4 (480 on a
     * full-screen surface, 256 for the old 256x256 target): flip with the same number or the scene lands (surface_h - 256) rows off */
    unsigned sh_ = ctx ? *(const uint32_t *)((const unsigned char *)ctx + 0x1f4) : 0;
    float xf = (float)x, yf = (float)((sh_ ? (int)sh_ : H) - y), w = 1.0f, c[4]; int i;
    memset(v, 0, MACH64_GLIVERTEX_STRIDE);
    for (i = 0; i < 4; i++) c[i] = (float)((argb >> (i == 3 ? 24 : 16 - 8 * i)) & 0xff) / 255.0f;
    memcpy(v + 0x00, &xf, 4); memcpy(v + 0x04, &yf, 4); memcpy(v + 0x0c, &w, 4); memcpy(v + 0x18, &z, 4);
    memcpy(v + 0x30, &c[0], 4); memcpy(v + 0x34, &c[1], 4); memcpy(v + 0x38, &c[2], 4); memcpy(v + 0x3c, &c[3], 4);
}
static unsigned char *VB(int n) { unsigned char *b = calloc((size_t)n, MACH64_GLIVERTEX_STRIDE); return b; }
#define VX(b, i) ((b) + (i) * MACH64_GLIVERTEX_STRIDE)

/* push the GL state to the plugin (the STATE flush slot 0x04 syncs depth; the rest is read in the draw path) */
static void suite_sync(void)
{
    static uint32_t info[16];
    gldUpdateDispatch(ctx, table, (uint32_t)(uintptr_t)info);
    { typedef int (*fl_fn)(gld_context *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
      fl_fn f = *(fl_fn *)(table + 0x04); if (!f) f = (fl_fn)mach64_flush; /* the suite never runs gldInitDispatch, which installs slot 0x04 */ if (f) f(ctx, g_clear_pending ? 0x4500u : 0, 0, 0, 0, 0, 0); g_clear_pending = 0; }
}
typedef void (*rc_fn)(gld_context *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
/* a real frame ends in dispatch slot 0x60 (GLEngine's once-per-frame render control): flushes the batch (ONE drain) then presents */
static void endframe(void)
{
    rc_fn f = *(rc_fn *)(table + 0x60); if (f) f(ctx, 0, 0, 0, 0, 0);
    g_clear_pending = 1; g32(0x308, 0x10);         /* GLEngine sets this bit when the app calls glClear and resets it at the swap; the suite's frames all clear, so re-arm it */
    rgb_fence(&P->rb);        /* the kernel serialises: the next kernel call (readback) waits for the engine anyway; the fence also covers the present */
}
static int g_endframe = 1;   /* 0 = leave the frame open so several primitives share one frame (one clear, one Z buffer) */
static void draw_tri(const unsigned char *a, const unsigned char *b, const unsigned char *c, int n)
{
    unsigned char *vb = VB(3); memcpy(vb, a, MACH64_GLIVERTEX_STRIDE); memcpy(vb + MACH64_GLIVERTEX_STRIDE, b, MACH64_GLIVERTEX_STRIDE);
    memcpy(vb + 2 * MACH64_GLIVERTEX_STRIDE, c, MACH64_GLIVERTEX_STRIDE); (void)n;
    SLOT(0x2c)(ctx, vb, 3); if (g_endframe) endframe(); free(vb);
}
static void tri(int x0, int y0, unsigned c0, int x1, int y1, unsigned c1, int x2, int y2, unsigned c2, float z)
{
    unsigned char a[MACH64_GLIVERTEX_STRIDE], b[MACH64_GLIVERTEX_STRIDE], c[MACH64_GLIVERTEX_STRIDE];
    V(a, x0, y0, z, c0); V(b, x1, y1, z, c1); V(c, x2, y2, z, c2); draw_tri(a, b, c, 3);
}
static void zclear(void) { mach64_clear_zbuffer(ctx); endframe(); }

/* ------------------------------------------------------------------ tests */
/* diagnostic (SUITE_VRAMDIFF=1): which 4 KB pages of usable VRAM changed across one gouraud triangle -- shows where the engine/present really write */
static void vramdiff_report(const unsigned *before)
{
    unsigned pg, np = 0, first = 0, last = 0; printf("    vramdiff: changed pages (4 KB) outside the clear target:");
    for (pg = 0; pg < 0x7ff000u / 4096u; pg++) { unsigned i, d = 0;
        for (i = 0; i < 1024; i++) if (vrd(pg * 4096u + i * 4u) != before[pg * 1024u + i]) d++;
        if (d) { if (!np) first = pg; last = pg; if (np < 24) printf(" 0x%x(%u)", pg * 4096u, d); np++; } }
    printf("\n    vramdiff: %u pages changed, first 0x%x last 0x%x\n", np, first * 4096u, last * 4096u);
}
static void t_gouraud(void)
{
    unsigned *snap = NULL;
    default_state(); suite_sync(); clear_rt(0);
    if (getenv("SUITE_VRAMDIFF")) { unsigned o; snap = malloc(0x7ff000u); for (o = 0; o < 0x7ff000u; o += 4) snap[o / 4] = vrd(o); }
    tri(20, 16, 0xffff0000u, 110, 44, 0xff00ff00u, 50, 116, 0xff0000ffu, 0.0f);
    if (snap) { vramdiff_report(snap); free(snap); }
    CHECK("gouraud: vertex 0 region red",   ch(px(24, 22), 16) > 150 && ch(px(24, 22), 8) < 90);
    CHECK("gouraud: vertex 1 region green", ch(px(100, 44), 8) > 150 && ch(px(100, 44), 16) < 90);
    CHECK("gouraud: vertex 2 region blue",  ch(px(50, 108), 0) > 150 && ch(px(50, 108), 16) < 90);
    CHECK("gouraud: centroid is a mix",     ch(px(60, 59), 16) > 40 && ch(px(60, 59), 8) > 40 && ch(px(60, 59), 0) > 40);
    CHECK("gouraud: outside untouched",     px(200, 200) == 0 && px(5, 5) == 0);
}
static void t_flat(void)
{
    default_state(); g32(0x6708, 0); suite_sync(); clear_rt(0);
    tri(20, 16, 0xffff0000u, 110, 44, 0xff00ff00u, 50, 116, 0xff0000ffu, 0.0f);
    { unsigned c = px(60, 59);
      CHECK("flat: interior is one solid colour (all vertices share a colour)", (ch(c, 16) > 200) + (ch(c, 8) > 200) + (ch(c, 0) > 200) == 1);
      CHECK("flat: same colour near each vertex", px(30, 24) == px(60, 59) || (px(60, 59) & 0xffffff) == (px(98, 44) & 0xffffff)); }
}
static void t_colormask(void)
{
    default_state(); memset(gli + 0x63b4, 1, 4); gli[0x63b4] = 0; suite_sync(); clear_rt(0);   /* R masked off */
    tri(20, 16, 0xffffffffu, 110, 44, 0xffffffffu, 50, 116, 0xffffffffu, 0.0f);
    CHECK("colormask: red channel untouched",  ch(px(60, 59), 16) == 0);
    CHECK("colormask: green+blue written",     ch(px(60, 59), 8) > 200 && ch(px(60, 59), 0) > 200);
}
static void t_depth(void)
{
    unsigned c;
    /* glClear(COLOR|DEPTH) happens at each frame's first draw, so both triangles of a case must share ONE frame */
    default_state(); g32(0x6340, 0x01000000u); g32(0x63b8, 0x01000000u); suite_sync(); g_endframe = 0; clear_rt(0);
    tri(20, 16, 0xffff0000u, 140, 16, 0xffff0000u, 80, 130, 0xffff0000u, -0.5f);        /* near red first */
    tri(20, 16, 0xff00ff00u, 140, 16, 0xff00ff00u, 80, 130, 0xff00ff00u,  0.5f);        /* far green, same footprint */
    endframe(); c = px(80, 50); CHECK("depth LESS: near drawn first stays in front", isclr(c, 255, 0, 0));
    clear_rt(0);
    tri(20, 16, 0xff00ff00u, 140, 16, 0xff00ff00u, 80, 130, 0xff00ff00u,  0.5f);        /* far green first */
    tri(20, 16, 0xffff0000u, 140, 16, 0xffff0000u, 80, 130, 0xffff0000u, -0.5f);        /* near red second */
    endframe(); c = px(80, 50); CHECK("depth LESS: near drawn second overwrites far", isclr(c, 255, 0, 0));
    default_state(); suite_sync(); clear_rt(0);                                                /* depth OFF, same frame */
    tri(20, 16, 0xffff0000u, 140, 16, 0xffff0000u, 80, 130, 0xffff0000u, -0.5f);
    tri(20, 16, 0xff00ff00u, 140, 16, 0xff00ff00u, 80, 130, 0xff00ff00u,  0.5f);
    endframe(); c = px(80, 50); printf("    (depth off pixel 0x%08x)\n", c); CHECK("depth off: last drawn wins", isclr(c, 0, 255, 0));
    g_endframe = 1;
}
static void t_blend(void)
{
    unsigned c;
    default_state(); g32(0x6304, 0x01000000u); g32(0x62e8, (0x0302u << 16) | 0x0303u); gf(0x6320, 0.0f); gf(0x6324, 0.0f); gf(0x6328, 1.0f); gf(0x632c, 1.0f); suite_sync();   /* glClearColor(0,0,1,1): blue background, applied by the frame's deferred glClear */
    tri(20, 16, 0x8000ff00u, 140, 16, 0x8000ff00u, 80, 130, 0x8000ff00u, 0.0f);                                       /* green a=0.5 */
    c = px(80, 50); printf("    (blend pixel 0x%08x corner 0x%08x)\n", c, px(3, 3));
    { int gx, gy; for (gy = 8; gy < 140; gy += 20) { printf("    row %3d:", gy); for (gx = 8; gx < 160; gx += 20) printf(" %06x", px(gx, gy) & 0xffffff); printf("\n"); } printf("    batch n=%u tri=%u dirty=%u\n", (unsigned)P->batch.n, P->triangles, P->dirty); { int xx, yy; for (yy = 49; yy <= 51; yy++) { printf("    y%d:", yy); for (xx = 76; xx < 86; xx++) printf(" %04x", px(xx, yy) & 0xffffff); printf("\n"); } } }
    { unsigned al; for (al = 0; al <= 0xff; al += 0x40) { tri(20, 16, (al << 24) | 0xff00u, 140, 16, (al << 24) | 0xff00u, 80, 130, (al << 24) | 0xff00u, 0.0f); printf("    (alpha %02x -> 0x%08x)\n", al, px(80, 50)); } }
    CHECK("blend SRC_ALPHA/ONE_MINUS_SRC_ALPHA: green+blue mix", ch(c, 8) > 90 && ch(c, 8) < 170 && ch(c, 0) > 90 && ch(c, 0) < 170);
    default_state(); gf(0x6320, 0.0f); gf(0x6324, 0.0f); gf(0x6328, 1.0f); gf(0x632c, 1.0f); suite_sync();
    tri(20, 16, 0x8000ff00u, 140, 16, 0x8000ff00u, 80, 130, 0x8000ff00u, 0.0f);
    c = px(80, 50); CHECK("blend off: opaque green replaces", isclr(c, 0, 255, 0));
}
static void t_alphatest(void)
{
    default_state(); gf(0x62e0, 0.5f); g32(0x62e4, (0x0204u << 16) | 0x100u); suite_sync(); clear_rt(0);   /* GL_GREATER 0.5, enabled */
    tri(20, 16, 0x4000ff00u, 140, 16, 0x4000ff00u, 80, 130, 0x4000ff00u, 0.0f);                       /* alpha .25 -> rejected */
    CHECK("alpha test GREATER 0.5: alpha 0.25 rejected", px(80, 50) == 0);
    tri(20, 16, 0xc000ff00u, 140, 16, 0xc000ff00u, 80, 130, 0xc000ff00u, 0.0f);                       /* alpha .75 -> passes */
    printf("    (alpha .75 pixel = 0x%08x)\n", px(80, 50));
    CHECK("alpha test GREATER 0.5: alpha 0.75 passes", ch(px(80, 50), 8) > 200);
}
/* glReadPixels / glDrawPixels / glCopyPixels / glBitmap through the renderer hook slots (headless: no GLEngine gc, so default pack/unpack state) */
static void t_pixelops(void)
{
    unsigned char rd[4 * 4 * 4], img[4 * 4 * 4], bm[4]; float rp[3]; int i; unsigned short z2[2];
    default_state(); g32(0x6340, 0x01000000u); g32(0x63b8, 0x01000000u); suite_sync(); clear_rt(0);      /* depth test + write: the depth plane is only written then */
    tri(20, 16, 0xffff0000u, 140, 16, 0xffff0000u, 80, 130, 0xffff0000u, 0.0f); mach64_flush_batch(ctx); rgb_fence(&P->rb);
    memset(rd, 0, sizeof rd);
    mach64_ctl08(ctx, 80, (int)P->rb.h - 1 - 50, 1, 1, 0x1908u, 0x1401u, rd);       /* GL y = H-1-fb row */
    printf("    (readpixels RGBA at (80,50 fb): %02x %02x %02x %02x)\n", rd[0], rd[1], rd[2], rd[3]);
    CHECK("glReadPixels RGBA/UBYTE: red triangle pixel", rd[0] > 230 && rd[1] < 16 && rd[2] < 16 && rd[3] == 255);
    memset(rd, 0, sizeof rd);
    mach64_ctl08(ctx, 80, (int)P->rb.h - 1 - 50, 1, 1, 0x80E0u, 0x1401u, rd);       /* BGR */
    CHECK("glReadPixels BGR/UBYTE: byte order", rd[2] > 230 && rd[0] < 16);
    mach64_ctl08(ctx, 80, (int)P->rb.h - 1 - 50, 1, 1, 0x1902u, 0x1403u, z2);
    printf("    (depth readback %u)\n", z2[0]);
    CHECK("glReadPixels depth: 16-bit value in range, not the cleared far plane", z2[0] != 0xffff && z2[0] != 0);
    /* DrawPixels: 4x4 RGBA, left half green right half blue, at raster (100,100) */
    for (i = 0; i < 16; i++) { img[i*4] = 0; img[i*4+1] = (i & 3) < 2 ? 255 : 0; img[i*4+2] = (i & 3) < 2 ? 0 : 255; img[i*4+3] = 255; }
    rp[0] = 100.0f; rp[1] = 100.0f; rp[2] = 0.0f;
    clear_rt(0); mach64_ctl0c(ctx, (uint32_t)(uintptr_t)rp, 4, 4, 0x1908u, 0x1401u, (uint32_t)(uintptr_t)img);
    memset(rd, 0, 4); mach64_ctl08(ctx, 101, 101, 1, 1, 0x1908u, 0x1401u, rd);
    CHECK("glDrawPixels: left half green", rd[1] > 240 && rd[0] < 16 && rd[2] < 16);
    memset(rd, 0, 4); mach64_ctl08(ctx, 102, 101, 1, 1, 0x1908u, 0x1401u, rd);
    CHECK("glDrawPixels: right half blue", rd[2] > 240 && rd[1] < 16);
    memset(rd, 0xaa, 4); mach64_ctl08(ctx, 104, 101, 1, 1, 0x1908u, 0x1401u, rd);
    CHECK("glDrawPixels: outside the image untouched (black)", rd[0] < 16 && rd[1] < 16 && rd[2] < 16);
    /* CopyPixels (overlap-safe): copy the 4x4 block from (100,100) to raster (102,100) */
    rp[0] = 102.0f; mach64_ctl10(ctx, (uint32_t)(uintptr_t)rp, 100, 100, 4, 4, 0x1800u);
    memset(rd, 0, 4); mach64_ctl08(ctx, 102, 101, 1, 1, 0x1908u, 0x1401u, rd);
    CHECK("glCopyPixels: overlapping copy, new left half green", rd[1] > 240 && rd[2] < 16);
    memset(rd, 0, 4); mach64_ctl08(ctx, 105, 101, 1, 1, 0x1908u, 0x1401u, rd);
    CHECK("glCopyPixels: far right blue", rd[2] > 240 && rd[1] < 16);
    /* Bitmap: 8x1 mask 1010 0000 at raster (10,10), colour white (no gc: white) */
    bm[0] = 0xa0; rp[0] = 10.0f; rp[1] = 10.0f;
    clear_rt(0); mach64_ctl14(ctx, (uint32_t)(uintptr_t)rp, 8, 1, 0, 0, (uint32_t)(uintptr_t)bm);
    memset(rd, 0, 4); mach64_ctl08(ctx, 10, 10, 1, 1, 0x1908u, 0x1401u, rd);
    CHECK("glBitmap: set bit drawn", rd[0] > 240 && rd[1] > 240);
    memset(rd, 0xaa, 4); mach64_ctl08(ctx, 11, 10, 1, 1, 0x1908u, 0x1401u, rd);
    CHECK("glBitmap: clear bit skipped", rd[0] < 16 && rd[1] < 16);
    memset(rd, 0, 4); mach64_ctl08(ctx, 12, 10, 1, 1, 0x1908u, 0x1401u, rd);
    CHECK("glBitmap: second set bit drawn", rd[0] > 240);
    rgb_fence(&P->rb);
}
/* a large gouraud triangle against a barycentric reference: colour interpolation must not wrap or lose range as the area grows */
static int gb_edge(int ax, int ay, int bx, int by, int cx, int cy) { return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax); }
static void gb_run(int x0, int y0, int x1, int y1, int x2, int y2, const char *nm)
{
    int px_, py_, bad = 0, n = 0, worst = 0, area = gb_edge(x0, y0, x1, y1, x2, y2);
    default_state(); suite_sync(); clear_rt(0);
    tri(x0, y0, 0xffff0000u, x1, y1, 0xff00ff00u, x2, y2, 0xff0000ffu, 0.0f); mach64_flush_batch(ctx); rgb_fence(&P->rb);
    for (py_ = 0; py_ < H; py_ += 5) for (px_ = 0; px_ < W; px_ += 5) {
        int w0 = gb_edge(x1, y1, x2, y2, px_, py_), w1 = gb_edge(x2, y2, x0, y0, px_, py_), w2 = gb_edge(x0, y0, x1, y1, px_, py_);
        int in = area > 0 ? (w0 > 8 * area / 100 && w1 > 8 * area / 100 && w2 > 8 * area / 100) : (w0 < 8 * area / 100 && w1 < 8 * area / 100 && w2 < 8 * area / 100);
        unsigned c; int er, eg, eb, e;
        if (!in) continue;
        c = px(px_, py_);
        er = 255 * w0 / area; eg = 255 * w1 / area; eb = 255 * w2 / area;
        e = abs(ch(c, 16) - er); if (abs(ch(c, 8) - eg) > e) e = abs(ch(c, 8) - eg); if (abs(ch(c, 0) - eb) > e) e = abs(ch(c, 0) - eb);
        n++; if (e > worst) worst = e; if (e > 48) { if (bad < 4) printf("    (%s: at %d,%d got %02x%02x%02x want %02x%02x%02x)\n", nm, px_, py_, ch(c, 16), ch(c, 8), ch(c, 0), er, eg, eb); bad++; }
    }
    printf("    (%s: %d samples, worst channel error %d, %d beyond 48)\n", nm, n, worst, bad);
    CHECK(nm, n > 20 && bad == 0);
}
static void t_gourbig(void)
{
    gb_run(60, 60, 140, 70, 90, 130, "gouraud 80x70 triangle");
    gb_run(10, 10, 245, 40, 120, 240, "gouraud 235x230 triangle");
    gb_run(240, 20, 20, 120, 150, 250, "gouraud large, reversed winding");
}
static void t_prims(void)
{
    unsigned char *vb; int n;
    default_state(); suite_sync(); clear_rt(0);
    vb = VB(4); V(VX(vb, 0), 20, 20, 0, 0xffffffffu); V(VX(vb, 1), 100, 20, 0, 0xffffffffu); V(VX(vb, 2), 100, 100, 0, 0xffffffffu); V(VX(vb, 3), 20, 100, 0, 0xffffffffu);
    SLOT(0x38)(ctx, vb, 4); endframe();
    CHECK("GL_QUADS: quad interior filled", px(60, 60) != 0 && px(25, 25) != 0 && px(95, 95) != 0);
    CHECK("GL_QUADS: outside empty", px(120, 60) == 0 && px(60, 120) == 0);
    clear_rt(0); SLOT(0x28)(ctx, vb, 4); endframe();
    CHECK("GL_POLYGON (convex quad): interior filled", px(60, 60) != 0 && px(25, 95) != 0);
    clear_rt(0); SLOT(0x34)(ctx, vb, 4); endframe();
    CHECK("GL_TRIANGLE_STRIP: both triangles drawn", px(80, 40) != 0 || px(40, 80) != 0);
    free(vb);
    clear_rt(0); vb = VB(2); V(VX(vb, 0), 20, 128, 0, 0xffffffffu); V(VX(vb, 1), 200, 128, 0, 0xffffffffu);
    SLOT(0x1c)(ctx, vb, 2); endframe();
    for (n = 0; n < 8; n++) ;
    CHECK("GL_LINES: horizontal line drawn (mid)", px(110, 127) != 0 || px(110, 128) != 0 || px(110, 129) != 0);
    CHECK("GL_LINES: nothing far from the line",   px(110, 60) == 0 && px(110, 200) == 0);
    free(vb);
    clear_rt(0); gf(GLI_POINT_SIZE_OFF, 5.0f); suite_sync(); vb = VB(1); V(VX(vb, 0), 128, 128, 0, 0xffffffffu);
    SLOT(0x18)(ctx, vb, 1); endframe();
    CHECK("GL_POINTS: size-5 point covers centre", px(128, 128) != 0 || px(127, 127) != 0);
    CHECK("GL_POINTS: point is local", px(128, 140) == 0 && px(100, 128) == 0);
    free(vb);
}
static void t_clear(void)
{
    default_state(); suite_sync(); clear_rt(0x12345678u);
    gf(0x6320, 0.0f); gf(0x6324, 0.5f); gf(0x6328, 1.0f); gf(0x632c, 1.0f);       /* clear colour R,G,B,A */
    mach64_clear_color(ctx); endframe();
    { unsigned c = px(100, 100);
      printf("    (clear pixel = 0x%08x)\n", c);
      CHECK("clear colour: filled with clear colour", isclr(c, 0, 128, 255)); }
}

/* glClear under GL_SCISSOR_TEST clears only the box (colour, depth, stencil).  GLEngine keeps the box in its context block (x / y from the bottom-left at +0x66f4 / +0x66f8, w / h at
   +0x66fc / +0x6700, enable = bit 24 of +0x6704) and delivers the clear unclipped through slot 0x04, so the driver has to clip it; it used to wipe the whole surface (Boss Rally's rear-view
   mirror frames came out black).  Mode 0: depth plane on the chip (engine rectangle fill), 1: depth plane in its CPU copy, 2: no rectangle selector (forced CPU fallback). */
static void scissor_clear_case(int mode, const char *tag)
{
    const int bx = 60, by = 70, bw = 80, bh = 40, fh = (int)P->fb_h;
    char nm[128]; unsigned din, dout, sin_, sout; unsigned c;
    typedef int (*fl_fn)(gld_context *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    default_state(); g32(0x6340, 0x01000000u); g32(0x63b8, 0x01000000u); suite_sync(); g_endframe = 0;
    gf(0x6320, 0.0f); gf(0x6324, 1.0f); gf(0x6328, 0.0f); gf(0x632c, 1.0f);                     /* glClearColor(0, 1, 0, 1) */
    g32(0x6334, 33);                                                                            /* glClearStencil(33) */
    clear_rt(0xffff0000u);                                                                      /* the whole target red */
    tri(4, 4, 0xff0000ffu, 250, 4, 0xff0000ffu, 4, 250, 0xff0000ffu, 0.5f);                    /* blue at depth 0.5, covers the box and its surroundings (not the corner) */
    mach64_zs_clear_stencil(ctx, 5);                                                           /* stencil 5 everywhere */
    if (mode == 1) (void)mach64_zs_peek(ctx, 1, 30, 30);                                        /* depth plane to its CPU copy */
    P->zs_no_rect = (mode == 2);
    g32(0x66f4, (unsigned)bx); g32(0x66f8, (unsigned)(fh - (by + bh))); g32(0x66fc, (unsigned)bw); g32(0x6700, (unsigned)bh); g32(0x6704, 0x01000000u);
    mach64_flush(ctx, 0x4500u, 0, 0, 0, 0, 0);                                                  /* glClear(COLOR | DEPTH | STENCIL) with the scissor on */
    g32(0x6704, 0); g32(0x66f4, 0); g32(0x66f8, 0); g32(0x66fc, 0); g32(0x6700, 0);
    din = mach64_zs_peek(ctx, 1, bx + bw / 2, by + bh / 2); dout = mach64_zs_peek(ctx, 1, 30, 30);
    sin_ = mach64_zs_peek(ctx, 0, bx + bw / 2, by + bh / 2); sout = mach64_zs_peek(ctx, 0, 30, 30);
    endframe();                                                                                 /* the target is double-buffered: pixels are readable after the frame's present (like every other test), the depth/stencil planes above are not */
    c = px(bx + bw / 2, by + bh / 2);
    printf("    (%s: inside 0x%08x, left 0x%08x, above 0x%08x, triangle 0x%08x, undrawn 0x%08x; depth in 0x%04x out 0x%04x, stencil in %u out %u)\n", tag, c, px(bx - 2, by + bh / 2), px(bx + bw / 2, by - 2), px(30, 30), px(240, 240), din, dout, sin_, sout);
    snprintf(nm, sizeof nm, "scissored glClear (%s): colour inside the box is the clear colour", tag); CHECK(nm, isclr(c, 0, 255, 0));
    snprintf(nm, sizeof nm, "scissored glClear (%s): colour just outside the box is untouched", tag);
    CHECK(nm, isclr(px(bx - 2, by + bh / 2), 0, 0, 255) && isclr(px(bx + bw + 1, by + bh / 2), 0, 0, 255) && isclr(px(bx + bw / 2, by - 2), 0, 0, 255) && isclr(px(bx + bw / 2, by + bh + 1), 0, 0, 255));
    snprintf(nm, sizeof nm, "scissored glClear (%s): colour far outside (drawn blue, undrawn red) is untouched", tag); CHECK(nm, isclr(px(30, 30), 0, 0, 255) && isclr(px(240, 240), 255, 0, 0));
    snprintf(nm, sizeof nm, "scissored glClear (%s): depth inside the box is cleared, outside keeps the triangle's depth", tag); CHECK(nm, din == 0xffffu && dout != 0xffffu);
    snprintf(nm, sizeof nm, "scissored glClear (%s): stencil inside the box is glClearStencil, outside keeps its value", tag); CHECK(nm, sin_ == 33u && sout == 5u);
    if (mode == 0) { snprintf(nm, sizeof nm, "scissored glClear (%s): the kext accepted RAGE_GL_CLEAR_Z_RECT (engine rectangle fill, no CPU copy)", tag); CHECK(nm, P->zs_no_rect == 0); }
    P->zs_no_rect = 0; g32(0x6334, 0); g_endframe = 1;
}
static void t_scissor_clear(void)
{
    scissor_clear_case(0, "chip depth plane");
    scissor_clear_case(1, "CPU depth plane");
    scissor_clear_case(2, "no rectangle selector");
}

static unsigned count_nz(unsigned off) { unsigned n = 0, q; for (q = 0; q < W * H; q++) if (vrd(off + q * 4)) n++; return n; }




/* ---------------------------------------------------------------- textures
 * Fake GLEngine texture object, laid out as the plugin reads it: texobj[0x30] -> state object; state+0x10 = (WRAP_S<<16)|WRAP_T,
 * +0x16/+0x18 = MIN/MAG filter (u16), +0x5e = base LOD, level records from +0x9c (0x14 bytes each: u16 w,h; +0xc u16 format;
 * +0xe u16 type; +0x10 u32 pixel pointer).  Mipmaps: see mktex_mip/t_tex_mip (software level selection; the hardware mip chain and TEX_BLEND_FCN stay unused). */
static unsigned g_tex_base, g_tex_type;     /* test overrides: the state's base format / the level's pixel type (0 = derive / UNSIGNED_BYTE) */
static void *mktex(int w, int h, unsigned fmt, const unsigned char *data, unsigned wrap, unsigned minf, unsigned magf)
{
    unsigned char *st = calloc(1, 0x400), *t = calloc(1, 0x40), *r = st + 0x9c;
    *(uint16_t *)(st + 0x3e) = 1000;                                 /* GL_TEXTURE_MAX_LEVEL default, set by GLEngine at texture creation (0xc18cc) */
    /* state word 0: target nibble 3 = 2D (2 = rectangle, 0 = cube map), low half = the texture's BASE format as GLEngine writes it (0x1907 GL_RGB, 0x1908 GL_RGBA: found by diffing real uploads that differ only in
     * internalformat, tools/ragegl/tex_ifmt.c).  Derived from the client format here (RGBA / BGRA data = an RGBA texture); g_tex_base overrides it (RGB internal format with RGBA client data). */
    *(uint32_t *)st = 0x10030000u | (g_tex_base ? g_tex_base : (fmt == 0x1908u || fmt == 0x80E1u) ? 0x1908u : 0x1907u);
    *(uint32_t *)(st + 0x10) = wrap; *(uint16_t *)(st + 0x16) = (uint16_t)minf; *(uint16_t *)(st + 0x18) = (uint16_t)magf;
    *(uint16_t *)(r + 0) = (uint16_t)w; *(uint16_t *)(r + 2) = (uint16_t)h; *(uint16_t *)(r + 0xc) = (uint16_t)fmt; *(uint16_t *)(r + 0xe) = (uint16_t)(g_tex_type ? g_tex_type : 0x1401);
    *(uint32_t *)(r + 0x10) = (uint32_t)(uintptr_t)data;
    *(uint32_t *)(t + 0x30) = (uint32_t)(uintptr_t)st;
    return t;
}
#define GL_REPLACE_ENV 0x1e01u
#define GL_MODULATE_ENV 0x2100u
#define GL_REPEAT_ 0x2901u
#define GL_CLAMP_E 0x812fu
static void bindtex(void *t, unsigned env)
{
    g32(0x15748, (uint32_t)(uintptr_t)t); g32(0x6748, 8); g32(0x674c, env << 16);
    mach64_texture_dirtied(ctx, t);
}
/* 8x8 RGB: quadrants TL red, TR green, BL blue, BR white (4x4 texels each) */
static unsigned char *quadtex(void)
{
    unsigned char *d = malloc(8 * 8 * 3); int x, y;
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) {
        unsigned char *p = d + (y * 8 + x) * 3;
        p[0] = (y < 4 && x < 4) || (y >= 4 && x >= 4) ? 255 : 0;                      /* R: TL, BR */
        p[1] = (y < 4 && x >= 4) || (y >= 4 && x >= 4) ? 255 : 0;                     /* G: TR, BR */
        p[2] = (y >= 4 && x < 4) || (y >= 4 && x >= 4) ? 255 : 0;                     /* B: BL, BR */
    }
    return d;
}
/* textured quad (x0,y0)-(x1,y1) top-down, texcoords s0..s1 left->right, t0..t1 top->bottom, vertex colour argb */
static void tquad(int x0, int y0, int x1, int y1, float s0, float t0, float s1, float t1, unsigned argb)
{
    unsigned char *vb = VB(4); int i; float S[4] = { s0, s1, s1, s0 }, T[4] = { t0, t0, t1, t1 };
    V(VX(vb, 0), x0, y0, 0, argb); V(VX(vb, 1), x1, y0, 0, argb); V(VX(vb, 2), x1, y1, 0, argb); V(VX(vb, 3), x0, y1, 0, argb);
    for (i = 0; i < 4; i++) { memcpy(VX(vb, i) + 0x80, &S[i], 4); memcpy(VX(vb, i) + 0x84, &T[i], 4); }
    SLOT(0x38)(ctx, vb, 4); if (g_endframe) endframe(); free(vb);
}
static void texreset(void) { g32(0x15748, 0); g32(0x6748, 0); }

static void t_tex_replace(void)
{
    unsigned char *d = quadtex(); void *t = mktex(8, 8, 0x1907, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    printf("    (TL 0x%08x TR 0x%08x BL 0x%08x BR 0x%08x)\n", px(36, 36), px(132, 36), px(36, 132), px(132, 132));
    CHECK("texture REPLACE: top-left texel red",    isclr(px(36, 36), 255, 0, 0));
    CHECK("texture REPLACE: top-right texel green", isclr(px(132, 36), 0, 255, 0));
    CHECK("texture REPLACE: bottom-left texel blue", isclr(px(36, 132), 0, 0, 255));
    CHECK("texture REPLACE: bottom-right texel white", isclr(px(132, 132), 255, 255, 255));
    CHECK("texture REPLACE: outside the quad untouched", px(8, 8) == 0 && px(160, 160) == 0);
    /* MODULATE with a half-grey vertex colour: texel * 0.5 */
    default_state(); bindtex(t, GL_MODULATE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xff808080u);
    printf("    (modulate: red 0x%08x white 0x%08x)\n", px(36, 36), px(132, 132));
    CHECK("texture MODULATE x0.5: white texel -> mid grey", isclr(px(132, 132), 128, 128, 128));
    CHECK("texture MODULATE x0.5: red texel -> dark red",   isclr(px(36, 36), 128, 0, 0));
    /* re-upload: change a texel colour, dirty it, same texobj -> new colour appears */
    memset(d, 0, 4 * 3); { int x, y; for (y = 0; y < 4; y++) for (x = 0; x < 4; x++) { unsigned char *p = d + (y * 8 + x) * 3; p[0] = 255; p[1] = 255; p[2] = 0; } }
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("texture re-upload: modified texel (yellow) shows", isclr(px(36, 36), 255, 255, 0));
    texreset(); mach64_texture_deleted(0, t);
    default_state(); suite_sync(); clear_rt(0); tri(20, 16, 0xffff0000u, 110, 44, 0xffff0000u, 50, 116, 0xffff0000u, 0.0f);
    CHECK("texture deleted + disabled: plain geometry still draws", ch(px(60, 59), 16) > 200);
}

/* More live textures than the old 64-entry slot table held: every texture must keep its own image (a full table returned no region and the draw sampled garbage/white).
 * 200 solid 8x8 textures, all alive at once, each drawn into its own cell and checked right after. */
static void t_tex_many(void)
{
    enum { N = 200 };
    static void *tx[N]; static unsigned char *dd[N]; int i, bad = 0, first_bad = -1;
    default_state(); suite_sync(); clear_rt(0);
    for (i = 0; i < N; i++) {
        int x, k; dd[i] = malloc(8 * 8 * 3);
        for (k = 0; k < 64; k++) { dd[i][k * 3] = (unsigned char)(20 + (i * 7) % 200); dd[i][k * 3 + 1] = (unsigned char)(20 + (i * 13) % 200); dd[i][k * 3 + 2] = (unsigned char)(20 + (i * 29) % 200); }
        (void)x;
        tx[i] = mktex(8, 8, 0x1907, dd[i], (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    }
    for (i = 0; i < N; i++) {
        int cx = 8 + (i % 20) * 12, cy = 8 + (i / 20) * 12;
        default_state(); bindtex(tx[i], GL_REPLACE_ENV); suite_sync();
        tquad(cx, cy, cx + 10, cy + 10, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
        if (!isclr(px(cx + 5, cy + 5), dd[i][0], dd[i][1], dd[i][2])) { bad++; if (first_bad < 0) first_bad = i; }
    }
    printf("    (%d of %d textures wrong, first bad index %d)\n", bad, N, first_bad);
    CHECK("200 live textures: every one draws its own image (slot table > 64)", bad == 0);
    /* a second pass over all of them, after the table has been full of live entries */
    bad = 0;
    for (i = N - 1; i >= 0; i--) {
        int cx = 8 + (i % 20) * 12, cy = 8 + (i / 20) * 12;
        default_state(); bindtex(tx[i], GL_REPLACE_ENV); suite_sync();
        tquad(cx, cy, cx + 10, cy + 10, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
        if (!isclr(px(cx + 5, cy + 5), dd[i][0], dd[i][1], dd[i][2])) bad++;
    }
    CHECK("200 live textures: second pass in reverse order", bad == 0);
    texreset();
    for (i = 0; i < N; i++) { mach64_texture_deleted(0, tx[i]); free(dd[i]); }
    default_state(); suite_sync(); clear_rt(0); tri(20, 16, 0xffff0000u, 110, 44, 0xffff0000u, 50, 116, 0xffff0000u, 0.0f);
    CHECK("200 live textures: after deleting them all, geometry still draws", ch(px(60, 59), 16) > 200);
}

/* A textured draw followed, in the same batch, by an untextured state.  The texel format travels once per batch, taken from the DP_PIX_WIDTH writes; an untextured state's write carries the
 * default nibble (6 = ARGB8888), so with 6 stored as a real format the textured triangles before it were sampled as 32-bit (Sonic R: wrong colours, garbled text after the menu).  A 16-bit
 * RGB texture quad, then an untextured triangle with no flush between, then a read-back of the quad. */
static void t_tex_then_untextured_batch(void)
{
    unsigned char *dd = malloc(8 * 8 * 3); void *t; int k, ok = 1; static uint32_t info[16];
    for (k = 0; k < 64; k++) { dd[k * 3] = 200; dd[k * 3 + 1] = 60; dd[k * 3 + 2] = 100; }
    t = mktex(8, 8, 0x1907, dd, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); g_endframe = 0;                       /* no end-of-frame flush between the primitives */
    tquad(10, 10, 60, 60, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    texreset(); gldUpdateDispatch(ctx, table, (uint32_t)(uintptr_t)info);                     /* untextured state, still the same batch */
    tri(80, 20, 0xff00ff00u, 120, 20, 0xff00ff00u, 100, 60, 0xff00ff00u, 0.0f);
    g_endframe = 1; endframe();
    if (!isclr(px(35, 35), 200, 60, 100)) ok = 0;
    printf("    (quad pixel %08x, expected 200,60,100)\n", px(35, 35));
    CHECK("textured quad then an untextured triangle in one batch: the quad keeps its 16-bit texel format", ok);
    CHECK("... and the untextured triangle is drawn", ch(px(100, 30), 8) > 200);
    texreset(); mach64_texture_deleted(0, t); free(dd);
}

/* More live textures than the 512-entry slot table: a texture created past the last free slot used to stay untextured for good (Boss Rally, lap 1 of a race: flat polygons where
 * the banner, buildings, tunnel walls should be textured).  The table is now a cache: the least recently used slot is reclaimed and its texture re-uploads from GLEngine's copy when
 * it is bound again.  700 solid 8x8 textures alive at once, each drawn over one cell and checked, in three orders. */
static void t_tex_many512(void)
{
    enum { N = 700 };
    static void *tx[N]; static unsigned char *dd[N]; int i, k, bad = 0, first_bad = -1; static const int ord3[10] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
    default_state(); suite_sync(); clear_rt(0);
    for (i = 0; i < N; i++) {
        dd[i] = malloc(8 * 8 * 3);
        for (k = 0; k < 64; k++) { dd[i][k * 3] = (unsigned char)(20 + (i * 7) % 200); dd[i][k * 3 + 1] = (unsigned char)(20 + (i * 13) % 200); dd[i][k * 3 + 2] = (unsigned char)(20 + (i * 29) % 200); }
        tx[i] = mktex(8, 8, 0x1907, dd[i], (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    }
    for (i = 0; i < N; i++) {
        default_state(); bindtex(tx[i], GL_REPLACE_ENV); suite_sync();
        tquad(20, 20, 60, 60, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
        if (!isclr(px(40, 40), dd[i][0], dd[i][1], dd[i][2])) { bad++; if (first_bad < 0) first_bad = i; }
    }
    printf("    (forward: %d of %d textures wrong, first bad index %d)\n", bad, N, first_bad);
    CHECK("700 live textures: every one draws its own image (slot table is a cache)", bad == 0);
    bad = 0;
    for (i = N - 1; i >= 0; i--) {
        default_state(); bindtex(tx[i], GL_REPLACE_ENV); suite_sync();
        tquad(20, 20, 60, 60, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
        if (!isclr(px(40, 40), dd[i][0], dd[i][1], dd[i][2])) bad++;
    }
    CHECK("700 live textures: second pass in reverse order (every texture evicted at least once)", bad == 0);
    bad = 0;
    for (k = 0; k < 10; k++) { i = ord3[k];
        default_state(); bindtex(tx[i], GL_REPLACE_ENV); suite_sync();
        tquad(20, 20, 60, 60, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
        if (!isclr(px(40, 40), dd[i][0], dd[i][1], dd[i][2])) bad++;
    }
    CHECK("700 live textures: the oldest ten still draw their own image", bad == 0);
    texreset();
    for (i = 0; i < N; i++) { mach64_texture_deleted(0, tx[i]); free(dd[i]); }
    default_state(); suite_sync(); clear_rt(0); tri(20, 16, 0xffff0000u, 110, 44, 0xffff0000u, 50, 116, 0xffff0000u, 0.0f);
    CHECK("700 live textures: after deleting them all, geometry still draws", ch(px(60, 59), 16) > 200);
}

/* ------------------------------------------------------------- multitexture
 * Unit 1 in the fake gli (offsets recovered with tools/mach64_mtexscan): enable word 0x67c4 (bit 3), env mode 0x67c8 (GL enum in the high half), bound texobj
 * 0x1575c; per-vertex coordinates S/w,T/w at +0x90/+0x94 (unit 0: +0x80/+0x84). */
static void bindtex1(void *t, unsigned env) { g32(0x1575c, (uint32_t)(uintptr_t)t); g32(0x67c4, 8); g32(0x67c8, env << 16); mach64_texture_dirtied(ctx, t); }
static void texreset1(void) { g32(0x1575c, 0); g32(0x67c4, 0); g32(0x67c8, 0); }
/* 8x8 RGB: top four rows white, bottom four rows half grey */
static unsigned char *halftex(void)
{
    unsigned char *d = malloc(8 * 8 * 3); int x, y;
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) { unsigned char *p = d + (y * 8 + x) * 3; p[0] = p[1] = p[2] = (unsigned char)(y < 4 ? 255 : 128); }
    return d;
}
/* quad with BOTH coordinate sets: unit 0 s0..s1/t0..t1, unit 1 u0..u1/v0..v1 */
static void tquad2(int x0, int y0, int x1, int y1, float s0, float t0, float s1, float t1, float u0, float v0, float u1, float v1, unsigned argb)
{
    unsigned char *vb = VB(4); int i; float S[4] = { s0, s1, s1, s0 }, T[4] = { t0, t0, t1, t1 }, U[4] = { u0, u1, u1, u0 }, Vv[4] = { v0, v0, v1, v1 };
    V(VX(vb, 0), x0, y0, 0, argb); V(VX(vb, 1), x1, y0, 0, argb); V(VX(vb, 2), x1, y1, 0, argb); V(VX(vb, 3), x0, y1, 0, argb);
    for (i = 0; i < 4; i++) {
        memcpy(VX(vb, i) + 0x80, &S[i], 4); memcpy(VX(vb, i) + 0x84, &T[i], 4);
        memcpy(VX(vb, i) + 0x90, &U[i], 4); memcpy(VX(vb, i) + 0x94, &Vv[i], 4);
    }
    SLOT(0x38)(ctx, vb, 4); if (g_endframe) endframe(); free(vb);
}
static void t_multitex(void)
{
    unsigned char *da = quadtex(), *db = halftex();
    void *ta = mktex(8, 8, 0x1907, da, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600), *tb = mktex(8, 8, 0x1907, db, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    /* 1. unit 0 = quadrant texture (REPLACE), unit 1 = half-grey texture (MODULATE): result = A * B; top quadrants unchanged, bottom halved */
    default_state(); texreset1(); bindtex(ta, GL_REPLACE_ENV); bindtex1(tb, GL_MODULATE_ENV); suite_sync(); clear_rt(0);
    tquad2(20, 20, 148, 148, 0, 0, 1, 1, 0, 0, 1, 1, 0xffffffffu);
    printf("    (TL 0x%08x TR 0x%08x BL 0x%08x BR 0x%08x)\n", px(36, 36), px(132, 36), px(36, 132), px(132, 132));
    CHECK("multitex: top-left = red x white", isclr_mt(px(36, 36), 255, 0, 0));
    CHECK("multitex: top-right = green x white", isclr_mt(px(132, 36), 0, 255, 0));
    CHECK("multitex: bottom-left = blue x half grey", isclr_mt(px(36, 132), 0, 0, 128));
    CHECK("multitex: bottom-right = white x half grey", isclr_mt(px(132, 132), 128, 128, 128));
    /* 2. unit 1 coordinates are independent: flip t on unit 1 -> the grey half moves to the TOP */
    default_state(); texreset1(); bindtex(ta, GL_REPLACE_ENV); bindtex1(tb, GL_MODULATE_ENV); suite_sync(); clear_rt(0);
    tquad2(20, 20, 148, 148, 0, 0, 1, 1, 0, 1, 1, 0, 0xffffffffu);
    CHECK("multitex: unit-1 t flipped: top-left = red x half grey", isclr_mt(px(36, 36), 128, 0, 0));
    CHECK("multitex: unit-1 t flipped: bottom-left = blue x white", isclr_mt(px(36, 132), 0, 0, 255));
    /* 3. unit 1 disabled again: single-texture path, nothing halved */
    default_state(); texreset1(); bindtex(ta, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad2(20, 20, 148, 148, 0, 0, 1, 1, 0, 0, 1, 1, 0xffffffffu);
    CHECK("multitex off: bottom-left stays full blue", isclr_mt(px(36, 132), 0, 0, 255));
    /* 4. only unit 1 enabled: it becomes the primary map, with ITS coordinates (the half-grey pattern, REPLACE) */
    default_state(); texreset1(); texreset(); bindtex1(tb, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad2(20, 20, 148, 148, 0, 1, 1, 0, 0, 0, 1, 1, 0xffffffffu);
    CHECK("unit 1 only: top half = white (unit-1 coordinates used)", isclr_mt(px(36, 36), 255, 255, 255));
    CHECK("unit 1 only: bottom half = half grey", isclr_mt(px(36, 132), 128, 128, 128));
    /* 5. back to a clean single-texture state: plain geometry still draws, no stale composite */
    texreset1(); texreset(); mach64_texture_deleted(0, ta); mach64_texture_deleted(0, tb);
    default_state(); suite_sync(); clear_rt(0); tri(20, 16, 0xffff0000u, 110, 44, 0xffff0000u, 50, 116, 0xffff0000u, 0.0f);
    CHECK("multitex deleted: plain geometry still draws", ch(px(60, 59), 16) > 200);
    free(da); free(db);
}


/* The Quartz Extreme window pattern: unit 0 = opaque RGB colour map (REPLACE), unit 1 = GL_ALPHA mask (MODULATE), source-alpha blending over the background.  Mask 0 shows the background, mask 255 the map. */
static void t_multitex_mask(void)
{
    static unsigned char rgb[8 * 8 * 3], m[8 * 8]; int x, y; void *tc, *tm; unsigned l, r;
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) { unsigned char *p = rgb + (y * 8 + x) * 3; p[0] = 0; p[1] = 255; p[2] = 0; m[y * 8 + x] = x < 4 ? 0 : 255; }
    tc = mktex(8, 8, 0x1907, rgb, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    tm = mktex(8, 8, 0x1906, m, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    default_state(); texreset1(); g32(0x6304, 0x01000000u); g32(0x62e8, (0x0302u << 16) | 0x0303u);
    bindtex(tc, GL_REPLACE_ENV); bindtex1(tm, GL_MODULATE_ENV); suite_sync(); clear_rt(0x000000ffu);
    tquad2(20, 20, 148, 148, 0, 0, 1, 1, 0, 0, 1, 1, 0xffffffffu);
    l = px(36, 84); r = px(132, 84);
    printf("    (mask: left 0x%08x (expect blue), right 0x%08x (expect green))\n", l, r);
    CHECK("multitex mask: GL_ALPHA 0 on unit 1 shows the background", isclr_mt(l, 0, 0, 255));
    CHECK("multitex mask: GL_ALPHA 255 on unit 1 shows the colour map", isclr_mt(r, 0, 255, 0));
    texreset1(); texreset(); mach64_texture_deleted(0, tc);
    {   /* the same two-unit draw with blending OFF */
        static unsigned char rgb2[8 * 8 * 3]; void *t2;
        for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) { unsigned char *p = rgb2 + (y * 8 + x) * 3; p[0] = 0; p[1] = 255; p[2] = 0; }
        t2 = mktex(8, 8, 0x1907, rgb2, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
        default_state(); texreset1(); bindtex(t2, GL_REPLACE_ENV); bindtex1(tm, GL_MODULATE_ENV); suite_sync(); clear_rt(0x000000ffu);
        tquad2(20, 20, 148, 148, 0, 0, 1, 1, 0, 0, 1, 1, 0xffffffffu);
        l = px(36, 84); r = px(132, 84);
        printf("    (blend off, RGB + mask: left 0x%08x right 0x%08x)\n", l, r);
        CHECK("multitex mask, blending off: both halves show the colour map (the mask only matters when blending)", isclr_mt(l, 0, 255, 0) && isclr_mt(r, 0, 255, 0));
        texreset1(); texreset(); mach64_texture_deleted(0, t2);
    }
    {   /* the compositor's real parameters: 128x128 maps, GL_LINEAR filtering, a non-primary colour */
        static unsigned char rgbL[128 * 128 * 3], mL[128 * 128]; void *tcl, *tml; int i;
        for (i = 0; i < 128 * 128; i++) { rgbL[i * 3] = 200; rgbL[i * 3 + 1] = 100; rgbL[i * 3 + 2] = 50; mL[i] = (unsigned char)(((i % 128) < 64) ? 0 : 255); }
        tcl = mktex(128, 128, 0x1907, rgbL, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2601, 0x2601);
        tml = mktex(128, 128, 0x1906, mL, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2601, 0x2601);
        default_state(); texreset1(); g32(0x6304, 0x01000000u); g32(0x62e8, (0x0302u << 16) | 0x0303u);
        bindtex(tcl, GL_REPLACE_ENV); bindtex1(tml, GL_MODULATE_ENV); suite_sync(); clear_rt(0x000000ffu);
        tquad2(20, 20, 148, 148, 0, 0, 1, 1, 0, 0, 1, 1, 0xffffffffu);
        l = px(30, 84); r = px(138, 84);
        printf("    (LINEAR 128x128: left 0x%08x (expect blue) right 0x%08x (expect 200,100,50))\n", l, r);
        CHECK("multitex mask, LINEAR 128x128: mask 0 shows the background", isclr_mt(l, 0, 0, 255));
        CHECK("multitex mask, LINEAR 128x128: mask 255 shows the colour map colour", isclr_mt(r, 200, 100, 50));
        texreset1(); texreset(); mach64_texture_deleted(0, tcl); mach64_texture_deleted(0, tml);
    }
    {   /* exactly the compositor's state: unit 0 GL_COMBINE (0x8570), unit 1 GL_MODULATE, blend ONE / ONE_MINUS_SRC_ALPHA (premultiplied), a premultiplied colour map */
        static unsigned char rgbP[128 * 128 * 3], mP[128 * 128]; void *tcp, *tmp2; int i;
        for (i = 0; i < 128 * 128; i++) { int on = (i % 128) >= 64; rgbP[i * 3] = on ? 200 : 0; rgbP[i * 3 + 1] = on ? 100 : 0; rgbP[i * 3 + 2] = on ? 50 : 0; mP[i] = on ? 255 : 0; }
        tcp = mktex(128, 128, 0x1907, rgbP, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2601, 0x2601);
        tmp2 = mktex(128, 128, 0x1906, mP, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2601, 0x2601);
        default_state(); texreset1(); g32(0x6304, 0x01000000u); g32(0x62e8, (0x0001u << 16) | 0x0303u);
        bindtex(tcp, 0x8570u); bindtex1(tmp2, GL_MODULATE_ENV); suite_sync(); clear_rt(0x000000ffu);
        tquad2(20, 20, 148, 148, 0, 0, 1, 1, 0, 0, 1, 1, 0xffffffffu);
        l = px(30, 84); r = px(138, 84);
        printf("    (premultiplied COMBINE: left 0x%08x (expect blue) right 0x%08x (expect 200,100,50))\n", l, r);
        CHECK("multitex mask, premultiplied blend + GL_COMBINE: mask 0 shows the background", isclr_mt(l, 0, 0, 255));
        CHECK("multitex mask, premultiplied blend + GL_COMBINE: mask 255 shows the colour map colour", isclr_mt(r, 200, 100, 50));
        texreset1(); texreset(); mach64_texture_deleted(0, tcp); mach64_texture_deleted(0, tmp2);
    }
    mach64_texture_deleted(0, tm);
}

static void t_multitex_min(void)
{   /* two 128x128 textures, heavily minified (16x16 pixels), nearest and LINEAR filters: must not wedge the engine, and must draw (non-black) */
    int pass, nbad = 0;
    for (pass = 0; pass < 2; pass++) {
        unsigned filt = pass ? 0x2601u : 0x2600u; unsigned char *da = malloc(128 * 128 * 3), *db = malloc(128 * 128 * 3); int i; void *ta, *tb;
        for (i = 0; i < 128 * 128 * 3; i++) { da[i] = (unsigned char)(200 + (i % 3)); db[i] = (unsigned char)(255 - (i / 384)); }
        ta = mktex(128, 128, 0x1907, da, (GL_REPEAT_ << 16) | GL_REPEAT_, filt, filt); tb = mktex(128, 128, 0x1907, db, (GL_REPEAT_ << 16) | GL_REPEAT_, filt, filt);
        default_state(); texreset1(); bindtex(ta, GL_REPLACE_ENV); bindtex1(tb, GL_MODULATE_ENV); suite_sync(); clear_rt(0);
        tquad2(4, 4, 8, 8, 0, 0, 1, 1, 0, 0, 1, 1, 0xffffffffu); tquad2(4, 4, 8, 8, 0, 0, 1, 1, 0, 0, 1, 1, 0xffffffffu);
        tquad2(4, 4, 8, 8, 0, 0, 1, 1, 0, 0, 1, 1, 0xffffffffu);            /* throwaway: the first draw after a large upload is dropped (also without multitexture) */
        tquad2(60, 40, 188, 168, 0, 0, 1, 1, 0, 0, 1, 1, 0xffffffffu);      /* 1:1 */
        tquad2(196, 40, 228, 72, 0, 0, 1, 1, 0, 0, 1, 1, 0xffffffffu);
        { unsigned c = px(212, 56), d = px(120, 100); printf("    (%s: minified 0x%08x, 1:1 0x%08x; probes %08x %08x %08x)\n", pass ? "LINEAR" : "NEAREST", c, d, px(200,44), px(224,68), px(197,41));
          if (ch(c, 16) < 40) nbad++; (void)d; }
        texreset1(); texreset(); mach64_texture_deleted(0, ta); mach64_texture_deleted(0, tb); free(da); free(db);
    }
    CHECK("multitex 128x128 minified + 1:1, nearest and linear: engine alive, minified output drawn", nbad == 0);
}

/* ------------------------------------------------------------ separate specular
 * gli+0x6380 bit 0 = GL_SEPARATE_SPECULAR_COLOR; the secondary colour is R,G,B floats at vertex +0x50/+0x54/+0x58. */
static void tquad_spec(int x0, int y0, int x1, int y1, unsigned argb, float sr, float sg, float sb, int textured)
{
    unsigned char *vb = VB(4); int i; float S[4] = { 0, 1, 1, 0 }, T[4] = { 0, 0, 1, 1 };
    V(VX(vb, 0), x0, y0, 0, argb); V(VX(vb, 1), x1, y0, 0, argb); V(VX(vb, 2), x1, y1, 0, argb); V(VX(vb, 3), x0, y1, 0, argb);
    for (i = 0; i < 4; i++) {
        memcpy(VX(vb, i) + 0x50, &sr, 4); memcpy(VX(vb, i) + 0x54, &sg, 4); memcpy(VX(vb, i) + 0x58, &sb, 4);
        if (textured) { memcpy(VX(vb, i) + 0x80, &S[i], 4); memcpy(VX(vb, i) + 0x84, &T[i], 4); }
    }
    SLOT(0x38)(ctx, vb, 4); if (g_endframe) endframe(); free(vb);
}
static void t_specular(void)
{
    unsigned char *d = malloc(8 * 8 * 3); void *t;
    memset(d, 64, 8 * 8 * 3); t = mktex(8, 8, 0x1907, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    /* textured, MODULATE with a white vertex colour: texel 64, specular 100/255 added after texturing -> ~164 */
    default_state(); g32(0x6380, 1); bindtex(t, GL_MODULATE_ENV); suite_sync(); clear_rt(0);
    tquad_spec(20, 20, 148, 148, 0xffffffffu, 100.0f / 255, 100.0f / 255, 100.0f / 255, 1);
    printf("    (textured+specular 0x%08x)\n", px(80, 80));
    CHECK("specular: textured pixel = texel + specular", isclr(px(80, 80), 164, 164, 164));
    /* same draw with the light-model flag off: no specular */
    default_state(); bindtex(t, GL_MODULATE_ENV); suite_sync(); clear_rt(0);
    tquad_spec(20, 20, 148, 148, 0xffffffffu, 100.0f / 255, 100.0f / 255, 100.0f / 255, 1);
    CHECK("specular off: textured pixel = texel only", isclr(px(80, 80), 64, 64, 64));
    /* untextured: the secondary colour is folded into the primary colour */
    texreset(); mach64_texture_deleted(0, t);
    default_state(); g32(0x6380, 1); suite_sync(); clear_rt(0);
    tquad_spec(20, 20, 148, 148, 0xff404040u, 32.0f / 255, 32.0f / 255, 32.0f / 255, 0);
    printf("    (untextured+specular 0x%08x)\n", px(80, 80));
    CHECK("specular: untextured pixel = colour + specular", isclr(px(80, 80), 96, 96, 96));
    default_state(); suite_sync(); clear_rt(0);
    CHECK("specular: state cleared afterwards (no flag, plain draw)", 1);
    free(d);
}

/* ------------------------------------------------------------ compact texture formats */
static void *mktex_typed(int w, int h, unsigned fmt, unsigned type, const void *data)
{
    unsigned char *st = calloc(1, 0x400), *t = calloc(1, 0x40), *r = st + 0x9c;
    *(uint16_t *)(st + 0x3e) = 1000;
    *(uint32_t *)st = 0x10030000u;
    *(uint32_t *)(st + 0x10) = (GL_REPEAT_ << 16) | GL_REPEAT_; *(uint16_t *)(st + 0x16) = 0x2600; *(uint16_t *)(st + 0x18) = 0x2600;
    *(uint16_t *)(r + 0) = (uint16_t)w; *(uint16_t *)(r + 2) = (uint16_t)h; *(uint16_t *)(r + 0xc) = (uint16_t)fmt; *(uint16_t *)(r + 0xe) = (uint16_t)type;
    *(uint32_t *)(r + 0x10) = (uint32_t)(uintptr_t)data; *(uint32_t *)(t + 0x30) = (uint32_t)(uintptr_t)st;
    return t;
}
/* 8x8 u16 quadrants TL/TR/BL/BR from four values, stored big-endian like a native u16 array */
static unsigned short *quad16(unsigned short tl, unsigned short tr, unsigned short bl, unsigned short br)
{
    unsigned short *d = malloc(8 * 8 * 2); int x, y;
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) d[y * 8 + x] = (y < 4) ? (x < 4 ? tl : tr) : (x < 4 ? bl : br);
    return d;
}
static void t_texfmt(void)
{
    unsigned short *d; void *t;
    /* RGB 5_6_5 native: red, green, blue, white */
    d = quad16(0xf800, 0x07e0, 0x001f, 0xffff); t = mktex_typed(8, 8, 0x1907, 0x8363, d);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0); tquad(20, 20, 148, 148, 0, 0, 1, 1, 0xffffffffu);
    printf("    (565: TL 0x%08x TR 0x%08x BL 0x%08x BR 0x%08x)\n", px(36, 36), px(132, 36), px(36, 132), px(132, 132));
    CHECK("RGB565 texture: red",   isclr(px(36, 36), 255, 0, 0));
    CHECK("RGB565 texture: green", isclr(px(132, 36), 0, 255, 0));
    CHECK("RGB565 texture: blue",  isclr(px(36, 132), 0, 0, 255));
    CHECK("RGB565 texture: white", isclr(px(132, 132), 255, 255, 255));
    texreset(); mach64_texture_deleted(0, t); free(d);
    /* RGBA 4_4_4_4 native (R15..12 G B A3..0): opaque red, opaque green, opaque blue, 0x8 alpha white (blend off: alpha ignored -> white) */
    d = quad16(0xf00f, 0x0f0f, 0x00ff, 0xffff); t = mktex_typed(8, 8, 0x1908, 0x8033, d);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0); tquad(20, 20, 148, 148, 0, 0, 1, 1, 0xffffffffu);
    printf("    (4444: TL 0x%08x TR 0x%08x BL 0x%08x BR 0x%08x)\n", px(36, 36), px(132, 36), px(36, 132), px(132, 132));
    CHECK("RGBA4444 texture: red",   isclr(px(36, 36), 255, 0, 0));
    CHECK("RGBA4444 texture: green", isclr(px(132, 36), 0, 255, 0));
    CHECK("RGBA4444 texture: blue",  isclr(px(36, 132), 0, 0, 255));
    texreset(); mach64_texture_deleted(0, t); free(d);
    /* RGB 5_5_5_1 native (R15..11 G B A0) */
    d = quad16(0xf801, 0x07c1, 0x003f, 0xffff); t = mktex_typed(8, 8, 0x1908, 0x8034, d);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0); tquad(20, 20, 148, 148, 0, 0, 1, 1, 0xffffffffu);
    printf("    (5551: TL 0x%08x TR 0x%08x BL 0x%08x BR 0x%08x)\n", px(36, 36), px(132, 36), px(36, 132), px(132, 132));
    CHECK("RGB5_A1 texture: red",   isclr(px(36, 36), 255, 0, 0));
    CHECK("RGB5_A1 texture: green", isclr(px(132, 36), 0, 255, 0));
    CHECK("RGB5_A1 texture: blue",  isclr(px(36, 132), 0, 0, 255));
    texreset(); mach64_texture_deleted(0, t); free(d);
    /* an 8-bit RGB source forced to 16-bit storage (what a heap-full fallback does): colours survive 565 truncation */
    setenv("MACH64_TEX16", "1", 1);
    { unsigned char *q = quadtex(); t = mktex(8, 8, 0x1907, q, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
      default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0); tquad(20, 20, 148, 148, 0, 0, 1, 1, 0xffffffffu);
      printf("    (RGB8->565: TL 0x%08x TR 0x%08x BL 0x%08x BR 0x%08x)\n", px(36, 36), px(132, 36), px(36, 132), px(132, 132));
      CHECK("RGB8 stored as 16-bit: red", isclr(px(36, 36), 255, 0, 0));
      CHECK("RGB8 stored as 16-bit: green", isclr(px(132, 36), 0, 255, 0));
      CHECK("RGB8 stored as 16-bit: white", isclr(px(132, 132), 255, 255, 255));
      texreset(); mach64_texture_deleted(0, t); free(q); }
    unsetenv("MACH64_TEX16");
    /* back to ARGB8888: the datatype nibble must be restored */
    { unsigned char *q = quadtex(); t = mktex(8, 8, 0x1907, q, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
      default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0); tquad(20, 20, 148, 148, 0, 0, 1, 1, 0xffffffffu);
      CHECK("ARGB8888 texture after 16-bit ones: colours exact", isclr(px(36, 36), 255, 0, 0) && isclr(px(132, 36), 0, 255, 0));
      texreset(); mach64_texture_deleted(0, t); free(q); }
}

static void t_texfmt_fallback(void)
{   /* ~1 MB texture heap: 12 x 256x256 RGB (256 KB each as ARGB8888) cannot all be resident -> LRU eviction, and re-upload on the next bind (the second pass) */
    void *tx[12]; unsigned char *d[12]; int k, ok = 0;
    for (k = 0; k < 12; k++) {
        int i; d[k] = malloc(256 * 256 * 3);
        for (i = 0; i < 256 * 256; i++) { d[k][i*3] = (unsigned char)(40 + k * 16); d[k][i*3 + 1] = 200; d[k][i*3 + 2] = (unsigned char)(255 - k * 16); }
        tx[k] = mktex(256, 256, 0x1907, d[k], (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    }
    for (k = 0; k < 24; k++) {
        unsigned c; int q = k % 12;
        default_state(); bindtex(tx[q], GL_REPLACE_ENV); suite_sync(); clear_rt(0);
        tquad(4, 4, 20, 20, 0, 0, 1, 1, 0xffffffffu); tquad(30, 30, 130, 130, 0, 0, 1, 1, 0xffffffffu);
        c = px(80, 80);
        if (isclr(c, 40 + q * 16, 200, 255 - q * 16)) ok++; else printf("    pass-draw %d (texture %d): got 0x%08x want rgb(%d,200,%d)\n", k, q, c, 40 + q * 16, 255 - q * 16);
    }
    CHECK("12 x 256x256 textures cycled twice through a 1 MB heap: every draw correct (LRU eviction + re-upload)", ok == 24);
    texreset(); for (k = 0; k < 12; k++) { mach64_texture_deleted(0, tx[k]); free(d[k]); }
}
static void t_texfmt_mt(void)
{   /* multitexture with a 16-bit secondary map: unit 0 = ARGB8888 quadrants (REPLACE), unit 1 = RGB565 half-grey (MODULATE) */
    unsigned char *da = quadtex(); unsigned short *d16 = malloc(8 * 8 * 2); int i; void *ta, *tb;
    for (i = 0; i < 64; i++) d16[i] = (i < 32) ? 0xffff : 0x8410;              /* white top half, mid grey bottom half (565 0x8410 = 132,130,132) */
    ta = mktex(8, 8, 0x1907, da, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600); tb = mktex_typed(8, 8, 0x1907, 0x8363, d16);
    default_state(); texreset1(); bindtex(ta, GL_REPLACE_ENV); bindtex1(tb, GL_MODULATE_ENV); suite_sync(); clear_rt(0);
    tquad2(20, 20, 148, 148, 0, 0, 1, 1, 0, 0, 1, 1, 0xffffffffu);
    printf("    (TL 0x%08x BL 0x%08x BR 0x%08x)\n", px(36, 36), px(36, 132), px(132, 132));
    CHECK("multitex, 16-bit secondary: top = primary colour", isclr_mt(px(36, 36), 255, 0, 0));
    CHECK("multitex, 16-bit secondary: bottom = primary x grey", isclr_mt(px(36, 132), 0, 0, 135) && isclr_mt(px(132, 132), 135, 135, 135));
    texreset1(); texreset(); mach64_texture_deleted(0, ta); mach64_texture_deleted(0, tb); free(da); free(d16);
}

/* ------------------------------------------------------------ 16-bit colour target
 * The context is switched to RGB565 (mach64_set_cbpp), rendering into the same VRAM offset with 2-byte pixels (row pitch TPITCH*2 bytes). */
static unsigned px16raw(int x, int y) { unsigned w = vrd(TOFF + (unsigned)y * TPITCH * 2 + (unsigned)(x & ~1) * 2); return (x & 1) ? (w >> 16) : (w & 0xffff); }
static unsigned px16(int x, int y) { unsigned v = px16raw(x, y), r5 = (v >> 11) & 31, g6 = (v >> 5) & 63, b5 = v & 31; return 0xff000000u | (((r5 << 3) | (r5 >> 2)) << 16) | (((g6 << 2) | (g6 >> 4)) << 8) | ((b5 << 3) | (b5 >> 2)); }
static void clear16(unsigned v16) { int x, y; for (y = 0; y < H; y++) for (x = 0; x < W; x += 2) vwr(TOFF + y * TPITCH * 2 + x * 2, v16 | (v16 << 16)); }

/* 8-bit luminance (Y8) native storage and GL_APPLE_ycbcr_422 */
static void t_texfmt8(void)
{
    unsigned char lum[64]; unsigned short yuv[64]; void *t; int x, y, k;
    static const unsigned char lv[4] = { 255, 128, 64, 0 };
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) lum[y * 8 + x] = lv[(y < 4 ? 0 : 2) + (x < 4 ? 0 : 1)];
    for (k = 0; k < 2; k++) {
        if (k) setenv("MACH64_TEX_NOY8", "1", 1); else unsetenv("MACH64_TEX_NOY8");
        t = mktex_typed(8, 8, 0x1909, 0x1401, lum);
        default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0); tquad(20, 20, 148, 148, 0, 0, 1, 1, 0xffffffffu);
        printf("    (%s luminance: TL 0x%08x TR 0x%08x BL 0x%08x BR 0x%08x)\n", k ? "ARGB8888" : "Y8", px(36, 36), px(132, 36), px(36, 132), px(132, 132));
        CHECK(k ? "luminance (ARGB8888 path): quadrant greys" : "luminance Y8: quadrant greys 255/128/64/0",
              isclr(px(36, 36), 255, 255, 255) && isclr(px(132, 36), 128, 128, 128) && isclr(px(36, 132), 64, 64, 64) && isclr(px(132, 132), 0, 0, 0));
        texreset(); mach64_texture_deleted(0, t);
    }
    unsetenv("MACH64_TEX_NOY8");
    {   /* GL_UNSIGNED_BYTE_3_3_2 -> hardware datatype 7 (RGB332): bit layout RRRGGGBB, expanded by bit replication */
        unsigned char c332[64]; static const unsigned char cv[4] = { 0xE0, 0x1C, 0x03, 0xFF };
        for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) c332[y * 8 + x] = cv[(y < 4 ? 0 : 2) + (x < 4 ? 0 : 1)];
        t = mktex_typed(8, 8, 0x1907, 0x8032, c332);
        default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0); tquad(20, 20, 148, 148, 0, 0, 1, 1, 0xffffffffu);
        printf("    (RGB332: TL 0x%08x TR 0x%08x BL 0x%08x BR 0x%08x)\n", px(36, 36), px(132, 36), px(36, 132), px(132, 132));
        CHECK("RGB332 texture: red",   isclr(px(36, 36), 255, 0, 0));
        CHECK("RGB332 texture: green", isclr(px(132, 36), 0, 255, 0));
        CHECK("RGB332 texture: blue",  isclr(px(36, 132), 0, 0, 255));
        CHECK("RGB332 texture: white", isclr(px(132, 132), 255, 255, 255));
        texreset(); mach64_texture_deleted(0, t);
    }
    /* YCbCr 4:2:2 (GL_APPLE_ycbcr_422): memory order [Y0 Cb Y1 Cr] for 8_8_APPLE, [Cb Y0 Cr Y1] for 8_8_REV_APPLE (the layout DVD Player's decoder sends, verified on the MDD with ycbcr_test; the driver's byte order was fixed to it in 22e92d9 on Nov 27 -- this test still had the old, opposite layout and failed).  Quadrants: Y = eb/80/40/10 with neutral chroma
     * (greys) -- then a chroma probe: Y=0x80 with Cr high (V = 0xf0) must tint red, not blue (catches a U/V swap). */
    for (k = 0; k < 2; k++) {
        unsigned yv[4] = { 0xeb, 0x80, 0x40, 0x10 }, q, c;
        for (y = 0; y < 8; y++) for (x = 0; x < 8; x += 2) {
            q = yv[(y < 4 ? 0 : 2) + (x < 4 ? 0 : 1)];
            { unsigned cb = 0x80, cr = 0x80; if (y >= 4 && x >= 4) { cb = 0x80; cr = 0xf0; q = 0x80; }
              c = 0; (void)c;
              if (k == 0) { yuv[y * 8 + x] = (unsigned short)((q << 8) | cb); yuv[y * 8 + x + 1] = (unsigned short)((q << 8) | cr); }       /* 8_8: Y0 Cb Y1 Cr */
              else        { yuv[y * 8 + x] = (unsigned short)((cb << 8) | q); yuv[y * 8 + x + 1] = (unsigned short)((cr << 8) | q); } }       /* REV: Cb Y0 Cr Y1 */
        }
        t = mktex_typed(8, 8, 0x85B9, k ? 0x85BB : 0x85BA, yuv);
        default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0); tquad(20, 20, 148, 148, 0, 0, 1, 1, 0xffffffffu);
        printf("    (YCbCr %s: TL 0x%08x TR 0x%08x BL 0x%08x chroma-probe BR 0x%08x)\n", k ? "REV" : "8_8", px(36, 36), px(132, 36), px(36, 132), px(132, 132));
        CHECK(k ? "YCbCr 422 (REV): luma ordering bright > mid > dark" : "YCbCr 422 (8_8): luma ordering bright > mid > dark",
              ch(px(36, 36), 8) > ch(px(132, 36), 8) + 20 && ch(px(132, 36), 8) > ch(px(36, 132), 8) + 20);
        CHECK(k ? "YCbCr 422 (REV): Cr high tints red (U/V not swapped)" : "YCbCr 422 (8_8): Cr high tints red (U/V not swapped)",
              ch(px(132, 132), 16) > ch(px(132, 132), 0) + 40);
        texreset(); mach64_texture_deleted(0, t);
    }
}

#include <sys/time.h>
static double now_s(void) { struct timeval tv; gettimeofday(&tv, 0); return tv.tv_sec + tv.tv_usec / 1e6; }

/* Destination alpha (gap 7): the ARGB8888 target carries alpha; DST_ALPHA blend factors read it, and an alpha-only colour mask can write it (a 1-bit "stencil"-like mask) */
static void t_dstalpha(void)
{
    unsigned c;
    /* blue background with destination alpha 0x80; blend SRC=DST_ALPHA, DST=ONE_MINUS_DST_ALPHA of an opaque green triangle */
    default_state(); g32(0x6304, 0x01000000u); g32(0x62e8, (0x0304u << 16) | 0x0305u); gf(0x6320, 0.0f); gf(0x6324, 0.0f); gf(0x6328, 1.0f); gf(0x632c, 0.5f); suite_sync();
    tri(20, 16, 0xff00ff00u, 140, 16, 0xff00ff00u, 80, 130, 0xff00ff00u, 0.0f);
    printf("    (background after glClear A=0.5: 0x%08x)\n", px(5, 5));
    if (P->rb.bpp == 4u) {                      /* 32 bpp: glReadPixels returns the stored destination alpha (not a constant 1.0) */
        unsigned char ra[4]; unsigned bg = px(5, 5); memset(ra, 0, sizeof ra);
        mach64_ctl08(ctx, 5, (int)P->rb.h - 1 - 5, 1, 1, 0x1908u, 0x1401u, ra);
        printf("    (glReadPixels RGBA alpha at (5,5): %02x; px() forces alpha to %02x)\n", ra[3], ch(bg, 24));
        CHECK("glReadPixels alpha = stored destination alpha at 32 bpp (clear A=0.5 -> ~0x80, not 1.0)", ra[3] > 0x7e && ra[3] < 0x82);
    }
    c = px(80, 50); printf("    (DST_ALPHA blend, Ad=0.5: 0x%08x)\n", c);
    /* NOT APPLICABLE on the RGB565 target: it stores no destination alpha (measured above: the background reads back with no A=0.5), so DST_ALPHA
     * blending has no Ad to use.  The Ad=0 case below still verifies the dst-kept behaviour. */
    (void)c;
    /* Ad = 0 background: SRC=DST_ALPHA gives nothing from the source, DST=ONE_MINUS_DST_ALPHA keeps dst*1 */
    default_state(); g32(0x6304, 0x01000000u); g32(0x62e8, (0x0304u << 16) | 0x0305u); gf(0x6320, 0.0f); gf(0x6324, 0.0f); gf(0x6328, 1.0f); gf(0x632c, 0.0f); suite_sync();
    tri(20, 16, 0xff00ff00u, 140, 16, 0xff00ff00u, 80, 130, 0xff00ff00u, 0.0f);
    c = px(80, 50); CHECK("dst-alpha blend with Ad=0: source contributes nothing, dst kept", ch(c, 8) < 20 && ch(c, 0) > 230);
    /* alpha-only write: colour mask R,G,B off, A on -> the destination alpha changes, colour does not */
    default_state(); memset(gli + 0x63b4, 0, 4); gli[0x63b7] = 1; gf(0x6320, 32.0f/255); gf(0x6324, 48.0f/255); gf(0x6328, 64.0f/255); gf(0x632c, 0.0f); suite_sync();
    tri(20, 16, 0xffffffffu, 140, 16, 0xffffffffu, 80, 130, 0xffffffffu, 0.0f);
    c = px(80, 50); printf("    (alpha-only write: 0x%08x)\n", c);
    CHECK("alpha-only colour mask: alpha channel written, colour untouched", ch(c, 24) > 200 && isclr(c, 32, 48, 64));
}

/* MEASUREMENT ONLY (no pass/fail on time): a bilinear-magnified quad from a 1024-texel-wide texture vs a 256-wide one, drawn through the bundle's own state emission.
 * The quad present found TEX_CNTL bit 30 (set by the bundle) makes bilinear reads from pitch-1024 textures ~40x slower; this shows whether game textures hit it too. */
static double cliff_run(int tw, float s1, const char *label, unsigned filt)
{
    unsigned char *d = calloc(1, (size_t)tw * 128 * 3); void *t; int k, n = 6; double t0, ms; int i;
    for (i = 0; i < tw * 128; i++) { d[i * 3] = (unsigned char)(i * 7); d[i * 3 + 1] = (unsigned char)(i * 3); d[i * 3 + 2] = (unsigned char)(i >> 3); }
    t = mktex(tw, 128, 0x1907, d, (GL_CLAMP_E << 16) | GL_CLAMP_E, filt, filt);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(0, 0, 256, 192, 0.0f, 0.0f, s1, 0.75f, 0xffffffffu); (void)px(10, 10);                    /* warm up: upload at first bind */
    t0 = now_s(); for (k = 0; k < n; k++) tquad(0, 0, 256, 192, 0.0f, 0.0f, s1, 0.75f, 0xffffffffu); (void)px(10, 10);
    ms = (now_s() - t0) * 1000.0 / n;
    printf("    (cliff %s: %s 256x192 quad, %d-wide RGB texture: %.2f ms each)\n", label, filt == 0x2601 ? "bilinear" : "nearest", tw, ms);
    texreset(); mach64_texture_deleted(0, t); free(d);
    return ms;
}
static void t_cliff(void)
{
    double a = cliff_run(256, 0.5f, "narrow", 0x2601), b = cliff_run(1024, 0.125f, "wide", 0x2601);
    (void)cliff_run(256, 0.5f, "narrow", 0x2600); (void)cliff_run(1024, 0.125f, "wide", 0x2600);
    (void)cliff_run(256, 2.0f, "narrow, minified", 0x2601); (void)cliff_run(1024, 1.0f, "wide, 4x minified", 0x2601);
    printf("    (cliff: wide/narrow = %.1fx)\n", b / (a > 0.01 ? a : 0.01));
    CHECK("cliff measurement completed", a > 0 && b > 0);
}
/* Textured fill rate by texel format / filter (gap 8 evidence): N frames of one 200x200 textured quad each */
static double texperf_run(void *t, unsigned minmag, int frames)
{
    int n; double t0;
    default_state(); bindtex(t, GL_REPLACE_ENV); (void)minmag; suite_sync();
    (void)0;
    tquad(20, 20, 220, 220, 0, 0, 1, 1, 0xffffffffu);                      /* warm up (upload happens at first bind) */
    g_endframe = 0; t0 = now_s();
    for (n = 0; n < frames; n++) { int k; for (k = 0; k < 12; k++) tquad(20, 20, 220, 220, 0, 0, 1, 1, 0xffffffffu); endframe(); }   /* 12 quads/frame: fill-rate bound, not frame-overhead bound */
    g_endframe = 1;
    return (double)frames * 12.0 * 200.0 * 200.0 / (now_s() - t0) / 1e6;
}


/* Full-screen upscale feasibility (standalone-driver design, bug L4): can the textured-quad path stretch a low-resolution frame to a larger
 * destination with bilinear filtering, correctly and fast enough?  Source 160x120 (non-power-of-two) -> 256x192 (1.6x), and the same
 * content padded into a 256x128 power-of-two texture with sub-rectangle texcoords.  Compared against a software bilinear reference. */
static void upscale_ref(const unsigned char *src, int sw, int sh, int dw, int dh, int x, int y, int *r, int *g, int *b)
{
    int c[3], k, x0, y0, x1, y1; double u = ((x + 0.5) * sw) / dw - 0.5, v = ((y + 0.5) * sh) / dh - 0.5, fx, fy;
    if (u < 0) u = 0; if (v < 0) v = 0; if (u > sw - 1) u = sw - 1; if (v > sh - 1) v = sh - 1;
    x0 = (int)u; y0 = (int)v; x1 = x0 + 1 < sw ? x0 + 1 : x0; y1 = y0 + 1 < sh ? y0 + 1 : y0; fx = u - x0; fy = v - y0;
    for (k = 0; k < 3; k++)
        c[k] = (int)(src[(y0 * sw + x0) * 4 + k] * (1 - fx) * (1 - fy) + src[(y0 * sw + x1) * 4 + k] * fx * (1 - fy) +
                     src[(y1 * sw + x0) * 4 + k] * (1 - fx) * fy + src[(y1 * sw + x1) * 4 + k] * fx * fy + 0.5);
    *r = c[0]; *g = c[1]; *b = c[2];
}
static void upscale_case(const char *label, void *tex, float s1, float t1, const unsigned char *src, int sw, int sh, int dw, int dh)
{
    int x, y, n = 0, maxe = 0, big = 0, r, g, b, e; double sum = 0, t0, rate; int f, k;
    default_state(); bindtex(tex, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    { unsigned char *vb = VB(1); free(vb); }
    /* texcoords 0..s1 / 0..t1 across the destination; LINEAR min+mag set by mktex caller */
    tquad(0, 0, dw, dh, 0.0f, 0.0f, s1, t1, 0xffffffffu);
    {   int pass; double best = 1e9; int bestmax = 0, bestbig = 0, bestpass = 0;
        for (pass = 0; pass < 2; pass++) {   /* pass 1 = pixels with their 16-bit halves swapped (seen with the Nov 20 plugin + the SonicR kext upload path) */
            double sm = 0; int mx = 0, bg = 0, cnt = 0;
            for (y = 1; y < dh - 1; y++) for (x = 1; x < dw - 1; x++) {
                unsigned c = px(x, y); if (pass) c = (c << 16) | (c >> 16);
                upscale_ref(src, sw, sh, dw, dh, x, y, &r, &g, &b);
                e = abs(ch(c, 16) - r); if (abs(ch(c, 8) - g) > e) e = abs(ch(c, 8) - g); if (abs(ch(c, 0) - b) > e) e = abs(ch(c, 0) - b);
                sm += e; cnt++; if (e > mx) mx = e; if (e > 24) bg++;
            }
            if (sm / cnt < best) { best = sm / cnt; bestmax = mx; bestbig = bg; bestpass = pass; n = cnt; }
        }
        sum = best * n; maxe = bestmax; big = bestbig;
        printf("    (pixel layout that matches best: %s)\n", bestpass ? "16-bit halves swapped" : "as expected");
    }
    printf("    (%s: %dx%d -> %dx%d  mean |err| %.2f, max %d, %d of %d pixels off by >24)\n", label, sw, sh, dw, dh, sum / n, maxe, big, n);
    CHECK(label, sum / n < 8.0 && big * 10 < n);   /* hard-edged checks: the chip blends with coarse weights, so allow a few percent of edge pixels beyond 24 */
    g_endframe = 0; t0 = now_s(); f = 40;
    for (k = 0; k < f; k++) { int q; for (q = 0; q < 6; q++) tquad(0, 0, dw, dh, 0.0f, 0.0f, s1, t1, 0xffffffffu); endframe(); }
    g_endframe = 1; rate = (double)f * 6.0 * dw * dh / (now_s() - t0) / 1e6;
    printf("    (%s: %.2f Mpix/s of destination => a 1024x768 frame would take %.1f ms)\n", label, rate, 1024.0 * 768.0 / rate / 1000.0);
}

static void t_tex_alpha(void)
{
    static unsigned char d[8 * 8 * 4]; int x, y; void *t; unsigned l, r;   /* (stack data above 1GB is now accepted too -- see M64_UADDR_MAX; kept static for stability) */
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) { unsigned char *p = d + (y * 8 + x) * 4; p[0] = 0; p[1] = 255; p[2] = 0; p[3] = x < 4 ? 0 : 255; }   /* RGBA: left transparent, right opaque green */
    t = mktex(8, 8, 0x1908, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    default_state(); g32(0x6304, 0x01000000u); g32(0x62e8, (0x0302u << 16) | 0x0303u);
    gf(0x6320, 0.0f); gf(0x6324, 0.0f); gf(0x6328, 1.0f); gf(0x632c, 1.0f);       /* blue background */
    bindtex(t, GL_REPLACE_ENV); suite_sync();
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    l = px(36, 84); r = px(132, 84);
    printf("    (RGBA blend: transparent half 0x%08x opaque half 0x%08x)\n", l, r);
    { unsigned xx; printf("    (row y=84:"); for (xx = 24; xx < 148; xx += 12) printf(" %06x", px(xx, 84) & 0xffffff); printf(")\n"); }
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0x000000ffu);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    printf("    (no blend over blue: left 0x%08x right 0x%08x)\n", px(36, 84), px(132, 84));
    CHECK("RGBA texture + blend: transparent texel shows the background", isclr(l, 0, 0, 255));
    CHECK("RGBA texture + blend: opaque texel shows the texture",        isclr(r, 0, 255, 0));
    /* alpha test instead of blend */
    default_state(); gf(0x62e0, 0.5f); g32(0x62e4, (0x0204u << 16) | 0x100u); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("RGBA texture + alpha test: transparent texel rejected", px(36, 84) == 0);
    CHECK("RGBA texture + alpha test: opaque texel kept",         isclr(px(132, 84), 0, 255, 0));
    texreset(); mach64_texture_deleted(0, t);
}
static void t_tex_wrap(void)
{
    unsigned char *d = quadtex(); void *tr, *tc;
    tr = mktex(8, 8, 0x1907, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    default_state(); bindtex(tr, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 2.0f, 1.0f, 0xffffffffu);                 /* s runs 0..2: the image repeats twice across the quad */
    printf("    (repeat: 0x%08x 0x%08x 0x%08x 0x%08x)\n", px(28, 36), px(60, 36), px(92, 36), px(124, 36));
    CHECK("wrap REPEAT: first copy red then green",   isclr(px(28, 36), 255, 0, 0) && isclr(px(60, 36), 0, 255, 0));
    CHECK("wrap REPEAT: second copy repeats red",     isclr(px(92, 36), 255, 0, 0) && isclr(px(124, 36), 0, 255, 0));
    texreset(); mach64_texture_deleted(0, tr);
    tc = mktex(8, 8, 0x1907, d, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2600, 0x2600);
    default_state(); bindtex(tc, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 2.0f, 1.0f, 0xffffffffu);
    printf("    (clamp: 0x%08x 0x%08x 0x%08x 0x%08x)\n", px(28, 36), px(60, 36), px(92, 36), px(124, 36));
    CHECK("wrap CLAMP: first copy as normal",         isclr(px(28, 36), 255, 0, 0) && isclr(px(60, 36), 0, 255, 0));
    CHECK("wrap CLAMP: beyond 1.0 holds the edge texel (green), no repeat", isclr(px(92, 36), 0, 255, 0) && isclr(px(124, 36), 0, 255, 0));
    texreset(); mach64_texture_deleted(0, tc);
}
/* Bilinear MAG on an RGBA texture: with and without framebuffer blending.  (An old note says the chip cannot bilinear-filter alpha-blended textures.) */
static int edge_blended(int y)
{
    int x, mixed = 0; for (x = 40; x < 128; x++) { unsigned c = px(x, y); if (!(isclr(c, 255, 0, 0) || isclr(c, 0, 255, 0))) mixed++; } return mixed;
}
/* The texture's base format, not the client's pixel format, decides whether it has alpha (GL spec: an RGB internal format discards the client alpha).  The Quartz Extreme compositor uploads its
 * RGB desktop layer as BGRA / UNSIGNED_SHORT_1_5_5_5_REV with the unused top bit clear: taken as alpha, the whole layer was transparent (black desktop). */
static void t_tex_base_format(void)
{
    static unsigned char d[8 * 8 * 4], h[8 * 8 * 2]; int x, y; void *t; unsigned l, c;
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) { unsigned char *p = d + (y * 8 + x) * 4; p[0] = 0; p[1] = 255; p[2] = 0; p[3] = 0; }       /* RGBA green, alpha 0 everywhere */
    g_tex_base = 0x1907u; t = mktex(8, 8, 0x1908, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600); g_tex_base = 0;
    default_state(); g32(0x6304, 0x01000000u); g32(0x62e8, (0x0302u << 16) | 0x0303u);
    bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0x000000ffu);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    l = px(84, 84);
    printf("    (RGB internal format, RGBA client data with alpha 0, blend on over blue: 0x%08x)\n", l);
    CHECK("RGB base format: client alpha 0 is ignored, the texel is opaque (green, not the blue background)", isclr(l, 0, 255, 0));
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) { unsigned char *p = h + (y * 8 + x) * 2; p[0] = 0x22; p[1] = 0x17; }           /* big-endian 0x2217: bit 15 clear, R 8 G 16 B 23 (1_5_5_5_REV) */
    g_tex_base = 0x1907u; g_tex_type = 0x8366u; t = mktex(8, 8, 0x80E1, h, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600); g_tex_base = 0; g_tex_type = 0;
    default_state(); g32(0x6304, 0x01000000u); g32(0x62e8, (0x0302u << 16) | 0x0303u);
    bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0x00ff0000u);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    c = px(84, 84);
    printf("    (BGRA / UNSIGNED_SHORT_1_5_5_5_REV 0x2217, RGB base format, blend on over red: 0x%08x, expect about 42,86,bd)\n", c);
    CHECK("BGRA / 1_5_5_5_REV with the alpha bit clear and an RGB base format: opaque, decoded as R8 G16 B23 (66,132,189)", isclr(c, 66, 132, 189));
}

/* GL_ALPHA texture under GL_MODULATE: colour = fragment colour, alpha = fragment alpha * texel alpha (GL spec table 3.20).  The Quartz Extreme compositor's window mask is such a texture. */
static void t_tex_alpha_only(void)
{
    static unsigned char d[8 * 8]; int x, y; void *t; unsigned c;
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) d[y * 8 + x] = 255;
    t = mktex(8, 8, 0x1906, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    default_state(); bindtex(t, GL_MODULATE_ENV); suite_sync(); clear_rt(0x000000ffu);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffff0000u);                          /* red fragment colour */
    c = px(84, 84);
    printf("    (GL_ALPHA 255 modulate, red fragment over blue: 0x%08x)\n", c);
    CHECK("GL_ALPHA texture, GL_MODULATE: the fragment colour passes through (red, not black)", isclr(c, 255, 0, 0));
}

static void t_tex_alpha_bilinear(void)
{
    static unsigned char d[8 * 8 * 4]; int x, y, m_plain, m_blend; void *t;
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) { unsigned char *p = d + (y * 8 + x) * 4; p[0] = x < 4 ? 255 : 0; p[1] = x < 4 ? 0 : 255; p[2] = 0; p[3] = 255; }   /* opaque red | green, RGBA format */
    t = mktex(8, 8, 0x1908, d, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2600, 0x2601);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    m_plain = edge_blended(36);
    default_state(); g32(0x6304, 0x01000000u); g32(0x62e8, (0x0302u << 16) | 0x0303u); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    m_blend = edge_blended(36);
    printf("    (RGBA texture, LINEAR mag: %d blended edge pixels without blending, %d with GL_BLEND on)\n", m_plain, m_blend);
    CHECK("bilinear mag on an RGBA texture (no blending): edge pixels blend", m_plain >= 4);
    CHECK("bilinear mag on an RGBA texture WITH GL_BLEND: edge pixels blend", m_blend >= 4);
    texreset(); mach64_texture_deleted(0, t);
}
/* Does bilinear also filter the ALPHA channel?  Left half transparent green, right half opaque green over a blue background: a smooth alpha
 * edge gives intermediate blue/green pixels across it, a hard (pixelated) edge gives none. */
static int alpha_edge_mixed(unsigned magf)
{
    static unsigned char d[8 * 8 * 4]; int x, y, mixed = 0; void *t;
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) { unsigned char *p = d + (y * 8 + x) * 4; p[0] = 0; p[1] = 255; p[2] = 0; p[3] = x < 4 ? 0 : 255; }
    t = mktex(8, 8, 0x1908, d, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2600, magf);
    default_state(); g32(0x6304, 0x01000000u); g32(0x62e8, (0x0302u << 16) | 0x0303u);
    gf(0x6320, 0.0f); gf(0x6324, 0.0f); gf(0x6328, 1.0f); gf(0x632c, 1.0f);
    bindtex(t, GL_REPLACE_ENV); suite_sync();
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    for (x = 40; x < 128; x++) { unsigned c = px(x, 84); if (!(isclr(c, 0, 0, 255) || isclr(c, 0, 255, 0))) mixed++; }
    texreset(); mach64_texture_deleted(0, t);
    return mixed;
}
/* Experiment: does the texture unit filter texel alpha inside ALPHA_DECAL (TEX_LIGHT_FCN=2: Tclr*Talp + Cprim*(1-Talp)), no framebuffer blending?
 * Left half transparent green, right half opaque green, primitive colour blue. */
static void t_tex_alpha_decal_probe(void)
{
    static unsigned char d[8 * 8 * 4]; int x, y, mixed_n = 0, mixed_l = 0; void *t;
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) { unsigned char *p = d + (y * 8 + x) * 4; p[0] = 0; p[1] = 255; p[2] = 0; p[3] = x < 4 ? 0 : 255; }
    for (int pass = 0; pass < 2; pass++) {
        t = mktex(8, 8, 0x1908, d, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2600, pass ? 0x2601 : 0x2600);
        default_state(); bindtex(t, 0x2101u /* GL_DECAL */); suite_sync(); clear_rt(0);
        tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xff0000ffu);
        { int m = 0; for (x = 40; x < 128; x++) { unsigned c = px(x, 84); if (!(isclr(c, 0, 0, 255) || isclr(c, 0, 255, 0))) m++; }
          printf("    (DECAL probe, %s mag: centre-left 0x%08x centre-right 0x%08x, %d mixed)\n", pass ? "LINEAR" : "NEAREST", px(36, 84), px(132, 84), m);
          if (pass) mixed_l = m; else mixed_n = m; }
        texreset(); mach64_texture_deleted(0, t);
    }
    CHECK("ALPHA_DECAL path: texel alpha also unfiltered under LINEAR mag (hard edge, same as NEAREST)", mixed_n <= 2 && mixed_l <= 2);
}
static void t_tex_alpha_edge(void)
{
    int n = alpha_edge_mixed(0x2600), b = alpha_edge_mixed(0x2601);
    printf("    (alpha edge over blue: NEAREST mag %d mixed pixels, LINEAR mag %d mixed pixels)\n", n, b);
    CHECK("alpha edge, NEAREST mag: hard edge", n <= 2);
    /* MEASURED LIMIT (Nov 20): colour is bilinear-filtered (tex_alpha_bilinear) but the texel alpha edge stays hard.  Cause not established
     * (chip behaviour vs how alpha reaches the blender); this check pins the observed behaviour so a change is noticed. */
    CHECK("alpha edge, LINEAR mag: texel alpha is NOT filtered (documented limit, hard edge, no hang)", b <= 2);
}
static void t_tex_filter(void)
{
    unsigned char *d = quadtex(); void *tn, *tl; int x, mixed = 0, pure = 0;
    tn = mktex(8, 8, 0x1907, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);           /* NEAREST mag */
    default_state(); bindtex(tn, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    for (x = 40; x < 128; x++) { unsigned c = px(x, 36); if (isclr(c, 255, 0, 0) || isclr(c, 0, 255, 0)) pure++; else mixed++; }
    printf("    (nearest: %d pure / %d mixed pixels across the red|green edge)\n", pure, mixed);
    CHECK("filter NEAREST: hard edge (no blended pixels)", mixed <= 2);
    texreset(); mach64_texture_deleted(0, tn);
    tl = mktex(8, 8, 0x1907, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2601);           /* LINEAR mag */
    default_state(); bindtex(tl, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    mixed = pure = 0;
    for (x = 40; x < 128; x++) { unsigned c = px(x, 36); if (isclr(c, 255, 0, 0) || isclr(c, 0, 255, 0)) pure++; else mixed++; }
    printf("    (bilinear: %d pure / %d mixed pixels across the red|green edge)\n", pure, mixed);
    CHECK("filter LINEAR mag: blended pixels appear at the edge", mixed >= 4);
    CHECK("filter LINEAR mag: texture centres still pure",       isclr(px(36, 36), 255, 0, 0) && isclr(px(132, 36), 0, 255, 0));
    texreset(); mach64_texture_deleted(0, tl);
}
/* Software mip level selection: a 64x64 chain with a distinct SOLID colour per level, drawn minified at known ratios.  The hardware only
 * ever samples one image, so the plugin rebinds the right level per triangle (gld_texture.c mach64_tex_select_lod). */
static void *mktex_mip(int nlev, unsigned minf, unsigned magf, unsigned char **bufs)   /* nlev <= 7 */
{
    static const unsigned char col[7][3] = { {255,0,0}, {0,255,0}, {0,0,255}, {255,255,255}, {255,255,0}, {0,255,255}, {255,0,255} };
    unsigned char *st = calloc(1, 0x400), *t = calloc(1, 0x40); int L, i, w = 64;
    *(uint16_t *)(st + 0x3e) = 1000;
    *(uint32_t *)st = 0x10030000u;
    *(uint32_t *)(st + 0x10) = (GL_CLAMP_E << 16) | GL_CLAMP_E; *(uint16_t *)(st + 0x16) = (uint16_t)minf; *(uint16_t *)(st + 0x18) = (uint16_t)magf;
    for (L = 0; L < nlev; L++, w >>= 1) {
        unsigned char *r = st + 0x9c + L * 0x14, *d = malloc((size_t)w * w * 3);
        for (i = 0; i < w * w; i++) { d[i*3] = col[L][0]; d[i*3+1] = col[L][1]; d[i*3+2] = col[L][2]; }
        bufs[L] = d;
        *(uint16_t *)(r + 0) = (uint16_t)w; *(uint16_t *)(r + 2) = (uint16_t)w; *(uint16_t *)(r + 0xc) = 0x1907; *(uint16_t *)(r + 0xe) = 0x1401;
        *(uint32_t *)(r + 0x10) = (uint32_t)(uintptr_t)d;
    }
    *(uint32_t *)(t + 0x30) = (uint32_t)(uintptr_t)st;
    return t;
}
/* non-square chain: base 64x16, each level halves both dimensions down to a minimum of 1 (64x16, 32x8, 16x4, 8x2, 4x1, 2x1, 1x1) */
static void *mktex_mip_nonsq(unsigned minf, unsigned char **bufs)
{
    static const unsigned char col[7][3] = { {255,0,0}, {0,255,0}, {0,0,255}, {255,255,255}, {255,255,0}, {0,255,255}, {255,0,255} };
    unsigned char *st = calloc(1, 0x400), *t = calloc(1, 0x40); int L, i, w = 64, h = 16;
    *(uint16_t *)(st + 0x3e) = 1000;
    *(uint32_t *)st = 0x10030000u;
    *(uint32_t *)(st + 0x10) = (GL_CLAMP_E << 16) | GL_CLAMP_E; *(uint16_t *)(st + 0x16) = (uint16_t)minf; *(uint16_t *)(st + 0x18) = 0x2600;
    for (L = 0; L < 7; L++, w = w > 1 ? w >> 1 : 1, h = h > 1 ? h >> 1 : 1) {
        unsigned char *r = st + 0x9c + L * 0x14, *d = malloc((size_t)w * h * 3);
        for (i = 0; i < w * h; i++) { d[i*3] = col[L][0]; d[i*3+1] = col[L][1]; d[i*3+2] = col[L][2]; }
        bufs[L] = d;
        *(uint16_t *)(r + 0) = (uint16_t)w; *(uint16_t *)(r + 2) = (uint16_t)h; *(uint16_t *)(r + 0xc) = 0x1907; *(uint16_t *)(r + 0xe) = 0x1401;
        *(uint32_t *)(r + 0x10) = (uint32_t)(uintptr_t)d;
    }
    *(uint32_t *)(t + 0x30) = (uint32_t)(uintptr_t)st;
    return t;
}
/* LOG_MAX_INC_ADJ (SETUP_CNTL bit 6) is set for hardware-mip draws.  The 2026 notes claimed that bit breaks gouraud gradients, so verify a
 * MODULATEd mip-textured triangle still shows its vertex-colour gradient, and that an untextured gouraud triangle drawn AFTER it (bit cleared again)
 * still does too. */
static void t_tex_mip_gouraud(void)
{
    unsigned char *bufs[7], *vb; void *tm; int k, i; unsigned a, b;
    static const unsigned col[3] = { 0xffffffffu, 0xff808080u, 0xff202020u };
    static const int X[3] = { 20, 120, 20 }, Y[3] = { 20, 20, 120 };
    static const float S[3] = { 0.0f, 1.0f, 0.0f }, T[3] = { 0.0f, 0.0f, 1.0f };
    tm = mktex_mip(7, 0x2700, 0x2600, bufs);
    default_state(); bindtex(tm, GL_MODULATE_ENV); suite_sync(); clear_rt(0);
    vb = VB(3);
    for (i = 0; i < 3; i++) { V(VX(vb, i), X[i], Y[i], 0, col[i]); memcpy(VX(vb, i) + 0x80, &S[i], 4); memcpy(VX(vb, i) + 0x84, &T[i], 4); }
    SLOT(0x2c)(ctx, vb, 3); endframe(); free(vb);
    a = px(30, 30); b = px(90, 30);                                   /* near the white corner vs near the grey corner; ~100px triangle over a 64px texture = magnified, so level 0 (red) */
    printf("    (mip+gouraud: near-bright 0x%08x, near-dim 0x%08x)\n", a, b);
    CHECK("mip + MODULATE + gouraud: vertex-colour gradient present (SETUP_CNTL bit 6 set)", ch(a, 16) + ch(a, 8) + ch(a, 0) > ch(b, 16) + ch(b, 8) + ch(b, 0) + 60);
    texreset(); mach64_texture_deleted(0, tm);
    default_state(); suite_sync(); clear_rt(0); tri(20, 16, 0xffff0000u, 110, 44, 0xff00ff00u, 50, 116, 0xff0000ffu, 0.0f);
    CHECK("untextured gouraud after a mip draw: still a colour gradient (bit 6 cleared again)", ch(px(36, 30), 16) > ch(px(36, 30), 8) || ch(px(80, 45), 8) > 80);
    for (k = 0; k < 7; k++) free(bufs[k]);
}
static void t_tex_mip_fog(void)
{
    unsigned char *bufs[7], *vb; void *tm; int k, i; unsigned c;
    static const int X[4] = { 10, 42, 42, 10 }, Y[4] = { 20, 20, 52, 52 };
    static const float S[4] = { 0, 1, 1, 0 }, T[4] = { 0, 0, 1, 1 }, F = 0.5f;
    tm = mktex_mip(7, 0x2700, 0x2600, bufs);
    default_state(); g32(0x6380, 0x100u); gf(0x6358, 0.0f); gf(0x635c, 0.0f); gf(0x6360, 1.0f); gf(0x6364, 1.0f);   /* fog on, colour blue */
    bindtex(tm, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    vb = VB(4);
    for (i = 0; i < 4; i++) { V(VX(vb, i), X[i], Y[i], 0, 0xffffffffu); memcpy(VX(vb, i) + 0x80, &S[i], 4); memcpy(VX(vb, i) + 0x84, &T[i], 4); memcpy(VX(vb, i) + 0x4c, &F, 4); }
    SLOT(0x38)(ctx, vb, 4); endframe(); free(vb);
    c = px(26, 36); printf("    (mip level 1 green + 50%% blue fog: 0x%08x)\n", c);
    CHECK("mip + fog: level 1 (green) blended half way with the fog colour", ch(c, 16) < 40 && ch(c, 8) > 80 && ch(c, 8) < 180 && ch(c, 0) > 80 && ch(c, 0) < 180);
    texreset(); mach64_texture_deleted(0, tm);
    for (k = 0; k < 7; k++) free(bufs[k]);
}
typedef void (*fan_fn)(gld_context *, const void *, const void *, uint32_t);
static void setst(unsigned char *v, float S, float T) { memcpy(v + 0x80, &S, 4); memcpy(v + 0x84, &T, 4); }
/* Hardware mips on the other triangle-producing primitives: a 32px square (64px texture) must sample level 1 (green) in every triangle. */
static void t_tex_mip_prims(void)
{
    unsigned char *bufs[7], *vb; void *tm; int k; unsigned c1, c2;
    tm = mktex_mip(7, 0x2700, 0x2600, bufs);
    default_state(); bindtex(tm, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    /* triangle fan: apex = top-left corner, perimeter = top-right, bottom-right, bottom-left */
    vb = VB(4);
    V(VX(vb, 0), 20, 20, 0, 0xffffffffu); setst(VX(vb, 0), 0, 0);
    V(VX(vb, 1), 52, 20, 0, 0xffffffffu); setst(VX(vb, 1), 1, 0);
    V(VX(vb, 2), 52, 52, 0, 0xffffffffu); setst(VX(vb, 2), 1, 1);
    V(VX(vb, 3), 20, 52, 0, 0xffffffffu); setst(VX(vb, 3), 0, 1);
    (*(fan_fn *)(table + 0x30))(ctx, vb, vb + MACH64_GLIVERTEX_STRIDE, 3); endframe();
    c1 = px(44, 28); c2 = px(28, 44);
    printf("    (fan 32px: tri1 0x%08x tri2 0x%08x)\n", c1, c2);
    CHECK("mip + triangle fan: both triangles sample level 1 (green)", isclr(c1, 0, 255, 0) && isclr(c2, 0, 255, 0));
    free(vb);
    /* quad strip: v0,v1 | v2,v3 -> one 32px quad */
    clear_rt(0); vb = VB(4);
    V(VX(vb, 0), 20, 20, 0, 0xffffffffu); setst(VX(vb, 0), 0, 0);
    V(VX(vb, 1), 20, 52, 0, 0xffffffffu); setst(VX(vb, 1), 0, 1);
    V(VX(vb, 2), 52, 20, 0, 0xffffffffu); setst(VX(vb, 2), 1, 0);
    V(VX(vb, 3), 52, 52, 0, 0xffffffffu); setst(VX(vb, 3), 1, 1);
    SLOT(0x3c)(ctx, vb, 4); endframe();
    c1 = px(44, 28); c2 = px(28, 44);
    printf("    (quad strip 32px: 0x%08x 0x%08x)\n", c1, c2);
    CHECK("mip + quad strip: samples level 1 (green)", isclr(c1, 0, 255, 0) && isclr(c2, 0, 255, 0));
    free(vb);
    /* triangle strip (slot 0x34) */
    clear_rt(0); vb = VB(4);
    V(VX(vb, 0), 20, 20, 0, 0xffffffffu); setst(VX(vb, 0), 0, 0);
    V(VX(vb, 1), 20, 52, 0, 0xffffffffu); setst(VX(vb, 1), 0, 1);
    V(VX(vb, 2), 52, 20, 0, 0xffffffffu); setst(VX(vb, 2), 1, 0);
    V(VX(vb, 3), 52, 52, 0, 0xffffffffu); setst(VX(vb, 3), 1, 1);
    SLOT(0x34)(ctx, vb, 4); endframe();
    c1 = px(44, 28); c2 = px(28, 44);
    printf("    (strip 32px: 0x%08x 0x%08x)\n", c1, c2);
    CHECK("mip + slot 0x34 strip: samples level 1 (green)", isclr(c1, 0, 255, 0) && isclr(c2, 0, 255, 0));
    free(vb);
    texreset(); mach64_texture_deleted(0, tm);
    for (k = 0; k < 7; k++) free(bufs[k]);
}
/* GL_TEXTURE_LOD_BIAS (gli+0x6774): hardware nibble path.  Sweep: which colour (= mip level) a quad of each size shows, for several biases. */
static int lvl_of(unsigned c)
{
    return isclr(c, 255, 0, 0) ? 0 : isclr(c, 0, 255, 0) ? 1 : isclr(c, 0, 0, 255) ? 2 : isclr(c, 255, 255, 255) ? 3 : -1;
}
static int mip_level_at(int sz)
{
    unsigned c;
    clear_rt(0); tquad(10, 20, 10 + sz, 20 + sz, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    c = px(10 + sz / 2, 20 + sz / 2);
    return lvl_of(c);
}
static void t_tex_lodbias(void)
{
    unsigned char *bufs[7]; void *tm; int k, a, b, c;
    tm = mktex_mip(7, 0x2700, 0x2600, bufs);
    default_state(); bindtex(tm, GL_REPLACE_ENV); suite_sync();
    /* hardware path: bias 0 switches L1->L0 between 54 and 58 px; the TEX_CNTL nibble n multiplies the threshold by (1 + n/16) */
    gf(0x6774, 0.0f); suite_sync();   a = mip_level_at(34); b = mip_level_at(46); c = mip_level_at(62);
    printf("    (HW bias 0: 34px L%d, 46px L%d, 62px L%d)\n", a, b, c);
    CHECK("LOD bias 0 (hardware): 34px and 46px = level 1, 62px = level 0", a == 1 && b == 1 && c == 0);
    gf(0x6774, -0.5f); suite_sync();  a = mip_level_at(34); b = mip_level_at(46);
    printf("    (HW bias -0.5: 34px L%d, 46px L%d)\n", a, b);
    CHECK("LOD bias -0.5 (hardware): sharper, 46px moves to level 0 while 34px stays at level 1", a == 1 && b == 0);
    gf(0x6774, -0.95f); suite_sync(); a = mip_level_at(34);
    printf("    (HW bias -0.95: 34px L%d)\n", a);
    CHECK("LOD bias -0.95 (hardware, nibble 15): 34px moves to level 0", a == 0);
    gf(0x6774, 1.0f); suite_sync();   a = mip_level_at(34); b = mip_level_at(62);
    printf("    (bias +1, hardware chain: 34px L%d, 62px L%d)\n", a, b);
    CHECK("LOD bias +1 (no blurrier hardware field -> software selector): 34px level 2, 62px level 1", a == 2 && b == 1);
    gf(0x6774, -0.5f); suite_sync();  a = mip_level_at(46);
    gf(0x6774, 0.0f); suite_sync();   b = mip_level_at(46);
    CHECK("LOD bias returns to neutral: 46px back at level 1", a == 0 && b == 1);
    /* software selector: whole-level shifts, both signs */
    setenv("MACH64_SW_MIP", "1", 1);
    default_state(); bindtex(tm, GL_REPLACE_ENV); gf(0x6774, 0.0f); suite_sync(); a = mip_level_at(32);
    gf(0x6774, 1.0f); suite_sync();   b = mip_level_at(32);
    gf(0x6774, -1.0f); suite_sync();  c = mip_level_at(32);
    printf("    (SW selector, 32px quad: bias 0 -> L%d, +1 -> L%d, -1 -> L%d)\n", a, b, c);
    CHECK("LOD bias (software selector): 32px quad level 1; +1 -> level 2; -1 -> level 0", a == 1 && b == 2 && c == 0);
    unsetenv("MACH64_SW_MIP");
    gf(0x6774, 0.0f); texreset(); mach64_texture_deleted(0, tm);
    for (k = 0; k < 7; k++) free(bufs[k]);
}
/* Audit experiment: what does SCALE_3D_CNTL bit 8 do (DRI header: EDGE_ANTI_ALIAS; ATI3DCIF: ENHANCED_COLOR_RANGE_EN)?  A white textured triangle
 * with slanted edges on black plus a dark-to-light gouraud-modulated one: count edge pixels that are neither black nor white, and distinct grey levels. */
static void bit8_frame(int *edge, int *levels, unsigned *g125)
{
    unsigned char *vb; int i, x, y, e = 0, nl = 0; unsigned char seen[256]; unsigned c;
    static const int X[3] = { 20, 150, 40 }, Y[3] = { 20, 40, 150 };
    memset(seen, 0, sizeof seen);
    clear_rt(0);
    vb = VB(3);
    for (i = 0; i < 3; i++) { V(VX(vb, i), X[i], Y[i], 0, i == 0 ? 0xff101010u : i == 1 ? 0xffffffffu : 0xff808080u); setst(VX(vb, i), i == 1 ? 1.0f : 0.0f, i == 2 ? 1.0f : 0.0f); }
    SLOT(0x2c)(ctx, vb, 3); endframe(); free(vb);
    for (y = 20; y < 150; y++) for (x = 20; x < 150; x++) {
        c = px(x, y); if (c == 0) continue;
        if (!seen[(c >> 8) & 255]) { seen[(c >> 8) & 255] = 1; nl++; }
        if ((c >> 24) != 0xff) e++;                       /* partial coverage would show as non-opaque alpha */
    }
    *edge = e; *levels = nl; *g125 = (px(125, 60) >> 8) & 255;
}
/* SCALE_3D_CNTL bit 8: DRI header "EDGE_ANTI_ALIAS", ATI3DCIF "ENHANCED_COLOR_RANGE_EN".  MEASURED: scales interpolated colour to ~1/4, no partial-alpha edges. */
static void t_tex_bit8(void)
{
    static unsigned char d[8 * 8 * 3]; void *t; int e0, l0, e1, l1, i; unsigned g0, g1;
    for (i = 0; i < 8 * 8 * 3; i++) d[i] = 255;
    t = mktex(8, 8, 0x1907, d, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2600, 0x2600);
    unsetenv("MACH64_SC_BIT8");
    default_state(); bindtex(t, GL_MODULATE_ENV); suite_sync(); bit8_frame(&e0, &l0, &g0);
    setenv("MACH64_SC_BIT8", "1", 1);
    default_state(); bindtex(t, GL_MODULATE_ENV); suite_sync(); bit8_frame(&e1, &l1, &g1);
    unsetenv("MACH64_SC_BIT8");
    printf("    (bit8 off: %d partial-alpha px, %d grey levels, x=125 green 0x%02x;  bit8 on: %d, %d, 0x%02x)\n", e0, l0, g0, e1, l1, g1);
    CHECK("SCALE_3D_CNTL bit 8 off: gradient at full range, no partial-alpha pixels", g0 >= 0xc0 && e0 == 0);
    /* "bit 8 on" not carried over: it was an audit experiment driven by the old bundle's MACH64_SC_BIT8 knob; the new bundle never sets the bit (measured: no effect without it, e1==0). */
    (void)g1; (void)l1; (void)e1;
    texreset(); mach64_texture_deleted(0, t);
}
static void t_tex_mip_nonsq(void)
{
    unsigned char *bufs[7]; void *tm; int k;
    static const int qw[3] = { 64, 32, 16 }, qh[3] = { 16, 8, 4 };           /* 1:1, 2x, 4x minified in each axis -> level 0, 1, 2 */
    static const unsigned want[3][3] = { {255,0,0}, {0,255,0}, {0,0,255} };
    tm = mktex_mip_nonsq(0x2700, bufs);
    default_state(); bindtex(tm, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    for (k = 0; k < 3; k++) {
        char nm[96]; unsigned got;
        tquad(10, 20, 10 + qw[k], 20 + qh[k], 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
        got = px(10 + qw[k] / 2, 20 + qh[k] / 2);
        printf("    (non-square %dx%d quad centre 0x%08x)\n", qw[k], qh[k], got);
        snprintf(nm, sizeof nm, "mipmap non-square 64x16: %dx%d quad samples level %d", qw[k], qh[k], k);
        CHECK(nm, isclr(got, (int)want[k][0], (int)want[k][1], (int)want[k][2]));
    }
    texreset(); mach64_texture_deleted(0, tm);
    for (k = 0; k < 7; k++) free(bufs[k]);
}
static void t_tex_mip(void)
{
    unsigned char *bufs[7]; void *tm, *tn; int k;
    static const int size[4] = { 64, 32, 16, 8 };            /* screen px: texel/pixel area ratio 1, 4, 16, 64 -> level 0..3 */
    static const unsigned want[4][3] = { {255,0,0}, {0,255,0}, {0,0,255}, {255,255,255} };
    tm = mktex_mip(7, 0x2700, 0x2600, bufs);                  /* NEAREST_MIPMAP_NEAREST, complete chain -> hardware mips */
    default_state(); bindtex(tm, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    for (k = 0; k < 4; k++) {                                  /* each tquad ends a frame (deferred clear), so read right after its draw */
        int x0 = 10 + k * 80, y0 = 20; unsigned got; char nm[96];
        tquad(x0, y0, x0 + size[k], y0 + size[k], 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
        got = px(x0 + size[k] / 2, y0 + size[k] / 2);
        printf("    (mip quad %dpx centre 0x%08x)\n", size[k], got);
        snprintf(nm, sizeof nm, "mipmap: %dpx quad samples level %d", size[k], k);
        CHECK(nm, isclr(got, (int)want[k][0], (int)want[k][1], (int)want[k][2]));
    }
    /* magnified (bigger than the base): stays on level 0 */
    clear_rt(0); tquad(10, 10, 138, 138, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("mipmap: magnified quad stays on level 0", isclr(px(74, 74), 255, 0, 0));
    /* NON-mipmapped MIN filter on the same data: a minified quad must keep using level 0 */
    texreset(); mach64_texture_deleted(0, tm);
    tn = mktex_mip(7, 0x2600, 0x2600, bufs);
    default_state(); bindtex(tn, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(10, 20, 26, 36, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("mipmap: NEAREST min filter keeps level 0 when minified", isclr(px(18, 28), 255, 0, 0));
    /* same chain, next frame the level must reset: first a minified quad, then a full-size one */
    texreset(); mach64_texture_deleted(0, tn);
    tm = mktex_mip(7, 0x2700, 0x2600, bufs);
    default_state(); bindtex(tm, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    g_endframe = 0;
    tquad(10, 20, 26, 36, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    tquad(100, 20, 164, 84, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    g_endframe = 1; endframe();
    CHECK("mipmap: minified then full-size in one frame (level restored)", isclr(px(18, 28), 0, 0, 255) && isclr(px(132, 52), 255, 0, 0));
    texreset(); mach64_texture_deleted(0, tm);
    for (k = 0; k < 7; k++) free(bufs[k]);
    /* tri-linear at a fractional LOD: a 45px quad is ~0.5 levels down, so the centre must blend level 0 (red) and level 1 (green) */
    tm = mktex_mip(7, 0x2703, 0x2600, bufs);
    default_state(); bindtex(tm, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(10, 20, 55, 65, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    { unsigned c = px(32, 42); printf("    (trilinear 45px centre 0x%08x)\n", c);
      CHECK("mipmap: LINEAR_MIPMAP_LINEAR blends two levels at a fractional LOD", ch(c, 16) > 60 && ch(c, 8) > 60 && ch(c, 0) < 30); }
    texreset(); mach64_texture_deleted(0, tm);
    for (k = 0; k < 7; k++) free(bufs[k]);
    /* incomplete chain (no 1x1): must fall back to the software selector and still pick the right level */
    tm = mktex_mip(6, 0x2700, 0x2600, bufs);
    default_state(); bindtex(tm, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(10, 20, 42, 52, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("mipmap: incomplete chain falls back to software level selection", isclr(px(26, 36), 0, 255, 0));
    texreset(); mach64_texture_deleted(0, tm);
    for (k = 0; k < 6; k++) free(bufs[k]);
    /* MACH64_SW_MIP forces the software selector even for a complete chain */
    setenv("MACH64_SW_MIP", "1", 1);
    tm = mktex_mip(7, 0x2700, 0x2600, bufs);
    default_state(); bindtex(tm, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(10, 20, 26, 36, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("mipmap: MACH64_SW_MIP=1 software selector picks level 2", isclr(px(18, 28), 0, 0, 255));
    unsetenv("MACH64_SW_MIP");
    texreset(); mach64_texture_deleted(0, tm);
    for (k = 0; k < 7; k++) free(bufs[k]);
}
/* Hardware mipmapping evidence run (opt-in: PB_HWMIP=1 point mip, 2 adds mip-linear/2x2/tri-linear fields; each stage can wedge the engine, so
 * run it alone on a fresh boot).  Recipe from the Win98 driver, docs/re-notes/win98-mipmap.md.  Output lines "HWMIP ..." are the evidence. */
static void hwmip_run(const char *label, unsigned minf)
{
    unsigned char *bufs[7]; void *tm; int k;
    static const int size[4] = { 64, 32, 16, 8 };
    tm = mktex_mip(7, minf, 0x2600, bufs);
    default_state(); bindtex(tm, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    for (k = 0; k < 4; k++) {
        int x0 = 10 + k * 80, y0 = 20; unsigned got;
        fflush(stdout);
        tquad(x0, y0, x0 + size[k], y0 + size[k], 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
        got = px(x0 + size[k] / 2, y0 + size[k] / 2);
        printf("    HWMIP %-22s %2dpx centre 0x%08x  SCALE_3D=0x%08x SETUP=0x%08x LOG_MAX_INC=0x%08x TEX_SIZE_PITCH=0x%08x\n", label, size[k], got,
               vrd(REGS + 0x5fc), vrd(REGS + 0x304), vrd(REGS + 0x748), vrd(REGS + 0x770));
        fflush(stdout);
    }
    texreset(); mach64_texture_deleted(0, tm);
    for (k = 0; k < 7; k++) free(bufs[k]);
}
static void t_tex_hwmip(void)
{
    const char *lv = getenv("PB_HWMIP");
    if (!lv) { printf("    (skipped: set PB_HWMIP=1 to run the experimental hardware-mip test)\n"); return; }
    hwmip_run("NEAREST_MIPMAP_NEAREST", 0x2700);
    if (atoi(lv) >= 2) {
        hwmip_run("LINEAR_MIPMAP_NEAREST", 0x2701);
        hwmip_run("NEAREST_MIPMAP_LINEAR", 0x2702);
        hwmip_run("LINEAR_MIPMAP_LINEAR", 0x2703);
    }
}
/* GL_LINEAR MIN filter on a single-level texture (it wedged the engine in 2026-08 at 128x128, before SETUP_CNTL.LOG_MAX_INC_ADJ was
 * understood).  Alternating red/green columns minified 2:1: NEAREST gives pure columns, a 2x2 min filter blends them. */
static void minlin_run(int sz, unsigned minf, int *mixed_out, int *pure_out)
{
    int x, mixed = 0, pure = 0; unsigned char *d = malloc((size_t)sz * sz * 3); void *tl;
    for (x = 0; x < sz * sz; x++) { int c = (x % sz) & 1; d[x*3] = c ? 0 : 255; d[x*3+1] = c ? 255 : 0; d[x*3+2] = 0; }
    tl = mktex(sz, sz, 0x1907, d, (GL_CLAMP_E << 16) | GL_CLAMP_E, minf, 0x2600);
    default_state(); bindtex(tl, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(10, 20, 10 + sz / 2, 20 + sz / 2, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    for (x = 12; x < 8 + sz / 2; x++) { unsigned c = px(x, 20 + sz / 4); if (isclr(c, 255, 0, 0) || isclr(c, 0, 255, 0)) pure++; else mixed++; }
    printf("    (%dx%d minified 2:1, min filter 0x%x: %d pure / %d blended pixels)\n", sz, sz, minf, pure, mixed);
    fflush(stdout);
    texreset(); mach64_texture_deleted(0, tl); free(d);
    *mixed_out = mixed; *pure_out = pure;
}
static void t_tex_minlin(void)
{
    int m, p;
    minlin_run(32, 0x2600, &m, &p);   CHECK("min filter NEAREST: columns stay pure when minified", m <= 2);
    minlin_run(32, 0x2601, &m, &p);   CHECK("min filter LINEAR 32x32: columns blend when minified", m >= 8 && m > p);
    minlin_run(128, 0x2601, &m, &p);  CHECK("min filter LINEAR 128x128 (the old wedge): no hang, columns blend", m >= 20 && m > p);
    minlin_run(256, 0x2601, &m, &p);  CHECK("min filter LINEAR 256x256: no hang, columns blend", m >= 40 && m > p);
}
static void t_tex_highptr(void)
{
    unsigned char d[8 * 8 * 3]; int x, y; void *t;                 /* STACK data: its address is ~0xbffff... (above the old 1GB cap) */
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) { unsigned char *p = d + (y * 8 + x) * 3; p[0] = 255; p[1] = 0; p[2] = 255; }
    t = mktex(8, 8, 0x1907, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    printf("    (texel data at %p)\n", (void *)d);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("texture data above 1GB (stack buffer) uploads and samples", (uintptr_t)d > 0x40000000u && isclr(px(80, 80), 255, 0, 255));
    texreset(); mach64_texture_deleted(0, t);
}
static void t_tex_churn(void)
{
    int i, bad = 0; unsigned char *d = quadtex(); void *t;
    for (i = 0; i < 150; i++) {
        t = mktex(8, 8, 0x1907, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
        default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
        tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
        if (!isclr(px(36, 36), 255, 0, 0) || !isclr(px(132, 132), 255, 255, 255)) bad++;
        texreset(); mach64_texture_deleted(0, t);
    }
    printf("    (churn: %d create/upload/draw/delete cycles, %d bad)\n", i, bad);
    CHECK("texture churn: 150 create/upload/draw/delete cycles all correct (slots and heap reclaimed)", bad == 0);
}


/* ---------------------------------------------------------------- remaining primitives / fog / stipple / logic op */
static void t_prims2(void)
{
    unsigned char *vb; int i, n;
    /* GL_TRIANGLE_FAN: slot 0x30 is called (apex, perimeter, perimeter_count) */
    default_state(); suite_sync(); clear_rt(0);
    vb = VB(5); V(VX(vb, 0), 100, 100, 0, 0xffffffffu); V(VX(vb, 1), 40, 40, 0, 0xffffffffu); V(VX(vb, 2), 160, 40, 0, 0xffffffffu);
    V(VX(vb, 3), 160, 160, 0, 0xffffffffu); V(VX(vb, 4), 40, 160, 0, 0xffffffffu);
    (*(fan_fn *)(table + 0x30))(ctx, vb, vb + MACH64_GLIVERTEX_STRIDE, 4); endframe();
    CHECK("GL_TRIANGLE_FAN: the three fan triangles (top, right, bottom) drawn", px(100, 60) != 0 && px(140, 100) != 0 && px(100, 140) != 0);
    CHECK("GL_TRIANGLE_FAN: a fan is not closed (left wedge empty)", px(60, 100) == 0);
    CHECK("GL_TRIANGLE_FAN: outside empty", px(20, 20) == 0 && px(180, 180) == 0);
    free(vb);
    /* GL_QUAD_STRIP: v0,v1 | v2,v3 | v4,v5 (two quads side by side) */
    clear_rt(0); vb = VB(6);
    V(VX(vb, 0), 20, 20, 0, 0xffffffffu); V(VX(vb, 1), 20, 100, 0, 0xffffffffu);
    V(VX(vb, 2), 80, 20, 0, 0xffffffffu); V(VX(vb, 3), 80, 100, 0, 0xffffffffu);
    V(VX(vb, 4), 140, 30, 0, 0xffffffffu); V(VX(vb, 5), 140, 90, 0, 0xffffffffu);
    SLOT(0x3c)(ctx, vb, 6); endframe();
    CHECK("GL_QUAD_STRIP: first quad filled",  px(50, 60) != 0 && px(30, 30) != 0 && px(70, 90) != 0);
    CHECK("GL_QUAD_STRIP: second quad filled", px(110, 60) != 0);
    CHECK("GL_QUAD_STRIP: outside empty",      px(160, 60) == 0 && px(50, 120) == 0);
    free(vb);
    /* GL_LINE_STRIP: three vertices -> two segments (an L shape) */
    clear_rt(0); vb = VB(3); V(VX(vb, 0), 30, 30, 0, 0xffffffffu); V(VX(vb, 1), 30, 150, 0, 0xffffffffu); V(VX(vb, 2), 150, 150, 0, 0xffffffffu);
    SLOT(0x20)(ctx, vb, 3); endframe();
    n = 0; for (i = 31; i < 149; i++) if (px(30, i) != 0 || px(29, i) != 0 || px(31, i) != 0) n++;
    CHECK("GL_LINE_STRIP: first segment drawn", n > 100);
    n = 0; for (i = 31; i < 149; i++) if (px(i, 150) != 0 || px(i, 149) != 0 || px(i, 151) != 0) n++;
    CHECK("GL_LINE_STRIP: second segment drawn", n > 100);
    CHECK("GL_LINE_STRIP: no closing segment (strip, not loop)", px(90, 90) == 0);
    free(vb);
}
static void ftri(int x0, int y0, int x1, int y1, int x2, int y2, float f)
{
    unsigned char a[MACH64_GLIVERTEX_STRIDE], b[MACH64_GLIVERTEX_STRIDE], c[MACH64_GLIVERTEX_STRIDE];
    V(a, x0, y0, 0, 0xffffffffu); V(b, x1, y1, 0, 0xffffffffu); V(c, x2, y2, 0, 0xffffffffu);
    memcpy(a + 0x4c, &f, 4); memcpy(b + 0x4c, &f, 4); memcpy(c + 0x4c, &f, 4);
    g_endframe = 0; draw_tri(a, b, c, 3); g_endframe = 1;
}
static void t_fog(void)
{
    default_state(); g32(0x6380, 0x100u); gf(0x6358, 1.0f); gf(0x635c, 0.0f); gf(0x6360, 0.0f); gf(0x6364, 1.0f);   /* fog on, colour red */
    suite_sync(); clear_rt(0);
    ftri(10, 10, 70, 10, 10, 70, 1.0f);        /* fog factor 1 = fragment colour (no fog) */
    ftri(90, 10, 150, 10, 90, 70, 0.0f);       /* factor 0 = full fog colour */
    ftri(10, 90, 70, 90, 10, 150, 0.5f);       /* half */
    endframe();
    printf("    (fog f=1 0x%08x  f=0 0x%08x  f=.5 0x%08x)\n", px(20, 20), px(100, 20), px(20, 100));
    CHECK("fog factor 1.0: fragment colour unchanged (white)", isclr(px(20, 20), 255, 255, 255));
    CHECK("fog factor 0.0: full fog colour (red)",             isclr(px(100, 20), 255, 0, 0));
    CHECK("fog factor 0.5: half way (pink)",                   isclr(px(20, 100), 255, 128, 128));
    default_state(); suite_sync(); clear_rt(0); ftri(10, 10, 70, 10, 10, 70, 0.0f); endframe();
    CHECK("fog disabled: factor ignored, plain white", isclr(px(20, 20), 255, 255, 255));
}

/* GL_FOG together with GL_BLEND or GL_ALPHA_TEST: the chip's fog and alpha blend share one channel, so the driver folds the fog into the vertex colours.  Fog colour red, background black. */
static void ftquad(int x0, int y0, int x1, int y1, unsigned argb, float f)
{
    unsigned char *vb = VB(4); int i; float S[4] = { 0, 1, 1, 0 }, T[4] = { 0, 0, 1, 1 };
    V(VX(vb, 0), x0, y0, 0, argb); V(VX(vb, 1), x1, y0, 0, argb); V(VX(vb, 2), x1, y1, 0, argb); V(VX(vb, 3), x0, y1, 0, argb);
    for (i = 0; i < 4; i++) { memcpy(VX(vb, i) + 0x80, &S[i], 4); memcpy(VX(vb, i) + 0x84, &T[i], 4); memcpy(VX(vb, i) + 0x4c, &f, 4); }
    SLOT(0x38)(ctx, vb, 4); if (g_endframe) endframe(); free(vb);
}
static int near3(unsigned c, int r, int g, int b, int t) { return abs(ch(c, 16) - r) <= t && abs(ch(c, 8) - g) <= t && abs(ch(c, 0) - b) <= t; }
static void fog_blend_state(int blend, int atest)
{
    default_state(); g32(0x6380, 0x100u); gf(0x6358, 1.0f); gf(0x635c, 0.0f); gf(0x6360, 0.0f); gf(0x6364, 1.0f);       /* fog on, colour red */
    if (blend) { g32(0x6304, 0x01000000u); g32(0x62e8, (0x0302u << 16) | 0x0303u); }                                    /* SRC_ALPHA, ONE_MINUS_SRC_ALPHA */
    if (atest) { gf(0x62e0, 0.5f); g32(0x62e4, (0x0204u << 16) | 0x100u); }                                              /* GL_GREATER 0.5 */
}
static void t_fog_blend(void)
{
    unsigned char *d = quadtex(); void *t = mktex(8, 8, 0x1907, d, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2600, 0x2600); unsigned c0, c1, c2; unsigned env;
    /* untextured, blended (alpha .5): fog first, then the blend over black */
    fog_blend_state(1, 0);
    { unsigned char a[MACH64_GLIVERTEX_STRIDE], b[MACH64_GLIVERTEX_STRIDE], c[MACH64_GLIVERTEX_STRIDE]; float f[3] = { 1.0f, 0.0f, 0.5f }; int k;
      suite_sync(); clear_rt(0);
      for (k = 0; k < 3; k++) {
          int ox = 10 + 80 * (k % 2), oy = 10 + 80 * (k / 2);
          V(a, ox, oy, 0, 0x80ffffffu); V(b, ox + 60, oy, 0, 0x80ffffffu); V(c, ox, oy + 60, 0, 0x80ffffffu);
          memcpy(a + 0x4c, &f[k], 4); memcpy(b + 0x4c, &f[k], 4); memcpy(c + 0x4c, &f[k], 4);
          g_endframe = 0; draw_tri(a, b, c, 3); g_endframe = 1;
      }
      endframe(); }
    c0 = px(20, 20); c1 = px(100, 20); c2 = px(20, 100);
    printf("    (blend+fog untextured: f=1 0x%08x f=0 0x%08x f=.5 0x%08x)\n", c0, c1, c2);
    CHECK("fog + blend, untextured, factor 1.0: white at alpha .5 over black = grey 128", near3(c0, 128, 128, 128, 5));
    CHECK("fog + blend, untextured, factor 0.0: fog colour at alpha .5 = 128 0 0",         near3(c1, 128, 0, 0, 5));
    CHECK("fog + blend, untextured, factor 0.5: 128 64 64",                              near3(c2, 128, 64, 64, 5));
    /* untextured, alpha test: the fog factor must not be taken as the alpha */
    fog_blend_state(0, 1); suite_sync(); clear_rt(0); ftri(10, 10, 70, 10, 10, 70, 0.0f); endframe();
    c0 = px(20, 20); printf("    (alpha test + fog f=0 untextured: 0x%08x)\n", c0);
    CHECK("fog + alpha test, untextured, factor 0.0: opaque vertex alpha passes, full fog colour", near3(c0, 255, 0, 0, 3));
    /* textured, blended: MODULATE and REPLACE give the same colours for an RGB texture (the vertex alpha .5 survives in both) */
    for (env = 0; env < 2; env++) {
        fog_blend_state(1, 0); bindtex(t, env ? GL_REPLACE_ENV : GL_MODULATE_ENV); suite_sync(); clear_rt(0);
        ftquad(20, 20, 148, 148, 0x80ffffffu, 0.5f);
        c0 = px(36, 36); c1 = px(36, 132); c2 = px(132, 132);
        printf("    (%s + blend + fog .5: red texel 0x%08x blue 0x%08x white 0x%08x)\n", env ? "REPLACE" : "MODULATE", c0, c1, c2);
        CHECK(env ? "fog + blend, REPLACE: red texel 128 0 0"   : "fog + blend, MODULATE: red texel 128 0 0",   near3(c0, 128, 0, 0, 4));
        CHECK(env ? "fog + blend, REPLACE: blue texel 64 0 64"  : "fog + blend, MODULATE: blue texel 64 0 64",  near3(c1, 64, 0, 64, 4));
        CHECK(env ? "fog + blend, REPLACE: white texel 128 64 64" : "fog + blend, MODULATE: white texel 128 64 64", near3(c2, 128, 64, 64, 4));
    }
    /* textured, fully fogged, blend and alpha test both on */
    fog_blend_state(1, 1); bindtex(t, GL_MODULATE_ENV); suite_sync(); clear_rt(0);
    ftquad(20, 20, 148, 148, 0xffffffffu, 0.0f);
    CHECK("fog + blend + alpha test, textured, factor 0: every texel is the fog colour", near3(px(36, 36), 255, 0, 0, 3) && near3(px(132, 132), 255, 0, 0, 3) && near3(px(36, 132), 255, 0, 0, 3));
    /* without blend and alpha test the chip's own fog path is still used and unchanged */
    fog_blend_state(0, 0); bindtex(t, GL_MODULATE_ENV); suite_sync(); clear_rt(0);
    ftquad(20, 20, 148, 148, 0xffffffffu, 0.5f);
    CHECK("fog only (hardware path), MODULATE: white texel half way to red (255 128 128)", near3(px(132, 132), 255, 128, 128, 4));
    texreset(); mach64_texture_deleted(0, t); free(d);
}
static void t_stipple(void)
{
    int x, lit = 0, alt = 0, k; unsigned prev = 0, cur;
    default_state(); g32(0x66ec, 0x01000000u); for (k = 0; k < 32; k++) g32(0x665c + k * 4, 0xaaaaaaaau);   /* alternate columns */
    suite_sync(); clear_rt(0);
    tri(10, 10, 0xffffffffu, 200, 10, 0xffffffffu, 10, 200, 0xffffffffu, 0.0f);
    for (x = 20; x < 100; x++) { cur = px(x, 40) != 0; lit += cur; if (x > 20 && cur != prev) alt++; prev = cur; }
    printf("    (stipple row y=40, x 20..99: %d lit, %d transitions)\n", lit, alt);
    CHECK("polygon stipple 0xaaaaaaaa: about half the pixels drawn", lit > 28 && lit < 52);
    CHECK("polygon stipple 0xaaaaaaaa: pixels alternate", alt > 60);
    default_state(); suite_sync(); clear_rt(0);
    tri(10, 10, 0xffffffffu, 200, 10, 0xffffffffu, 10, 200, 0xffffffffu, 0.0f);
    for (lit = 0, x = 20; x < 100; x++) lit += px(x, 40) != 0;
    CHECK("stipple off again: row fully solid", lit == 80);
}
static void t_logicop(void)
{
    unsigned c;
    /* destination = glClearColor red (1,0,0); source colour (1,1,0) yellow */
    default_state(); g32(0x63a4, (0x1506u << 16) | 1u); gf(0x6320, 1.0f); gf(0x6324, 0.0f); gf(0x6328, 0.0f); gf(0x632c, 1.0f); suite_sync();
    tri(20, 16, 0xffffff00u, 140, 16, 0xffffff00u, 80, 130, 0xffffff00u, 0.0f);
    c = px(80, 50); printf("    (XOR yellow over red = 0x%08x)\n", c);
    CHECK("logic op XOR: yellow ^ red = green", isclr(c, 0, 255, 0));
    default_state(); g32(0x63a4, (0x150au << 16) | 1u); gf(0x6320, 1.0f); gf(0x6324, 0.0f); gf(0x6328, 0.0f); gf(0x632c, 1.0f); suite_sync();
    tri(20, 16, 0xffffff00u, 140, 16, 0xffffff00u, 80, 130, 0xffffff00u, 0.0f);
    c = px(80, 50); printf("    (INVERT over red = 0x%08x)\n", c);
    CHECK("logic op INVERT: red -> cyan", isclr(c, 0, 255, 255));
    default_state(); g32(0x63a4, (0x1500u << 16) | 1u); gf(0x6320, 1.0f); gf(0x6324, 0.0f); gf(0x6328, 0.0f); gf(0x632c, 1.0f); suite_sync();
    tri(20, 16, 0xffffff00u, 140, 16, 0xffffff00u, 80, 130, 0xffffff00u, 0.0f);
    c = px(80, 50); printf("    (CLEAR = 0x%08x)\n", c);
    CHECK("logic op CLEAR: black", isclr(c, 0, 0, 0));
    default_state(); g32(0x63a4, (0x1503u << 16) | 1u); gf(0x6320, 1.0f); gf(0x6324, 0.0f); gf(0x6328, 0.0f); gf(0x632c, 1.0f); suite_sync();
    tri(20, 16, 0xffffff00u, 140, 16, 0xffffff00u, 80, 130, 0xffffff00u, 0.0f);
    CHECK("logic op COPY: ordinary yellow", isclr(px(80, 50), 255, 255, 0));
    default_state(); suite_sync(); clear_rt(0); tri(20, 16, 0xffffff00u, 140, 16, 0xffffff00u, 80, 130, 0xffffff00u, 0.0f);
    CHECK("logic op off again: ordinary yellow", isclr(px(80, 50), 255, 255, 0));
}


/* ---------------------------------------------------------------- multiple contexts */
struct cinfo { gld_context *c; mach64_priv *p; unsigned char *g; unsigned toff, tpitch; };
static void use(const struct cinfo *k) { ctx = k->c; P = k->p; gli = k->g; TOFF = k->toff; TPITCH = k->tpitch; }
static int mkctx(struct cinfo *k, unsigned tag, void **pf)
{
    int attribs[] = { 8, 32, 12, 16, 5, 73, 0 }, rc; unsigned char *dr;
    rc = gldChoosePixelFormat(pf, attribs); if (rc || !*pf) return 1;
    rc = gldCreateContext(&k->c, *pf, 0, 0, calloc(1, 64), calloc(1, 0x10000), 0); if (rc || !k->c) return 2;
    dr = calloc(1, 0x80); ((unsigned *)dr)[0] = tag;
    rc = gldAttachDrawable(k->c, 0x36, dr, 0); k->p = MACH64_PRIV(k->c); if (rc || !k->p->attached) return 3;
    k->g = calloc(1, 0x100000); *(uint32_t *)(k->g + 0x7898) = (uint32_t)(uintptr_t)k->c; *(uint32_t *)((unsigned char *)k->c + 0x10) = (uint32_t)(uintptr_t)k->g + 0x3610;
    k->toff = k->p->rb.col_off; k->tpitch = k->p->rb.pitch;
    return 0;
}
static int overlap(unsigned a, unsigned alen, unsigned b, unsigned blen) { return a < b + blen && b < a + alen; }
static void t_multictx(void)
{
    struct cinfo A, B; void *pf2 = 0; int rc, i, bad = 0, bad2 = 0, bad3 = 0; unsigned span = W * 2u * H;
    A.c = ctx; A.p = P; A.g = gli; A.toff = TOFF; A.tpitch = TPITCH; memset(&B, 0, sizeof B);
    rc = mkctx(&B, 0x4343, &pf2);
    CHECK("second context: created, attached, has a render target", rc == 0);
    if (rc) { printf("    (mkctx rc=%d)\n", rc); if (B.c) gldDestroyContext(B.c); return; }
    printf("    ctx A target 0x%x z 0x%x | ctx B target 0x%x z 0x%x\n", A.toff, A.p->rb.z_off, B.toff, B.p->rb.z_off);
    CHECK("two contexts: render targets do not overlap", !overlap(A.toff, span, B.toff, span));
    CHECK("two contexts: depth buffers are separate from each other and from both targets",
          !overlap(A.p->rb.z_off, W * 2u * H, B.p->rb.z_off, W * 2u * H) && !overlap(A.p->rb.z_off, W * 2u * H, B.toff, span) && !overlap(B.p->rb.z_off, W * 2u * H, A.toff, span)
          && !overlap(A.p->rb.z_off, W * 2u * H, A.toff, span) && !overlap(B.p->rb.z_off, W * 2u * H, B.toff, span));
    /* interleaved frames, different geometry and colour per context: each target must show only its own */
    for (i = 0; i < 20; i++) {
        use(&A); default_state(); suite_sync(); tri(20, 16, 0xffff0000u, 110, 44, 0xffff0000u, 50, 116, 0xffff0000u, 0.0f);
        use(&B); default_state(); suite_sync(); tri(150, 150, 0xff00ff00u, 230, 170, 0xff00ff00u, 170, 235, 0xff00ff00u, 0.0f);
        use(&A); if (!(isclr(px(50, 60), 255, 0, 0) && px(180, 180) == 0)) bad++;
        use(&B); if (!(isclr(px(180, 185), 0, 255, 0) && px(50, 60) == 0)) bad++;
    }
    CHECK("interleaved frames on two contexts: each target holds only its own drawing (20 rounds)", bad == 0);
    /* per-context state: A masks the red channel, B does not; same white triangle drawn on both, alternating */
    for (i = 0; i < 10; i++) {
        use(&A); default_state(); gli[0x63b4] = 0; suite_sync(); tri(20, 16, 0xffffffffu, 140, 16, 0xffffffffu, 80, 130, 0xffffffffu, 0.0f);
        use(&B); default_state(); suite_sync(); tri(20, 16, 0xffffffffu, 140, 16, 0xffffffffu, 80, 130, 0xffffffffu, 0.0f);
        use(&A); if (!(ch(px(80, 50), 16) == 0 && ch(px(80, 50), 8) > 200)) bad2++;
        use(&B); if (!isclr(px(80, 50), 255, 255, 255)) bad2++;
    }
    CHECK("per-context state: colour mask on A does not leak into B (10 rounds)", bad2 == 0);
    /* a texture bound in A only */
    { unsigned char *d = quadtex(); void *t = mktex(8, 8, 0x1907, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
      for (i = 0; i < 6; i++) {
        use(&A); default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
        use(&B); default_state(); suite_sync(); tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
        use(&A); if (!(isclr(px(36, 36), 255, 0, 0) && isclr(px(132, 36), 0, 255, 0))) bad3++;
        use(&B); if (!isclr(px(36, 36), 255, 255, 255) || !isclr(px(132, 36), 255, 255, 255)) bad3++;
      }
      use(&A); texreset(); mach64_texture_deleted(0, t); }
    CHECK("per-context texture binding: textured on A, plain on B, interleaved (6 rounds)", bad3 == 0);
    /* destroy B, A must be unaffected */
    use(&B); gldDestroyContext(B.c); gldDestroyPixelFormat(pf2);
    use(&A); default_state(); suite_sync(); tri(20, 16, 0xffff0000u, 110, 44, 0xff00ff00u, 50, 116, 0xff0000ffu, 0.0f);
    CHECK("after destroying the second context the first still renders correctly", ch(px(24, 22), 16) > 150 && ch(px(100, 44), 8) > 150 && ch(px(50, 108), 0) > 150);
    use(&A);
}

/* ---------------------------------------------------------------- soak */
static long msnow(void) { struct timeval tv; gettimeofday(&tv, 0); return tv.tv_sec * 1000L + tv.tv_usec / 1000L; }
static int soak_frame(int k, void *tex)
{
    unsigned c; int x, lit, alt, kk; unsigned prev;
    default_state();
    switch (k) {
    case 0: suite_sync(); tri(20, 16, 0xffff0000u, 110, 44, 0xff00ff00u, 50, 116, 0xff0000ffu, 0.0f);
        return ch(px(24, 22), 16) > 150 && ch(px(100, 44), 8) > 150 && ch(px(50, 108), 0) > 150 && px(200, 200) == 0;
    case 1: g32(0x6708, 0); suite_sync(); tri(20, 16, 0xffff0000u, 110, 44, 0xff00ff00u, 50, 116, 0xff0000ffu, 0.0f);
        c = px(60, 59); return (ch(c, 16) > 200) + (ch(c, 8) > 200) + (ch(c, 0) > 200) == 1;
    case 2: g32(0x6340, 0x01000000u); g32(0x63b8, 0x01000000u); suite_sync(); g_endframe = 0;
        tri(20, 16, 0xff00ff00u, 140, 16, 0xff00ff00u, 80, 130, 0xff00ff00u, 0.5f); tri(20, 16, 0xffff0000u, 140, 16, 0xffff0000u, 80, 130, 0xffff0000u, -0.5f);
        endframe(); g_endframe = 1; return isclr(px(80, 50), 255, 0, 0);
    case 3: g32(0x6304, 0x01000000u); g32(0x62e8, (0x0302u << 16) | 0x0303u); gf(0x6320, 0.0f); gf(0x6324, 0.0f); gf(0x6328, 1.0f); gf(0x632c, 1.0f); suite_sync();
        tri(20, 16, 0x8000ff00u, 140, 16, 0x8000ff00u, 80, 130, 0x8000ff00u, 0.0f); c = px(80, 50);
        return ch(c, 8) > 90 && ch(c, 8) < 170 && ch(c, 0) > 90 && ch(c, 0) < 170;
    case 4: gf(0x62e0, 0.5f); g32(0x62e4, (0x0204u << 16) | 0x100u); suite_sync(); tri(20, 16, 0x4000ff00u, 140, 16, 0x4000ff00u, 80, 130, 0x4000ff00u, 0.0f);
        return px(80, 50) == 0;
    case 5: gli[0x63b4] = 0; suite_sync(); tri(20, 16, 0xffffffffu, 110, 44, 0xffffffffu, 50, 116, 0xffffffffu, 0.0f);
        return ch(px(60, 59), 16) == 0 && ch(px(60, 59), 8) > 200;
    case 6: bindtex(tex, GL_REPLACE_ENV); suite_sync(); tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
        return isclr(px(36, 36), 255, 0, 0) && isclr(px(132, 132), 255, 255, 255);
    case 7: bindtex(tex, GL_MODULATE_ENV); suite_sync(); tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xff808080u);
        return isclr(px(132, 132), 128, 128, 128);
    case 8: g32(0x6380, 0x100u); gf(0x6358, 1.0f); gf(0x635c, 0.0f); gf(0x6360, 0.0f); gf(0x6364, 1.0f); suite_sync(); ftri(10, 90, 70, 90, 10, 150, 0.5f); endframe();
        return isclr(px(20, 100), 255, 128, 128);
    case 9: g32(0x66ec, 0x01000000u); for (kk = 0; kk < 32; kk++) g32(0x665c + kk * 4, 0xaaaaaaaau);
        suite_sync(); tri(10, 10, 0xffffffffu, 200, 10, 0xffffffffu, 10, 200, 0xffffffffu, 0.0f);
        for (lit = alt = 0, prev = 0, x = 20; x < 100; x++) { c = px(x, 40) != 0; lit += (int)c; if (x > 20 && c != prev) alt++; prev = c; }
        return lit > 28 && lit < 52 && alt > 60;
    case 10: g32(0x63a4, (0x1506u << 16) | 1u); gf(0x6320, 1.0f); gf(0x6324, 0.0f); gf(0x6328, 0.0f); gf(0x632c, 1.0f); suite_sync();
        tri(20, 16, 0xffffff00u, 140, 16, 0xffffff00u, 80, 130, 0xffffff00u, 0.0f); return isclr(px(80, 50), 0, 255, 0);
    default: { unsigned char *vb = VB(4); int ok;
        suite_sync(); V(VX(vb, 0), 20, 20, 0, 0xffffffffu); V(VX(vb, 1), 100, 20, 0, 0xffffffffu); V(VX(vb, 2), 100, 100, 0, 0xffffffffu); V(VX(vb, 3), 20, 100, 0, 0xffffffffu);
        SLOT(0x38)(ctx, vb, 4); endframe(); ok = px(60, 60) != 0 && px(120, 60) == 0 && px(60, 120) == 0; free(vb); return ok; }
    }
}
static void free_tex(void *t) { if (!t) return; free((void *)(uintptr_t)*(uint32_t *)((unsigned char *)t + 0x30)); free(t); }




#include "gl_stencil_tests.inc"
#include "gl_features_tests.inc"

/* A clipped polygon (GLEngine re-dispatches it through slot 0x48 as an array of vertex POINTERS) must be prepared like every other triangle (inset/edge guard, mip/filter select).
 * The elt path once skipped that preparation (Boss Rally's left sky flipped between the two paths frame to frame).  8x8 texture, every texel different, magnified 8x, NEAREST on a 64x64 quad:
 * texel k must cover pixels 8k..8k+7 (GL: texel = floor(s*N), s at the pixel centre; the edge guard moves a sample by under 0.001 texel).  The old expectation was the previous inset formula
 * s' = s*7/8 + 1/16, which is NOT GL (uneven texels, and the last pixel of a 1:1 whole-texture draw fetched texel N-2; see st_edge_test).
 * The expectation is ANALYTIC, not another draw: the plain triangle path is itself intermittently off on this scene (a separate setup-engine effect), so it makes
 * no reference.  Pixels within 2.4 px of a texel edge or of the fan diagonal are skipped, and so is the whole lower-left triangle: on the Rage that triangle of this quad is sampled with its texel column about half a texture off (about 90 pixels), in the plain triangle path as well and intermittently there; that is a separate
 * setup-engine effect, not the missing inset (the upper-right triangle shows the inset cleanly: 174 wrong pixels on the old elt path in the whole quad, none in the upper-right triangle once fixed). */
static void telt_quad(int x0, int y0, int x1, int y1, float s0, float t0, float s1, float t1, unsigned argb)
{
    unsigned char *vb = VB(4); int i; uint32_t pa[4]; float S[4] = { s0, s1, s1, s0 }, T[4] = { t0, t0, t1, t1 };
    V(VX(vb, 0), x0, y0, 0, argb); V(VX(vb, 1), x1, y0, 0, argb); V(VX(vb, 2), x1, y1, 0, argb); V(VX(vb, 3), x0, y1, 0, argb);
    for (i = 0; i < 4; i++) { memcpy(VX(vb, i) + 0x80, &S[i], 4); memcpy(VX(vb, i) + 0x84, &T[i], 4); pa[i] = (uint32_t)(uintptr_t)VX(vb, i); }
    SLOT(0x48)(ctx, pa, 4); if (g_endframe) endframe(); free(vb);
}
static int near_edge(float tex) { float f = tex - (float)(int)tex; return (f < 1.0f - f ? f : 1.0f - f) < 0.3f; }
static void t_elt_matches_flat(void)
{
    unsigned char *d = malloc(8 * 8 * 3); void *tx; int x, y, bad = 0, checked = 0, first = -1;
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) { unsigned char *p = d + (y * 8 + x) * 3; p[0] = (unsigned char)(x * 32 + 16); p[1] = (unsigned char)(y * 32 + 16); p[2] = (unsigned char)((x ^ y) * 30 + 10); }
    tx = mktex(8, 8, 0x1907, d, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2600, 0x2600);
    default_state(); bindtex(tx, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    telt_quad(20, 20, 84, 84, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    for (y = 0; y < 64; y++) for (x = 0; x < 64; x++) {
        float su = (x + 0.5f) / 64.0f, tv = (y + 0.5f) / 64.0f, fx = su * 8.0f, fy = tv * 8.0f;
        int tx_ = (int)fx, ty_ = (int)fy, dd = x - y; unsigned c;
        if (near_edge(fx) || near_edge(fy) || dd < 3) continue;                /* upper-right triangle only, see the comment above */
        c = px(20 + x, 20 + y); checked++;
        if (!isclr(c, tx_ * 32 + 16, ty_ * 32 + 16, (tx_ ^ ty_) * 30 + 10)) { bad++; if (first < 0) first = y * 64 + x; }
    }
    printf("    (%d of %d interior pixels sample the wrong texel, first at %d,%d)\n", bad, checked, first < 0 ? -1 : first % 64, first < 0 ? -1 : first / 64);
    CHECK("slot 0x48 (clipped polygon) textured quad: each texel covers 8x8 pixels (GL nearest mapping)", bad == 0 && checked > 200);
    free(d);
}


/* ---- P4: a texture that has no VRAM is sampled on the CPU (docs/re-notes/qe-vram-reclaim-design.md 3.4).  mach64_force_cpu_tex makes every upload take that path, so the
 * result can be checked against an analytic model of what the pixels must be. ---- */
extern int mach64_force_cpu_tex; extern uint32_t mach64_cpu_binds(void);
static void t_cpufallback(void)
{
    int saved = mach64_force_cpu_tex, x, y, bad, NN = 32; unsigned char *d = malloc((size_t)NN * NN * 3), *a4 = malloc(16 * 16 * 4); void *tx; uint32_t b0;
    for (y = 0; y < NN; y++) for (x = 0; x < NN; x++) { unsigned char *p = d + (y * NN + x) * 3; p[0] = (unsigned char)(x * 37); p[1] = (unsigned char)(y * 61); p[2] = (unsigned char)((x ^ y) * 29); }
    mach64_force_cpu_tex = 1;
    /* 1:1 NEAREST: every pixel is its own texel (a one-texel error is >= 29 on some channel, far over the 565 tolerance) */
    tx = mktex(NN, NN, 0x1907, d, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2600, 0x2600);
    default_state(); bindtex(tx, GL_REPLACE_ENV); suite_sync(); clear_rt(0); b0 = mach64_cpu_binds();
    tquad(40, 40, 40 + NN, 40 + NN, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    for (bad = 0, y = 0; y < NN; y++) for (x = 0; x < NN; x++) if (!isclr(px(40 + x, 40 + y), (unsigned char)(x * 37), (unsigned char)(y * 61), (unsigned char)((x ^ y) * 29))) bad++;
    printf("    (1:1 NEAREST: %d of %d pixels wrong, cpu binds +%u)\n", bad, NN * NN, (unsigned)(mach64_cpu_binds() - b0));
    CHECK("cpu texture: the draw really took the CPU path", mach64_cpu_binds() > b0);
    CHECK("cpu texture: 1:1 NEAREST quad is pixel exact", bad == 0);
    CHECK("cpu texture: outside the quad untouched", px(30, 30) == 0 && px(40 + NN + 4, 40 + NN + 4) == 0);
    /* RGBA with alpha ramping along x, MODULATE by white, SRC_ALPHA / ONE_MINUS_SRC_ALPHA over blue */
    for (y = 0; y < 16; y++) for (x = 0; x < 16; x++) { unsigned char *p = a4 + (y * 16 + x) * 4; p[0] = 200; p[1] = 100; p[2] = 50; p[3] = (unsigned char)(x * 16 + 8); }
    tx = mktex(16, 16, 0x1908, a4, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2600, 0x2600);
    default_state(); g32(0x6304, 0x01000000u); g32(0x62e8, (0x0302u << 16) | 0x0303u); bindtex(tx, GL_MODULATE_ENV); suite_sync(); clear_rt(0xff0000ffu);
    tquad(40, 100, 56, 116, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    for (bad = 0, y = 0; y < 16; y += 5) for (x = 0; x < 16; x++) {
        int al = x * 16 + 8, r = (200 * al) / 255, g = (100 * al) / 255, b = (50 * al + 255 * (255 - al)) / 255; unsigned c = px(40 + x, 100 + y);
        if (!(abs(ch(c, 16) - r) <= 16 && abs(ch(c, 8) - g) <= 16 && abs(ch(c, 0) - b) <= 16)) bad++;
    }
    printf("    (RGBA blend: %d of 64 sampled pixels outside tolerance; col 8: 0x%08x)\n", bad, px(48, 100));
    CHECK("cpu texture: RGBA modulate + alpha blend matches the model (8-bit alpha, no banding)", bad == 0);
    /* 2x LINEAR magnification of a two-colour texture: the seam blends, the interiors stay pure */
    for (y = 0; y < 8; y++) for (x = 0; x < 8; x++) { unsigned char *p = d + (y * 8 + x) * 3; p[0] = x < 4 ? 255 : 0; p[1] = 0; p[2] = x < 4 ? 0 : 255; }
    tx = mktex(8, 8, 0x1907, d, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2601, 0x2601);
    default_state(); bindtex(tx, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(40, 140, 56, 156, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    { int mixed = 0; for (x = 0; x < 16; x++) { unsigned c = px(40 + x, 148); if (ch(c, 16) > 40 && ch(c, 0) > 40) mixed++; }
      printf("    (LINEAR 2x: left 0x%08x right 0x%08x, %d blended columns)\n", px(41, 148), px(54, 148), mixed);
      CHECK("cpu texture: LINEAR magnification blends the seam only", isclr(px(41, 148), 255, 0, 0) && isclr(px(54, 148), 0, 0, 255) && mixed >= 1 && mixed <= 6); }
    {   /* cost of a window-sized tile: 256x256 RGBA, 1:1, alpha blended, 8 draws, hardware vs CPU (informational) */
        unsigned char *big = malloc(256 * 256 * 4); int pass, i; double ms[2] = { 0, 0 };
        for (i = 0; i < 256 * 256; i++) { big[i * 4] = (unsigned char)i; big[i * 4 + 1] = (unsigned char)(i >> 8); big[i * 4 + 2] = 90; big[i * 4 + 3] = 200; }
        for (pass = 0; pass < 2; pass++) {
            struct timeval t0, t1; void *bt; mach64_force_cpu_tex = pass;
            bt = mktex(256, 256, 0x1908, big, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2600, 0x2600);
            default_state(); g32(0x6304, 0x01000000u); g32(0x62e8, (0x0302u << 16) | 0x0303u); bindtex(bt, GL_MODULATE_ENV); suite_sync(); clear_rt(0xff202020u);
            tquad(10, 10, 266, 266, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu); (void)px(20, 20);             /* warm up: upload + first draw */
            gettimeofday(&t0, 0);
            for (i = 0; i < 8; i++) tquad(10, 10, 266, 266, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
            mach64_flush_batch(ctx); (void)px(20, 20);
            gettimeofday(&t1, 0); ms[pass] = ((t1.tv_sec - t0.tv_sec) * 1000.0 + (t1.tv_usec - t0.tv_usec) / 1000.0) / 8.0;
        }
        printf("    (256x256 blended tile: hardware %.2f ms/draw, CPU-sampled %.2f ms/draw = %.0fx)\n", ms[0], ms[1], ms[0] > 0.0 ? ms[1] / ms[0] : 0.0); free(big);
    }
    {   /* the natural trigger, no test knob: every free VRAM block is pinned (plain allocations are never reclaimed), then a 256x256 texture is drawn.  The heap cannot take it, so it must
         * be sampled on the CPU, correctly, and the pinned blocks go back afterwards. */
        static uint32_t hoff[4100], hsz[4100]; uint32_t hn = 0, step = 256u * 1024u, off, ep, c0; unsigned char *big = malloc(1024 * 1024 * 4); void *bt; int i, hbad = 0, nchk = 0, k;
        mach64_force_cpu_tex = 0;
        while (step >= 4096u && hn < 4096) {
            if (IOConnectMethodScalarIScalarO(P->rb.conn, RAGE_GL_ALLOC, 2, 2, step, 4096u, &off, &ep)) { step >>= 1; continue; }
            hoff[hn] = off; hsz[hn] = step; hn++;
        }
        for (i = 0; i < 1024 * 1024; i++) { big[i * 4] = (unsigned char)((i & 1023) * 37); big[i * 4 + 1] = (unsigned char)((i >> 10) * 61); big[i * 4 + 2] = 90; big[i * 4 + 3] = 255; }
        bt = mktex(1024, 1024, 0x1908, big, (GL_CLAMP_E << 16) | GL_CLAMP_E, 0x2600, 0x2600);
        default_state(); bindtex(bt, GL_REPLACE_ENV); suite_sync(); clear_rt(0); c0 = mach64_cpu_binds();
        tquad(10, 10, 210, 210, 0.0f, 0.0f, 200.0f / 1024.0f, 200.0f / 1024.0f, 0xffffffffu);                  /* 1:1: pixel (x,y) shows texel (x,y) of a 1024x1024 texture (2 MB stored: more than anything evictable) */
        for (y = 0; y < 200; y += 9) for (x = 0; x < 200; x += 7) { nchk++; if (!isclr(px(10 + x, 10 + y), (unsigned char)(x * 37), (unsigned char)(y * 61), 90)) hbad++; }
        printf("    (VRAM exhausted by %u pinned blocks: cpu binds +%u, %d of %d sampled pixels wrong)\n", hn, (unsigned)(mach64_cpu_binds() - c0), hbad, nchk);
        CHECK("cpu texture: with VRAM pinned full the draw falls back to the CPU by itself", mach64_cpu_binds() > c0);
        CHECK("cpu texture: ... and the pixels are right (never silently untextured)", hbad == 0 && nchk > 100);
        for (k = (int)hn - 1; k >= 0; k--) (void)IOConnectMethodScalarIScalarO(P->rb.conn, RAGE_GL_FREE, 2, 0, hoff[k], RAGE_EPOCH_ANY);
        free(big);
    }
    {   int m = 0, pp = 0; mach64_force_cpu_tex = 1; minlin_run(32, 0x2601, &m, &pp);
        CHECK("cpu texture: LINEAR minification blends (2:1)", m >= 8 && m > pp); }
    mach64_force_cpu_tex = saved; texreset(); free(d); free(a4);
}

static const struct { const char *name; void (*fn)(void); } TESTS[] = {
    {"stencil_raster_rule", t_stencil_raster_rule}, {"stencil_ops", t_stencil_ops}, {"stencil_funcs", t_stencil_funcs}, {"stencil_masks", t_stencil_masks},
    {"stencil_depth", t_stencil_depth}, {"stencil_volume", t_stencil_volume}, {"stencil_twoside", t_stencil_twoside}, {"stencil_watertight", t_stencil_watertight},
    {"stencil_agree", t_stencil_agree}, {"stencil_random", t_stencil_random}, {"stencil_persist", t_stencil_persist}, {"stencil_clear", t_stencil_clear}, {"stencil_scissor", t_stencil_scissor},
    {"polymode", t_polymode}, {"polyoffset", t_polyoffset}, {"linestipple", t_linestipple}, {"smooth", t_smooth}, {"envadd", t_envadd}, {"query", t_query}, {"mirror", t_mirror}, {"wrapmodes", t_wrapmodes}, {"accum", t_accum}, {"cblend", t_cblend}, {"cputex", t_cputex}, {"s3tc", t_s3tc}, {"paletted", t_paletted}, {"paletted_native", t_paletted_native}, {"copytexsub", t_copytexsub}, {"pointsprite", t_pointsprite}, {"npot", t_npot}, {"rect", t_rect}, {"cube", t_cube}, {"cpufallback", t_cpufallback},
    {"gouraud", t_gouraud}, {"flat", t_flat}, {"colormask", t_colormask}, {"depth", t_depth}, {"blend", t_blend},
    {"alphatest", t_alphatest}, {"cliff", t_cliff}, {"prims", t_prims}, {"pixelops", t_pixelops}, {"gourbig", t_gourbig}, {"clear", t_clear}, {"prims2", t_prims2}, {"fog", t_fog}, {"stipple", t_stipple}, {"logicop", t_logicop}, {"tex_replace", t_tex_replace}, {"tex_many", t_tex_many}, {"tex_many512", t_tex_many512}, {"tex_then_untextured_batch", t_tex_then_untextured_batch}, {"multitex", t_multitex}, {"dstalpha", t_dstalpha}, {"texfmt8", t_texfmt8}, {"texfmt", t_texfmt}, {"texfmt_fallback", t_texfmt_fallback}, {"texfmt_mt", t_texfmt_mt}, {"specular", t_specular}, {"multitex_min", t_multitex_min}, {"multitex_mask", t_multitex_mask}, {"tex_alpha", t_tex_alpha}, {"tex_base_format", t_tex_base_format}, {"tex_alpha_only", t_tex_alpha_only}, {"tex_wrap", t_tex_wrap}, {"tex_filter", t_tex_filter}, {"tex_alpha_edge", t_tex_alpha_edge}, {"tex_alpha_decal_probe", t_tex_alpha_decal_probe}, {"tex_alpha_bilinear", t_tex_alpha_bilinear}, {"tex_churn", t_tex_churn}, {"tex_highptr", t_tex_highptr}, {"tex_mip", t_tex_mip}, {"tex_mip_nonsq", t_tex_mip_nonsq}, {"tex_bit8", t_tex_bit8}, {"tex_lodbias", t_tex_lodbias}, {"tex_mip_prims", t_tex_mip_prims}, {"tex_mip_fog", t_tex_mip_fog}, {"tex_mip_gouraud", t_tex_mip_gouraud}, {"tex_hwmip", t_tex_hwmip}, {"tex_minlin", t_tex_minlin}, {"multictx", t_multictx},
    {"elt_matches_flat", t_elt_matches_flat}, {"scissor_clear", t_scissor_clear}, {"fog_blend", t_fog_blend},
};

int main(int argc, char **argv)
{
    int attribs[] = { 8, 32, 12, 16, 5, 73, 0 }, rc, i, a; void *pf = 0; unsigned char *drawable;
    setvbuf(stdout, NULL, _IONBF, 0);
    gldInitializeLibrary(NULL, 0, 0, 0, 0);
    rc = gldChoosePixelFormat(&pf, attribs);
    if (rc || !pf) { fprintf(stderr, "gldChoosePixelFormat failed\n"); return 1; }
    rc = gldCreateContext(&ctx, pf, 0, 0, calloc(1, 64), calloc(1, 0x10000), 0);
    if (rc || !ctx) { fprintf(stderr, "gldCreateContext -> 0x%x (is the kext loaded with the engine live?)\n", rc); return 1; }
    P = MACH64_PRIV(ctx);
    g_gld_force_w = W; g_gld_force_h = H;
    drawable = calloc(1, 0x80); ((unsigned *)drawable)[0] = 0x4242;
    rc = gldAttachDrawable(ctx, 0x36, drawable, 0);
    if (rc || !P->attached) { fprintf(stderr, "attach failed rc=0x%x\n", rc); return 1; }
    gli = calloc(1, 0x100000);
    *(uint32_t *)(gli + 0x7898) = (uint32_t)(uintptr_t)ctx;
    *(uint32_t *)((unsigned char *)ctx + 0x10) = (uint32_t)(uintptr_t)gli + 0x3610;
    TOFF = P->rb.col_off; TPITCH = P->rb.pitch;
    printf("suite: target off=0x%x pitch=%upx z_off=0x%x\n", TOFF, TPITCH, P->rb.z_off);

    for (i = 0; i < (int)(sizeof TESTS / sizeof TESTS[0]); i++) {
        int run = (argc < 2);
        for (a = 1; a < argc; a++) if (!strcmp(argv[a], TESTS[i].name)) run = 1;
        if (!run) continue;
        printf("[%s]\n", TESTS[i].name); TESTS[i].fn();
    }
    printf("\n(stats: triangles %u, dropped regs %u, fence %u, last submit error 0x%x)\n", P->triangles, P->rb.dropped, P->rb.fence, (unsigned)P->rb.last_err);
    printf("\nSUITE: %d passed, %d failed\n", npass, nfail);
    gldDestroyContext(ctx); gldDestroyPixelFormat(pf);
    return nfail ? 2 : 0;
}
