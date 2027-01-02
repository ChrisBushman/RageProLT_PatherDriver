/*
 * gld_prims.c - render-slot bodies: decompose GL primitives into triangles and
 * push them through the proven mach64_draw_triangle path.
 *
 * GLEngine calls these through the dispatch table (installed by gldUpdateDispatch)
 * as f(ctx, verts, count), where `verts` is the first of `count` incoming gli
 * vertices at stride 0x100.  The incoming vertex already carries X_Y/ARGB/Z
 * pre-packed to hardware format (recovered from ATIRage128GLDriver, slot 0x28 --
 * see docs/re-notes/gld-layer.md), so mach64_read_vertex is mostly a field copy.
 *
 * The mach64 setup engine is triangle-oriented, so every primitive is decomposed
 * to triangles: strips/fans/quads/polygons tessellate directly, and the point/line
 * family expands to quads (draw_point -> size x size quad, draw_line -> width-2
 * quad) fed through the same mach64_draw_triangle path.  ALL GL primitive modes are
 * implemented and wired (gld_dispatch.c): POINTS/LINES/LINE_STRIP/LINE_LOOP and the
 * clipped elt_points/elt_lines/elt_tris vectors, in addition to the triangle family.
 * (Point size / line width come from the gli -- GLI_POINT_SIZE / GLI_LINE_WIDTH.)
 */
#include "gld.h"
#include "rage_priv.h"
#include <unistd.h>
#include <stdio.h>

/* incoming gli-vertex field offsets (recovered) */
#define VOFF_S     0x00
#define VOFF_T     0x04
#define VOFF_W     0x08
#define VOFF_SPEC  0x0c
#define VOFF_XY    0x30
#define VOFF_ARGB  0x34
#define VOFF_Z     0x38

/* Recovered gli-vertex layout (dumped live from GLEngine, 0x100 stride):
 *   +0x00 float screen X   +0x04 float screen Y (window coords, y-up)
 *   +0x08 float screen Z   +0x0c float W
 *   +0x10..0x1c clip/NDC coords   +0x30/34/38 float R/G/B   +0x3c float A
 * Convert to our hardware vertex: pack screen X/Y (flip Y to top-down FB) and
 * fold the float color to 0x00RRGGBB. */
#define GVOFF_X    0x00
#define GVOFF_Y    0x04
#define GVOFF_Z    0x08
#define GVOFF_W    0x0c
#define GVOFF_R    0x30
#define GVOFF_G    0x34
#define GVOFF_B    0x38

static uint32_t chan(float f){ return rage_f2byte(gld_bits(f)); }

/* GL_ADD texture env: the chip's specular add happens after texturing, so the primary colour (plus any real specular) goes there and the diffuse colour
 * is white: texel * 1 + primary. */
static inline void env_add_fold(m64_vertex *o)
{
    uint32_t r = ((o->argb >> 16) & 0xff) + ((o->spec_argb >> 16) & 0xff), g = ((o->argb >> 8) & 0xff) + ((o->spec_argb >> 8) & 0xff), b = (o->argb & 0xff) + (o->spec_argb & 0xff);
    if (r > 255) r = 255; if (g > 255) g = 255; if (b > 255) b = 255;
    o->spec_argb = (o->spec_argb & 0xff000000u) | (r << 16) | (g << 8) | b;
    o->argb |= 0x00ffffffu;
}
void mach64_read_vertex(const void *vp, m64_vertex *o, m64_org fb_h)
{
    const unsigned char *v = (const unsigned char *)vp;
    float x = *(const float *)(v + GVOFF_X);
    float y = *(const float *)(v + GVOFF_Y);
    float w = *(const float *)(v + GVOFF_W);
    /* Depth for the Z buffer.  The screen-Z slot (+0x08) is 0 (GLEngine's window depth range
     * is degenerate for our surface), so derive it from +0x18.  +0x18 is CLIP-space z
     * (pre-perspective-divide); the true NDC z is clip_z / w = clip_z * (1/w), and +0x0c
     * holds 1/w.  (This used to treat +0x18 as NDC z directly -- correct for 2D/ortho where
     * w=1, but in perspective it left z well outside [-1,1] so depth clamped to the far plane
     * across much of the scene -> everything at max Z -> Z-fighting that flickered once a
     * textured cube rotated.)  window z = ndc_z*0.5 + 0.5 (default depth range). */
    float rw = (w != 0.0f) ? 1.0f / w : 1.0f;       /* shared by every texcoord pair below (fdivs is ~17 cycles on the G3) */
    float ndcz  = *(const float *)(v + 0x18) * w;   /* w == 1/w_clip (from +0x0c) */
    float depth = ndcz * 0.5f + 0.5f;
    if (mach64_zforce >= 0.0f) depth = mach64_zforce;       /* stencil emulation: constant depth */
    /* colour: the four raw words against the previous vertex's (flat-shaded and shared-colour meshes repeat them); same conversion on a miss */
    static uint32_t c_a, c_r, c_g, c_b, c_argb; static int c_ok;
    uint32_t wa = *(const uint32_t *)(v + 0x3c), wr = *(const uint32_t *)(v + GVOFF_R), wg = *(const uint32_t *)(v + GVOFF_G), wb_ = *(const uint32_t *)(v + GVOFF_B), argb;
    if (c_ok && wa == c_a && wr == c_r && wg == c_g && wb_ == c_b) argb = c_argb;
    else { argb = (rage_f2byte(wa) << 24) | (rage_f2byte(wr) << 16) | (rage_f2byte(wg) << 8) | rage_f2byte(wb_); c_a = wa; c_r = wr; c_g = wg; c_b = wb_; c_argb = argb; c_ok = 1; }
    if (mach64_black_rgb) argb &= 0xff000000u;
    mach64_pack_vertex(o, x + fb_h.ox, fb_h.fh - y, depth, w, argb);  /* GL y-up -> FB y-down */
    /* Per-vertex texcoords.  GLEngine hands us PERSPECTIVE-PREMULTIPLIED coords: +0x80/+0x84
     * hold S/w and T/w, and +0x0c holds 1/w (HW-proven via the cube test).  But the mach64
     * setup engine (with TEX_ST_DIRECT clear, our config) expects RAW S,T and does the
     * perspective divide itself -- address = interp(S*W)/interp(W) with W = 1/w -- so feeding
     * it the already-divided S/w makes it divide TWICE (address = S/w) and the texture warps
     * with perspective.  Un-premultiply here: raw S = (S/w)/(1/w).  (2D was immune: w=1.)
     * pack_vertex already put W = 1/w (from +0x0c) into o->w for the engine's divide. */
    {   float sw = *(const float *)(v + mach64_tex_vofs[0]);        /* S/w (unit 0: +0x80) */
        float tw = *(const float *)(v + mach64_tex_vofs[0] + 4);    /* T/w */
        float rs = sw * rw * mach64_tex_mscale[0] + mach64_tex_mbias[0];    /* w == 1/w_clip (from +0x0c) -> raw S = (S/w)/w; one reciprocal per vertex instead of a divide per coordinate */
        float rt = tw * rw * mach64_tex_mscale[1] + mach64_tex_mbias[1];
        __builtin_memcpy(&o->s, &rs, 4);
        __builtin_memcpy(&o->t, &rt, 4);
        if (mach64_tex_cube) { float rr = *(const float *)(v + mach64_tex_vofs[0] + 8) * rw; __builtin_memcpy(&o->r, &rr, 4); }
    }
    /* Secondary texture unit (ARB_multitexture): same gli vertex, coordinates one unit stride (0x10) further on (+0x90/+0x94; the Rage128 driver
     * copies exactly these fields), un-premultiplied by the same 1/w.  The hardware has ONE W per vertex plus SECONDARY_W, both = 1/w. */
    if (mach64_tex_vofs[1]) {
        float sw = *(const float *)(v + mach64_tex_vofs[1]), tw = *(const float *)(v + mach64_tex_vofs[1] + 4);
        float rs = sw * rw * mach64_tex_mscale2[0] + mach64_tex_mbias2[0], rt = tw * rw * mach64_tex_mscale2[1] + mach64_tex_mbias2[1];
        __builtin_memcpy(&o->s2, &rs, 4); __builtin_memcpy(&o->t2, &rt, 4); o->w2 = o->w;
    }
    /* GL_FOG: the LT Pro sources the interpolated fog factor from the SPECULAR alpha
     * (VERTEX_SPEC_ARGB[31:24]) -- NOT the primary vertex alpha the Rage128 reference
     * driver assumes (HW-proven inert here).  The per-vertex fog factor is at gli-vtx
     * +0x4c; the fog blend (fragment vs DP_FOG_CLR) is armed by SCALE_3D_CNTL
     * ALPHA_FOG_EN=FOG (bit12) in mach64_apply_fog.  mach64_fog_on is set per-draw by
     * mach64_bind_texture. */
    if (mach64_fog_on || mach64_fog_cpu) o->spec_argb = chan(*(const float *)(v + 0x4c)) << 24;
    if (mach64_spec_mode) {   /* separate specular colour: R,G,B floats at +0x50/+0x54/+0x58 (observed from real GLEngine with lighting on: +0x40 still holds the eye-space normal, +0x50 the lit specular) */
        uint32_t sr = chan(*(const float *)(v + 0x50)), sg = chan(*(const float *)(v + 0x54)), sb = chan(*(const float *)(v + 0x58));
        if (mach64_spec_mode == 1) o->spec_argb |= (sr << 16) | (sg << 8) | sb;          /* hardware adds it after texturing */
        else {                                                                         /* untextured: the hardware only adds it to textured pixels -> fold into the colour */
            uint32_t r = ((o->argb >> 16) & 0xff) + sr, gg = ((o->argb >> 8) & 0xff) + sg, b = (o->argb & 0xff) + sb;
            if (r > 255) r = 255; if (gg > 255) gg = 255; if (b > 255) b = 255;
            o->argb = (o->argb & 0xff000000u) | (r << 16) | (gg << 8) | b;
        }
    }
    if (mach64_env_add) env_add_fold(o);
}

#define VTX(base, i)  ((const void *)((const unsigned char *)(base) + (i) * MACH64_GLIVERTEX_STRIDE))

static inline void m64_inset(int n, float *scale, float *bias)
{
    /* Edge guard, NOT a texel-centre remap.  The chip interpolates S/T with a bias of about -1 LSB of a 16-bit fraction (2^-16 of the 0..1 range):
     * a sample exactly at s/t = 0 wraps to the last texel under REPEAT (the 1px line the guard was first added for).  The old remap
     * s' = s*(w-1)/w + 0.5/w also fixed that, but it moves the sample by (0.5 - s) texels -- onto a texel boundary at both ends of the texture -- so with
     * the bias the last N^2/65536 texels (1 @256, 4 @512, 16 @1024) of any sub-rectangle draw (an atlas sprite 1:1) fetched the PREVIOUS texel, and a
     * magnified draw at the texture ends was off by up to half a texel (proved on the Rage LT Pro with tools/ragegl/st_edge_test).
     * A constant 2-LSB guard keeps s' in [e, 1-e] (no wrap at either end) and moves a sample by at most n*2^-15 texel (0.03 at 1024). */
    const float e = 1.0f / 32768.0f;
    (void)n;
    *scale = 1.0f - 2.0f * e;
    *bias = e;
}

/* Pack an m64_vertex at gli-screen (gx,gy), taking colour/depth/w from vp.
 * Used to expand points/lines into quads (the mach64 setup engine only does
 * triangles), same y-flip + colour fold as mach64_read_vertex. */
static void pack_at(const void *vp, float gx, float gy, m64_org fb_h, m64_vertex *o,
                    int tex_w, int tex_h)
{
    const unsigned char *v = (const unsigned char *)vp;
    float w     = *(const float *)(v + GVOFF_W);              /* 1/w_clip */
    float depth = *(const float *)(v + 0x18) * w * 0.5f + 0.5f + mach64_zbias; /* clip_z*(1/w) -> NDC -> [0,1] */
    uint32_t argb = (chan(*(const float *)(v + 0x3c)) << 24)          /* vertex alpha: blended points/lines need it */
                  | (chan(*(const float *)(v + GVOFF_R)) << 16)
                  | (chan(*(const float *)(v + GVOFF_G)) <<  8)
                  |  chan(*(const float *)(v + GVOFF_B));
    mach64_pack_vertex(o, gx + fb_h.ox, fb_h.fh - gy, depth, w, argb);   /* zeros o->s/o->t */
    /* Per-vertex texcoords, so a TEXTURED point/line samples the vertex's texcoord rather
     * than texel (0,0).  GLEngine stores S/w,T/w at +0x80/+0x84 and 1/w at +0x0c (= w here),
     * so un-premultiply to raw S,T -- same as mach64_read_vertex.  draw_point passes the same
     * vertex for all 4 quad corners (uniform texcoord across the point); draw_line passes each
     * endpoint (the scaler interpolates the texture along the line). */
    {   float sw = *(const float *)(v + mach64_tex_vofs[0]), tw = *(const float *)(v + mach64_tex_vofs[0] + 4);
        float rs = ((w != 0.0f) ? sw / w : sw) * mach64_tex_mscale[0] + mach64_tex_mbias[0], rt = ((w != 0.0f) ? tw / w : tw) * mach64_tex_mscale[1] + mach64_tex_mbias[1];
        /* Edge guard for a texcoord in [0,1] (same as emit_tri does for triangles, see m64_inset): keeps the
         * chip's REPEAT from wrapping to the last column at s/t=0.  Skipped for tiling coords (>1). */
        if (tex_w > 0 && rs >= -0.001f && rs <= 1.001f && rt >= -0.001f && rt <= 1.001f) {
            float ss, bs; m64_inset(tex_w, &ss, &bs);
            rs = rs * ss + bs;
            rt = rt * ss + bs;
        }
        __builtin_memcpy(&o->s, &rs, 4); __builtin_memcpy(&o->t, &rt, 4);
    }
    if (mach64_tex_vofs[1]) {      /* secondary unit: same un-premultiply, no inset (points/lines sample the vertex coordinate directly) */
        float sw = *(const float *)(v + mach64_tex_vofs[1]), tw = *(const float *)(v + mach64_tex_vofs[1] + 4);
        float rs = ((w != 0.0f) ? sw / w : sw) * mach64_tex_mscale2[0] + mach64_tex_mbias2[0], rt = ((w != 0.0f) ? tw / w : tw) * mach64_tex_mscale2[1] + mach64_tex_mbias2[1];
        __builtin_memcpy(&o->s2, &rs, 4); __builtin_memcpy(&o->t2, &rt, 4); o->w2 = o->w;
    }
    if (mach64_fog_on || mach64_fog_cpu) o->spec_argb = chan(*(const float *)(v + 0x4c)) << 24;     /* fog factor, as mach64_read_vertex (points and lines are fogged too) */
    if (mach64_env_add) env_add_fold(o);
}

#define GLI_POINT_SIZE  0x6630
#define GLI_LINE_WIDTH  0x6394
#define GLI_POLYMODE    0x66e4      /* glPolygonMode: (front enum << 16) | back enum, GL_POINT 0x1b00 / GL_LINE 0x1b01 / GL_FILL 0x1b02 (found by gli diff) */
#define GLI_FRONTFACE   0x66e8
#define GLI_OFFSET_FACTOR 0x66dc    /* glPolygonOffset factor, units (floats); gli+0x66f0 bit 16 = GL_POLYGON_OFFSET_FILL */
#define GLI_OFFSET_UNITS  0x66e0
#define GLI_OFFSET_EN     0x66f0
static float gli_f(gld_context *ctx, uint32_t off) { uint32_t b = mach64_gli_u32(ctx, off); float f; __builtin_memcpy(&f, &b, 4); return f; }      /* halfword: 0x900 GL_CW, 0x901 GL_CCW */

#define FBH_OF(ctx) m64_org_of(ctx)
/* Read a gli float field (glPointSize@0x6630 / glLineWidth@0x6394), defaulting
 * to 1.0.  Returns the GL size clamped to a sane minimum. */
static float gli_size(gld_context *ctx, uint32_t off)
{
    uint32_t bits = mach64_gli_u32(ctx, off);
    float f;
    if (!bits) return 1.0f;
    __builtin_memcpy(&f, &bits, 4);
    return (f >= 1.0f) ? f : 1.0f;
}


/* ARB_point_parameters.  GLEngine only stores the state (glPointParameterfv, GLEngine 0x2aff0: min +0x6634, max +0x6638, fade threshold +0x663c, distance attenuation a,b,c
 * +0x6640/44/48) and copies it to the driver state block; it does not attenuate, so the size is derived here per vertex.  Eye distance d comes from the clip coordinates
 * (+0x18 z, +0x1c w) and the projection matrix (glMatrixMode 0x22088: GL_PROJECTION is slot 3, current matrix at gli+0x4e60+3*64): perspective w = m11*z_eye + m15,
 * orthographic z_clip = m10*z_eye + m14.  size' = size / sqrt(a + b*d + c*d*d), clamped to [min, max]. */
static int pt_fade_q8 = 256;      /* GL_POINT_FADE_THRESHOLD_SIZE: alpha factor for the point being drawn, Q8 */
static float pt_half(gld_context *ctx, const void *vp, float base_half)
{
    pt_fade_q8 = 256;
    float a = gli_f(ctx, 0x6640), b = gli_f(ctx, 0x6644), c = gli_f(ctx, 0x6648), mn = gli_f(ctx, 0x6634), mx = gli_f(ctx, 0x6638), d, den, sz;
    /* the context default for the maximum is exactly 1.0 (read live), which is GLEngine's "unset", not a request to clamp every point to one pixel */
    uint32_t any = mach64_gli_u32(ctx, 0x6640) | mach64_gli_u32(ctx, 0x6644) | mach64_gli_u32(ctx, 0x6648);
    if (mx == 1.0f) mx = 0.0f;
    int atten = any && !(a == 1.0f && b == 0.0f && c == 0.0f);
    if (!atten && mn <= 0.0f && (mx <= 0.0f || mx >= 8192.0f)) return base_half;
    sz = base_half * 2.0f;
    if (atten) {
        const unsigned char *v = (const unsigned char *)vp;
        float m10 = gli_f(ctx, 0x4f20 + 40), m11 = gli_f(ctx, 0x4f20 + 44), m14 = gli_f(ctx, 0x4f20 + 56), m15 = gli_f(ctx, 0x4f20 + 60);
        float zc = *(const float *)(v + 0x18), wc = *(const float *)(v + 0x1c);
        if (m11 != 0.0f) d = (wc - m15) / m11; else if (m10 != 0.0f) d = (zc - m14) / m10; else d = 0.0f;
        if (d < 0.0f) d = -d;
        den = a + d * (b + c * d);
        if (den > 0.0f) sz = sz * __builtin_sqrtf(1.0f / den); else sz = mx > 0.0f ? mx : sz;
    }
    if (sz < mn) sz = mn;
    if (mx > 0.0f && sz > mx) sz = mx;
    if (atten) { float th = gli_f(ctx, 0x663c); if (th > 0.0f && sz < th) { float f = sz / th; pt_fade_q8 = (int)(f * f * 256.0f); } }
    sz *= 0.5f;
    return sz < 0.5f ? 0.5f : sz;
}

/* ---- GL_POINT_SMOOTH / GL_LINE_SMOOTH: the chip has no coverage unit, so the primitive is built from geometry whose vertex alpha ramps from the vertex's
 * alpha (inside) to 0 (one pixel outside); with the app's usual glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA) the edge pixels blend by coverage.
 * gli+0x63a0 bit 16 = LINE_SMOOTH, gli+0x6650 bit 24 = POINT_SMOOTH. -------------------------------------------------------------------------------- */
#define GLI_LINE_SMOOTH  0x63a0
#define GLI_POINT_SMOOTH 0x6650
static void set_alpha(m64_vertex *o, uint32_t a) { o->argb = (o->argb & 0x00ffffffu) | (a << 24); }
static void smooth_tri(gld_context *ctx, m64_vertex *a, m64_vertex *b, m64_vertex *c) { mach64_draw_triangle(ctx, a, b, c); }
static void draw_point_smooth(gld_context *ctx, const void *vp, m64_org fb_h, float r)
{
    mach64_priv *p = MACH64_PRIV(ctx); const unsigned char *v = (const unsigned char *)vp;
    float x = *(const float *)(v + GVOFF_X), y = *(const float *)(v + GVOFF_Y), ri = r - 0.5f, ro = r + 0.5f;
    uint32_t alpha = chan(*(const float *)(v + 0x3c)); int n = (int)(8.0f + ro * 3.0f), i;
    int tw = (p->hw.textured && p->tex_w > 0 && p->tex_h > 0) ? p->tex_w : 0, th = p->tex_h;
    m64_vertex c, in0, in1, out0, out1;
    if (ri < 0.0f) ri = 0.0f;
    if (n > 48) n = 48; if (n < 12) n = 12;
    pack_at(vp, x, y, fb_h, &c, tw, th); set_alpha(&c, alpha);
    p->nonpoly = 1;
    for (i = 0; i < n; i++) {
        float a0 = 6.2831853f * (float)i / (float)n, a1 = 6.2831853f * (float)(i + 1) / (float)n;
        float c0 = __builtin_cosf(a0), s0 = __builtin_sinf(a0), c1 = __builtin_cosf(a1), s1 = __builtin_sinf(a1);
        pack_at(vp, x + ri * c0, y + ri * s0, fb_h, &in0, tw, th);   set_alpha(&in0, alpha);
        pack_at(vp, x + ri * c1, y + ri * s1, fb_h, &in1, tw, th);   set_alpha(&in1, alpha);
        pack_at(vp, x + ro * c0, y + ro * s0, fb_h, &out0, tw, th);  set_alpha(&out0, 0);
        pack_at(vp, x + ro * c1, y + ro * s1, fb_h, &out1, tw, th);  set_alpha(&out1, 0);
        if (ri > 0.0f) smooth_tri(ctx, &c, &in0, &in1);
        smooth_tri(ctx, &in0, &out0, &in1);
        smooth_tri(ctx, &in1, &out0, &out1);
    }
    p->nonpoly = 0;
}
static void draw_line_smooth(gld_context *ctx, const void *v0, const void *v1, m64_org fb_h, float wdt)
{
    mach64_priv *p = MACH64_PRIV(ctx); const unsigned char *a = (const unsigned char *)v0, *b = (const unsigned char *)v1;
    float x0 = *(const float *)(a + GVOFF_X), y0 = *(const float *)(a + GVOFF_Y), x1 = *(const float *)(b + GVOFF_X), y1 = *(const float *)(b + GVOFF_Y);
    float dx = x1 - x0, dy = y1 - y0, len = __builtin_sqrtf(dx * dx + dy * dy), nx, ny, h = wdt + 0.5f, off[4];
    uint32_t alpha0 = chan(*(const float *)(a + 0x3c)), alpha1 = chan(*(const float *)(b + 0x3c)), al0[4], al1[4];
    int tw = (p->hw.textured && p->tex_w > 0 && p->tex_h > 0) ? p->tex_w : 0, th = p->tex_h, k;
    m64_vertex A[4], B[4];
    if (len < 0.0001f) return;
    nx = -dy / len; ny = dx / len;
    off[0] = -h; off[1] = -(h - 1.0f > 0.0f ? h - 1.0f : 0.0f); off[2] = -off[1]; off[3] = h;
    al0[0] = 0; al0[1] = al0[2] = alpha0; al0[3] = 0; al1[0] = 0; al1[1] = al1[2] = alpha1; al1[3] = 0;
    for (k = 0; k < 4; k++) {
        pack_at(v0, x0 + nx * off[k], y0 + ny * off[k], fb_h, &A[k], tw, th); set_alpha(&A[k], al0[k]);
        pack_at(v1, x1 + nx * off[k], y1 + ny * off[k], fb_h, &B[k], tw, th); set_alpha(&B[k], al1[k]);
    }
    p->nonpoly = 1;
    for (k = 0; k < 3; k++) { smooth_tri(ctx, &A[k], &B[k], &A[k + 1]); smooth_tri(ctx, &B[k + 1], &A[k + 1], &B[k]); }
    p->nonpoly = 0;
}

/* One point -> a size x size quad (two same-winding triangles) centred on it.
 * s is the half-extent (GL point size is the diameter). */
#define GLI_POINT_SPRITE 0x6650     /* bit 16 = GL_POINT_SPRITE (bit 24 = GL_POINT_SMOOTH) */
#define GLI_COORD_REPLACE 0x6658    /* unit 0: GL_COORD_REPLACE */
static void draw_point(gld_context *ctx, const void *vp, m64_org fb_h, float s)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    if (mach64_gli_u32(ctx, GLI_POINT_SMOOTH) & 0x01000000u) { draw_point_smooth(ctx, vp, fb_h, s); return; }
    const unsigned char *v = (const unsigned char *)vp;
    float x = *(const float *)(v + GVOFF_X), y = *(const float *)(v + GVOFF_Y);
    int tw = (p->hw.textured && p->tex_w > 0 && p->tex_h > 0) ? p->tex_w : 0, th = p->tex_h;
    m64_vertex a, b, c, d;
    pack_at(vp, x - s, y - s, fb_h, &a, tw, th);
    pack_at(vp, x + s, y - s, fb_h, &b, tw, th);
    pack_at(vp, x - s, y + s, fb_h, &c, tw, th);
    pack_at(vp, x + s, y + s, fb_h, &d, tw, th);
    if (pt_fade_q8 != 256) { m64_vertex *q[4] = { &a, &b, &c, &d }; int k; for (k = 0; k < 4; k++) set_alpha(q[k], (((q[k]->argb >> 24) * (uint32_t)pt_fade_q8) + 128) >> 8); }
    if ((p->hw.textured || mach64_tex_cpu2d) && (mach64_gli_u32(ctx, GLI_POINT_SPRITE) & 0x00010000u) && (mach64_gli_u32(ctx, GLI_COORD_REPLACE) & 1u)) {     /* GL_POINT_SPRITE + GL_COORD_REPLACE: (s,t) run over the point, t = 0 at the top */
        m64_vertex *q[4] = { &a, &b, &c, &d }; static const float cs[4] = { 0.0f, 1.0f, 0.0f, 1.0f }, ct[4] = { 1.0f, 1.0f, 0.0f, 0.0f }; int k;
        for (k = 0; k < 4; k++) {
            float rs = cs[k] * mach64_tex_mscale[0] + mach64_tex_mbias[0], rt = ct[k] * mach64_tex_mscale[1] + mach64_tex_mbias[1];
            if (tw > 0) { rs = rs * (float)(tw - 1) / (float)tw + 0.5f / (float)tw; rt = rt * (float)(th - 1) / (float)th + 0.5f / (float)th; }
            __builtin_memcpy(&q[k]->s, &rs, 4); __builtin_memcpy(&q[k]->t, &rt, 4);
        }
    }
    p->nonpoly = 1;
    mach64_draw_triangle(ctx, &a, &b, &c);
    mach64_draw_triangle(ctx, &d, &c, &b);
    p->nonpoly = 0;
}

/* One line v0->v1 -> a width-2 quad, offset perpendicular to the major axis
 * (offset in Y for x-major lines, in X for y-major), per Mesa mach64_draw_line. */
static void draw_line_solid(gld_context *ctx, const void *v0, const void *v1, m64_org fb_h, float wdt);
#define GLI_STIPPLE_FACTOR 0x6398   /* glLineStipple factor (word), pattern in the high half of +0x639c; +0x63a0 bit 24 = GL_LINE_STIPPLE */
#define GLI_STIPPLE_EN     0x63a0
/* Vertex v0 + t * (v1 - v0) over every float of the gli vertex (x, y, 1/w, z, colour, texcoords: all linear in screen space). */
static void vlerp(unsigned char *o, const unsigned char *a, const unsigned char *b, float t)
{
    int i; for (i = 0; i < (int)MACH64_GLIVERTEX_STRIDE; i += 4) { float fa = *(const float *)(a + i), fb = *(const float *)(b + i); *(float *)(o + i) = fa + (fb - fa) * t; }
}
/* A stippled line: walk the major axis one pixel at a time, bit (i / factor) & 15 of the pattern (LSB first) decides on/off; each run of on pixels is a
 * solid segment between interpolated vertices. */
static void draw_line(gld_context *ctx, const void *v0, const void *v1, m64_org fb_h, float wdt)
{
    uint32_t pat, fac; float x0, y0, x1, y1, len; int n, i, run = -1;
    if (!(mach64_gli_u32(ctx, GLI_STIPPLE_EN) & 0x01000000u)) { draw_line_solid(ctx, v0, v1, fb_h, wdt); return; }
    pat = mach64_gli_u32(ctx, GLI_STIPPLE_FACTOR + 4) >> 16; fac = mach64_gli_u32(ctx, GLI_STIPPLE_FACTOR); if (fac < 1) fac = 1; if (fac > 256) fac = 256;
    x0 = *(const float *)((const unsigned char *)v0 + GVOFF_X); y0 = *(const float *)((const unsigned char *)v0 + GVOFF_Y);
    x1 = *(const float *)((const unsigned char *)v1 + GVOFF_X); y1 = *(const float *)((const unsigned char *)v1 + GVOFF_Y);
    len = (x1 - x0 < 0 ? x0 - x1 : x1 - x0); if ((y1 - y0 < 0 ? y0 - y1 : y1 - y0) > len) len = (y1 - y0 < 0 ? y0 - y1 : y1 - y0);
    n = (int)(len + 0.5f); if (n < 1) n = 1; if (n > 8192) n = 8192;
    for (i = 0; i <= n; i++) {
        int on = i < n && ((pat >> ((uint32_t)i / fac & 15u)) & 1u);
        if (on && run < 0) run = i;
        if (!on && run >= 0) {
            unsigned char a[MACH64_GLIVERTEX_STRIDE], b[MACH64_GLIVERTEX_STRIDE];
            vlerp(a, (const unsigned char *)v0, (const unsigned char *)v1, (float)run / (float)n); vlerp(b, (const unsigned char *)v0, (const unsigned char *)v1, (float)i / (float)n);
            draw_line_solid(ctx, a, b, fb_h, wdt); run = -1;
        }
    }
}
static void draw_line_solid(gld_context *ctx, const void *v0, const void *v1,
                      m64_org fb_h, float wdt)
{
    float x0 = *(const float *)((const unsigned char *)v0 + GVOFF_X);
    float y0 = *(const float *)((const unsigned char *)v0 + GVOFF_Y);
    float x1 = *(const float *)((const unsigned char *)v1 + GVOFF_X);
    float y1 = *(const float *)((const unsigned char *)v1 + GVOFF_Y);
    mach64_priv *p = MACH64_PRIV(ctx);
    float adx = x1 - x0, ady = y1 - y0, ix, iy;
    int tw = (p->hw.textured && p->tex_w > 0 && p->tex_h > 0) ? p->tex_w : 0, th = p->tex_h;
    m64_vertex A, B, C, D;
    if (mach64_gli_u32(ctx, GLI_LINE_SMOOTH) & 0x00010000u) { draw_line_smooth(ctx, v0, v1, fb_h, wdt); return; }
    if (adx < 0) adx = -adx;
    if (ady < 0) ady = -ady;
    if (adx > ady) { ix = 0.f; iy = wdt; } else { ix = wdt; iy = 0.f; }
    pack_at(v0, x0 - ix, y0 - iy, fb_h, &A, tw, th);
    pack_at(v1, x1 - ix, y1 - iy, fb_h, &B, tw, th);
    pack_at(v0, x0 + ix, y0 + iy, fb_h, &C, tw, th);
    pack_at(v1, x1 + ix, y1 + iy, fb_h, &D, tw, th);
    p->nonpoly = 1;
    mach64_draw_triangle(ctx, &A, &B, &C);
    mach64_draw_triangle(ctx, &D, &C, &B);
    p->nonpoly = 0;
}

/* Half-texel inset: remap the texcoord so u in [0,1] samples texel CENTRES
 * [0.5/w .. (w-0.5)/w] instead of the boundaries (u' = u*(w-1)/w + 0.5/w).  The
 * mach64's REPEAT floor-addresses the edge S slightly below 0 to the last column
 * (a 1px wrong-colour line down the left/top edge); insetting pins the edge sample
 * to texel 0 / w-1.  Applied ONLY when the triangle's texcoords are within [0,1]
 * (a texture drawn once) -- a genuinely TILING texture (u>1) is left untouched so
 * its tiling stays exact and isn't compressed by the inset. */
static float vst(int32_t bits) { float f; __builtin_memcpy(&f, &bits, 4); return f; }
static void  set_s(m64_vertex *v, float f) { __builtin_memcpy(&v->s, &f, 4); }
static void  set_t(m64_vertex *v, float f) { __builtin_memcpy(&v->t, &f, 4); }

/* Draw one triangle from three vertices that mach64_read_vertex has already converted (r0..r2; gv0..gv2 are the matching GLEngine vertices, for the
 * LOD area).  Fans, strips and quads convert each vertex ONCE and call this per triangle instead of re-reading 3 vertices per triangle. */
/* G3 maths: no FPU compares / divides per triangle.
 * m64_uv_within: all six texcoords in [-0.001, 1.001], tested on the float BIT PATTERNS (for IEEE singles the magnitude order equals the order of the bits with the sign cleared;
 * NaN/Inf fail both tests exactly as the float compare did).  m64_inset: s' = s*(1-2e) + e, e = 2^-15 (a constant edge guard, no divides). */
static inline int m64_bits_in_range(int32_t b)
{
    uint32_t mag = (uint32_t)b & 0x7fffffffu;
    return b < 0 ? mag <= 0x3a83126fu : mag <= 0x3f8020c5u;         /* 0.001f , 1.001f */
}
static inline int m64_uv_within(int32_t s0, int32_t s1, int32_t s2, int32_t t0, int32_t t1, int32_t t2)
{
    return m64_bits_in_range(s0) & m64_bits_in_range(s1) & m64_bits_in_range(s2) & m64_bits_in_range(t0) & m64_bits_in_range(t1) & m64_bits_in_range(t2);
}
/* m64_vertex is 10 words: copy them inline (the struct assignment compiled to a memcpy() call per vertex, ~2% of the main thread) */
static inline __attribute__((always_inline)) void m64_vcopy(m64_vertex *d, const m64_vertex *s)
{
    d->x_y = s->x_y; d->z = s->z; d->w = s->w; d->s = s->s; d->t = s->t; d->spec_argb = s->spec_argb; d->argb = s->argb; d->s2 = s->s2; d->t2 = s->t2; d->w2 = s->w2;
}

/* ---- glPolygonMode: GLEngine hands the driver the filled polygon; points/lines are ours to draw ----------------------------------------------------
 * pm_mode: 0 = fill, 1 = line, 2 = point for the face this triangle shows (front = the winding glFrontFace names).  pm_outline draws the polygon's edges
 * (or its vertices) through the line/point paths instead; `loop` closes the outline. */
static int pm_mode(gld_context *ctx, const void *g0, const void *g1, const void *g2)
{
    uint32_t pm = mach64_gli_u32(ctx, GLI_POLYMODE), m, ff;
    const unsigned char *a = (const unsigned char *)g0, *b = (const unsigned char *)g1, *c = (const unsigned char *)g2;
    float area; int front, ccw;
    if (pm == 0x1b021b02u || pm == 0) return 0;
    ff = mach64_gli_u32(ctx, GLI_FRONTFACE & ~3u); ff = (GLI_FRONTFACE & 2) ? (ff & 0xffffu) : (ff >> 16);
    ccw = (ff != 0x900u);
    area = (*(const float *)(b + GVOFF_X) - *(const float *)(a + GVOFF_X)) * (*(const float *)(c + GVOFF_Y) - *(const float *)(a + GVOFF_Y))
         - (*(const float *)(c + GVOFF_X) - *(const float *)(a + GVOFF_X)) * (*(const float *)(b + GVOFF_Y) - *(const float *)(a + GVOFF_Y));
    front = (area >= 0.0f) == (ccw != 0);
    m = front ? (pm >> 16) : (pm & 0xffffu);
    return m == 0x1b01u ? 1 : m == 0x1b00u ? 2 : 0;
}
static void pm_outline(gld_context *ctx, const void *const *gv, uint32_t n, int mode)
{
    m64_org fb_h = FBH_OF(ctx); float w = gli_size(ctx, GLI_LINE_WIDTH) * 0.5f, s = gli_size(ctx, GLI_POINT_SIZE) * 0.5f; uint32_t i;
    /* GL_POLYGON_OFFSET_LINE (+0x66f0 bit 24) / _POINT (+0x66ec bit 0): z += factor * max slope of the polygon + units * r, r = one chip depth step (2 / 65535) */
    int off = (mode == 2) ? (int)(mach64_gli_u32(ctx, 0x66ecu) & 1u) : (int)((mach64_gli_u32(ctx, GLI_OFFSET_EN) >> 24) & 1u);
    if (off && n >= 3) {
        const unsigned char *a = (const unsigned char *)gv[0], *b = (const unsigned char *)gv[1], *c = (const unsigned char *)gv[2];
        float x0 = *(const float *)(a + GVOFF_X), y0 = *(const float *)(a + GVOFF_Y), x1 = *(const float *)(b + GVOFF_X), y1 = *(const float *)(b + GVOFF_Y), x2 = *(const float *)(c + GVOFF_X), y2 = *(const float *)(c + GVOFF_Y);
        float z0 = *(const float *)(a + 0x18) * *(const float *)(a + GVOFF_W) * 0.5f, z1 = *(const float *)(b + 0x18) * *(const float *)(b + GVOFF_W) * 0.5f, z2 = *(const float *)(c + 0x18) * *(const float *)(c + GVOFF_W) * 0.5f;
        float det = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0), m = 0.0f;
        if (det != 0.0f) {
            float dzdx = ((z1 - z0) * (y2 - y0) - (z2 - z0) * (y1 - y0)) / det, dzdy = ((z2 - z0) * (x1 - x0) - (z1 - z0) * (x2 - x0)) / det;
            if (dzdx < 0) dzdx = -dzdx; if (dzdy < 0) dzdy = -dzdy; m = dzdx > dzdy ? dzdx : dzdy;
        }
        mach64_zbias = gli_f(ctx, GLI_OFFSET_FACTOR) * m + gli_f(ctx, GLI_OFFSET_UNITS) * (2.0f / 65535.0f);
    }
    if (mode == 2) { for (i = 0; i < n; i++) draw_point(ctx, gv[i], fb_h, pt_half(ctx, gv[i], s)); }
    else for (i = 0; i < n; i++) draw_line(ctx, gv[i], gv[(i + 1) % n], fb_h, w);
    mach64_zbias = 0.0f;
}
static void emit_tri_rv(gld_context *ctx, const m64_vertex *r0, const m64_vertex *r1, const m64_vertex *r2,
                        const void *gv0, const void *gv1, const void *gv2)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    { int pmode = pm_mode(ctx, gv0, gv1, gv2);
      if (pmode) { const void *g[3]; g[0] = gv0; g[1] = gv1; g[2] = gv2; pm_outline(ctx, g, 3, pmode); return; } }
    /* Work on the caller's vertices through const pointers; copy them (OWN) only when this triangle has to modify one (flat colour / texel inset): most triangles need no copy. */
    const m64_vertex *q0 = r0, *q1 = r1, *q2 = r2;
    m64_vertex v0, v1, v2; int own = 0;
#define OWN() do { if (!own) { m64_vcopy(&v0, r0); m64_vcopy(&v1, r1); m64_vcopy(&v2, r2); q0 = &v0; q1 = &v1; q2 = &v2; own = 1; } } while (0)
    /* glShadeModel(GL_FLAT): flatten to the provoking (GL default = LAST) vertex's colour so
     * the 3D scaler interpolates a constant.  For GL_TRIANGLES v2 is the provoking vertex. */
    if (mach64_flat_on) { OWN(); v0.argb = v2.argb; v1.argb = v2.argb; }
    if (mach64_gli_u32(ctx, GLI_OFFSET_EN) & 0x00010000u) {      /* GL_POLYGON_OFFSET_FILL: z += factor * max(|dz/dx|, |dz/dy|) + units * r (r = one resolvable depth step) */
        float fx0 = (float)((int16_t)((uint32_t)q0->x_y >> 16)), fy0 = (float)((int16_t)(q0->x_y & 0xffff)), fx1 = (float)((int16_t)((uint32_t)q1->x_y >> 16)), fy1 = (float)((int16_t)(q1->x_y & 0xffff));
        float fx2 = (float)((int16_t)((uint32_t)q2->x_y >> 16)), fy2 = (float)((int16_t)(q2->x_y & 0xffff));
        float z0 = (float)(q0->z >> 15), z1 = (float)(q1->z >> 15), z2 = (float)(q2->z >> 15);
        float det = (fx1 - fx0) * (fy2 - fy0) - (fx2 - fx0) * (fy1 - fy0), m = 0.0f, off, fac = gli_f(ctx, GLI_OFFSET_FACTOR), units = gli_f(ctx, GLI_OFFSET_UNITS);
        if (det != 0.0f) {
            float dzdx = ((z1 - z0) * (fy2 - fy0) - (z2 - z0) * (fy1 - fy0)) / det * 4.0f, dzdy = ((z2 - z0) * (fx1 - fx0) - (z1 - z0) * (fx2 - fx0)) / det * 4.0f;   /* per pixel (coordinates are in quarter pixels) */
            if (dzdx < 0) dzdx = -dzdx; if (dzdy < 0) dzdy = -dzdy; m = dzdx > dzdy ? dzdx : dzdy;
        }
        off = fac * m + units * 2.0f;   /* r = one resolvable step: the chip keeps depth >> 1 */
        if (off != 0.0f) {
            int32_t zz[3]; int k; float zf[3]; zf[0] = z0 + off; zf[1] = z1 + off; zf[2] = z2 + off;
            for (k = 0; k < 3; k++) zz[k] = zf[k] < 0.0f ? 0 : zf[k] > 65535.0f ? 65535 : (int32_t)zf[k];
            OWN(); v0.z = (int32_t)((uint32_t)zz[0] << 15); v1.z = (int32_t)((uint32_t)zz[1] << 15); v2.z = (int32_t)((uint32_t)zz[2] << 15);
        }
    }
    if (p->hw.textured && p->tex_slot) {        /* software mip level / min filter for this triangle */
        const unsigned char *g0 = (const unsigned char *)gv0, *g1 = (const unsigned char *)gv1, *g2 = (const unsigned char *)gv2;
        float x0 = *(const float *)(g0 + GVOFF_X), y0 = *(const float *)(g0 + GVOFF_Y);
        float x1 = *(const float *)(g1 + GVOFF_X), y1 = *(const float *)(g1 + GVOFF_Y);
        float x2 = *(const float *)(g2 + GVOFF_X), y2 = *(const float *)(g2 + GVOFF_Y);
        float ds0 = vst(q0->s), ds1 = vst(q1->s), ds2 = vst(q2->s), dt0 = vst(q0->t), dt1 = vst(q1->t), dt2 = vst(q2->t);
        mach64_tex_select_lod(ctx, 0.5f * ((x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)),
                                   0.5f * ((ds1 - ds0) * (dt2 - dt0) - (ds2 - ds0) * (dt1 - dt0)));
    }
    if (p->hw.textured && p->tex_w > 0 && p->tex_h > 0) {
        if (!mach64_tex_noinset && m64_uv_within(q0->s, q1->s, q2->s, q0->t, q1->t, q2->t)) {      /* non-tiling: inset to texel centres */
            float ss, bs, ts, bt; m64_inset(p->tex_w, &ss, &bs); m64_inset(p->tex_h, &ts, &bt);
            OWN();
            set_s(&v0, vst(v0.s)*ss+bs); set_s(&v1, vst(v1.s)*ss+bs); set_s(&v2, vst(v2.s)*ss+bs);
            set_t(&v0, vst(v0.t)*ts+bt); set_t(&v1, vst(v1.t)*ts+bt); set_t(&v2, vst(v2.t)*ts+bt);
        }
    }
    if (p->hw.textured && p->hw.multitex && p->tex2_w > 0 && p->tex2_h > 0) {      /* same half-texel inset for the secondary map */
        if (m64_uv_within(q0->s2, q1->s2, q2->s2, q0->t2, q1->t2, q2->t2)) {
            float ss, bs, ts, bt; m64_inset(p->tex2_w, &ss, &bs); m64_inset(p->tex2_h, &ts, &bt);
            OWN();
            { float f; f=vst(v0.s2)*ss+bs; __builtin_memcpy(&v0.s2,&f,4); f=vst(v1.s2)*ss+bs; __builtin_memcpy(&v1.s2,&f,4); f=vst(v2.s2)*ss+bs; __builtin_memcpy(&v2.s2,&f,4);
                       f=vst(v0.t2)*ts+bt; __builtin_memcpy(&v0.t2,&f,4); f=vst(v1.t2)*ts+bt; __builtin_memcpy(&v1.t2,&f,4); f=vst(v2.t2)*ts+bt; __builtin_memcpy(&v2.t2,&f,4); }
        }
    }
#undef OWN
    mach64_draw_triangle(ctx, q0, q1, q2);
}

static void emit_tri(gld_context *ctx, const void *base, uint32_t a, uint32_t b, uint32_t c)
{
    m64_vertex v0, v1, v2; m64_org fb_h = FBH_OF(ctx);
    mach64_read_vertex(VTX(base, a), &v0, fb_h);
    mach64_read_vertex(VTX(base, b), &v1, fb_h);
    mach64_read_vertex(VTX(base, c), &v2, fb_h);
    emit_tri_rv(ctx, &v0, &v1, &v2, VTX(base, a), VTX(base, b), VTX(base, c));
}

/* Reject an absurd vertex count: the STRIP/FAN/QUAD dispatch slots are mis-mapped
 * (labels off by one -- see gld_dispatch.c) and a mis-dispatched slot can hand us
 * a garbage count, which without this guard runs a loop over unmapped memory and
 * crashes the app.  GL_TRIANGLES is correctly dispatched and unaffected. */
#define PRIM_SANE(n) do { if ((n) > 0x40000u) return; } while (0)

/* Elements-tris vector (dispatch slot 0x48).  Apple's GLEngine does T&L + clipping in
 * software: when a primitive is clipped (GL_SCISSOR_TEST, or a triangle crossing the view
 * frustum), it re-dispatches the resulting clipped CONVEX POLYGON here as an ARRAY OF
 * VERTEX POINTERS (v[0..n-1] are uint32 addresses), NOT the flat contiguous array the
 * DrawArrays slots receive.  Each pointer targets a vertex in the SAME layout as the flat
 * path (window x,y @ +0x00/+0x04, colour @ +0x30..+0x3c, NDC z @ +0x18, s/t @ +0x80/+0x84),
 * so mach64_read_vertex works on the dereferenced vertex.  The polygon is convex, so
 * tessellate it as a triangle FAN from vertex 0 -- the same winding the source primitive
 * had (the clip preserves it, matching the flat path's setup-engine face test).
 * Recovered 2026-08-26 via the scissor RE (docs/re-notes/scissor.md).  Note: carries no
 * half-texel inset (emit_tri's texture path), so a *textured* clipped polygon samples the
 * raw texcoords -- fine for the common untextured/colour case. */
/* UPDATE: fixed -- each fan triangle now goes through emit_tri_rv like the flat path (see the loop below). */
void mach64_render_elt_tris(gld_context *ctx, const void *v, uint32_t n)
{
    const uint32_t *pa = (const uint32_t *)v;
    m64_org fb_h = FBH_OF(ctx);
    m64_vertex v0, vq[2];
    uint32_t i;
    PRIM_SANE(n);
    if (!v || n < 3) return;
    mach64_sync_depth_from_gli(ctx);
    mach64_bind_texture(ctx);
    { int pmode = pm_mode(ctx, (const void *)(uintptr_t)pa[0], (const void *)(uintptr_t)pa[1], (const void *)(uintptr_t)pa[2]);
      if (pmode) { const void *g[64]; uint32_t k, m = n > 64 ? 64 : n; for (k = 0; k < m; k++) g[k] = (const void *)(uintptr_t)pa[k]; pm_outline(ctx, g, m, pmode); return; } }
    mach64_read_vertex((const void *)(uintptr_t)pa[0], &v0, fb_h);   /* fan apex */
    mach64_read_vertex((const void *)(uintptr_t)pa[1], &vq[1], fb_h);
    for (i = 2; i < n; i++) {                                         /* each perimeter vertex is converted once and reused by the next triangle */
        m64_vertex *vp = &vq[(i - 1) & 1], *vc = &vq[i & 1];
        mach64_read_vertex((const void *)(uintptr_t)pa[i], vc, fb_h);
        /* same per-triangle preparation as the flat path (flat colour, polygon offset, mip/filter select, half-texel inset): a surface must
         * look the same whether or not GLEngine clipped it (Boss Rally left sky flipped between the two paths frame to frame). */
        emit_tri_rv(ctx, &v0, vp, vc, (const void *)(uintptr_t)pa[0], (const void *)(uintptr_t)pa[i - 1], (const void *)(uintptr_t)pa[i]);
    }
}

/* ---- triangle family (the proven hardware path) --------------------- */
void mach64_render_triangles(gld_context *ctx, const void *v, uint32_t n)
{
    uint32_t i;
    PRIM_SANE(n);
    mach64_sync_depth_from_gli(ctx);     /* Z_CNTL follows the app's GL depth state (GL_TRIANGLES
                                          * was missing this -- strip/fan/quad have it -- so a
                                          * depth-tested glBegin(GL_TRIANGLES) never enabled Z). */
    mach64_bind_texture(ctx);            /* upload+program texture if bound */
    for (i = 0; i + 3 <= n; i += 3) emit_tri(ctx, v, i, i+1, i+2);
}

void mach64_render_tri_strip(gld_context *ctx, const void *v, uint32_t n)
{
    uint32_t i;
    PRIM_SANE(n);
    mach64_sync_depth_from_gli(ctx);   /* Z_CNTL follows the app's GL depth state */
    mach64_bind_texture(ctx);          /* upload+program texture if bound */
    if (n < 3) return;
    {   m64_vertex q[3]; m64_org fb_h = FBH_OF(ctx);        /* rolling window of 3 converted vertices: each vertex is read once */
        mach64_read_vertex(VTX(v, 0), &q[0], fb_h);
        mach64_read_vertex(VTX(v, 1), &q[1], fb_h);
        for (i = 2; i < n; i++) {
            m64_vertex *a = &q[(i - 2) % 3], *b = &q[(i - 1) % 3], *c = &q[i % 3];
            mach64_read_vertex(VTX(v, i), c, fb_h);
            if (i & 1) emit_tri_rv(ctx, b, a, c, VTX(v, i-1), VTX(v, i-2), VTX(v, i));   /* flip winding on odd tris */
            else       emit_tri_rv(ctx, a, b, c, VTX(v, i-2), VTX(v, i-1), VTX(v, i));
        } }
}

void mach64_render_tri_fan(gld_context *ctx, const void *v, uint32_t n)
{
    uint32_t i;
    PRIM_SANE(n);
    mach64_sync_depth_from_gli(ctx);
    mach64_bind_texture(ctx);          /* upload+program texture if bound */
    if (n < 3) return;
    {   m64_vertex a, q[2]; m64_org fb_h = FBH_OF(ctx);      /* apex converted once, each perimeter vertex once */
        mach64_read_vertex(VTX(v, 0), &a, fb_h);
        mach64_read_vertex(VTX(v, 1), &q[1], fb_h);
        for (i = 2; i < n; i++) {
            m64_vertex *b = &q[(i - 1) & 1], *c = &q[i & 1];
            mach64_read_vertex(VTX(v, i), c, fb_h);
            emit_tri_rv(ctx, &a, b, c, VTX(v, 0), VTX(v, i-1), VTX(v, i));
        } }
}

/* GL_TRIANGLE_FAN dispatch slot (table+0x30) uses a DIFFERENT calling convention
 * than every other primitive slot: GLEngine calls it as
 *   f(ctx, apex_vertex, perimeter_verts, perimeter_count)
 * with the fan apex in r4, the perimeter array (contiguous immediately after the
 * apex) in r5, and the perimeter vertex count in r6 -- NOT f(ctx, verts, count).
 * The generic render_tri_fan reads the count from r5, which here is the perimeter
 * POINTER -> a garbage count -> a runaway loop over unmapped memory and a crash
 *.  The
 * apex is verts[0] and the perimeter is verts[1..], so the full contiguous array
 * is (perimeter_count + 1) vertices and the generic fan body over `apex` with that
 * total is correct. */
void mach64_render_tri_fan_slot(gld_context *ctx, const void *apex,
                                const void *perim, uint32_t m)
{
    /* The perimeter array is NOT always directly after the apex: GLEngine's 16-gons (Chess rook tops) have it at apex + 2 strides, so the old
     * "contiguous from apex" reading started on the wrong vertex and dropped the last one (a missing wedge).  Use the pointer we are given. */
    uint32_t i;
    PRIM_SANE(m);
    mach64_sync_depth_from_gli(ctx);
    mach64_bind_texture(ctx);
    if (m < 2 || !apex || !perim) return;
    {   m64_vertex a, q[2]; m64_org fb_h = FBH_OF(ctx);
        mach64_read_vertex(apex, &a, fb_h);
        mach64_read_vertex(perim, &q[0], fb_h);
        for (i = 1; i < m; i++) {
            m64_vertex *b = &q[(i - 1) & 1], *c = &q[i & 1];
            mach64_read_vertex(VTX(perim, i), c, fb_h);
            emit_tri_rv(ctx, &a, b, c, apex, VTX(perim, i - 1), VTX(perim, i));
        } }
}

void mach64_render_polygon(gld_context *ctx, const void *v, uint32_t n)
{
    PRIM_SANE(n);
    if (n >= 3) { int pmode = pm_mode(ctx, VTX(v, 0), VTX(v, 1), VTX(v, 2));
        if (pmode) { const void *g[64]; uint32_t k; if (n > 64) n = 64; for (k = 0; k < n; k++) g[k] = VTX(v, k); mach64_sync_depth_from_gli(ctx); mach64_bind_texture(ctx); pm_outline(ctx, g, n, pmode); return; } }
    mach64_render_tri_fan(ctx, v, n);            /* convex polygon = fan */
}

void mach64_render_quads(gld_context *ctx, const void *v, uint32_t n)
{
    uint32_t i;
    PRIM_SANE(n);
    mach64_sync_depth_from_gli(ctx);
    mach64_bind_texture(ctx);          /* upload+program texture if bound */
    for (i = 0; i + 4 <= n; i += 4) {            /* quad -> 2 tris (4 vertex conversions, not 6) */
        m64_vertex q[4]; m64_org fb_h = FBH_OF(ctx); int k;
        int pmode = pm_mode(ctx, VTX(v, i), VTX(v, i+1), VTX(v, i+2));
        if (pmode) { const void *g[4]; for (k = 0; k < 4; k++) g[k] = VTX(v, i + k); pm_outline(ctx, g, 4, pmode); continue; }     /* the 4 edges, no diagonal */
        for (k = 0; k < 4; k++) mach64_read_vertex(VTX(v, i + k), &q[k], fb_h);
        emit_tri_rv(ctx, &q[0], &q[1], &q[2], VTX(v, i), VTX(v, i+1), VTX(v, i+2));
        emit_tri_rv(ctx, &q[0], &q[2], &q[3], VTX(v, i), VTX(v, i+2), VTX(v, i+3));
    }
}

void mach64_render_quad_strip(gld_context *ctx, const void *v, uint32_t n)
{
    uint32_t i;
    PRIM_SANE(n);
    mach64_sync_depth_from_gli(ctx);
    mach64_bind_texture(ctx);          /* upload+program texture if bound */
    for (i = 0; i + 4 <= n; i += 2) {            /* strip quad -> 2 tris */
        m64_vertex q[4]; m64_org fb_h = FBH_OF(ctx); int k;
        for (k = 0; k < 4; k++) mach64_read_vertex(VTX(v, i + k), &q[k], fb_h);
        emit_tri_rv(ctx, &q[0], &q[1], &q[2], VTX(v, i), VTX(v, i+1), VTX(v, i+2));
        emit_tri_rv(ctx, &q[2], &q[1], &q[3], VTX(v, i+2), VTX(v, i+1), VTX(v, i+3));
    }
}

/* ---- point/line family: the mach64 setup engine is triangle-only, so each
 * point expands to a size x size quad and each line to a width-2 quad (draw_point/
 * draw_line above), both fed through the proven triangle path.  Dispatch slots are
 * 0x18 (POINTS), 0x1c (LINES), 0x20 (LINE_STRIP + LINE_LOOP) -- recovered empirically.
 * Each path calls mach64_bind_texture so it honours the
 * CURRENT GL texture state instead of inheriting whatever the last triangle draw
 * programmed (an untextured point stream after a textured quad would otherwise
 * sample stale texture bits).  pack_at now carries per-vertex texcoords, so a
 * TEXTURED point samples its vertex's texel (uniform across the point) and a
 * TEXTURED line interpolates the texture along its length. -- */
#define FB_H(ctx) m64_org_of(ctx)

/* gli offsets recovered by diffing point-size/line-width configs (tools/
 * mach64_ptlnstate): glPointSize float @0x6630, glLineWidth float @0x6394. */
void mach64_render_points(gld_context *ctx, const void *v, uint32_t n)
{
    m64_org fb_h = FB_H(ctx); float s = gli_size(ctx, GLI_POINT_SIZE) * 0.5f; uint32_t i;
    PRIM_SANE(n);
    mach64_sync_depth_from_gli(ctx);
    mach64_bind_texture(ctx);          /* honour current texture state (usu. off) */
    for (i = 0; i < n; i++) draw_point(ctx, VTX(v, i), fb_h, pt_half(ctx, VTX(v, i), s));
}
void mach64_render_lines(gld_context *ctx, const void *v, uint32_t n)
{
    m64_org fb_h = FB_H(ctx); float w = gli_size(ctx, GLI_LINE_WIDTH) * 0.5f; uint32_t i;
    PRIM_SANE(n);
    mach64_sync_depth_from_gli(ctx);
    mach64_bind_texture(ctx);
    for (i = 0; i + 2 <= n; i += 2) draw_line(ctx, VTX(v, i), VTX(v, i+1), fb_h, w);
}
void mach64_render_line_strip(gld_context *ctx, const void *v, uint32_t n)
{
    m64_org fb_h = FB_H(ctx); float w = gli_size(ctx, GLI_LINE_WIDTH) * 0.5f; uint32_t i;
    PRIM_SANE(n);
    mach64_sync_depth_from_gli(ctx);
    mach64_bind_texture(ctx);
    for (i = 1; i < n; i++) draw_line(ctx, VTX(v, i-1), VTX(v, i), fb_h, w);
}

/* ---- element (clipped) point/line vectors, slots 0x40 / 0x44 -------------
 * Like the tris case (mach64_render_elt_tris / slot 0x48), Apple's GLEngine software-clips
 * points and lines (scissor / frustum) and re-dispatches the survivors HERE as an ARRAY OF
 * VERTEX POINTERS (v[0..n-1] are heap addresses), not the flat contiguous array the
 * DrawArrays slots (0x18/0x1c) receive -- HW-verified via tools/mach64_clipptlntest.  A
 * clipped point survives unchanged (n = the surviving points); a clipped line keeps its 2
 * endpoints (moved onto the box edge).  Each pointer targets a vertex in the usual layout,
 * so draw_point/draw_line (which read window x,y @ +0x00/+0x04) work on the deref.  The
 * elt_is_ptr guard skips any non-pointer entry defensively. */
static int elt_is_ptr(uint32_t p) { return p > 0x10000u && p <= M64_UADDR_MAX; }

void mach64_render_elt_points(gld_context *ctx, const void *v, uint32_t n)
{
    const uint32_t *pa = (const uint32_t *)v;
    m64_org fb_h = FB_H(ctx); float s = gli_size(ctx, GLI_POINT_SIZE) * 0.5f; uint32_t i;
    PRIM_SANE(n);
    if (!v) return;
    mach64_sync_depth_from_gli(ctx);
    mach64_bind_texture(ctx);
    for (i = 0; i < n; i++)
        if (elt_is_ptr(pa[i])) draw_point(ctx, (const void *)(uintptr_t)pa[i], fb_h, pt_half(ctx, (const void *)(uintptr_t)pa[i], s));
}
void mach64_render_elt_lines(gld_context *ctx, const void *v, uint32_t n)
{
    const uint32_t *pa = (const uint32_t *)v;
    m64_org fb_h = FB_H(ctx); float w = gli_size(ctx, GLI_LINE_WIDTH) * 0.5f; uint32_t i;
    PRIM_SANE(n);
    if (!v) return;
    mach64_sync_depth_from_gli(ctx);
    mach64_bind_texture(ctx);
    for (i = 0; i + 2 <= n; i += 2)                 /* pointer pairs = clipped segments */
        if (elt_is_ptr(pa[i]) && elt_is_ptr(pa[i+1]))
            draw_line(ctx, (const void *)(uintptr_t)pa[i],
                           (const void *)(uintptr_t)pa[i+1], fb_h, w);
}

/* ---- private triangle path (not OpenGL; docs/re-notes/submit-speed.md) ------------------------------------------------------------------------------------------------------------------
 * The application gets the address from the environment variable RAGE_PRIV (set when a context installs its dispatch table; absent on any other renderer, and with RAGE_PRIVATE=0).
 * One context per process: the draw goes to the context that installed its dispatch table last.
 * It passes a fan of screen-space vertices, the affine transform to GL window coordinates (X = xf[0]*x + xf[1], Y = xf[2]*y + xf[3]) and the clip rectangle
 * {x0, y0, x1, y1} in those coordinates (viewport intersected with scissor: GLEngine clips both in software, so this path must).  Depth z is window depth,
 * rhw = 1/w_clip.  All GL state is taken from the context as for any draw.  Returns 0 if the state needs something this path does not do: draw it with GL. */
typedef struct { float x, y, z, rhw; uint32_t argb; uint32_t pad; float u, v; } rage_priv_vertex;
typedef struct { float x, y, z, w, u, v, c[4]; uint32_t argb; } pv_t;          /* window x,y; w = 1/w_clip; c[] only filled when the fan is clipped */
gld_context *g_priv_ctx;
#define PV_MAXIN 16
#define PV_MAX (PV_MAXIN + 4)

/* One clip plane (Sutherland-Hodgman): keep sign * (coordinate - limit) >= 0.  Depth is linear on screen; texture coordinates and colour are linear in clip space. */
static int pv_clip(const pv_t *in, int n, pv_t *out, int axis, float limit, float sign)
{
    int i, m = 0;
    for (i = 0; i < n && m < PV_MAX - 1; i++) {
        const pv_t *a = &in[i], *b = &in[(i + 1) % n];
        float da = sign * ((axis ? a->y : a->x) - limit), db = sign * ((axis ? b->y : b->x) - limit);
        if (da >= 0.0f) out[m++] = *a;
        if ((da >= 0.0f) != (db >= 0.0f)) {
            float t = da / (da - db), wa = a->w * (1.0f - t), wb = b->w * t, w = wa + wb, r = 1.0f / w; int k; pv_t *o = &out[m++];
            o->x = a->x + (b->x - a->x) * t; o->y = a->y + (b->y - a->y) * t; o->z = a->z + (b->z - a->z) * t; o->w = w;
            /* A new vertex on the right or bottom edge sits a quarter pixel inside, as GLEngine's clipper leaves it (the hair inside the limit truncates down; tools/ragegl/priv_test.c). */
            if (axis) o->y = sign > 0.0f ? limit + 1.0f / 128.0f : limit; else o->x = sign < 0.0f ? limit - 1.0f / 128.0f : limit;
            o->u = (a->u * wa + b->u * wb) * r; o->v = (a->v * wa + b->v * wb) * r;
            for (k = 0; k < 4; k++) o->c[k] = (a->c[k] * wa + b->c[k] * wb) * r;
            o->argb = ((uint32_t)(o->c[0] + 0.5f) << 24) | ((uint32_t)(o->c[1] + 0.5f) << 16) | ((uint32_t)(o->c[2] + 0.5f) << 8) | (uint32_t)(o->c[3] + 0.5f);
        }
    }
    return m;
}

static inline void pv_convert(m64_vertex *o, const pv_t *p, m64_org fb_h)
{
    float s = p->u * mach64_tex_mscale[0] + mach64_tex_mbias[0], t = p->v * mach64_tex_mscale[1] + mach64_tex_mbias[1];
    mach64_pack_vertex(o, p->x + fb_h.ox, fb_h.fh - p->y, p->z, p->w, mach64_black_rgb ? p->argb & 0xff000000u : p->argb);
    __builtin_memcpy(&o->s, &s, 4); __builtin_memcpy(&o->t, &t, 4);
}
/* One fan written as chip words straight into the batch: each vertex converted once and, slot 0 keeping the apex, each later triangle writing only its new vertex (the chip
 * takes the area's sign from the slot order).  W goes to the chip as given: the result does not depend on a common scale (tools/ragegl/priv_test.c, docs/re-notes/submit-speed.md).
 * Returns 0, nothing written, for state that needs the triangle-at-a-time path (emit_tri_rv); RAGE_AB=1 RAGE_PRIVDIRECT=0 forces that path. */
typedef struct { uint32_t s, t, si, ti, w, z, argb, xy; int in; } pv_w;
static inline uint32_t pv_bits(float f) { uint32_t u; __builtin_memcpy(&u, &f, 4); return u; }
static int pv_emit_direct(gld_context *ctx, const pv_t *p, int n)
{
    mach64_priv *pr = MACH64_PRIV(ctx); pv_w w[PV_MAX]; m64_org fb_h = FBH_OF(ctx); int i, textured, inset; uint32_t pm, *d;
    float ss = 1.0f, bs = 0.0f, ts = 1.0f, bt = 0.0f;
    static int dbg = -1;
    if (dbg < 0) dbg = getenv("RAGE_DRAWLOG") != 0 || getenv("RAGE_TRILOG") != 0;
    pm = mach64_gli_u32(ctx, GLI_POLYMODE);
    if (dbg || !pr->attached || mach64_fog_pre || (pm != 0x1b021b02u && pm != 0) || (mach64_gli_u32(ctx, GLI_OFFSET_EN) & 0x00010000u) || !mach64_tex_lod_fixed(ctx)) return 0;
    if (pr->hw.textured && pr->tex_slot) mach64_tex_select_lod(ctx, 1.0f, 1.0f);   /* the areas do not matter for such a texture */
    pr->qe_dirty = 1;
    mach64_frame_start(ctx);
    if (!pr->attached) return 1;
    if (mach64_tex_cpu2d && pr->zs_mode != 2) return 0;
    mach64_zs_prepare(ctx);
    if (pr->zs_mode == 2 || pr->hw.multitex) return 0;
    mach64_zs_note_hw(ctx);
    mach64_hw_begin(ctx, (size_t)(n - 2) * 26u + 64u);
    if (pr->batch.n + (size_t)(n - 2) * 26u > pr->batch.cap) return 0;
    textured = pr->hw.textured;
    inset = textured && pr->tex_w > 0 && pr->tex_h > 0 && !mach64_tex_noinset;
    if (inset) { m64_inset(pr->tex_w, &ss, &bs); m64_inset(pr->tex_h, &ts, &bt); }
    for (i = 0; i < n; i++) {
        pv_w *o = &w[i];
        const float bias = 1.0f / 256.0f;
        float x = p[i].x + fb_h.ox, y = fb_h.fh - p[i].y, s = p[i].u * mach64_tex_mscale[0] + mach64_tex_mbias[0], t = p[i].v * mach64_tex_mscale[1] + mach64_tex_mbias[1];
        int32_t xi = rage_f2q(gld_bits(x + bias)), yi = rage_f2q(gld_bits(y + bias)), zi = rage_f2q(gld_bits((p[i].z * 65535.0f + 0.5f) * 0.25f));
        if (zi < 0) zi = 0; else if (zi > 0xffff) zi = 0xffff;
        o->xy = (((uint32_t)xi & 0xffffu) << 16) | ((uint32_t)yi & 0xffffu);
        o->z = (uint32_t)zi << 15;
        o->w = p[i].w != 0.0f ? pv_bits(p[i].w) : pv_bits(1.0f);
        o->argb = mach64_black_rgb ? p[i].argb & 0xff000000u : p[i].argb;
        o->s = pv_bits(s); o->t = pv_bits(t);
        o->in = inset && m64_bits_in_range((int32_t)o->s) && m64_bits_in_range((int32_t)o->t);
        if (o->in) { o->si = pv_bits(gld_flt(o->s) * ss + bs); o->ti = pv_bits(gld_flt(o->t) * ts + bt); }
    }
    d = pr->batch.buf + pr->batch.n;
    {   int have[3] = { -1, -1, -1 };          /* what each vertex slot holds: index * 2 + "inset S/T" */
        for (i = 2; i < n; i++) {
            /* the new vertex goes into the slot that does not hold the previous one */
            const int s1 = (have[1] >> 1) == i - 1 ? i - 1 : (have[2] >> 1) == i - 1 ? i : i - 1, s2 = s1 == i ? i - 1 : i;
            const pv_w *a = &w[0], *b = &w[s1], *c = &w[s2];
            int x0 = (int16_t)(a->xy >> 16), y0 = (int16_t)a->xy, x1 = (int16_t)(b->xy >> 16), y1 = (int16_t)b->xy, x2 = (int16_t)(c->xy >> 16), y2 = (int16_t)c->xy;
            int dxa = x0 - x2, dyb = y1 - y2, dya = y0 - y2, dxb = x1 - x2, in, k, want[3]; float ooa;
            if ((unsigned)(dxa + 32767) <= 65534u && (unsigned)(dyb + 32767) <= 65534u && (unsigned)(dya + 32767) <= 65534u && (unsigned)(dxb + 32767) <= 65534u) {
                int cross = dxa * dyb - dya * dxb;
                if (cross == 0) continue;
                ooa = 16.0f / (float)cross;
            } else {
                long long cross = (long long)dxa * dyb - (long long)dya * dxb;
                if (cross == 0) continue;
                ooa = 16.0f / (float)cross;
            }
            in = a->in & b->in & c->in;
            want[0] = in; want[1] = s1 * 2 + in; want[2] = s2 * 2 + in;
            for (k = 0; k < 3; k++) if (have[k] != want[k]) {
                const pv_w *v = &w[want[k] >> 1];
                have[k] = want[k];
                d[0] = MACH64_ADRINDEX(MACH64_VERTEX_SLOT(k)) | (6u << 16);
                d[1] = in ? v->si : v->s; d[2] = in ? v->ti : v->t;
                d[3] = v->w; d[4] = 0; d[5] = v->z; d[6] = v->argb; d[7] = v->xy;
                d += 8;
            }
            d[0] = MACH64_ADRINDEX(MACH64_ONE_OVER_AREA_UC); d[1] = pv_bits(ooa); d += 2;
            pr->triangles++;
        }
    }
    pr->batch.n = (size_t)(d - pr->batch.buf);
    return 1;
}

/* The polygon p[0..n) as a fan. */
static void pv_draw(gld_context *ctx, const pv_t *p, int n)
{
    m64_vertex mv[PV_MAX]; m64_org fb_h; int i;
    static int direct = -1;
    if (direct < 0) { const char *e = getenv("RAGE_AB") ? getenv("RAGE_PRIVDIRECT") : 0; direct = !e || e[0] != '0'; }
    if (direct && pv_emit_direct(ctx, p, n)) return;
    fb_h = FBH_OF(ctx);
    for (i = 0; i < n; i++) pv_convert(&mv[i], &p[i], fb_h);
    /* &p[i] stands in for the GLEngine vertex: emit_tri_rv reads only x, y from it (offsets 0 and 4) */
    for (i = 2; i < n; i++) emit_tri_rv(ctx, &mv[0], &mv[i - 1], &mv[i], &p[0], &p[i - 1], &p[i]);
}

/* Brings the bound texture and depth state up to date; 0 = state the private path does not do. */
static int pv_state_ok(gld_context *ctx)
{
    mach64_sync_depth_from_gli(ctx);
    mach64_bind_texture(ctx);
    if (mach64_fog_on || mach64_fog_cpu || mach64_spec_mode || mach64_env_add || mach64_tex_cube || mach64_flat_on || mach64_tex_vofs[0] != 0x80u || mach64_tex_vofs[1] || mach64_zforce >= 0.0f) return 0;
    return 1;
}

static int rage_priv_fan(const rage_priv_vertex *v, int n, const float *xf, const int *clip)
{
    gld_context *ctx = g_priv_ctx;
    pv_t a[PV_MAX]; unsigned char code[PV_MAXIN]; int i, out = 0, all = 15; float x0, y0, x1, y1;
    if (!ctx || n < 3 || n > PV_MAXIN) return 0;
    if (!pv_state_ok(ctx)) return 0;
    x0 = (float)clip[0]; y0 = (float)clip[1]; x1 = (float)clip[2]; y1 = (float)clip[3];
    for (i = 0; i < n; i++) {
        pv_t *o = &a[i];
        o->x = xf[0] * v[i].x + xf[1]; o->y = xf[2] * v[i].y + xf[3]; o->z = v[i].z; o->w = v[i].rhw > 0.0f ? v[i].rhw : 1.0f; o->u = v[i].u; o->v = v[i].v; o->argb = v[i].argb;
        code[i] = (unsigned char)((o->x < x0) | (o->x > x1) << 1 | (o->y < y0) << 2 | (o->y > y1) << 3); out |= code[i]; all &= code[i];
    }
    if (all) return 1;                                        /* wholly beyond one edge: drawn, as nothing */
    if (out) {
        /* An edge of clip[] at or beyond the drawable's own edge is left to the chip (the kernel's scissor is the window), while the fan stays within a guard band.
         * An edge inside the drawable is clipped here: the chip knows nothing of it. */
        const mach64_priv *pr = MACH64_PRIV(ctx);
        const int chip = (x0 <= 0.0f) | (x1 >= (float)pr->fb_w) << 1 | (y0 <= 0.0f) << 2 | (y1 >= (float)pr->fb_h) << 3;
        if (chip) {
            for (i = 0; i < n; i++) if (!(a[i].x > -1024.0f && a[i].x < 2048.0f && a[i].y > -1024.0f && a[i].y < 1792.0f)) break;
            if (i == n) { out &= ~chip; for (i = 0; i < n; i++) code[i] &= (unsigned char)~chip; }
        }
    }
    if (!out) { pv_draw(ctx, a, n); return 1; }
    for (i = 0; i < n; i++) { a[i].c[0] = (float)(a[i].argb >> 24); a[i].c[1] = (float)((a[i].argb >> 16) & 255u); a[i].c[2] = (float)((a[i].argb >> 8) & 255u); a[i].c[3] = (float)(a[i].argb & 255u); }
    /* Each triangle of the fan is clipped on its own, as GLEngine does: the same vertices, so the chip samples the same texels.  Most triangles of such a fan are wholly
     * inside (drawn from the once-converted vertices) or wholly beyond one edge (nothing). */
    {   m64_vertex mv[PV_MAXIN]; m64_org fb_h = FBH_OF(ctx);
        for (i = 0; i < n; i++) if (!code[i]) pv_convert(&mv[i], &a[i], fb_h);
        for (i = 2; i < n; i++) {
            pv_t t[PV_MAX], u[PV_MAX], *p = t; int m = 3, o = code[0] | code[i - 1] | code[i];
            if (code[0] & code[i - 1] & code[i]) continue;
            if (!o) { emit_tri_rv(ctx, &mv[0], &mv[i - 1], &mv[i], &a[0], &a[i - 1], &a[i]); continue; }
            t[0] = a[0]; t[1] = a[i - 1]; t[2] = a[i];
            if (o & 1) { m = pv_clip(p, m, p == t ? u : t, 0, x0, 1.0f); p = p == t ? u : t; }
            if (o & 2) { m = pv_clip(p, m, p == t ? u : t, 0, x1, -1.0f); p = p == t ? u : t; }
            if (o & 4) { m = pv_clip(p, m, p == t ? u : t, 1, y0, 1.0f); p = p == t ? u : t; }
            if (o & 8) { m = pv_clip(p, m, p == t ? u : t, 1, y1, -1.0f); p = p == t ? u : t; }
            if (m >= 3) pv_draw(ctx, p, m);
        }
    }
    return 1;                                                 /* wholly outside: drawn, as nothing */
}
/* ---- version 2 (common/rage_priv.h): the application's vertices are already in the chip's formats ------------------------------------------------------------- */
static int rage_priv2_target(rage_target *out)
{
    gld_context *ctx = g_priv_ctx; m64_org fb_h; const mach64_priv *pr;
    if (!ctx) return 0;
    pr = MACH64_PRIV(ctx); fb_h = FBH_OF(ctx);
    out->ox = fb_h.ox; out->oy = fb_h.fh; out->width = (int)pr->fb_w; out->height = (int)pr->fb_h;
    return 1;
}

static int rage_priv2_tex_map(float m[4], float inset[4])
{
    gld_context *ctx = g_priv_ctx; const mach64_priv *pr;
    if (!ctx || !pv_state_ok(ctx)) return 0;
    pr = MACH64_PRIV(ctx);
    m[0] = mach64_tex_mscale[0]; m[1] = mach64_tex_mbias[0]; m[2] = mach64_tex_mscale[1]; m[3] = mach64_tex_mbias[1];
    inset[0] = inset[2] = 1.0f; inset[1] = inset[3] = 0.0f;
    if (pr->hw.textured && pr->tex_w > 0 && pr->tex_h > 0 && !mach64_tex_noinset) { m64_inset(pr->tex_w, &inset[0], &inset[1]); m64_inset(pr->tex_h, &inset[2], &inset[3]); }
    return 1;
}

static int rage_priv2_fan(const rage_pos *const *p, const rage_st *st, int n)
{
    gld_context *ctx = g_priv_ctx; mach64_priv *pr; uint32_t pm, *d; int have[3] = { -1, -1, -1 }, i;
    if (!ctx || n < 3 || n > PV_MAX || !pv_state_ok(ctx)) return 0;
    pr = MACH64_PRIV(ctx);
    pm = mach64_gli_u32(ctx, GLI_POLYMODE);
    if (!pr->attached || mach64_black_rgb || mach64_fog_pre || (pm != 0x1b021b02u && pm != 0) || (mach64_gli_u32(ctx, GLI_OFFSET_EN) & 0x00010000u) || !mach64_tex_lod_fixed(ctx)) return 0;
    if (pr->hw.textured && pr->tex_slot) mach64_tex_select_lod(ctx, 1.0f, 1.0f);
    pr->qe_dirty = 1;
    mach64_frame_start(ctx);
    if (!pr->attached) return 1;
    if (mach64_tex_cpu2d && pr->zs_mode != 2) return 0;
    mach64_zs_prepare(ctx);
    if (pr->zs_mode == 2 || pr->hw.multitex) return 0;
    mach64_zs_note_hw(ctx);
    mach64_hw_begin(ctx, (size_t)(n - 2) * 26u + 64u);
    if (pr->batch.n + (size_t)(n - 2) * 26u > pr->batch.cap) return 0;
    d = pr->batch.buf + pr->batch.n;
    for (i = 2; i < n; i++) {
        const int s1 = have[1] == i - 1 ? i - 1 : have[2] == i - 1 ? i : i - 1, s2 = s1 == i ? i - 1 : i;      /* the new vertex takes the slot not holding the last one */
        const uint32_t axy = p[0]->xy, bxy = p[s1]->xy, cxy = p[s2]->xy;
        const int dxa = (int16_t)(axy >> 16) - (int16_t)(cxy >> 16), dyb = (int16_t)bxy - (int16_t)cxy, dya = (int16_t)axy - (int16_t)cxy, dxb = (int16_t)(bxy >> 16) - (int16_t)(cxy >> 16);
        int k, want[3]; float ooa;
        if ((unsigned)(dxa + 32767) <= 65534u && (unsigned)(dyb + 32767) <= 65534u && (unsigned)(dya + 32767) <= 65534u && (unsigned)(dxb + 32767) <= 65534u) {
            const int cross = dxa * dyb - dya * dxb;
            if (cross == 0) continue;
            ooa = 16.0f / (float)cross;
        } else {
            const long long cross = (long long)dxa * dyb - (long long)dya * dxb;
            if (cross == 0) continue;
            ooa = 16.0f / (float)cross;
        }
        want[0] = 0; want[1] = s1; want[2] = s2;
        for (k = 0; k < 3; k++) if (have[k] != want[k]) {
            const rage_pos *v = p[want[k]];
            have[k] = want[k];
            d[0] = MACH64_ADRINDEX(MACH64_VERTEX_SLOT(k)) | (6u << 16);
            d[1] = pv_bits(st[want[k]].s); d[2] = pv_bits(st[want[k]].t);
            d[3] = pv_bits(v->w); d[4] = 0; d[5] = v->z; d[6] = v->argb; d[7] = v->xy;
            d += 8;
        }
        d[0] = MACH64_ADRINDEX(MACH64_ONE_OVER_AREA_UC); d[1] = pv_bits(ooa); d += 2;
        pr->triangles++;
    }
    pr->batch.n = (size_t)(d - pr->batch.buf);
    return 1;
}

static const rage_priv2 g_priv2 = { RAGE_PRIV2_VERSION, rage_priv2_target, rage_priv2_tex_map, rage_priv2_fan };

void mach64_priv_publish(gld_context *ctx)
{
    char s[24]; const char *e = getenv("RAGE_PRIVATE");
    if (e && e[0] == '0') return;
    g_priv_ctx = ctx;
    snprintf(s, sizeof s, "%lu", (unsigned long)(uintptr_t)&rage_priv_fan); setenv("RAGE_PRIV", s, 1);
    snprintf(s, sizeof s, "%lu", (unsigned long)(uintptr_t)&g_priv2); setenv("RAGE_PRIV2", s, 1);
}
void mach64_priv_forget(gld_context *ctx) { if (g_priv_ctx == ctx) g_priv_ctx = 0; }
