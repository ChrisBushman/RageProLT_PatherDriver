#include <stdio.h>
#include <stdlib.h>
/*
 * gld_core.c - the bundle's draw path on the standalone kernel client (design section 4).
 *
 * What changed from the Apple-kext bundle: there is no Apple surface, no kernel peek, no worker thread and no mapped register window.
 * The colour target and Z buffer are kernel-allocated VRAM blocks; every draw is a validated batch (rgb_flush); the frame is presented
 * by a kernel blit from the target to the scanout (rgb_present).  The kernel serialises: a batch returns without waiting, the next
 * kernel call waits for it.  All numeric work on vertices is integer (rage_vmath.h) -- single-float arithmetic only where noted.
 */
#include <sys/time.h>
#include <unistd.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include "gld.h"
#include "rage_abi.h"

#define GLI_CLEAR_COLOR 0x6320
extern uint32_t mach64_gen_next;
extern void mach64_tex_invalidate(const rgb_t *rb);
extern void mach64_tex_ctx_gone(rgb_t *rb);

/* ---- geometry -------------------------------------------------------- */
/* post-T&L float vertex -> hardware m64_vertex.  X/Y in 2 sub-pixel bits (exact integer conversion), colour/depth as in the old driver.
 * (Bit-exact against the float casts: tests/vmath_test.c.) */
void mach64_pack_vertex(m64_vertex *out, float x, float y, float z, float w, uint32_t argb)
{
    /* The conversion truncates to a quarter pixel.  GLEngine's float transform leaves coordinates that are exactly on a pixel edge a few ulp short (a 30 px quad at x=435 arrives as
     * 464.99998), and truncating that drops a whole sub-pixel: the quad's right/bottom edge falls 1/4 px early, the last pixel column is under-covered and the texture is squeezed
     * (a QE menu-bar highlight came out one pixel narrower than with the CPU compositor).  A bias of 1/256 px, far above the float noise and far below a sub-pixel step, keeps
     * exact edges exact.  (Skipped for |coord| >= 2^15, where it is lost in rounding and no screen coordinate lives.) */
    const float bias = 1.0f / 256.0f;
    int32_t xi = rage_f2q(gld_bits(x + bias)), yi = rage_f2q(gld_bits(y + bias));
    int32_t zi = rage_f2q(gld_bits((z * 65535.0f + 0.5f) * 0.25f));      /* (int)(z*65535+0.5) via the exact x4 conversion */
    uint32_t wb = (w != 0.0f) ? gld_bits(w) : gld_bits(1.0f);
    if (zi < 0) zi = 0; else if (zi > 0xffff) zi = 0xffff;
    out->x_y = (int32_t)((((uint32_t)xi & 0xffffu) << 16) | ((uint32_t)yi & 0xffffu));
    out->z   = (int32_t)((uint32_t)zi << 15);                            /* 17.15: 16-bit depth in [30:15] */
    out->w   = (int32_t)wb;
    out->s = out->t = 0;
    out->s2 = out->t2 = out->w2 = 0; out->r = 0;
    out->spec_argb = 0;
    out->argb = argb;
}

/* ---- the gli (GLEngine's per-context state block) --------------------
 * ctx+0x10 points into it; the block is found by the back-pointer at +0x7898 (user space only, bounded). */
gld_context *g_gli_ctx; uint32_t g_gli_p10, g_gli_g;
void mach64_gli_forget(gld_context *ctx) { mach64_priv_forget(ctx); if (g_gli_ctx == ctx) { g_gli_ctx = 0; g_gli_g = 0; } }
static uint32_t gli_find_slow(gld_context *ctx);
static inline uint32_t gli_find(gld_context *ctx)
{
    uint32_t p10 = *(const uint32_t *)((const char *)ctx + 0x10);
    if (g_gli_ctx == ctx && g_gli_p10 == p10 && g_gli_g && *(const uint32_t *)(uintptr_t)(g_gli_g + 0x7898) == (uint32_t)(uintptr_t)ctx) return g_gli_g;       /* the hit: one compare chain, inlined */
    return gli_find_slow(ctx);
}
static uint32_t gli_find_slow(gld_context *ctx)
{
    uint32_t p10 = *(const uint32_t *)((const char *)ctx + 0x10), off;
    for (off = 0; off <= 0x8000; off += 4) {
        uint32_t g = p10 - off;
        if (g < 0x10000 || g > M64_UADDR_MAX) break;
        if (*(const uint32_t *)(uintptr_t)(g + 0x7898) == (uint32_t)(uintptr_t)ctx) { g_gli_ctx = ctx; g_gli_p10 = p10; g_gli_g = g; return g; }
    }
    return 0;
}
uint32_t mach64_gli_u32_slow(gld_context *ctx, uint32_t off)
{
    uint32_t g = gli_find(ctx);
    return g ? *(const uint32_t *)(uintptr_t)(g + off) : 0;
}

#ifdef RAGE_DEBUG_SCAN
/* Debug (compiled only with -DRAGE_DEBUG_SCAN): find where GLEngine keeps a client palette.  The test (tools/ragegl/ci_shared_pal) gives the palette entries (i, 255-i, 7*i); this looks for entries 0..2
 * inline in GLEngine's per-context block (stride 3 or 4 bytes) or behind a pointer stored in it, using vm_read_overwrite so a bad pointer cannot fault.  Output on stderr, first 12 calls only. */
#include <mach/mach.h>
static int dbg_rd(uintptr_t a, void *buf, size_t n) { vm_size_t sz = n; return vm_read_overwrite(mach_task_self(), (vm_address_t)a, (vm_size_t)n, (vm_address_t)buf, &sz) == KERN_SUCCESS && sz == n; }
static int dbg_pal_at(const unsigned char *b, int stride)   /* ci_shared_pal palette A: entry i = (i, 0, 255-i); palette B: (0, i, 255-i): entries 1..3 (entry 0 alone is too common) */
{
    int i, a = 1, bb = 1;
    for (i = 1; i < 4; i++) {
        if (b[i * stride] != (unsigned char)i || b[i * stride + 1] != 0 || b[i * stride + 2] != (unsigned char)(255 - i)) a = 0;
        if (b[i * stride] != 0 || b[i * stride + 1] != (unsigned char)i || b[i * stride + 2] != (unsigned char)(255 - i)) bb = 0;
    }
    return a ? 1 : bb ? 2 : 0;
}
static int g_scan_hits; static uint32_t g_scan_ptr;
/* scan [base, base+size) (already copied to buf): inline palette at any 4-byte offset, or a pointer to memory holding it; depth > 0 follows pointers to structs (first 0x300 bytes) */
static void dbg_scan_buf(const unsigned char *buf, uint32_t size, const char *chain, int depth)
{
    uint32_t o; unsigned char t[0x300];
    for (o = 0; o + 12 <= size && g_scan_hits < 40; o += 4) {
        uint32_t w = *(const uint32_t *)(buf + o);
        if (g_scan_ptr && w == g_scan_ptr) { fprintf(stderr, "  %s+0x%04x: == target\n", chain, o); g_scan_hits++; continue; }
        if (!g_scan_ptr && dbg_pal_at(buf + o, 3)) { fprintf(stderr, "  %s+0x%04x: inline stride-3 palette %c\n", chain, o, "?AB"[dbg_pal_at(buf + o, 3)]); g_scan_hits++; }
        else if (!g_scan_ptr && dbg_pal_at(buf + o, 4)) { fprintf(stderr, "  %s+0x%04x: inline stride-4 palette %c\n", chain, o, "?AB"[dbg_pal_at(buf + o, 4)]); g_scan_hits++; }
        else if (w >= 0x10000u && w <= M64_UADDR_MAX && dbg_rd(w, t, 16)) {
            if (!g_scan_ptr && dbg_pal_at(t, 3)) { fprintf(stderr, "  %s+0x%04x: pointer 0x%08x -> stride-3 palette %c\n", chain, o, w, "?AB"[dbg_pal_at(t, 3)]); g_scan_hits++; }
            else if (!g_scan_ptr && dbg_pal_at(t, 4)) { fprintf(stderr, "  %s+0x%04x: pointer 0x%08x -> stride-4 palette %c\n", chain, o, w, "?AB"[dbg_pal_at(t, 4)]); g_scan_hits++; }
            else if (depth > 0 && (w & 3u) == 0) { uint32_t n = 0x1000u - (w & 0xfffu); if (n > sizeof t) n = sizeof t; if (n >= 16u && dbg_rd(w, t, n)) { char c2[96]; snprintf(c2, sizeof c2, "%s+0x%04x->(0x%08x)", chain, o, w); dbg_scan_buf(t, n, c2, depth - 1); } }
        }
    }
}
void mach64_dbg_scan_pal(gld_context *ctx, const char *tag)
{
    (void)0;
    static int calls; uint32_t g = gli_find(ctx); static unsigned char blk[0x7a00];
    if (!g || calls++ >= 60) return;
    if (!dbg_rd(g, blk, sizeof blk)) { fprintf(stderr, "SCANPAL %s: cannot read the GLI block 0x%x\n", tag, g); return; }
    fprintf(stderr, "SCANPAL %s: GLI block 0x%08x\n", tag, g); g_scan_hits = 0; { const char *e = getenv("RAGE_SCANPTR"); g_scan_ptr = e ? (uint32_t)strtoul(e, 0, 16) : 0; }
    { const char *e = getenv("RAGE_DUMPAT"); if (e) { uint32_t d = (uint32_t)strtoul(e, 0, 16), k; unsigned char x[0xc0]; if (dbg_rd(d, x, sizeof x)) { fprintf(stderr, "  DUMP %08x:", d); for (k = 0; k < sizeof x; k += 4) fprintf(stderr, "%s%08x", (k & 31) ? " " : "\n   ", *(uint32_t *)(x + k)); fprintf(stderr, "\n"); } } }
    dbg_scan_buf(blk, sizeof blk, "GLI", g_scan_ptr ? 1 : 3);
    if (g_scan_hits == 0) fprintf(stderr, "  (no palette found, 3 levels)\n");
}
#endif
static void glidiff(gld_context *ctx, const char *tag)
{
    static uint32_t snap[0x2000]; static int have; static const char *fn; static int fn_set; uint32_t g, o, n = 0; FILE *f;
    if (!fn_set) { fn = getenv("RAGE_GLIDIFF"); fn_set = 1; }         /* read once: this runs on every draw */
    if (!fn) return;
    g = gli_find(ctx); if (!g) return;
    f = fopen(fn, "a"); if (!f) return;
    for (o = 0x300; o < 0x7e00; o += 4) { uint32_t v = *(const uint32_t *)(uintptr_t)(g + o), i = o / 4 - 0xc0; if (i >= sizeof snap / 4) continue;
        if (have && snap[i] != v) { if (!n++) fprintf(f, "-- %s\n", tag); fprintf(f, "  %04x: %08x -> %08x\n", o, snap[i], v); } snap[i] = v; }
    have = 1; fclose(f);
}
float mach64_zbias = 0.0f;
float mach64_zforce = -1.0f;

/* GL depth + stencil state -> Z_CNTL and the stencil/depth emulation (gld_stencil.c).  gli+0x6340 bit24 = GL_DEPTH_TEST, +0x633c >> 16 = glDepthFunc,
 * +0x63b8 bit24 = glDepthMask; the stencil words are documented in gld_stencil.c. */
void mach64_sync_depth_from_gli(gld_context *ctx)
{
    uint32_t gli = gli_find(ctx);
    if (!gli) return;
    mach64_zs_sync(ctx, gli);
}

/* ---- state ----------------------------------------------------------- */
void mach64_init_state(mach64_priv *p)
{
    m64_state *s = &p->hw;
    memset(s, 0, sizeof *s);
    s->scale_3d_cntl = MACH64_SCALE_3D_CNTL_SOLID;
    s->setup_cntl    = MACH64_SETUP_CNTL_SHADE;
    s->z_cntl        = 0;
    s->dp_pix_width  = 0x60040464u;                 /* RGB565 (the kernel owns the real value; kept for the shadow) */
    s->sc_left_right = 0x1fff0000;
    s->sc_top_bottom = 0x3fff0000;
    s->dp_write_mask = 0xffffffffu;
    s->clr_cmp_cntl  = 0;
    s->ci_key        = -1;
    s->dp_mix        = MACH64_DP_MIX_SS;
    s->dp_src        = MACH64_DP_SRC_3D;
    s->alpha_tst_cntl = (7u << 4) | (4u << 8);
    p->cbpp = 2;
    p->dirty |= MACH64_DIRTY_STATE;
}

/* ---- surface lock --------------------------------------------------- */
/* One process-wide recursive lock for everything that rebuilds, frees or presents a window surface.  The idle-repaint thread presents on its own thread, and a context that cannot
 * get VRAM frees OTHER contexts' surfaces (evict_offscreen); without a lock those overlapped a resize/re-attach/present on the main thread (stale geometry, a surface released
 * under a present).  Recursive: mode_check -> build_surface -> evict.  Never held across mach64_repaint_stop (it joins the thread, which takes this lock). */
static pthread_mutex_t g_sm; static pthread_once_t g_sm_once = PTHREAD_ONCE_INIT;
static void sm_init(void) { pthread_mutexattr_t a; pthread_mutexattr_init(&a); pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE); pthread_mutex_init(&g_sm, &a); }
static void sm_lock(void) { pthread_once(&g_sm_once, sm_init); pthread_mutex_lock(&g_sm); }
static void sm_unlock(void) { pthread_mutex_unlock(&g_sm); }

/* ---- surface --------------------------------------------------------- */
/* Windowed contexts of this process.  VRAM is small (about 4.4 MB free at 1024x768x32): an app that creates a second GL view while an earlier one's window is not on
 * screen (Chess: a 740x680 view that is never shown, then the real 630x418 one) would fail with kCGLBadAlloc.  When a surface cannot be built, the surfaces of the other
 * contexts whose windows are not on screen are freed first; each is rebuilt on its next draw/present (mach64_mode_check). */
#define SURF_REG_MAX 32
static mach64_priv *g_surf_reg[SURF_REG_MAX];
static void surf_register(mach64_priv *p)
{
    int i;
    for (i = 0; i < SURF_REG_MAX; i++) if (g_surf_reg[i] == p) return;
    for (i = 0; i < SURF_REG_MAX; i++) if (!g_surf_reg[i]) { g_surf_reg[i] = p; return; }
}
void mach64_surf_unregister(mach64_priv *p)
{
    int i;
    for (i = 0; i < SURF_REG_MAX; i++) if (g_surf_reg[i] == p) g_surf_reg[i] = 0;
}
static int evict_offscreen(mach64_priv *self)
{
    int i, n = 0;
    for (i = 0; i < SURF_REG_MAX; i++) {
        mach64_priv *q = g_surf_reg[i]; short vr[16][4];
        if (!q || q == self || !q->attached || !q->rb.col_off || !q->win_mode || !q->cgs_win) continue;
        if (mach64_cgs_visible_rects(q->cgs_win, q->cgs_surf, (int)q->win_x, (int)q->win_y, (int)q->fb_w, (int)q->fb_h, vr, 16) != -2) continue;
        q->batch.n = 0;                                   /* queued draws targeted the surface that is going away */
        rgb_fence(&q->rb);
        rgb_release(&q->rb);
        q->surf_evicted = 1;
        n++;
    }
    return n;
}

/* (Re)build the kernel render target (+ Z) for the drawable size.  Called at attach and again after a display mode change. */
static int build_surface_impl(gld_context *ctx);
/* Z (and the stencil that lives in it) is bound on the first depth/stencil use (mach64_zs_have / rgb_z_ensure), never at attach: an application that does not use depth (a 2D or
 * paletted-sprite renderer, whatever its pixel format says) keeps those 0.8 MB (800x499) for textures, which on an 8 MB card next to a 32 bpp scanout and target is a fifth of what it gets.
 * Debug: /Library/RageProLT/eager-z restores the old behaviour (every surface is built with Z); /Library/RageProLT/lazy-z is still honoured (a no-op now). */
static int lazy_z(void) { static int v = -1; if (v < 0) v = access("/Library/RageProLT/eager-z", F_OK) != 0; return v; }
int mach64_build_surface(gld_context *ctx) { int rc; sm_lock(); rc = build_surface_impl(ctx); sm_unlock(); return rc; }
static int build_surface_impl(gld_context *ctx)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    int rc;
    if (!p->fb_w || !p->fb_h) return -1;
    {   /* the colour target has the scanout's pixel size (the kernel's present is a raw copy): 32 bpp when the scanout is 32 bpp and the VRAM budget allows, else 16 bpp
         * (which cannot be presented to a 32 bpp scanout until the textured-quad present, design 5 / L4) */
        uint32_t dw = 0, dh = 0, dbpp = 2u, want = 2u;
        if (!rgb_display(&p->rb, &dw, &dh, &dbpp) && dbpp == 4u) want = 4u;
        p->scr_w = dw; p->scr_h = dh;
        p->fs_scale = (!p->win_mode && !p->offscreen && !p->surf_mode && dw && dh && (p->fb_w < dw || p->fb_h < dh)) ? 1u : 0u;      /* FS_SCALE: a smaller full-screen drawable is stretched to the scanout */
        if (p->offscreen) want = 4u;                                                                   /* off-screen: full-precision ARGB8888 target (falls back to 16 bpp below if the VRAM does not allow it) */
        if (p->fs_scale || p->bk_scale) want = 2u;                                                                    /* a 4 KB-pitch 32 bpp texture is ~30x slower to sample (387 ms vs 13 ms per 1024x768, measured): stretch from a 16 bpp target */
        p->use_ovl = (p->fs_scale && rgb_overlay_wanted(&p->rb, p->fb_w)) ? 1u : 0u;                  /* overlay present: no engine time per frame; falls back to the quad if the kernel refuses */
        p->rb.dbl = (int)p->use_ovl; p->rb.ovl_fail = 0;
        p->rb.pot_pitch = (p->fs_scale || p->bk_scale) ? 1u : 0u;                                      /* the quad samples the target as a power-of-two texture */
        /* A single-buffered context draws to the FRONT buffer, which is the screen: whatever is already there stays, blending combines with it, nothing is presented later.  Emulating that
         * with a private target that starts black and is copied over the scanout at every glFlush erased everything the context did not redraw -- the Quartz Extreme compositor, which
         * composites layer by layer onto the desktop, painted a black desktop.  So a single-buffered, un-scaled, full-screen context renders into the display block itself
         * (RAGE_GL_SET_TARGET_SCANOUT); if the kernel does not offer it (older kext) the private-target path below is used as before. */
        p->direct = 0;
        p->qe_priv = 0; p->qe_dirty = 0; p->qe_need = 0;
        if (p->surf_mode && !p->win_mode && !p->offscreen && dw && dh && (dbpp == 2u || dbpp == 4u) && access("/Library/RageProLT/qe-no-compose", F_OK) != 0) {
            /* Off-screen compose: the layers of one update (desktop tiles, bar, icons) are drawn into a private display-sized target (same addressing as the display, so the origin/scissor logic is
             * unchanged) and only the finished rectangle is copied to the scanout (mach64_qe_commit): the intermediate states are never visible.  On by default; /Library/RageProLT/qe-no-compose disables it.  The target is pre-filled with the screen rectangle (rgb_copy_from_scanout) so
             * that pixels the update does not draw (a 2D window-move copy has already moved them on the display) survive the blit back. */
            p->rb.pot_pitch = 0;
            rc = 0;
            {   /* the update draws the shape's REGION (not the whole bounds: a 2D window-move copy fills the rest on the display); copy those rectangles in, and blit only them back */
                uint32_t cnt = 0, ri; int rx, ry, rw, rh;
                p->qe_rn = 0;
                if (rgb_surf_rect(&p->rb, p->surf_id, 0, &rx, &ry, &rw, &rh, &cnt) || cnt == 0 || cnt > 16u) { rx = (int)p->sx; ry = (int)p->sy; rw = (int)p->fb_w; rh = (int)p->fb_h; cnt = 1; }
                for (ri = 0; ri < cnt && !rc && p->qe_rn < 16; ri++) {
                    if (ri && rgb_surf_rect(&p->rb, p->surf_id, ri, &rx, &ry, &rw, &rh, &cnt)) { rc = -1; break; }
                    if (rx < 0) { rw += rx; rx = 0; } if (ry < 0) { rh += ry; ry = 0; }
                    if (rx + rw > (int)dw) rw = (int)dw - rx; if (ry + rh > (int)dh) rh = (int)dh - ry;
                    if (rw <= 0 || rh <= 0) continue;
                    p->qe_r[p->qe_rn][0] = rx; p->qe_r[p->qe_rn][1] = ry; p->qe_r[p->qe_rn][2] = rw; p->qe_r[p->qe_rn][3] = rh; p->qe_rn++;
                }
            }
            if (!rc) {
                /* Only the rows the update touches get memory: the target is display-shaped (same pitch and row numbers, so the origin/scissor logic is unchanged) but backed by a BAND of rows
                 * [y0, y1) around the region rectangles (kernel RAGE_GL_SET_TARGET_BAND).  A dock magnify update is ~100 rows, not 768: at 32 bpp a display-sized target plus Z (3 + 1.5 MB) does not fit
                 * next to the 3 MB scanout, a band does.  Falls back to the full-size target (old kext, no room, /Library/RageProLT/qe-no-band). */
                int ri, y0 = (int)dh, y1 = 0;
                for (ri = 0; ri < p->qe_rn; ri++) { if (p->qe_r[ri][1] < y0) y0 = p->qe_r[ri][1]; if (p->qe_r[ri][1] + p->qe_r[ri][3] > y1) y1 = p->qe_r[ri][1] + p->qe_r[ri][3]; }
                rc = -1;
                if (p->qe_rn > 0 && y0 >= 0 && y1 > y0 && (uint32_t)y1 <= dh && access("/Library/RageProLT/qe-no-band", F_OK) != 0) rc = rgb_surface_band(&p->rb, dw, dh, dbpp, (uint32_t)y0, (uint32_t)y1, 0);      /* Z is lazy (rgb_z_ensure): most updates never use depth */
                if (rc) rc = rgb_surface(&p->rb, dw, dh, dbpp, 0);
                if (!rc) rc = rgb_scissor(&p->rb, (int)p->sx, (int)(p->sx + p->fb_w) - 1, (int)p->sy, (int)(p->sy + p->fb_h) - 1);
            }
            if (!rc) { p->qe_priv = 1; p->qe_need = 1; } else { rgb_release(&p->rb); rc = 0; }   /* refused (old kext, no VRAM): draw on the live display instead */
        }
        if (!p->qe_priv && !p->win_mode && !p->offscreen && !p->dbuf && !p->fs_scale && !p->bk_scale && dw && dh && (p->surf_mode || (p->fb_w == dw && p->fb_h == dh)) && (dbpp == 2u || dbpp == 4u) && !getenv("RAGE_NO_DIRECT")) {
            rc = rgb_surface_scanout(&p->rb, !(lazy_z() || p->surf_mode));      /* a QE display surface never uses depth: Z is bound on first use */
            if (!rc) p->direct = 1;
            /* a QE display surface is a sub-rectangle of the scanout target: the hardware clip is that rectangle (the target, scissor and Z stay display-sized and display-addressed) */
            if (!rc && p->surf_mode) rc = rgb_scissor(&p->rb, (int)p->sx, (int)(p->sx + p->fb_w) - 1, (int)p->sy, (int)(p->sy + p->fb_h) - 1);
        }
        if (p->surf_mode && !p->direct && !p->qe_priv) { p->surf_mode = 0; p->attached = 0; return 0x2720; }   /* no way to show a display surface from a private target: let GLEngine pick another renderer */
        if (!p->direct && !p->qe_priv) {   int attempt;
            for (attempt = 0; attempt < 2; attempt++) {
                p->rb.pot_pitch = (p->fs_scale || p->bk_scale) ? 1u : 0u;
                rc = rgb_surface(&p->rb, p->fb_w, p->fb_h, want, !lazy_z());
                if (rc && want == 4u) { p->rb.pot_pitch = 1; rc = rgb_surface(&p->rb, p->fb_w, p->fb_h, 2, !lazy_z()); }
                if (!rc || attempt || !p->win_mode || !evict_offscreen(p)) break;       /* out of VRAM: free the off-screen windows' surfaces and try once more */
            }
        }
        { static const char *sl = (const char *)1; if (sl == (const char *)1) sl = getenv("RAGE_SURF_LOG");       /* debug: RAGE_SURF_LOG=1 logs every surface build to stderr */
          if (sl) fprintf(stderr, "RAGE_SURF: ctx %p drawable %ux%u win_mode %d scanout %ux%u bpp %u -> target bpp %u rc %d (fs_scale %u)\n", (void *)ctx, p->fb_w, p->fb_h, (int)p->win_mode, dw, dh, dbpp, p->rb.bpp, rc, p->fs_scale); }   /* 16 bpp target on a 32 bpp scanout: presented through the 3D engine, so power-of-two pitch */
        p->cbpp = p->rb.bpp ? p->rb.bpp : 2u;
    }
    if (rc) { p->attached = 0; return rc; }
    p->rb.gen = rgb_gen(&p->rb);
    p->mode_gen = p->rb.gen;
    p->attached = 1; p->surf_evicted = 0;
    if (p->win_mode) surf_register(p);
    mach64_zs_reset(p);
    p->frame_new = 1;
    p->init_clear = (p->direct || p->qe_priv) ? 0 : 1;   /* a private target is undefined at first and starts cleared; the display block already holds the picture, and so does a QE compose target (pre-filled from the screen) */
    p->dirty |= MACH64_DIRTY_STATE;
    return 0;
}

/* 1 = fine to draw; 0 = a mode change is in progress or the surface could not be rebuilt: draw/present nothing. */
static int mode_check_impl(gld_context *ctx);
int mach64_mode_check(gld_context *ctx) { int rc; sm_lock(); rc = mode_check_impl(ctx); sm_unlock(); return rc; }
static int mode_check_impl(gld_context *ctx)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    uint32_t g;
    if (!p || !p->attached) return 0;
    if (p->surf_evicted && !p->rb.col_off) {                 /* freed for another context: build it again now */
        if (mach64_build_surface(ctx)) { p->attached = 1; return 0; }           /* still no room: draw nothing, try again next time */
    }
    g = rgb_gen(&p->rb);
    if (g & 1u) return 0;
    if (g != p->mode_gen) {
        p->batch.n = 0;                         /* anything queued targeted the old surface */
        p->rb.ovl_on = 0;                       /* the overlay was disabled by the kernel's will-change hook */
        rgb_release(&p->rb);                    /* the kernel does NOT drop our colour/Z blocks on a mode change (it only clears its cached target state): give them back, or every mode change leaks a display-sized target + Z until VRAM is full and the next compose target is refused */
        mach64_tex_invalidate(&p->rb);
        if (mach64_build_surface(ctx)) return 0;
    }
    return 1;
}

/* ---- batching -------------------------------------------------------- */
uint32_t mach64_nreplay, mach64_nreplay_dropped;   /* statistics: batches replayed after a reclaim, batches given up on */
/* The batch names several textures and some were taken by another context.  Submitted whole they would all have to be resident at once, and under VRAM pressure they cannot be
 * (the quads of those that did not fit were drawn without their texture: white tiles on the Quartz Extreme desktop).  Submit one texture's stretch at a time instead, each behind
 * the state it started with, so a submit never needs more than one texture -- what an unjoined batch needs. */
static void flush_split(gld_context *ctx)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    size_t n = p->batch.n, cap = n + 512u;
    uint32_t *words = (uint32_t *)malloc(n * 4u), *out = (uint32_t *)malloc(cap * 4u);
    int k, tries;
    if (!words || !out) { free(words); free(out); mach64_nreplay_dropped++; mach64_tex_replay_drop(&p->rb); return; }
    memcpy(words, p->batch.buf, n * 4u);
    p->in_replay = 1;                               /* the uploads below must not flush this batch again */
    for (k = 0; k < p->nseg; k++) {
        const gld_seg *g = &p->seg[k];
        size_t a = k ? g->at : 0, b = k + 1 < p->nseg ? p->seg[k + 1].at : n;
        m64_cmdbuf t; uint32_t st = 1;
        m64_cb_init(&t, out, cap); t.direct = p->batch.direct; t.tfmt = t.tfmt2 = t.have = 0;
        m64_emit_state(&t, &g->st);
        memcpy(t.buf + t.n, words + a, (b - a) * 4u); t.n += b - a;
        p->rb.bgen = ++mach64_gen_next;             /* only this stretch's texture is pending from here on: every other block may be evicted to make room */
        for (tries = 0; tries < 8 && st; tries++) {
            rgb_remap map;
            mach64_tex_replay_drop(&p->rb);
            /* No room usually means other clients' textures are still inside the kernel's grace window (8 submits, or 8 x 33 ms idle): wait and ask again. */
            if (mach64_tex_seg_restore(ctx, &p->rb, g->key, g->off, g->len, &map)) { usleep(40000); continue; }
            rgb_set_remap(&p->rb, &map, 1); st = 0;
            rgb_flush_ex(&p->rb, &t, &st);
            if (st) mach64_tex_note_batch_refs(&p->rb);
        }
        if (st) mach64_nreplay_dropped++;           /* this texture alone does not fit: leave its stretch undrawn, counted */
    }
    rgb_set_remap(&p->rb, 0, 0);
    mach64_tex_replay_drop(&p->rb);
    p->in_replay = 0;
    mach64_tex_evicted_hint();
    free(words); free(out);
}
void mach64_flush_batch(gld_context *ctx)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    uint32_t st = 0; int tries;
    if (!p || !p->batch.buf) return;
    if (p->in_replay) return;                                   /* a reclaim replay is re-uploading textures: the batch it replays must stay as it is */
    if (p->batch.n == 0) { mach64_tex_replay_drop(&p->rb); return; }
    /* The kernel validates the textures and the owner's reclaim epoch, binds and submits under one lock; a refused batch (status != 0) bound and submitted NOTHING.  Another context may
     * have reclaimed texture blocks this batch refers to: refresh what we still own, re-upload what was lost, remap the old offsets in the buffered TEX_n_OFF writes, submit again
     * (docs/re-notes/qe-vram-reclaim-design.md 3.3).  The records of textures lost earlier (mach64_tex_replay_pending) are handled BEFORE the first submit: their old offset may have been
     * given to a new block of ours, which the kernel would accept silently. */
    {   rgb_remap map[RGB_REMAP_MAX]; uint32_t nmap = 0;
        for (tries = 0; ; tries++) {
            if (mach64_tex_replay_pending(&p->rb) && p->nseg >= 1 && !p->seg_unknown && (p->nseg > 1 || !p->seg[0].st.multitex)) { mach64_nreplay++; flush_split(ctx); break; }
            if (mach64_tex_replay_pending(&p->rb)) { p->in_replay = 1; nmap = mach64_tex_replay_prepare(ctx, &p->rb, map, RGB_REMAP_MAX, nmap); p->in_replay = 0; mach64_nreplay++; }
            rgb_set_remap(&p->rb, map, nmap);                   /* the remap always applies to the ORIGINAL offsets in the buffer; tries compose it */
            st = 0;
            rgb_flush_ex(&p->rb, &p->batch, &st);
            if (!st) break;
            if (tries >= 5) { if (getenv("RAGE_RECLAIM_STATS")) fprintf(stderr, "reclaim: DROPPED batch: status 0x%x nmap %u epoch %u (bgen %u, batch n %u)\n", st, nmap, p->rb.epoch, p->rb.bgen, (unsigned)p->batch.n); mach64_nreplay_dropped++; mach64_tex_replay_drop(&p->rb); break; }   /* six refusals in a row (other contexts reclaim continuously): give the batch up, counted */
            mach64_tex_note_batch_refs(&p->rb);                 /* refresh residency + epoch; records the batch textures that were lost */
        }
        rgb_set_remap(&p->rb, 0, 0);
    }
    p->rb.bgen = ++mach64_gen_next;
    m64_cb_init(&p->batch, p->batchbuf, GLD_BATCH_DWORDS);
    p->dirty |= MACH64_DIRTY_STATE;          /* the next batch re-emits the render state */
}

/* glClear honours GL_SCISSOR_TEST.  GLEngine keeps the box in its context block (x / y from the BOTTOM-left at +0x66f4 / +0x66f8, w / h at +0x66fc / +0x6700, the enable is bit 24 of +0x6704:
   docs/re-notes/scissor.md) and hands the clear to the driver unclipped (slot 0x04), so the driver must clip it: before this a scissored glClear wiped the whole surface (the Boss Rally
   rear-view mirror frames came out black).  Returns 0 for a whole-surface clear, else 1 with r[] = x0, y0, x1, y1 in framebuffer pixels (top-left origin; empty when the box is). */
static int clear_box(gld_context *ctx, int r[4])
{
    mach64_priv *p = MACH64_PRIV(ctx);
    int32_t x, y, w, h, x1, y1, fw = (int32_t)p->fb_w, fh = (int32_t)p->fb_h;
    if (!gli_find(ctx) || !(mach64_gli_u32(ctx, 0x6704) & 0x01000000u)) return 0;
    x = (int32_t)mach64_gli_u32(ctx, 0x66f4); y = (int32_t)mach64_gli_u32(ctx, 0x66f8); w = (int32_t)mach64_gli_u32(ctx, 0x66fc); h = (int32_t)mach64_gli_u32(ctx, 0x6700);
    x1 = w > 0 ? x + w : x; y1 = h > 0 ? y + h : y;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > fw) x1 = fw;
    if (y1 > fh) y1 = fh;
    if (x1 < x) x1 = x;
    if (y1 < y) y1 = y;
    if (x == 0 && y == 0 && x1 == fw && y1 == fh) return 0;
    r[0] = x; r[2] = x1; r[1] = fh - y1; r[3] = fh - y;            /* GL bottom-left -> framebuffer top-left */
    return 1;
}

static void colour_clear(gld_context *ctx, const int *box)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    uint32_t gli = gli_find(ctx), c565 = 0;
    p->qe_dirty = 1;
    if (gli && p->rb.bpp == 4u) {                  /* ARGB8888 target: the kernel fill takes 0xAARRGGBB */
        uint32_t r = rage_f2byte(mach64_gli_u32(ctx, GLI_CLEAR_COLOR + 0)), g = rage_f2byte(mach64_gli_u32(ctx, GLI_CLEAR_COLOR + 4));
        uint32_t b = rage_f2byte(mach64_gli_u32(ctx, GLI_CLEAR_COLOR + 8)), a = rage_f2byte(mach64_gli_u32(ctx, GLI_CLEAR_COLOR + 12));
        c565 = (a << 24) | (r << 16) | (g << 8) | b;
    } else if (p->rb.bpp == 4u) c565 = 0;
    else if (gli) {
        uint32_t r = rage_f2byte(mach64_gli_u32(ctx, GLI_CLEAR_COLOR + 0));
        uint32_t g = rage_f2byte(mach64_gli_u32(ctx, GLI_CLEAR_COLOR + 4));
        uint32_t b = rage_f2byte(mach64_gli_u32(ctx, GLI_CLEAR_COLOR + 8));
        c565 = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
    }
    mach64_flush_batch(ctx);
    {   int ox = p->surf_mode ? (int)p->sx : 0, oy = p->surf_mode ? (int)p->sy : 0;     /* a QE display surface is a sub-rectangle of the scanout target */
        if (box) { if (box[2] > box[0] && box[3] > box[1]) rgb_fill(&p->rb, ox + box[0], oy + box[1], box[2] - box[0], box[3] - box[1], c565); }
        else rgb_fill(&p->rb, ox, oy, (int)p->fb_w, (int)p->fb_h, c565);
    }
    p->dirty |= MACH64_DIRTY_STATE;                /* the kernel fill reprogrammed the engine for 2D */
}

void mach64_clear_color(gld_context *ctx) { colour_clear(ctx, 0); }
void mach64_clear_zbuffer(gld_context *ctx)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    mach64_zs_clear_depth(ctx);                       /* lazy unless the chip's Z currently holds the depth plane */
}

/* The deferred per-frame clear (armed by frame_new; GLEngine dispatches no clear entry point for our surface).  Colour on the frame's first draw;
 * Z on the first draw that actually uses depth (a frame's first draws are often depth-off). */
void mach64_frame_start(gld_context *ctx)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    if (p->k2d_touched) { p->k2d_touched = 0; p->dirty |= MACH64_DIRTY_STATE; }       /* the idle-repaint thread blitted in between */
    glidiff(ctx, "frame_start");
    if (p->frame_new) {
        if (!mach64_mode_check(ctx)) return;
        if (p->qe_priv && p->qe_need) { int ri; p->qe_need = 0; for (ri = 0; ri < p->qe_rn; ri++) (void)rgb_copy_from_scanout(&p->rb, p->qe_r[ri][0], p->qe_r[ri][1], p->qe_r[ri][2], p->qe_r[ri][3], p->qe_r[ri][0], p->qe_r[ri][1]); }   /* the target starts as what is on screen NOW (after the 2D copy) */
        /* glClear reaches the driver through slot 0x04 (mach64_flush, a2 = the GL_*_BUFFER_BIT mask, found in GLEngine's glClear at 0x4530 which
         * tail-calls ctx[0x78ac]); an app that never clears (Flurry fades the last frame with a quad) keeps its colour buffer, so the frame start
         * only clears a new, undefined surface. */
        if (p->init_clear) { colour_clear(ctx, 0); mach64_zs_clear_stencil(ctx, mach64_gli_u32(ctx, 0x6334)); }
        p->init_clear = 0;
        p->z_clear_pending = 1;
        p->frame_new = 0;
    }
    if (p->z_clear_pending) {
        p->z_clear_pending = 0;
        mach64_zs_clear_depth(ctx);
    }
}

int mach64_draw_triangle(gld_context *ctx, const m64_vertex *v0, const m64_vertex *v1, const m64_vertex *v2)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    if (!p->attached) return 0;
    p->qe_dirty = 1;
    {   static const char *dl = (const char *)1;                          /* debug: RAGE_DRAWLOG=<file> logs every draw while presents 230..236 (one menu frame sequence) */
        if (dl == (const char *)1) dl = getenv("RAGE_DRAWLOG");
        if (dl && p->presents >= 230u && p->presents <= 236u) { FILE *f = fopen(dl, "a");
            if (f) { int xs0 = (int16_t)(v0->x_y >> 16) / 4, ys0 = (int16_t)(v0->x_y & 0xffff) / 4, xs1 = (int16_t)(v1->x_y >> 16) / 4, ys1 = (int16_t)(v1->x_y & 0xffff) / 4, xs2 = (int16_t)(v2->x_y >> 16) / 4, ys2 = (int16_t)(v2->x_y & 0xffff) / 4;
                fprintf(f, "DRAW present %u tex %u fmt 0x%x scale3d 0x%08x tex0off 0x%x v(%d,%d)(%d,%d)(%d,%d) argb %08x\n", (unsigned)p->presents, (unsigned)p->hw.textured, (unsigned)p->hw.tex_fmt, (unsigned)p->hw.tex_scale_3d, (unsigned)p->hw.tex_0_off, xs0, ys0, xs1, ys1, xs2, ys2, (unsigned)v0->argb); fclose(f); } } }
    { static const char *tl = (const char *)1; static unsigned ntl;     /* debug: RAGE_TRILOG=<file> logs one line per distinct draw state (texture/blend registers, vertex colour, screen box) */
      static uint32_t seen[256][8]; static unsigned nseen;
      if (tl == (const char *)1) tl = getenv("RAGE_TRILOG");
      if (tl && nseen < 256u && ntl < 3000u) {
        int xs[3], ys[3], i, x0, x1, y0, y1; const m64_vertex *vv[3]; uint32_t sg[8]; unsigned k; vv[0] = v0; vv[1] = v1; vv[2] = v2;
        for (i = 0; i < 3; i++) { xs[i] = (int16_t)(vv[i]->x_y >> 16); ys[i] = (int16_t)(vv[i]->x_y & 0xffff); }
        x0 = x1 = xs[0]; y0 = y1 = ys[0]; for (i = 1; i < 3; i++) { if (xs[i] < x0) x0 = xs[i]; if (xs[i] > x1) x1 = xs[i]; if (ys[i] < y0) y0 = ys[i]; if (ys[i] > y1) y1 = ys[i]; }
        sg[0] = (uint32_t)p->hw.tex_size_pitch; sg[1] = (uint32_t)p->hw.tex_scale_3d; sg[2] = (uint32_t)p->hw.tex_cntl; sg[3] = (uint32_t)p->hw.tex_fmt; sg[4] = (uint32_t)p->hw.scale_3d_cntl; sg[5] = v0->argb; sg[6] = (uint32_t)((x1 / 4 - x0 / 4) | ((y1 / 4 - y0 / 4) << 16)); sg[7] = (uint32_t)p->hw.textured;
        for (k = 0; k < nseen; k++) if (!memcmp(seen[k], sg, sizeof sg)) break;
        if (k == nseen) { FILE *f = fopen(tl, "a"); memcpy(seen[nseen++], sg, sizeof sg);
          if (f) { fprintf(f, "STATE %u drawable %ux%u win %d textured %u tex_size_pitch 0x%08x tex_scale_3d 0x%08x tex_cntl 0x%08x tex_fmt 0x%08x scale_3d_cntl 0x%08x argb 0x%08x box x %d..%d y %d..%d (px) st0 %08x,%08x\n", nseen, p->fb_w, p->fb_h, (int)p->win_mode, sg[7], sg[0], sg[1], sg[2], sg[3], sg[4], sg[5], x0 / 4, x1 / 4, y0 / 4, y1 / 4, (unsigned)v0->s, (unsigned)v0->t); fclose(f); ntl++; } } }
    }
    mach64_frame_start(ctx);
    if (!p->attached) return 0;
    if (mach64_tex_cpu2d && p->zs_mode != 2) return mach64_zs_cpu_tex_draw(ctx, v0, v1, v2);     /* texture without VRAM: CPU-shaded (design 3.4) */
    mach64_zs_prepare(ctx);                          /* put the stencil/depth planes where this draw needs them */
    if (p->zs_mode == 2) return mach64_zs_cpu_draw(ctx, v0, v1, v2);
    mach64_zs_note_hw(ctx);
    return mach64_hw_tri(ctx, v0, v1, v2);
}

/* GL_FOG together with GL_BLEND: the chip's fog and its alpha blend share one channel, so the fog is folded into the vertex colours (the factor f is in spec alpha,
 * put there by mach64_read_vertex).  Untextured: colour = c*f + fog*(1-f).  Textured: diffuse = c*f and specular = s*f + fog*(1-f), which the chip adds after texturing,
 * giving tex*(c*f) + (1-f)*fog; modes 3 and 4 (REPLACE-like environments) use a white diffuse so the texel is scaled by f alone. */
static uint32_t prefog_mix(uint32_t c, uint32_t f, uint32_t fogc) { return (c * f + fogc * (255u - f) + 127u) / 255u; }
static void prefog_vertex(m64_vertex *v)
{
    uint32_t f = v->spec_argb >> 24, fr = (mach64_fog_pre_rgb >> 16) & 0xff, fg = (mach64_fog_pre_rgb >> 8) & 0xff, fb = mach64_fog_pre_rgb & 0xff;
    uint32_t a = v->argb >> 24, r = (v->argb >> 16) & 0xff, g = (v->argb >> 8) & 0xff, b = v->argb & 0xff;
    if (mach64_fog_pre == 1) {
        v->argb = (a << 24) | (prefog_mix(r, f, fr) << 16) | (prefog_mix(g, f, fg) << 8) | prefog_mix(b, f, fb);
        v->spec_argb = 0;
    } else {
        uint32_t sr = (v->spec_argb >> 16) & 0xff, sg = (v->spec_argb >> 8) & 0xff, sb = v->spec_argb & 0xff;
        if (mach64_fog_pre >= 3) { r = g = b = 255; if (mach64_fog_pre == 4) a = 255; }          /* REPLACE-like: texel colour only; an RGBA texel supplies the alpha, an RGB texture keeps the vertex alpha (GL) */
        v->argb = (a << 24) | (prefog_mix(r, f, 0) << 16) | (prefog_mix(g, f, 0) << 8) | prefog_mix(b, f, 0);
        v->spec_argb = (prefog_mix(sr, f, fr) << 16) | (prefog_mix(sg, f, fg) << 8) | prefog_mix(sb, f, fb);
    }
}

#define M64_TSIG(sig, s, i) do { (sig)[0] = (s)->tex_0_off; (sig)[1] = (s)->tex_size_pitch; (sig)[2] = (s)->tex_fmt; (sig)[3] = (s)->tex_cntl; (sig)[4] = (s)->tex_scale_3d; (sig)[5] = (s)->tex2_off; (sig)[6] = (s)->tex2_size_pitch; \
    (sig)[7] = 0; for ((i) = 0; (i) < 11; (i)++) (sig)[7] = (sig)[7] * 31u + (s)->tex_mip_off[i]; (sig)[8] = (uint32_t)(s)->tex_mip; (sig)[9] = (s)->ci_seed; } while (0)
/* With RAGE_FBIT_TEXSTREAM a colour-index batch may go on into another single-level texture of the same setup and palette: only the offset (and size) differ, and the state block writes
 * them in place (tools/ragegl/chipx.c: proven for colour-index textures only; other formats still start a new submit). */
/* The submit-path features are on; NAME=0 turns one off (to isolate a fault): RAGE_JOIN any texture format may change inside a batch, RAGE_SLIM a short state block when only the
 * texture address changed, RAGE_PACKETS the chip's packet stream goes to the kernel as built, RAGE_SHARED it is built in the kernel-mapped buffer.  The environment is read once;
 * RAGE_AB=1 re-reads it every time, so one process can draw the same frame both ways.  RAGE_COUNTS=1 prints at exit how often each was used. */
enum { M64_SW_JOIN, M64_SW_SLIM, M64_SW_PACKETS, M64_SW_SHARED, M64_SW_N };
static int m64_counting;
static unsigned long m64_joins, m64_splits, m64_slims, m64_fulls, m64_pkts, m64_shared;
/* RAGE_COUNTS: which change of sampler setup ends a batch - each distinct transition and how often */
#define M64_NTR 96
static struct { uint32_t k[6]; unsigned long n; } m64_tr[M64_NTR]; static unsigned m64_ntr; static unsigned long m64_tr_lost;
static void m64_note_split(const uint32_t *a, const uint32_t *b)
{
    uint32_t k[6]; unsigned i;
    k[0] = a[2] << 8 | b[2]; k[1] = a[3] ^ b[3]; k[2] = a[4] ^ b[4];
    k[3] = (uint32_t)(a[5] != b[5]) | (uint32_t)(a[6] != b[6]) << 1; k[4] = a[8] << 1 | b[8]; k[5] = a[9] != b[9];
    for (i = 0; i < m64_ntr; i++) if (!__builtin_memcmp(m64_tr[i].k, k, sizeof k)) { m64_tr[i].n++; return; }
    if (m64_ntr == M64_NTR) { m64_tr_lost++; return; }
    __builtin_memcpy(m64_tr[m64_ntr].k, k, sizeof k); m64_tr[m64_ntr++].n = 1;
}
static void m64_split_report(void)
{
    unsigned i;
    for (i = 0; i < m64_ntr; i++) { const uint32_t *k = m64_tr[i].k;
        fprintf(stderr, "RAGE_SPLIT: %lu fmt %u>%u cntl^%08x scale3d^%08x tex2 %u mip %u seed %u\n", m64_tr[i].n, k[0] >> 8, k[0] & 255u, k[1], k[2], k[3], k[4], k[5]); }
    fprintf(stderr, "RAGE_SPLIT: lost %lu\n", m64_tr_lost);
}
static void m64_count_report(void) { fprintf(stderr, "RAGE_COUNTS: joined %lu split %lu, state blocks short %lu full %lu, packet batches %lu shared %lu\n", m64_joins, m64_splits, m64_slims, m64_fulls, m64_pkts, m64_shared); }
static int m64_on(int k)
{
    static const char *const name[M64_SW_N] = { "RAGE_JOIN", "RAGE_SLIM", "RAGE_PACKETS", "RAGE_SHARED" };
    static int v[M64_SW_N], ab = -1; const char *e; int i;
    if (ab < 0) {
        for (i = 0; i < M64_SW_N; i++) { e = getenv(name[i]); v[i] = !e || e[0] != '0'; }
        ab = getenv("RAGE_AB") != 0;
        if (getenv("RAGE_COUNTS")) { m64_counting = 1; atexit(m64_count_report); atexit(m64_split_report); }
    }
    if (!ab) return v[k];
    e = getenv(name[k]); return !e || e[0] != '0';
}
/* EXPERIMENT, off by default: RAGE_XJOIN=1 lets TEX_CNTL / SCALE_3D_CNTL differ inside a batch (same texel format); RAGE_XSYNC=0 leaves out the register write ahead of such a change. */
static int m64_xenv(const char *n, int dflt, int *cache) { const char *e; if (*cache < 0 || getenv("RAGE_AB")) { e = getenv(n); *cache = e ? atoi(e) : dflt; } return *cache; }
static int m64_xjoin(void) { static int c = -1; return m64_xenv("RAGE_XJOIN", 0, &c); }
static int m64_xsync(void) { static int c = -1; return m64_xenv("RAGE_XSYNC", 1, &c); }
/* Another texture may join the batch when only its address and size differ: the state block writes them in place (tools/ragegl/chipx.c, tex_merge_test.c, tex_edge_test.c).
 * With RAGE_JOIN=0 only colour-index textures join, as before 0.16. */
static int m64_tsig_joins(const uint32_t *a, const uint32_t *b)
{
    int same = a[3] == b[3] && a[4] == b[4] && a[5] == b[5] && a[6] == b[6] && !a[8] && !b[8] && a[9] == b[9];
    if (same && a[2] == b[2] && (a[2] == 2u || m64_on(M64_SW_JOIN))) { m64_joins++; return 1; }
    if (m64_xjoin() && a[2] == b[2] && a[2] != 2u && a[5] == b[5] && a[6] == b[6] && !a[8] && !b[8]) { m64_joins++; return 1; }
    if (m64_counting) m64_note_split(a, b);
    m64_splits++; return 0;
}
/* The batch ready to take `room` dwords of triangles: flushed if full or the sampler setup changed, and the state block written if anything changed. */
void mach64_hw_begin(gld_context *ctx, size_t room)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    size_t need, limit;
    if (!p->batch.buf) m64_cb_init(&p->batch, p->batchbuf, GLD_BATCH_DWORDS);
    need = ((p->dirty & MACH64_DIRTY_STATE) ? 96u : 0u) + room;
    /* A colour-index (CI8) batch must fit ONE kernel submit chunk (8000 register pairs, rgb_flush_ex): the kext runs the palette seed draw -- itself a textured quad that rewrites
     * TEX_SIZE_PITCH / SCALE_3D_CNTL / the texture offset -- before EVERY chunk, but only the first chunk carries the state block, so every later chunk sampled with the seed's setup
     * (quad 182 of a run onward came out black: proved with ci8_batch, RGBA and flat quads of the same pair count are fine).  Pairs <= dwords, so a dword limit under the chunk size is safe. */
    limit = (p->hw.textured && p->hw.tex_fmt == 2u) ? GLD_BATCH_CI_LIMIT : GLD_BATCH_LIMIT;
    if (p->batch.direct && limit > RAGE_PACKET_MAX_DW - 256u) limit = RAGE_PACKET_MAX_DW - 256u;
    if (p->batch.n + need > limit) { mach64_flush_batch(ctx); mach64_tex_restamp(); if (p->moved_seen != mach64_tex_moved()) { (void)mach64_bind_texture(ctx); mach64_tex_restamp(); } }        /* a full buffer is a normal mid-frame flush now (no present semantics) */
    if ((p->dirty & MACH64_DIRTY_STATE) && p->hw.textured) {
        /* The engine reads the texture registers while the previous triangles are still being drawn: a texture offset/size/format/filter change inside a
         * batch makes them sample the NEW texture (Chess board: every dark square drawn light).  Start a new submit whenever the sampler setup changes. */
        uint32_t sig[10]; const m64_state *s = &p->hw; int i;
        M64_TSIG(sig, s, i);
        if (p->batch.n && p->tsig_valid && __builtin_memcmp(sig, p->tsig, sizeof sig) && !((p->rb.features & RAGE_FBIT_TEXSTREAM) && !s->multitex && p->nseg < GLD_SEG_MAX && m64_tsig_joins(p->tsig, sig))) {
            mach64_flush_batch(ctx); mach64_tex_restamp();
            if (p->moved_seen != mach64_tex_moved()) {           /* the flush replayed lost textures and this draw's own texture moved: its state still names the old block.  Bind again. */
                (void)mach64_bind_texture(ctx); mach64_tex_restamp(); M64_TSIG(sig, s, i);
            }
        }
        __builtin_memcpy(p->tsig, sig, sizeof sig); p->tsig_valid = 1;
    }
    if (p->hw.textured && p->hw.tex_fmt == 2u && p->batch.n == 0) p->dirty |= MACH64_DIRTY_STATE;   /* the kext's palette seed draw (before every colour-index batch) rewrites the draw registers: begin each such batch with the full state */
    if (p->batch.n == 0) {
        uint32_t *sh;
        p->emitted_valid = 0; p->batch.tfmt = p->batch.tfmt2 = p->batch.have = 0;
        p->nseg = 0; p->seg_unknown = 0;
        p->batch.direct = (p->rb.features & RAGE_FBIT_PACKETS) && m64_on(M64_SW_PACKETS);
        p->batch.buf = p->batchbuf; p->batch.cap = GLD_BATCH_DWORDS;
        if (p->batch.direct) {
            m64_pkts++;
            if (m64_on(M64_SW_SHARED) && (sh = rgb_shared(&p->rb))) { p->batch.buf = sh; p->batch.cap = p->rb.shared_dw; m64_shared++; }
        }
    }
    if (p->dirty & MACH64_DIRTY_STATE) {
        /* Only the texture's address differs from the block this batch already carries: write the address and flush the texture cache, not the whole block. */
        m64_state was;
        if (p->hw.textured && (!p->nseg || p->hw.tex_0_off < p->seg[p->nseg - 1].off || p->hw.tex_0_off - p->seg[p->nseg - 1].off >= p->seg[p->nseg - 1].len ||
                                 (m64_xjoin() && (p->hw.tex_scale_3d != p->seg[p->nseg - 1].st.tex_scale_3d || p->hw.tex_cntl != p->seg[p->nseg - 1].st.tex_cntl)))) {
            gld_seg g;                              /* another texture from here on */
            g.at = (uint32_t)p->batch.n; g.st = p->hw;
            if (p->nseg < GLD_SEG_MAX && mach64_tex_at(&p->rb, p->hw.tex_0_off, &g.key, &g.off, &g.len)) p->seg[p->nseg++] = g; else p->seg_unknown = 1;
        }
        /* A new texture address reaches the triangles still being drawn: their last pixels sample the NEXT texture (tools/ragegl/tex_edge_test.c).  One register write ahead of it
         * stops that (measured; most registers work, SETUP_CNTL does not; the chip's rule is not documented).  RAGE_SYNC=0 leaves it out, for the test. */
        if (p->batch.n && p->emitted_valid && p->hw.textured && (p->hw.tex_0_off != p->emitted.tex_0_off || p->hw.tex_size_pitch != p->emitted.tex_size_pitch ||
            (m64_xjoin() && m64_xsync() && (p->hw.tex_scale_3d != p->emitted.tex_scale_3d || p->hw.tex_cntl != p->emitted.tex_cntl)))) {
            const char *e = getenv("RAGE_AB") ? getenv("RAGE_SYNC") : 0;
            if (!e || atoi(e)) m64_reg(&p->batch, MACH64_SCALE_3D_CNTL, p->emitted.textured ? p->emitted.tex_scale_3d : p->emitted.scale_3d_cntl);
        }
        if (m64_on(M64_SW_SLIM) && p->emitted_valid && p->hw.textured && !p->hw.multitex && !p->hw.tex_mip && p->hw.tex_fmt != 2u &&
            (__builtin_memcpy(&was, &p->emitted, sizeof was), was.tex_0_off = p->hw.tex_0_off, __builtin_memcmp(&was, &p->hw, sizeof was) == 0)) {
            m64_emit_texoff(&p->batch, &p->hw); m64_slims++;
        } else { m64_emit_state(&p->batch, &p->hw); m64_fulls++; }
        __builtin_memcpy(&p->emitted, &p->hw, sizeof p->emitted); p->emitted_valid = 1;
        p->dirty &= ~MACH64_DIRTY_STATE;
    }
    p->batch.multitex = p->hw.textured && p->hw.multitex;
}
/* One triangle through the hardware. */
int mach64_hw_tri(gld_context *ctx, const m64_vertex *v0, const m64_vertex *v1, const m64_vertex *v2)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    m64_vertex pf0, pf1, pf2;
    if (mach64_fog_pre) { pf0 = *v0; pf1 = *v1; pf2 = *v2; prefog_vertex(&pf0); prefog_vertex(&pf1); prefog_vertex(&pf2); v0 = &pf0; v1 = &pf1; v2 = &pf2; }
    mach64_hw_begin(ctx, 64u);
    /* Normalise the perspective W so the triangle's largest is 1.0: S,T are raw and the engine computes interp(S*W)/interp(W), so a common scale leaves
     * the result unchanged, but a tiny W (a far-plane 2D background: W = 1/3000) underflows the setup engine's fixed-point range -> black texture. */
    if (p->hw.textured) {
        float wa = gld_flt((uint32_t)v0->w), wb = gld_flt((uint32_t)v1->w), wc = gld_flt((uint32_t)v2->w), mx = wa > wb ? wa : wb;
        if (wc > mx) mx = wc;
        if (mx > 0.0f && mx < 0.5f) {
            m64_vertex a = *v0, b = *v1, c = *v2;
            float k = 1.0f / mx;
            a.w = (int32_t)gld_bits(wa * k); b.w = (int32_t)gld_bits(wb * k); c.w = (int32_t)gld_bits(wc * k);
            a.w2 = a.w; b.w2 = b.w; c.w2 = c.w;
            if (!m64_emit_triangle(&p->batch, &a, &b, &c)) return 0;
            p->triangles++;
            return 1;
        }
    }
    if (!m64_emit_triangle(&p->batch, v0, v1, v2)) return 0;
    p->triangles++;
    return 1;
}

/* ---- present --------------------------------------------------------- */
/* Everything drawn so far -> the scanout: a kernel blit (clipped to the display) from the target at (0,0) to the window origin. */
static const char *g_ptrace_fn = (const char *)1;
static void ptrace_log(const mach64_priv *p, int n, short (*vr)[4])
{
    FILE *f = fopen(g_ptrace_fn, "a"); struct timeval tv; int i;
    if (!f) return;
    gettimeofday(&tv, 0);
    fprintf(f, "%ld.%06d pid=%d win=%u/%u at %u,%u %ux%u rects=%d", (long)tv.tv_sec, (int)tv.tv_usec, (int)getpid(), p->cgs_win, p->cgs_surf, p->win_x, p->win_y, p->fb_w, p->fb_h, n);
    for (i = 0; i < n && i < 4; i++) fprintf(f, " [%d,%d %dx%d]", vr[i][0], vr[i][1], vr[i][2], vr[i][3]);
    fprintf(f, "\n"); fclose(f);
}
/* Blit the target to the scanout: only the part of a window that no window in front covers (CGS z-order), at the window's current position.
 * Returns 1 if the kernel blit reprogrammed the engine. */
static int present_rects(mach64_priv *p)
{
    if (g_ptrace_fn == (const char *)1) g_ptrace_fn = getenv("RAGE_PTRACE");        /* debug: RAGE_PTRACE=<file> logs every present (checked once) */
    if (p->win_mode && p->cgs_win) {
        if (!p->rb.col_off) return 0;                                /* surface freed for another context */
        int wx = 0, wy = 0, ww = 0, wh = 0, n, i; short vr[16][4];
        int W = (int)(p->bk_scale ? p->win_w : p->fb_w), H = (int)(p->bk_scale ? p->win_h : p->fb_h);        /* the window's real size (the target is smaller when a back-buffer size is in force) */
        if (mach64_cgs_resolve_bounds(p->cgs_win, p->cgs_surf, 0, &wx, &wy, &ww, &wh) && ww == W && wh == H) {
            p->win_x = (uint32_t)wx; p->win_y = (uint32_t)wy;
        }
        n = mach64_cgs_visible_rects(p->cgs_win, p->cgs_surf, (int)p->win_x, (int)p->win_y, W, H, vr, 16);
        {   static int pf = -1; if (pf < 0) pf = getenv("RAGE_PRESENT_FULL") ? 1 : 0;                 /* debug experiment: present the whole window, ignoring windows in front of it */
            if (pf && n > 0) { n = 1; vr[0][0] = (short)p->win_x; vr[0][1] = (short)p->win_y; vr[0][2] = (short)W; vr[0][3] = (short)H; } }
        {   /* A window in front of ours (DVD Player's translucent controller) is drawn by the window server by blending over whatever the framebuffer holds beneath it.  We never write
             * under a covered area, so that was stale black.  Whenever the covered set changes (appears, moves, fades, goes away) present the whole window once, so the video is
             * underneath, then go back to clipped presents.  RAGE_NO_COVER_FILL=1 turns this off. */
            static int nf = -1; uint32_t sig = 0x9e3779b9u * (uint32_t)(n + 1); int k, had = n > 0;
            if (nf < 0) nf = getenv("RAGE_NO_COVER_FILL") ? 1 : 0;
            for (k = 0; k < n; k++) sig = sig * 31u + (uint32_t)(unsigned short)vr[k][0] + ((uint32_t)(unsigned short)vr[k][1] << 11) + ((uint32_t)(unsigned short)vr[k][2] << 3) + ((uint32_t)(unsigned short)vr[k][3] << 17);
            if (!nf && n > 0 && sig != p->cov_sig && (n > 1 || vr[0][2] != W || vr[0][3] != H || p->cov_sig)) {
                /* ...but only under the app's OWN windows: a window of another process in front (a prompt, the Dock) was painted by the window server once and is not repainted, so
                 * filling over it left stale 3D pixels inside its rectangle until the window server happened to redraw it. */
                short fr[16][4]; int fn = mach64_cgs_visible_rects_foreign(p->cgs_win, p->cgs_surf, (int)p->win_x, (int)p->win_y, W, H, fr, 16), k2;
                if (fn < 0) { fn = 1; fr[0][0] = (short)p->win_x; fr[0][1] = (short)p->win_y; fr[0][2] = (short)W; fr[0][3] = (short)H; }
                for (k2 = 0; k2 < fn; k2++) { vr[k2][0] = fr[k2][0]; vr[k2][1] = fr[k2][1]; vr[k2][2] = fr[k2][2]; vr[k2][3] = fr[k2][3]; }
                n = fn;
            }
            if (had) p->cov_sig = sig;
        }
        if (g_ptrace_fn) ptrace_log(p, n, vr);
        if (n == 0 || n == -2) return 0;                              /* completely covered, or the window is not on screen (blitting it would leave stale pixels the window server never repaints) */
        if (n > 0) {
            for (i = 0; i < n; i++) {
                if (!p->bk_scale) { rgb_present(&p->rb, vr[i][0] - (int)p->win_x, vr[i][1] - (int)p->win_y, vr[i][2], vr[i][3], vr[i][0], vr[i][1]); continue; }
                {   /* stretch the target over the window: the visible rectangle maps to a source rectangle (floor/ceil so adjacent rectangles leave no gap) */
                    int lx = vr[i][0] - (int)p->win_x, ly = vr[i][1] - (int)p->win_y, rx = lx + vr[i][2], by = ly + vr[i][3];
                    int sx0 = lx * (int)p->fb_w / W, sy0 = ly * (int)p->fb_h / H, sx1 = (rx * (int)p->fb_w + W - 1) / W, sy1 = (by * (int)p->fb_h + H - 1) / H;
                    if (sx1 > (int)p->fb_w) sx1 = (int)p->fb_w; if (sy1 > (int)p->fb_h) sy1 = (int)p->fb_h;
                    if (sx1 <= sx0 || sy1 <= sy0) continue;
                    { static const char *sl2 = (const char *)1; static unsigned nsl;      /* debug: RAGE_SCALELOG=<file> logs the first scaled presents */
                      if (sl2 == (const char *)1) sl2 = getenv("RAGE_SCALELOG");
                      if (sl2 && nsl < 600u) { FILE *f = fopen(sl2, "a"); if (f) { fprintf(f, "SCALED %u rect %d/%d src %d,%d %dx%d -> dst %d,%d %dx%d (target %ux%u window %dx%d at %u,%u)\n", nsl, i, n, sx0, sy0, sx1 - sx0, sy1 - sy0, vr[i][0], vr[i][1], vr[i][2], vr[i][3], p->fb_w, p->fb_h, W, H, p->win_x, p->win_y); fclose(f); nsl++; } } }
                    if (rgb_present_scaled(&p->rb, sx0, sy0, sx1 - sx0, sy1 - sy0, vr[i][0], vr[i][1], vr[i][2], vr[i][3], 1))
                        rgb_present(&p->rb, sx0, sy0, sx1 - sx0 < vr[i][2] ? sx1 - sx0 : vr[i][2], sy1 - sy0 < vr[i][3] ? sy1 - sy0 : vr[i][3], vr[i][0], vr[i][1]);      /* the kernel refused: unscaled copy */
                }
            }
            return 1;
        }
    }
    if (p->fs_scale && !p->win_mode && p->use_ovl && !rgb_overlay_present(&p->rb, p->scr_w, p->scr_h)) return 1;   /* overlay: one engine blit (the copy into the other block) reprogrammed the engine for 2D */
    if (p->fs_scale && !p->win_mode) {                                  /* FS_SCALE: stretch the whole target over the scanout (bilinear); fall back to a 1:1 copy if the kernel refuses */
        if (!rgb_present_scaled(&p->rb, 0, 0, (int)p->fb_w, (int)p->fb_h, 0, 0, (int)p->scr_w, (int)p->scr_h, 1)) return 1;
    }
    rgb_present(&p->rb, 0, 0, (int)p->fb_w, (int)p->fb_h, (int)p->win_x, (int)p->win_y);
    return 1;
}

static void present_impl(gld_context *ctx);
void mach64_present(gld_context *ctx) { sm_lock(); present_impl(ctx); sm_unlock(); }
static void present_impl(gld_context *ctx)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    if (!p || !p->attached) return;
    mach64_flush_batch(ctx);
    if (!mach64_mode_check(ctx)) return;
    if (p->offscreen) { rgb_fence(&p->rb); mach64_offscreen_flush(p); p->presents++; return; }       /* off-screen: into the app's memory, never onto the scanout */
    if (p->qe_priv) {
        if (p->qe_dirty) { p->qe_dirty = 0; { int ri; for (ri = 0; ri < p->qe_rn; ri++) (void)rgb_present(&p->rb, p->qe_r[ri][0], p->qe_r[ri][1], p->qe_r[ri][2], p->qe_r[ri][3], p->qe_r[ri][0], p->qe_r[ri][1]); }
            /* The finished update is on the screen: give the private target (band + lazy Z) back.  Held between updates it was up to a whole display (3 MB at 1024x768x32, next to the 3 MB scanout), and an idle
             * Quartz Extreme desktop then left a GL client (Flurry, Sonic R) too little VRAM for its own target.  The next draw rebuilds it (mach64_mode_check, the surf_evicted path) and copies the
             * screen back in, so a later layer of the same update still sees the committed pixels. */
            p->batch.n = 0; rgb_fence(&p->rb); rgb_release(&p->rb); p->surf_evicted = 1; }
        p->presents++; return; }   /* QE off-screen compose: the finished rectangle goes to the screen in one blit */
    if (p->direct) { (void)rgb_present(&p->rb, 0, 0, 1, 1, 0, 0); p->presents++; return; }   /* the kernel only waits for the engine and flushes its pixel cache: the batch just flushed already drew on the screen */                         /* front-buffer rendering: the batch just flushed already drew on the screen; no copy, and the window server knows these pixels (it composited them) */
    if (!p->win_mode) p->scan_dirty = 1;                              /* full screen: the window server knows nothing of these pixels (see mach64_desktop_refresh) */
    {   static const char *dd = (const char *)1; static unsigned ndump;      /* debug: RAGE_DUMP=<dir> writes the render target (before the present) as a PPM every 25th present, and a line of statistics to <dir>/dump.log */
        if (dd == (const char *)1) dd = getenv("RAGE_DUMP");
        if (dd && p->rb.col_off && p->fb_w <= 1024u && p->fb_h <= 1024u && (p->presents % 25u) == 0u && ndump < 80u) {
            int H = (int)p->fb_h, W = (int)p->fb_w; void *cbw = mach64_cb_open(ctx, 0, H);
            if (cbw) { char fn[300]; FILE *f; uint32_t nz = 0, tot = 0; unsigned bandnz[8] = { 0 }; int x, r;
                snprintf(fn, sizeof fn, "%s/t%04u.ppm", dd, ndump); f = fopen(fn, "wb");
                if (f) fprintf(f, "P6\n%d %d\n255\n", W, H);
                for (r = 0; r < H; r++) for (x = 0; x < W; x++) { uint32_t pv = 0; unsigned R = 0, G = 0, B = 0; unsigned char o[3];
                    if (mach64_cb_get(cbw, H - 1 - r, x, &pv)) mach64_cb_unpack(ctx, pv, &R, &G, &B);
                    o[0] = (unsigned char)R; o[1] = (unsigned char)G; o[2] = (unsigned char)B; if (f) fwrite(o, 1, 3, f);
                    tot++; if (R | G | B) { nz++; bandnz[r * 8 / H]++; } }
                mach64_cb_close(ctx, cbw, 0); if (f) fclose(f);
                snprintf(fn, sizeof fn, "%s/dump.log", dd); f = fopen(fn, "a");
                if (f) { fprintf(f, "DUMP %u present %u %dx%d nonblack %u/%u bands(top->bottom) %u %u %u %u %u %u %u %u\n", ndump, (unsigned)p->presents, W, H, nz, tot, bandnz[0], bandnz[1], bandnz[2], bandnz[3], bandnz[4], bandnz[5], bandnz[6], bandnz[7]); fclose(f); }
                ndump++; } } }
    if (present_rects(p)) p->dirty |= MACH64_DIRTY_STATE;                /* the kernel blit reprogrammed the engine for 2D */
    p->presents++;
}

/* The idle-repaint thread (see mach64_priv).  Every 100 ms: if the context did nothing for three ticks, copy the target again. */
static void *repaint_thread(void *arg)
{
    mach64_priv *p = (mach64_priv *)arg; uint32_t last = 0xffffffffu; int idle = 0;
    while (p->rp_run) {
        uint32_t act; int sl;
        for (sl = 0; sl < 10 && p->rp_run; sl++) usleep(10000);          /* 100 ms in slices: mach64_repaint_stop (attach/resize/detach) must not wait a whole tick */
        if (!p->rp_run) break;
        act = p->triangles + p->presents;
        if (act != last) { last = act; idle = 0; continue; }
        if (++idle < 3 || !p->attached || !p->win_mode || !p->rb.col_off) continue;
        idle = 0;
        sm_lock();
        if (p->rp_run && p->attached && p->win_mode && p->rb.col_off && present_rects(p)) p->k2d_touched = 1;
        sm_unlock();
    }
    return 0;
}
void mach64_repaint_start(mach64_priv *p)
{
    pthread_t t;
    if (p->rp_started || !p->win_mode) return;
    p->rp_run = 1;
    if (pthread_create(&t, 0, repaint_thread, p) == 0) { p->rp_thread = (unsigned long)t; p->rp_started = 1; } else p->rp_run = 0;
}
void mach64_repaint_stop(mach64_priv *p)
{
    if (!p->rp_started) return;
    p->rp_run = 0;
    pthread_join((pthread_t)p->rp_thread, 0);
    p->rp_started = 0;
}

int gldFlush(gld_context *ctx)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    if (!p) return 0;
    mach64_flush_batch(ctx);
    if (!p->dbuf && p->attached && !p->offscreen) mach64_present(ctx);       /* off-screen contexts copy to memory at glFinish / CGLFlushDrawable only */                    /* single-buffered: the scanout copy is the only visible result */
    return 0;
}

int gldFinish(gld_context *ctx)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    if (!p) return 0;
    mach64_flush_batch(ctx);
    if (p->attached) {
        rgb_fence(&p->rb);
        mach64_present(ctx);
        rgb_fence(&p->rb);
    }
    p->frame_new = 1;
    return 0;
}

void *gldAllocVertexBuffer(gld_context *ctx, uint32_t size) { (void)ctx; (void)size; return 0; }
int gldCompleteVertexBuffer(gld_context *ctx, void *vb) { (void)ctx; (void)vb; return 0; }
void gldFreeVertexBuffer(gld_context *ctx, void *vb) { (void)ctx; (void)vb; }

/* ---- control slots ---------------------------------------------------- */

/* table[0x04] = the STATE flush: sync the app's depth state into Z_CNTL before the batch renders. */
int mach64_flush(gld_context *ctx, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5, uint32_t a6, uint32_t a7)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    (void)a3; (void)a4; (void)a5; (void)a6; (void)a7;
    mach64_sync_depth_from_gli(ctx);
    if ((a2 & 0x4700u) && p && p->attached) {
        mach64_frame_start(ctx);                     /* arm the frame (mode check, undefined-surface clear) before the app's own clear */
        if (!p->attached) return 0;
        int box[4], part = clear_box(ctx, box);       /* a scissored glClear clears only the box (colour, depth, stencil; the accumulation buffer still ignores the scissor) */
        if (a2 & 0x4000u) colour_clear(ctx, part ? box : 0);
        if (a2 & 0x0100u) {
            if (part) mach64_zs_clear_depth_rect(ctx, box[0], box[1], box[2], box[3]);
            else { p->z_clear_pending = 0; mach64_zs_clear_depth(ctx); }
        }
        if (a2 & 0x0200u) mach64_accum_clear(ctx);
        if (a2 & 0x0400u) { if (part) mach64_zs_clear_stencil_rect(ctx, mach64_gli_u32(ctx, 0x6334), box[0], box[1], box[2], box[3]); else mach64_zs_clear_stencil(ctx, mach64_gli_u32(ctx, 0x6334)); }
    }
    return 0;
}

void mach64_dispatch_complete(gld_context *ctx, const void *v, uint32_t n) { (void)ctx; (void)v; (void)n; }

/* Dispatch slot 0x60 = GLEngine's once-per-frame render-control / buffer-swap hook: flush, present, arm the next frame's clears. */
void mach64_dispatch_render_ctl(gld_context *ctx, uint32_t a4, uint32_t a5, uint32_t a6, uint32_t a7, uint32_t a8)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    (void)a4; (void)a5; (void)a6; (void)a7; (void)a8;
    if (!p || !p->attached) return;
    mach64_frame_start(ctx);                    /* a clear-only frame still presents its clear colour */
    mach64_present(ctx);
    p->frame_new = 1;
}
