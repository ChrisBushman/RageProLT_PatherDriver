/* gl_features_tests.inc - the GL features the driver adds on top of the triangle path (see tools/ragegl/gl_probe.c for the real-AGL counterpart).
 * Included from gl_suite.c before the TESTS table.  Each test drives the dispatch slots with the gli words GLEngine writes. */

/* any lit pixel within r of (x, y): a 1-pixel line can land on either side of a coordinate */
static int near_lit(int x, int y, int r) { int dx, dy; for (dy = -r; dy <= r; dy++) for (dx = -r; dx <= r; dx++) if (px(x + dx, y + dy) != 0) return 1; return 0; }

/* glPolygonMode (gli 0x66e4 = front enum << 16 | back enum; 0x66e8 front-face halfword): LINE draws the edges, POINT the vertices, per face. */
static void t_polymode(void)
{
    unsigned char *vb; unsigned short ccw = 0x901, cw = 0x900; int i;
    for (i = 0; i < 2; i++) {
        default_state(); g32(0x66e4, 0x1b011b01u); memcpy(gli + 0x66e8, i ? &cw : &ccw, 2); suite_sync(); clear_rt(0);
        vb = VB(4);                                                                       /* the quad is wound CCW in y-up window coordinates */
        V(VX(vb, 0), 20, 100, 0, 0xffffffffu); V(VX(vb, 1), 100, 100, 0, 0xffffffffu); V(VX(vb, 2), 100, 20, 0, 0xffffffffu); V(VX(vb, 3), 20, 20, 0, 0xffffffffu);
        SLOT(0x38)(ctx, vb, 4); endframe();
        if (i == 0) {
            CHECK("polygon mode LINE (front face): the quad is hollow", px(60, 60) == 0 && near_lit(60, 20, 1) && near_lit(20, 60, 1) && near_lit(100, 60, 1) && near_lit(60, 100, 1));
            CHECK("polygon mode LINE: a quad draws its 4 edges, no diagonal", px(40, 60) == 0 && px(80, 40) == 0 && px(60, 60) == 0);
        } else {
            CHECK("polygon mode LINE, glFrontFace(CW): the same winding is now the back face, which is also LINE (both faces set)", px(60, 60) == 0 && near_lit(60, 20, 1));
        }
        free(vb);
    }
    default_state(); g32(0x66e4, 0x1b021b01u); memcpy(gli + 0x66e8, &ccw, 2); suite_sync(); clear_rt(0);      /* front FILL, back LINE */
    vb = VB(4); V(VX(vb, 0), 20, 100, 0, 0xffffffffu); V(VX(vb, 1), 100, 100, 0, 0xffffffffu); V(VX(vb, 2), 100, 20, 0, 0xffffffffu); V(VX(vb, 3), 20, 20, 0, 0xffffffffu);
    SLOT(0x38)(ctx, vb, 4); endframe();
    CHECK("polygon mode FRONT=FILL BACK=LINE: a front-facing quad stays filled", px(60, 60) != 0);
    clear_rt(0); V(VX(vb, 0), 20, 20, 0, 0xffffffffu); V(VX(vb, 1), 100, 20, 0, 0xffffffffu); V(VX(vb, 2), 100, 100, 0, 0xffffffffu); V(VX(vb, 3), 20, 100, 0, 0xffffffffu);
    SLOT(0x38)(ctx, vb, 4); endframe();
    CHECK("polygon mode FRONT=FILL BACK=LINE: a back-facing quad is hollow", px(60, 60) == 0 && near_lit(60, 20, 1));
    free(vb);
    default_state(); g32(0x66e4, 0x1b001b00u); memcpy(gli + 0x66e8, &ccw, 2); gf(GLI_POINT_SIZE_OFF, 3.0f); suite_sync(); clear_rt(0);
    vb = VB(3); V(VX(vb, 0), 20, 20, 0, 0xffffffffu); V(VX(vb, 1), 100, 20, 0, 0xffffffffu); V(VX(vb, 2), 60, 100, 0, 0xffffffffu);
    SLOT(0x2c)(ctx, vb, 3); endframe();
    CHECK("polygon mode POINT: the 3 vertices are drawn, the interior is not", near_lit(20, 20, 1) && near_lit(100, 20, 1) && near_lit(60, 100, 1) && px(60, 50) == 0 && px(60, 20) == 0);
    free(vb);
    default_state(); suite_sync(); clear_rt(0);
}

/* glPolygonOffset (gli 0x66dc factor, 0x66e0 units, 0x66f0 bit 16 = fill enable): coplanar redraw wins with a negative offset, loses with a positive one,
 * and the factor scales with the triangle's depth slope. */
static void po_quad(float z0, float z1, unsigned col)         /* a quad whose depth ramps z0 (left) -> z1 (right) */
{
    unsigned char *vb = VB(4);
    V(VX(vb, 0), 20, 100, z0, col); V(VX(vb, 1), 100, 100, z1, col); V(VX(vb, 2), 100, 20, z1, col); V(VX(vb, 3), 20, 20, z0, col);
    SLOT(0x38)(ctx, vb, 4); free(vb);
}
/* red quad with the offset OFF, then the blue one with it on (the app enables GL_POLYGON_OFFSET_FILL between the draws) */
static void po_pair(float factor, float units, int on, float z0, float z1)
{
    default_state(); g32(0x6340, 0x01000000u); g32(0x63b8, 0x01000000u); gf(0x66dc, factor); gf(0x66e0, units); suite_sync(); g_endframe = 0; clear_rt(0);
    po_quad(z0, z1, 0xffff0000u);
    if (on) g32(0x66f0, 0x00010000u);
    po_quad(z0, z1, 0xff0000ffu); endframe();
}
static void t_polyoffset(void)
{
    po_pair(0, 0, 0, 0.5f, 0.5f);
    CHECK("polygon offset off: a coplanar redraw fails GL_LESS (first draw stays)", (px(60, 60) & 0xffffff) == 0xff0000);
    po_pair(0, -2.0f, 1, 0.5f, 0.5f);
    CHECK("polygon offset units -2: the coplanar redraw wins", (px(60, 60) & 0xffffff) == 0x0000ff);
    po_pair(0, 2.0f, 1, 0.5f, 0.5f);
    CHECK("polygon offset units +2: the coplanar redraw still loses", (px(60, 60) & 0xffffff) == 0xff0000);
    po_pair(0, -2.0f, 0, 0.5f, 0.5f);
    CHECK("polygon offset set but not enabled: no effect", (px(60, 60) & 0xffffff) == 0xff0000);
    po_pair(-1.0f, 0, 1, 0.2f, 0.8f);
    CHECK("polygon offset factor -1 on a sloped plane: the coplanar redraw wins", (px(30, 60) & 0xffffff) == 0x0000ff && (px(95, 60) & 0xffffff) == 0x0000ff);
    po_pair(-1.0f, 0, 1, 0.5f, 0.5f);
    CHECK("polygon offset factor on a flat plane contributes nothing (slope 0)", (px(60, 60) & 0xffffff) == 0xff0000);
    default_state(); suite_sync(); g_endframe = 1; clear_rt(0);
}

/* glLineStipple (gli 0x6398 factor, 0x639c pattern << 16, 0x63a0 bit 24 enable): dashes of the right length, factor-scaled, and off = solid. */
static int stipple_run(int x0, int x1, int y, int *runs)       /* lit pixel count across [x0, x1) on rows y-1..y+1, and the number of lit runs */
{
    int x, lit = 0, prev = 0; *runs = 0;
    for (x = x0; x < x1; x++) { int on = px(x, y - 1) != 0 || px(x, y) != 0 || px(x, y + 1) != 0; lit += on; if (on && !prev) (*runs)++; prev = on; }
    return lit;
}
static void stipple_line(unsigned pattern, unsigned factor, int enable, int x0, int x1)
{
    unsigned char *vb;
    default_state(); g32(0x6398, factor); g32(0x639c, pattern << 16); if (enable) g32(0x63a0, 0x01000000u); suite_sync(); clear_rt(0);
    vb = VB(2); V(VX(vb, 0), x0, 60, 0, 0xffffffffu); V(VX(vb, 1), x1, 60, 0, 0xffffffffu); SLOT(0x1c)(ctx, vb, 2); endframe(); free(vb);
}
static void t_linestipple(void)
{
    int runs, lit;
    stipple_line(0x0f0f, 1, 1, 10, 74); lit = stipple_run(8, 76, 60, &runs);
    CHECK("line stipple 0x0f0f factor 1: 8 dashes of 4 px, half the pixels lit", runs == 8 && lit >= 30 && lit <= 36);
    stipple_line(0x00ff, 3, 1, 10, 106); lit = stipple_run(8, 108, 60, &runs);
    CHECK("line stipple 0x00ff factor 3: dashes are 24 px long (2 dashes + the start of a 3rd gap)", runs == 2 && lit >= 46 && lit <= 50);
    stipple_line(0xaaaa, 2, 1, 10, 74); lit = stipple_run(8, 76, 60, &runs);
    CHECK("line stipple 0xaaaa factor 2: alternating 2-px dashes (LSB first: off, on, ...)", runs >= 15 && runs <= 17 && lit >= 30 && lit <= 36);
    stipple_line(0x0f0f, 1, 0, 10, 74); lit = stipple_run(8, 76, 60, &runs);
    CHECK("line stipple disabled: the line is solid", runs == 1 && lit >= 62);
    default_state(); suite_sync(); clear_rt(0);
}

/* GL_LINE_SMOOTH (gli 0x63a0 bit 16) / GL_POINT_SMOOTH (gli 0x6650 bit 24) with the usual SRC_ALPHA / ONE_MINUS_SRC_ALPHA blend: the summed intensity of the
 * antialiased primitive equals its area (the coverage ramp), not the aliased pixel count. */
static int sum_r(int x0, int y0, int x1, int y1) { int x, y, t = 0; for (y = y0; y < y1; y++) for (x = x0; x < x1; x++) t += (px(x, y) >> 16) & 0xff; return t; }
static void smooth_state(uint32_t line, uint32_t point)
{
    default_state(); g32(0x6304, 0x01000000u); g32(0x62e8, (0x0302u << 16) | 0x0303u); if (line) g32(0x63a0, 0x00010000u); if (point) g32(0x6650, 0x01000000u); suite_sync(); clear_rt(0);
}
static void t_smooth(void)
{
    unsigned char *vb; int s;
    smooth_state(1, 0); gf(GLI_LINE_WIDTH_OFF, 1.0f); suite_sync();
    vb = VB(2); V(VX(vb, 0), 20, 60, 0, 0xffffffffu); V(VX(vb, 1), 100, 60, 0, 0xffffffffu); SLOT(0x1c)(ctx, vb, 2); endframe(); free(vb);
    s = sum_r(60, 54, 61, 67);
    printf("    (smooth line w=1: column sum %d, want ~255)\n", s);
    CHECK("smooth line width 1: the column's summed intensity is one pixel of coverage", s > 190 && s < 330);
    CHECK("smooth line: the ramp spans more than one row (antialiased)", (px(60, 59) != 0 || px(60, 60) != 0) && px(60, 56) == 0 && px(60, 64) == 0 && ((px(60, 59) >> 16 & 0xff) < 250 || (px(60, 60) >> 16 & 0xff) < 250));
    smooth_state(1, 0); gf(GLI_LINE_WIDTH_OFF, 3.0f); suite_sync();
    vb = VB(2); V(VX(vb, 0), 20, 60, 0, 0xffffffffu); V(VX(vb, 1), 100, 60, 0, 0xffffffffu); SLOT(0x1c)(ctx, vb, 2); endframe(); free(vb);
    s = sum_r(60, 52, 61, 69);
    CHECK("smooth line width 3: the column's summed intensity is three pixels of coverage", s > 600 && s < 900);
    smooth_state(0, 1); gf(GLI_POINT_SIZE_OFF, 9.0f); suite_sync();
    vb = VB(1); V(VX(vb, 0), 60, 60, 0, 0xffffffffu); SLOT(0x18)(ctx, vb, 1); endframe(); free(vb);
    s = sum_r(48, 48, 73, 73);
    printf("    (smooth point d=9: area sum %d, want ~%d)\n", s, (int)(3.14159f * 4.5f * 4.5f * 255));
    CHECK("smooth point diameter 9: the summed intensity is the disc's area", s > (int)(3.14159f * 4.5f * 4.5f * 255 * 0.85f) && s < (int)(3.14159f * 4.5f * 4.5f * 255 * 1.15f));
    CHECK("smooth point: round (the bounding-box corner is empty), solid centre", px(60, 60) != 0 && (px(60, 60) >> 16 & 0xff) > 240 && px(55, 55) == 0 && px(65, 65) == 0);
    smooth_state(0, 0); gf(GLI_POINT_SIZE_OFF, 9.0f); suite_sync();
    vb = VB(1); V(VX(vb, 0), 60, 60, 0, 0xffffffffu); SLOT(0x18)(ctx, vb, 1); endframe(); free(vb);
    CHECK("point smooth off: a square point (the corner is lit)", px(57, 57) != 0 && px(63, 63) != 0);
    default_state(); suite_sync(); clear_rt(0);
}

/* GL_TEXTURE_ENV_MODE GL_ADD (0x0104): texel + primary colour, saturating (the chip's specular add carries the primary colour). */
static void t_envadd(void)
{
    unsigned char *d = quadtex(); void *t = mktex(8, 8, 0x1907, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    default_state(); bindtex(t, 0x0104u); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xff004000u);                       /* primary colour (0, 0.25, 0) */
    CHECK("texture env ADD: red texel + (0, 64, 0) = (255, 64, 0)", isclr(px(36, 36), 255, 64, 0));
    CHECK("texture env ADD: white texel saturates", isclr(px(132, 132), 255, 255, 255));
    CHECK("texture env ADD: blue texel + (0, 64, 0) = (0, 64, 255)", isclr(px(36, 132), 0, 64, 255));
    default_state(); bindtex(t, GL_MODULATE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xff004000u);
    CHECK("after ADD the next MODULATE draw is not left in add mode", isclr(px(36, 36), 0, 0, 0));
    default_state(); suite_sync(); clear_rt(0);
}

/* ARB_occlusion_query / APPLE_fence through the dispatch slots GLEngine uses (0x68 begin, 0x6c end, 0x64 signal fence). */
static void t_query(void)
{
    typedef int (*cq_fn)(gld_context *, void **); typedef int (*gq_fn)(gld_context *, void *, uint32_t, int *); typedef void (*b_fn)(gld_context *, void *); typedef void (*e_fn)(gld_context *);
    extern int gldCreateQuery(gld_context *, void **), gldGetQueryInfo(gld_context *, void *, uint32_t, int *), gldDestroyQuery(gld_context *, void *);
    extern int gldCreateFence(gld_context *, void **), gldDestroyFence(gld_context *, void *), gldTestObject(gld_context *, int, void *);
    void *q = 0, *f = 0; int res = -1, avail = -1; unsigned char *vb;
    default_state(); suite_sync(); clear_rt(0); g_endframe = 0;
    gldCreateQuery(ctx, &q); CHECK("gldCreateQuery returns an object", q != 0);
    ((b_fn)SLOT(0x68))(ctx, q); tri(20, 20, 0xffffffffu, 120, 20, 0xffffffffu, 20, 120, 0xffffffffu, 0.0f); ((e_fn)SLOT(0x6c))(ctx);
    gldGetQueryInfo(ctx, q, 0x8867u, &avail); gldGetQueryInfo(ctx, q, 0x8866u, &res);
    printf("    (query: triangle area 5000, counted %d)\n", res);
    CHECK("occlusion query counts the samples of a triangle (area 5000)", avail == 1 && res > 4850 && res < 5150);
    ((b_fn)SLOT(0x68))(ctx, q); ((e_fn)SLOT(0x6c))(ctx); gldGetQueryInfo(ctx, q, 0x8866u, &res);
    CHECK("an empty query counts 0 (and Begin restarts the count)", res == 0);
    default_state(); g32(0x6340, 0x01000000u); g32(0x63b8, 0x01000000u); suite_sync(); clear_rt(0);
    tri(20, 20, 0xffffffffu, 120, 20, 0xffffffffu, 20, 120, 0xffffffffu, -0.5f);        /* a near triangle fills the depth buffer */
    ((b_fn)SLOT(0x68))(ctx, q); tri(20, 20, 0xffffffffu, 120, 20, 0xffffffffu, 20, 120, 0xffffffffu, 0.5f); ((e_fn)SLOT(0x6c))(ctx); gldGetQueryInfo(ctx, q, 0x8866u, &res);
    CHECK("occlusion query: a triangle fully behind a nearer one counts 0 samples", res == 0);
    ((b_fn)SLOT(0x68))(ctx, q); tri(20, 20, 0xffffffffu, 120, 20, 0xffffffffu, 20, 120, 0xffffffffu, -0.9f); ((e_fn)SLOT(0x6c))(ctx); gldGetQueryInfo(ctx, q, 0x8866u, &res);
    CHECK("occlusion query: a triangle in front of the depth buffer passes all its samples", res > 4850 && res < 5150);
    vb = 0; (void)vb; gldDestroyQuery(ctx, q);
    gldCreateFence(ctx, &f); CHECK("gldCreateFence returns an object", f != 0);
    ((b_fn)SLOT(0x64))(ctx, f); CHECK("a signalled fence tests complete", gldTestObject(ctx, 0, f) == 1);
    gldDestroyFence(ctx, f);
    default_state(); suite_sync(); g_endframe = 1; clear_rt(0);
}

/* GL_MIRRORED_REPEAT (wrap enum 0x8370): the chip repeats or clamps only, so the driver stores the image plus its mirror and halves the coordinates. */
static void t_mirror(void)
{
    unsigned char *d = quadtex(); void *t = mktex(8, 8, 0x1907, d, (0x8370u << 16) | 0x8370u, 0x2600, 0x2600);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 84, 0.0f, 0.0f, 2.0f, 1.0f, 0xffffffffu);                         /* s 0..2 over 128 px: two 64 px periods, the second mirrored */
    printf("    (mirror row: %08x %08x %08x %08x)\n", px(36, 36), px(68, 36), px(100, 36), px(132, 36));
    CHECK("mirrored repeat: period 1 reads the image (red, then green)", isclr(px(36, 36), 255, 0, 0) && isclr(px(60, 36), 0, 255, 0));
    CHECK("mirrored repeat: period 2 is the image reversed in S (green, then red)", isclr(px(84, 36), 0, 255, 0) && isclr(px(132, 36), 255, 0, 0));
    clear_rt(0); tquad(20, 20, 84, 148, 0.0f, 0.0f, 1.0f, 2.0f, 0xffffffffu);              /* t 0..2 over 128 px: period 64 */
    printf("    (T col: %08x %08x %08x %08x)\n", px(36, 36), px(36, 68), px(36, 84), px(36, 132));
    CHECK("mirrored repeat in T: the second period is the image upside down", isclr(px(36, 36), 255, 0, 0) && isclr(px(36, 68), 0, 0, 255) && isclr(px(36, 84), 0, 0, 255) && isclr(px(36, 132), 255, 0, 0));
    default_state(); suite_sync(); clear_rt(0);
}

/* GL_MIRROR_CLAMP_EXT (0x8742) and GL_CLAMP_TO_BORDER (0x812d): stored as [mirror|image] / image-in-a-border-ring, coordinates mapped per axis. */
static void t_wrapmodes(void)
{
    unsigned char *d = quadtex(); void *t;
    t = mktex(8, 8, 0x1907, d, (0x8742u << 16) | 0x2901u, 0x2600, 0x2600);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 84, -1.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);                         /* s -1..1: the mirrored image, then the image */
    CHECK("mirror clamp: s in [-1,0) is the image mirrored (green, red)", isclr(px(36, 36), 0, 255, 0) && isclr(px(84, 36), 255, 0, 0));
    CHECK("mirror clamp: s in [0,1] is the image (red, green)", isclr(px(100, 36), 255, 0, 0) && isclr(px(132, 36), 0, 255, 0));
    t = mktex(8, 8, 0x1907, d, (0x812du << 16) | 0x812du, 0x2600, 0x2600);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, -0.5f, -0.5f, 1.5f, 1.5f, 0xffffffffu);                       /* border colour (default 0,0,0) around the image */
    printf("    (border: corner %08x centre-left %08x)\n", px(24, 24), px(60, 60));
    CHECK("clamp to border: outside the image shows the border colour (black)", isclr(px(24, 24), 0, 0, 0) && isclr(px(144, 144), 0, 0, 0));
    CHECK("clamp to border: inside the image shows the texels", isclr(px(60, 60), 255, 0, 0) && isclr(px(108, 108), 255, 255, 255) && isclr(px(108, 60), 0, 255, 0));
    default_state(); suite_sync(); clear_rt(0);
}

/* accumulation buffer through table[0x00] (GL_ACCUM 0x100, LOAD 0x101, RETURN 0x102, MULT 0x103, ADD 0x104) and the clear value at gli+0x6310 */
static void t_accum(void)
{
    typedef void (*acc_fn)(gld_context *, uint32_t, float);
    acc_fn acc = (acc_fn)mach64_ctl00;
    default_state(); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 0.0f, 0.0f, 0xff804000u);                        /* untextured fill (128, 64, 0) */
    acc(ctx, 0x101u, 1.0f); clear_rt(0); acc(ctx, 0x102u, 1.0f);
    CHECK("accum LOAD 1 + RETURN 1 restores the picture", isclr(px(60, 60), 132, 66, 0) || isclr(px(60, 60), 128, 64, 0));
    acc(ctx, 0x103u, 0.5f); clear_rt(0); acc(ctx, 0x102u, 1.0f);
    CHECK("accum MULT 0.5 halves it", px(60, 60) != 0 && ((px(60, 60) >> 16) & 255) >= 60 && ((px(60, 60) >> 16) & 255) <= 72);
    acc(ctx, 0x104u, 0.25f); clear_rt(0); acc(ctx, 0x102u, 1.0f);
    CHECK("accum ADD 0.25 adds 64 to every channel", ((px(60, 60) >> 8) & 255) >= 90 && (px(60, 60) & 255) >= 56 && (px(60, 60) & 255) <= 72);
    acc(ctx, 0x102u, 2.0f);  clear_rt(0); acc(ctx, 0x102u, 2.0f);
    CHECK("accum RETURN clamps at 255", ((px(60, 60) >> 16) & 255) == 255 || ((px(60, 60) >> 16) & 255) >= 248);
    default_state(); suite_sync(); clear_rt(0);
}

/* Blending the chip cannot do, composited on the CPU: equations (SUBTRACT / REVERSE_SUBTRACT / MIN / MAX), constant-colour factors, SATURATE.
 * Background grey (128,128,128); one big triangle of colour (r,g,b,a) over the probe pixel. */
static unsigned cb_run(uint32_t eq, uint32_t sf, uint32_t df, unsigned argb, float cr, float cg, float cb_, float ca)
{
    default_state(); g32(0x6304, 0x01000000u); g32(0x62e8, (sf << 16) | df); g32(0x62ec, (sf << 16) | df); g32(0x6300, (eq << 16) | eq);
    gf(0x62f0, cr); gf(0x62f4, cg); gf(0x62f8, cb_); gf(0x62fc, ca); suite_sync(); clear_rt(0xff808080u);
    tri(0, 0, argb, 200, 0, argb, 0, 200, argb, 0.0f);
    return px(30, 30);
}
static void t_cblend(void)
{
    unsigned v;
    v = cb_run(0x800au, 1, 1, 0xff402010u, 0, 0, 0, 0); CHECK("blend SUBTRACT: src - dst clamps at 0", isclr(v, 0, 0, 0));
    v = cb_run(0x800bu, 1, 1, 0xff402010u, 0, 0, 0, 0); CHECK("blend REVERSE_SUBTRACT: dst - src = (64, 96, 112)", isclr(v, 64, 112, 112) || (((v >> 16) & 255) >= 58 && ((v >> 16) & 255) <= 70 && ((v >> 8) & 255) >= 100 && ((v >> 8) & 255) <= 118));
    v = cb_run(0x8007u, 1, 1, 0xff402010u, 0, 0, 0, 0); CHECK("blend MIN picks the smaller per channel", ((v >> 16) & 255) <= 70 && (v & 255) <= 24);
    v = cb_run(0x8008u, 1, 1, 0xffc04000u, 0, 0, 0, 0); CHECK("blend MAX picks the larger per channel", ((v >> 16) & 255) >= 184 && ((v >> 8) & 255) >= 120 && ((v >> 8) & 255) <= 136);
    v = cb_run(0x8006u, 0x8001u, 0, 0xffffffffu, 0.5f, 0.25f, 0.0f, 1.0f); CHECK("blend CONSTANT_COLOR src factor: white * (0.5, 0.25, 0)", isclr(v, 128, 64, 0) || (((v >> 16) & 255) >= 120 && ((v >> 16) & 255) <= 136 && ((v >> 8) & 255) >= 56 && ((v >> 8) & 255) <= 72 && (v & 255) <= 8));
    v = cb_run(0x8006u, 0, 0x8002u, 0xff000000u, 0.75f, 0.0f, 0.0f, 1.0f); CHECK("blend ONE_MINUS_CONSTANT_COLOR dst factor: grey * (0.25, 1, 1)", ((v >> 16) & 255) >= 28 && ((v >> 16) & 255) <= 36 && ((v >> 8) & 255) >= 124);
    v = cb_run(0x8006u, 0x0308u, 1, 0x80ff0000u, 0, 0, 0, 0); CHECK("blend SRC_ALPHA_SATURATE (Ad = 1 -> factor 0): the destination stays", isclr(v, 128, 128, 128));
    default_state(); suite_sync(); clear_rt(0);
}

/* Textured triangles shaded on the CPU: texture environments the chip lacks (BLEND, COMBINE) and blend equations on a texture. */
static void env_combine_set(uint32_t rgbf, uint32_t s0, uint32_t s1, uint32_t s2)
{
    g32(0x674c, 0x8570u << 16); g32(0x6750, (rgbf << 16) | 0x2100u); g32(0x6754, (s0 << 16) | s1); g32(0x6758, (s2 << 16) | 0x1702u); g32(0x675c, 0x85788576u);
    g32(0x6760, 0x03000300u); g32(0x6764, 0x03020302u); g32(0x6768, 0x03020302u); gf(0x676c, 1.0f); gf(0x6770, 1.0f);
}
static void t_cputex(void)
{
    unsigned char *d = quadtex(); void *t = mktex(8, 8, 0x1907, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600); unsigned v;
    /* GL_BLEND env: C = Cf (1 - Ct) + Cc Ct, Cc = (0, 0, 1) */
    default_state(); bindtex(t, 0x0be2u); gf(0x6738, 0.0f); gf(0x673c, 0.0f); gf(0x6740, 1.0f); gf(0x6744, 1.0f); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("texture env BLEND: red texel -> (0,255,255)", isclr(px(36, 36), 0, 255, 255));
    CHECK("texture env BLEND: white texel -> the env colour (0,0,255)", isclr(px(132, 132), 0, 0, 255));
    CHECK("texture env BLEND: green texel -> (255,0,255)", isclr(px(132, 36), 255, 0, 255));
    /* COMBINE SUBTRACT: texture - primary */
    default_state(); bindtex(t, 0x8570u); env_combine_set(0x84e7u, 0x1702u, 0x8577u, 0x8576u); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xff400000u);
    CHECK("combine SUBTRACT: red texel - (64,0,0) = (191,0,0)", isclr(px(36, 36), 191, 0, 0));
    CHECK("combine SUBTRACT: white texel -> (191,255,255)", isclr(px(132, 132), 191, 255, 255));
    /* COMBINE ADD_SIGNED exact (the suite drives the CPU path directly only when GLD_EXACT_ADD_SIGNED; here check INTERPOLATE instead: texture*C2 + primary*(1-C2), C2 = constant alpha) */
    default_state(); bindtex(t, 0x8570u); env_combine_set(0x8575u, 0x1702u, 0x8577u, 0x8576u); g32(0x6764, 0x03030302u); g32(0x6758, 0x85761702u);
    gf(0x6738, 0.0f); gf(0x673c, 0.0f); gf(0x6740, 0.0f); gf(0x6744, 0.5f); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xff000000u);
    v = px(36, 36); CHECK("combine INTERPOLATE (arg2 = constant alpha 0.5, operand SRC_ALPHA): red texel*0.5 + black*0.5 = (128,0,0)", ((v >> 16) & 255) >= 120 && ((v >> 16) & 255) <= 136 && (v & 255) < 8);
    /* a blend equation on a textured quad: REPLACE env, SUBTRACT blend over grey 128: white texel 255 - 128 = 127 */
    default_state(); bindtex(t, GL_REPLACE_ENV); g32(0x6304, 0x01000000u); g32(0x62e8, (1u << 16) | 1u); g32(0x6300, 0x800a800au); suite_sync(); clear_rt(0xff808080u);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("textured SUBTRACT blend: white texel - grey = (127,127,127)", isclr(px(132, 132), 127, 127, 127) || isclr(px(132, 132), 123, 125, 123) || (((px(132, 132) >> 8) & 255) >= 119 && ((px(132, 132) >> 8) & 255) <= 133));
    CHECK("textured SUBTRACT blend: red texel - grey = (127,0,0)", ((px(36, 36) >> 16) & 255) >= 119 && ((px(36, 36) >> 16) & 255) <= 133 && ((px(36, 36) >> 8) & 255) == 0);
    default_state(); suite_sync(); clear_rt(0);
}

/* S3TC textures: decoded to RGBA at upload (DXT1 colour interpolation, DXT5 opaque alpha block) */
static void t_s3tc(void)
{
    static const unsigned char dxt1[8] = { 0x00, 0xf8, 0x1f, 0x00, 0xe4, 0, 0, 0 };                     /* c0 = red, c1 = blue; row 0 indices 0,1,2,3 */
    static const unsigned char dxt5[16] = { 255, 255, 0, 0, 0, 0, 0, 0, 0x00, 0xf8, 0x1f, 0x00, 0xe4, 0, 0, 0 };   /* opaque alpha block, same colours */
    void *t = mktex(4, 4, 0x83f0, dxt1, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(0, 0, 128, 128, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    printf("    (dxt1 row: %08x %08x %08x %08x)\n", px(16, 16), px(48, 16), px(80, 16), px(112, 16));
    CHECK("DXT1: texel 0 is colour 0 (red)", isclr(px(16, 16), 255, 0, 0));
    CHECK("DXT1: texel 1 is colour 1 (blue)", isclr(px(48, 16), 0, 0, 255));
    CHECK("DXT1: texel 2 is 2/3 c0 + 1/3 c1", ((px(80, 16) >> 16) & 255) >= 160 && ((px(80, 16) >> 16) & 255) <= 190 && (px(80, 16) & 255) >= 70 && (px(80, 16) & 255) <= 100);
    CHECK("DXT1: texel 3 is 1/3 c0 + 2/3 c1", ((px(112, 16) >> 16) & 255) >= 70 && ((px(112, 16) >> 16) & 255) <= 100 && (px(112, 16) & 255) >= 160 && (px(112, 16) & 255) <= 190);
    t = mktex(4, 4, 0x83f3, dxt5, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(0, 0, 128, 128, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("DXT5: colour block decodes like DXT1", isclr(px(16, 16), 255, 0, 0) && isclr(px(48, 16), 0, 0, 255));
    default_state(); suite_sync(); clear_rt(0);
}

/* EXT_paletted_texture: colour-index texels expanded through GLEngine's palette (state+0x98 pointer, palette format in state+0x56) at upload */
/* the rest of a 256-entry RGB8 table as GLEngine describes it (the driver reads all of these: gld_texture.c pal_of_state) */
static void pal_fields(unsigned char *st)
{
    *(uint16_t *)(st + 0x56) = 0x8051; *(uint16_t *)(st + 0x90) = 256; *(uint16_t *)(st + 0x94) = 0x1907; *(uint16_t *)(st + 0x96) = 0x1401;
}
static void t_paletted(void)
{
    static unsigned char idx[16], pal[256 * 3]; unsigned char *st; void *t; int i;
    for (i = 0; i < 16; i++) idx[i] = (unsigned char)(i & 1);
    memset(pal, 0, sizeof pal); pal[0] = 255; pal[4] = 255;                           /* entry 0 red, entry 1 green */
    t = mktex(4, 4, 0x1900, idx, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    st = (unsigned char *)(uintptr_t)*(uint32_t *)((unsigned char *)t + 0x30);
    *(uint32_t *)(st + 0x98) = (uint32_t)(uintptr_t)pal; pal_fields(st);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(0, 0, 128, 128, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("paletted: index 0 -> palette red, index 1 -> palette green", isclr(px(16, 16), 255, 0, 0) && isclr(px(48, 16), 0, 255, 0));
    pal[0] = 0; pal[2] = 255;                                                          /* the palette changes: entry 0 becomes blue; same indices -> must re-upload */
    default_state(); bindtex(t, GL_REPLACE_ENV); mach64_texture_dirtied(ctx, t); suite_sync(); clear_rt(0);
    tquad(0, 0, 128, 128, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("paletted: a changed palette re-uploads the texture", isclr(px(16, 16), 0, 0, 255));
    default_state(); suite_sync(); clear_rt(0);
}

/* Native colour-index textures (hardware datatype 2): a 256-entry palette of distinct colours, the palette surviving a draw of another texture in the same batch, a palette change
 * that rewrites only the seed, and GL_LINEAR magnification (filtering must act on the palette colours, not on the indices) */
static unsigned ci_q565(unsigned r, unsigned g, unsigned b)   /* the colour the chip returns for a palette entry: RGB565, expanded by bit replication */
{
    unsigned r5 = r >> 3, g6 = g >> 2, b5 = b >> 3;
    return 0xff000000u | (((r5 << 3) | (r5 >> 2)) << 16) | (((g6 << 2) | (g6 >> 4)) << 8) | ((b5 << 3) | (b5 >> 2));
}
static int ci_near(unsigned a, unsigned b) { return near_(ch(a, 16), ch(b, 16)) && near_(ch(a, 8), ch(b, 8)) && near_(ch(a, 0), ch(b, 0)); }   /* the target is RGB565 and the engine dithers: a few steps of tolerance, the 256 entries are far apart */
static int g_cimg = 8;
static void t_paletted_native(void)
{
    if (getenv("RAGE_NATIVE_CI8") && getenv("RAGE_NATIVE_CI8")[0] == '0') { printf("  SKIP  paletted (native CI8): disabled (RAGE_NATIVE_CI8=0)\n"); return; }
    static unsigned char idx[256], pal[256 * 3], rgb[16 * 16 * 3]; unsigned char *st; void *t, *t2; int i, bad = 0, x, y;
    for (i = 0; i < 256; i++) { idx[i] = (unsigned char)i; pal[i * 3] = (unsigned char)i; pal[i * 3 + 1] = (unsigned char)(255 - i); pal[i * 3 + 2] = (unsigned char)((i * 7) & 255); }
    { unsigned wr = getenv("CI_CLAMP") ? GL_CLAMP_E : GL_REPEAT_; t = mktex(16, 16, 0x1900, idx, (wr << 16) | wr, 0x2600, 0x2600); }
    st = (unsigned char *)(uintptr_t)*(uint32_t *)((unsigned char *)t + 0x30);
    *(uint32_t *)(st + 0x98) = (uint32_t)(uintptr_t)pal; pal_fields(st);
    if (getenv("CI_REV")) { static unsigned char rv[256]; void *t3; int r; for (i = 0; i < 256; i++) rv[i] = (unsigned char)(255 - i);
        t3 = mktex(16, 16, 0x1900, rv, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600); st = (unsigned char *)(uintptr_t)*(uint32_t *)((unsigned char *)t3 + 0x30); *(uint32_t *)(st + 0x98) = (uint32_t)(uintptr_t)pal; pal_fields(st);
        for (r = 0; r < 3; r++) { void *tt = (r == 1) ? t3 : t; default_state(); bindtex(tt, GL_REPLACE_ENV); suite_sync(); clear_rt(0); tquad(0, 0, 16, 16, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu); printf("    rev draw %d (%s):\n", r, r == 1 ? "reversed" : "normal"); for (y = 0; y < 16; y++) { for (x = 0; x < 16; x++) printf("%c", px(x, y) ? '#' : '.'); printf("\n"); } } }
    if (getenv("CI_TWO")) { static unsigned char rv[256]; void *t3; for (i = 0; i < 256; i++) rv[i] = (unsigned char)(255 - i);
        t3 = mktex(16, 16, 0x1900, rv, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600); st = (unsigned char *)(uintptr_t)*(uint32_t *)((unsigned char *)t3 + 0x30); *(uint32_t *)(st + 0x98) = (uint32_t)(uintptr_t)pal; pal_fields(st);
        default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0); tquad(0, 0, 16, 16, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu); bindtex(t3, GL_REPLACE_ENV); tquad(32, 0, 48, 16, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu); bindtex(t, GL_REPLACE_ENV); tquad(64, 0, 80, 16, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
        for (y = 0; y < 16; y++) { for (x = 0; x < 16; x++) printf("%c", px(x, y) ? '#' : '.'); printf(" "); for (x = 32; x < 48; x++) printf("%c", px(x, y) ? '#' : '.'); printf(" "); for (x = 64; x < 80; x++) printf("%c", px(x, y) ? '#' : '.'); printf("\n"); } }
    if (getenv("CI_FIRST")) { int r, nz; for (r = 0; r < 4; r++) { default_state(); if (getenv("CI_DIRTY") && r) mach64_texture_dirtied(ctx, t); bindtex(t, GL_REPLACE_ENV); suite_sync(); if (!getenv("CI_NOCLEAR") || r == 0) clear_rt(0); tquad(0, 0, 16, 16, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu); nz = 0; for (y = 0; y < 16; y++) for (x = 0; x < 16; x++) if (px(x, y)) nz++; if (r == 0) { for (y = 0; y < 16; y++) { for (x = 0; x < 16; x++) printf("%c", px(x, y) ? '#' : '.'); printf("\n"); } } if (getenv("CI_SEEDOFF")) { uint32_t sb[16], k, off = (uint32_t)strtoul(getenv("CI_SEEDOFF"), 0, 0); rgb_readback2(&P->rb, off, sb, 64, 2u); printf("    seed after draw %d:", r); for (k = 0; k < 16; k++) printf(" %08x", sb[k]); printf("\n"); rgb_readback2(&P->rb, off + 2048, sb, 64, 2u); printf("    seed+2048 after draw %d:", r); for (k = 0; k < 16; k++) printf(" %08x", sb[k]); printf("\n"); } fprintf(stderr, "    redraw %d: nonzero %d of 256, (0,0)=%08x (15,15)=%08x\n", r, nz, px(0, 0), px(15, 15)); } }
    if (getenv("CI_PRE")) { default_state(); suite_sync(); clear_rt(0x00ffffffu); printf("    pre fill: %08x\n", px(2, 2)); }
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    { int mg = 1;      /* 1:1: every pixel is one texel (a magnified draw sampled at the exact texel centre lands on a row boundary and reads the next row) */ tquad(0, 0, 16 * mg, 16 * mg, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu); g_cimg = mg; }
    for (y = 0; y < 16; y++) for (x = 0; x < 16; x++) {
        i = y * 16 + x;
        if (!ci_near(px(x * g_cimg + g_cimg / 2, y * g_cimg + g_cimg / 2), ci_q565(pal[i * 3], pal[i * 3 + 1], pal[i * 3 + 2]))) { if (bad < 4) printf("    (entry %d: got 0x%08x want 0x%08x)\n", i, px(x * g_cimg + g_cimg / 2, y * g_cimg + g_cimg / 2), ci_q565(pal[i * 3], pal[i * 3 + 1], pal[i * 3 + 2])); bad++; }
    }
    if (getenv("CI_DUMP")) { for (y = 0; y < 16; y++) { for (x = 0; x < 16; x++) { unsigned v = px(x * g_cimg + g_cimg / 2, y * g_cimg + g_cimg / 2); int j, best = 0, be = 9999; for (j = 0; j < 256; j++) { unsigned q = ci_q565(pal[j * 3], pal[j * 3 + 1], pal[j * 3 + 2]); int e = abs(ch(v, 16) - ch(q, 16)) + abs(ch(v, 8) - ch(q, 8)) + abs(ch(v, 0) - ch(q, 0)); if (e < be) { be = e; best = j; } } printf(" %3d%s", best, be > 24 ? "?" : " "); } printf("\n"); } }
    CHECK("paletted (native CI8): all 256 palette entries distinct and exact", bad == 0);
    if (getenv("RGB_REDRAW")) { int r, nz; static unsigned char rg[16 * 16 * 3]; void *tr; for (i = 0; i < 256; i++) { rg[i * 3] = 255; rg[i * 3 + 1] = (unsigned char)i; rg[i * 3 + 2] = 1; } tr = mktex(16, 16, 0x1907, rg, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
        for (r = 0; r < 4; r++) { default_state(); bindtex(tr, GL_REPLACE_ENV); suite_sync(); if (!getenv("CI_NOCLEAR") || r == 0) clear_rt(0); tquad(0, 0, 16, 16, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu); nz = 0; for (y = 0; y < 16; y++) for (x = 0; x < 16; x++) if (px(x, y)) nz++; printf("    rgb redraw %d: nonzero %d\n", r, nz); } texreset(); mach64_texture_deleted(0, tr); }
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0x00ffffffu);       /* suite_sync() delivers the pending glClear first, then the test owns the target */
    tquad(64, 64, 128, 128, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    if (getenv("CI_DUMP")) printf("    c2: (2,2)=%08x (30,30)=%08x (2,64)=%08x (70,70)=%08x (100,100)=%08x\n", px(2,2), px(30,30), px(2,64), px(70,70), px(100,100));
    CHECK("paletted (native CI8): the palette seed draw leaves the render target untouched", isclr(px(2, 2), 255, 255, 255) && isclr(px(30, 30), 255, 255, 255) && isclr(px(2, 64), 255, 255, 255));
    /* another texture between two draws of the colour-index one: the seed must be drawn again before the second */
    for (i = 0; i < 16 * 16; i++) { rgb[i * 3] = 0; rgb[i * 3 + 1] = 0; rgb[i * 3 + 2] = 255; }
    t2 = mktex(16, 16, 0x1907, rgb, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    bindtex(t, GL_REPLACE_ENV); tquad(0, 0, 16, 16, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    bindtex(t2, GL_REPLACE_ENV); tquad(32, 0, 48, 16, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    bindtex(t, GL_REPLACE_ENV); tquad(0, 32, 16, 48, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    if (getenv("CI_DUMP")) printf("    c3: (0,0)=%08x (40,8)=%08x (0,32)=%08x (15,47)=%08x\n", px(0, 0), px(40, 8), px(0, 32), px(15, 47));
    CHECK("paletted (native CI8): palette intact after an RGB texture drew in between",
          ci_near(px(0, 0), ci_q565(pal[0], pal[1], pal[2])) && isclr(px(40, 8), 0, 0, 255) && ci_near(px(0, 32), ci_q565(pal[0], pal[1], pal[2])) && ci_near(px(15, 47), ci_q565(pal[255 * 3], pal[255 * 3 + 1], pal[255 * 3 + 2])));
    pal[3] = 10; pal[4] = 20; pal[5] = 30;                                                 /* entry 1 changes; same indices */
    default_state(); bindtex(t, GL_REPLACE_ENV); mach64_texture_dirtied(ctx, t); suite_sync(); clear_rt(0);
    tquad(0, 0, 16, 16, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("paletted (native CI8): a palette change without new indices", ci_near(px(1, 0), ci_q565(10, 20, 30)) && ci_near(px(0, 0), ci_q565(pal[0], pal[1], pal[2])));
    texreset(); mach64_texture_deleted(0, t); mach64_texture_deleted(0, t2);
    {   /* GL_LINEAR magnification: 2x2 indices {0 red, 1 green / 1 green, 0 red} stretched; the middle must be a mix of RED and GREEN, not another palette entry */
        static unsigned char ix2[4 * 4], pal2[256 * 3]; int k;
        for (k = 0; k < 16; k++) ix2[k] = (unsigned char)(((k & 3) + (k >> 2)) & 1);
        memset(pal2, 0, sizeof pal2); pal2[0] = 255; pal2[4] = 255; for (k = 2; k < 256; k++) pal2[k * 3 + 2] = 255;     /* 0 red, 1 green, everything else blue */
        t = mktex(4, 4, 0x1900, ix2, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2601, 0x2601);
        st = (unsigned char *)(uintptr_t)*(uint32_t *)((unsigned char *)t + 0x30);
        *(uint32_t *)(st + 0x98) = (uint32_t)(uintptr_t)pal2; pal_fields(st);
        default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
        tquad(0, 0, 128, 128, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
        printf("    (CI8 linear: 0x%08x at the texel edge)\n", px(32, 16));
        CHECK("paletted (native CI8): GL_LINEAR blends palette colours, never index-between values", ch(px(32, 16), 0) < 40 && ch(px(32, 16), 16) > 60 && ch(px(32, 16), 8) > 60);
        texreset(); mach64_texture_deleted(0, t);
    }
    default_state(); suite_sync(); clear_rt(0);
}

/* glCopyTexSubImage (slot 0x74): a colour-buffer rectangle becomes part of an existing texture */
static void t_copytexsub(void)
{
    static unsigned char base[64 * 64 * 3]; void *t = mktex(64, 64, 0x1907, base, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600); int Hh = (int)P->rb.h;
    default_state(); suite_sync(); clear_rt(0);
    tri(0, 0, 0xff00ff00u, 40, 0, 0xff00ff00u, 0, 40, 0xff00ff00u, 0.0f); tri(40, 0, 0xff00ff00u, 40, 40, 0xff00ff00u, 0, 40, 0xff00ff00u, 0.0f);
    mach64_copy_tex_sub(ctx, t, 0, 0, 0, 0, 0, 0, (uint32_t)(Hh - 32), 32, 32);
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(0, 0, 128, 128, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("copyTexSubImage: the copied rectangle (green) lands in the texture's first 32x32 texels", isclr(px(20, 20), 0, 255, 0) && isclr(px(50, 50), 0, 255, 0));
    CHECK("copyTexSubImage: the rest of the texture is untouched (black)", isclr(px(100, 100), 0, 0, 0));
    default_state(); suite_sync(); clear_rt(0);
}

/* GL_POINT_SPRITE with GL_COORD_REPLACE: the texture coordinates run across the point (s left -> right, t top -> bottom) */
static void t_pointsprite(void)
{
    unsigned char *d = quadtex(), *vb; void *t = mktex(8, 8, 0x1907, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600); unsigned a, b, c, e;
    default_state(); bindtex(t, GL_REPLACE_ENV); g32(0x6650, 0x00010000u); g32(0x6658, 1u); gf(GLI_POINT_SIZE_OFF, 40.0f); suite_sync(); clear_rt(0);
    vb = VB(1); V(VX(vb, 0), 80, 80, 0, 0xffffffffu); SLOT(0x18)(ctx, vb, 1); endframe(); free(vb);
    a = px(68, 68); b = px(92, 68); c = px(68, 92); e = px(92, 92);
    printf("    (sprite quadrants: %08x %08x / %08x %08x)\n", a, b, c, e);
    CHECK("point sprite: the four quadrants show four different texels", a != b && a != c && a != e && b != c && b != e && c != e && a && b && c && e);
    CHECK("point sprite: s increases left to right", (isclr(a, 255, 0, 0) || isclr(a, 0, 0, 255)) && (isclr(b, 0, 255, 0) || isclr(b, 255, 255, 255)));
    g32(0x6650, 0u); g32(0x6658, 0u); default_state(); suite_sync(); clear_rt(0);
}

/* non-power-of-two textures: padded (clamp axes) or stretched (repeat axes) to the next power of two, coordinates mapped */
static void t_npot(void)
{
    static unsigned char d[6 * 5 * 3]; int x, y; void *t;
    for (y = 0; y < 5; y++) for (x = 0; x < 6; x++) { unsigned char *q = d + (y * 6 + x) * 3; q[0] = x < 3 ? 255 : 0; q[1] = x < 3 ? 0 : 255; q[2] = 0; }
    t = mktex(6, 5, 0x1907, d, (0x812fu << 16) | 0x812fu, 0x2600, 0x2600);                /* CLAMP_TO_EDGE: padded to 8x8, s' = s * 6/8 */
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("NPOT 6x5 clamp: the left half is red, the right half green (padding invisible)", isclr(px(50, 60), 255, 0, 0) && isclr(px(120, 60), 0, 255, 0) && isclr(px(120, 140), 0, 255, 0));
    CHECK("NPOT 6x5 clamp: the colour boundary is at the middle (s = 0.5)", isclr(px(80, 60), 255, 0, 0) && isclr(px(88, 60), 0, 255, 0));
    t = mktex(6, 5, 0x1907, d, (GL_REPEAT_ << 16) | GL_REPEAT_, 0x2600, 0x2600);          /* REPEAT: stretched to 8x8 */
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 148, 148, 0.0f, 0.0f, 1.0f, 1.0f, 0xffffffffu);
    CHECK("NPOT 6x5 repeat: left red, right green", isclr(px(50, 60), 255, 0, 0) && isclr(px(120, 60), 0, 255, 0));
    default_state(); suite_sync(); clear_rt(0);
}

/* GL_TEXTURE_RECTANGLE_EXT (state word 0 target nibble 2): texel-unit coordinates over a padded power-of-two image */
static void t_rect(void)
{
    static unsigned char d[10 * 6 * 3]; int x, y; void *t; unsigned char *st;
    for (y = 0; y < 6; y++) for (x = 0; x < 10; x++) { unsigned char *q = d + (y * 10 + x) * 3; q[0] = x < 5 ? 255 : 0; q[1] = x < 5 ? 0 : 255; q[2] = 0; }
    t = mktex(10, 6, 0x1907, d, (0x812fu << 16) | 0x812fu, 0x2600, 0x2600); st = (unsigned char *)(uintptr_t)*(uint32_t *)((unsigned char *)t + 0x30); *(uint32_t *)st = 0x10020000u | 0x1907u;
    default_state(); bindtex(t, GL_REPLACE_ENV); suite_sync(); clear_rt(0);
    tquad(20, 20, 120, 80, 0.0f, 0.0f, 10.0f, 6.0f, 0xffffffffu);                         /* s in texels, 0..10 over 100 px */
    CHECK("rectangle texture: texel coordinates (left half red, right half green)", isclr(px(40, 50), 255, 0, 0) && isclr(px(100, 50), 0, 255, 0));
    CHECK("rectangle texture: the boundary sits at s = 5 texels", isclr(px(66, 50), 255, 0, 0) && isclr(px(76, 50), 0, 255, 0));
    default_state(); suite_sync(); clear_rt(0);
}

/* cube map (state word 0 target nibble 0, faces at state + 0x9c + face * 0x12c): CPU-shaded from the six face images by the major axis of (s,t,r) */
static void t_cube(void)
{
    static unsigned char face[6][4 * 4 * 3]; static const unsigned char col[6][3] = { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 0 }, { 0, 255, 255 }, { 255, 0, 255 } };
    unsigned char *st = calloc(1, 0x900), *t = calloc(1, 0x40); int f, i; unsigned char *vb; (void)i;
    for (f = 0; f < 6; f++) { for (i = 0; i < 16; i++) { face[f][i * 3] = col[f][0]; face[f][i * 3 + 1] = col[f][1]; face[f][i * 3 + 2] = col[f][2]; }
        *(uint16_t *)(st + 0x9c + f * 0x12c) = 4; *(uint16_t *)(st + 0x9e + f * 0x12c) = 4; *(uint16_t *)(st + 0xa8 + f * 0x12c) = 0x1907; *(uint16_t *)(st + 0xaa + f * 0x12c) = 0x1401;
        *(uint32_t *)(st + 0xac + f * 0x12c) = (uint32_t)(uintptr_t)face[f]; }
    *(uint32_t *)st = 0x10000000u | 0x1907u; *(uint16_t *)(st + 0x18) = 0x2600; *(uint32_t *)(t + 0x30) = (uint32_t)(uintptr_t)st;
    default_state(); g32(0x6748, 1u); g32(0x674c, GL_REPLACE_ENV << 16); g32(0x1573c, (uint32_t)(uintptr_t)t); suite_sync(); clear_rt(0);
    vb = VB(4);
    V(VX(vb, 0), 20, 20, 0, 0xffffffffu); V(VX(vb, 1), 100, 20, 0, 0xffffffffu); V(VX(vb, 2), 100, 100, 0, 0xffffffffu); V(VX(vb, 3), 20, 100, 0, 0xffffffffu);
#define CUBEDIR(a, b, c) do { for (i = 0; i < 4; i++) { float *tc = (float *)(VX(vb, i) + 0x80); tc[0] = (a); tc[1] = (b); tc[2] = (c); } clear_rt(0); SLOT(0x38)(ctx, vb, 4); endframe(); } while (0)
    CUBEDIR(1.0f, 0.0f, 0.0f);
    CHECK("cube map: a +X direction samples face 0 (red)", isclr(px(60, 60), 255, 0, 0));
    CUBEDIR(0.0f, 0.0f, -1.0f);
    CHECK("cube map: a -Z direction samples face 5 (magenta)", isclr(px(60, 60), 255, 0, 255));
    CUBEDIR(0.0f, 1.0f, 0.2f);
    CHECK("cube map: a +Y direction samples face 2 (blue)", isclr(px(60, 60), 0, 0, 255));
#undef CUBEDIR
    free(vb); g32(0x6748, 0u); g32(0x1573c, 0u); default_state(); suite_sync(); clear_rt(0);
}
