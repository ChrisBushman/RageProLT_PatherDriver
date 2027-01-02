#include <stdio.h>
#include "rage_backend.h"
#include <string.h>
#include <stdlib.h>
#include "rage_abi.h"
#include "mach64_regs.h"

#include <mach/mach_time.h>
/* RAGE_STATS=1: once a second on stderr: flushes, register pairs, time inside the submit calls, other kernel calls (fill/clear-Z/present) */
static uint64_t g_st_kn[3], g_st_kc[3];     /* per kind (0 fill, 1 clear-Z, 2 present): ns and calls */
static int g_stats = -1; static uint64_t g_st_t0, g_st_flush_ns, g_st_other_ns, g_st_nfl, g_st_pairs, g_st_nother, g_st_frames, g_st_fence_ns;
static uint64_t st_now(void) { static mach_timebase_info_data_t tb; if (!tb.denom) mach_timebase_info(&tb); return mach_absolute_time() * tb.numer / tb.denom; }
static void st_report(uint64_t now)
{
    if (!g_st_t0) { g_st_t0 = now; return; }
    if (now - g_st_t0 < 1000000000ull) return;
    fprintf(stderr, "RAGE_STATS: %llu frames, %llu flushes (%llu pairs, avg %llu), %llu ms in submit; %llu other calls, %llu ms, %llu ms waiting for the chip after submit (RAGE_STATS=2); fill %llu/%llu ms, clearZ %llu/%llu ms, present %llu/%llu ms\n", (unsigned long long)g_st_frames, (unsigned long long)g_st_nfl, (unsigned long long)g_st_pairs,
            (unsigned long long)(g_st_nfl ? g_st_pairs / g_st_nfl : 0), (unsigned long long)(g_st_flush_ns / 1000000ull), (unsigned long long)g_st_nother, (unsigned long long)(g_st_other_ns / 1000000ull), (unsigned long long)(g_st_fence_ns / 1000000ull), (unsigned long long)g_st_kc[0], (unsigned long long)(g_st_kn[0]/1000000ull), (unsigned long long)g_st_kc[1], (unsigned long long)(g_st_kn[1]/1000000ull), (unsigned long long)g_st_kc[2], (unsigned long long)(g_st_kn[2]/1000000ull));
    g_st_t0 = now; g_st_flush_ns = g_st_other_ns = g_st_fence_ns = g_st_nfl = g_st_pairs = g_st_nother = g_st_frames = 0; g_st_kn[0] = g_st_kn[1] = g_st_kn[2] = g_st_kc[0] = g_st_kc[1] = g_st_kc[2] = 0;
}
#define STAT_ON() (g_stats < 0 ? (g_stats = getenv("RAGE_STATS") ? (getenv("RAGE_STATS")[0] == '2' ? 2 : 1) : 0) : g_stats)
static void rgb_trace(int sel) { static int on = -1; if (on < 0) on = getenv("RAGE_TRACE") != 0; if (on) fprintf(stderr, "RTRACE sel %d\n", sel); }
#define CALL(sel, nin, nout, ...) (rgb_trace((int)(sel)), IOConnectMethodScalarIScalarO(b->conn, sel, nin, nout, __VA_ARGS__))

/* Plain (non-texture) block free: the epoch check is for texture blocks, which other contexts may reclaim; a colour/Z block is never reclaimable. */
static int rgb_free_raw(rgb_t *b, uint32_t off)
{ return b->tex_reclaim ? (int)CALL(RAGE_GL_FREE, 2, 0, off, RAGE_EPOCH_ANY) : (int)CALL(RAGE_GL_FREE, 1, 0, off); }

/* ALLOC: the new kext returns {offset, epoch}, an older one {offset}.  `extra` is OR-ed into the align argument (RAGE_ALLOC_TEXTURE).  b->epoch_seen = the kernel's epoch for this client at the allocation. */
static int rgb_alloc_raw(rgb_t *b, uint32_t bytes, uint32_t extra, uint32_t *off)
{
    uint32_t ep = 0; int rc;
    if (b->tex_reclaim) { rc = (int)CALL(RAGE_GL_ALLOC, 2, 2, (bytes + 4095u) & ~4095u, 4096u | extra, off, &ep); if (!rc) b->epoch_seen = ep; return rc; }
    return (int)CALL(RAGE_GL_ALLOC, 2, 1, (bytes + 4095u) & ~4095u, 4096u, off);
}

uint32_t *rgb_shared(rgb_t *b)
{
    vm_address_t at = 0; vm_size_t size = 0;
    if (b->shared || b->shared_failed || !(b->features & RAGE_FBIT_SHARED)) return b->shared;
    if (IOConnectMapMemory(b->conn, RAGE_MEM_PACKETS, mach_task_self(), &at, &size, kIOMapAnywhere) || size < RAGE_PACKET_MAX_DW * 4u) { b->shared_failed = 1; return 0; }
    b->shared = (uint32_t *)at; b->shared_dw = RAGE_PACKET_MAX_DW;
    return b->shared;
}
int rgb_open(rgb_t *b)
{
    mach_port_t m; io_service_t svc; kern_return_t kr; uint32_t end;
    memset(b, 0, sizeof *b);
    IOMasterPort(MACH_PORT_NULL, &m);
    svc = IOServiceGetMatchingService(m, IOServiceMatching("RageLTDevice"));
    if (!svc) return -1;
    kr = IOServiceOpen(svc, mach_task_self(), RAGE_CLIENT_GL, &b->conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) return (int)kr;
    kr = CALL(RAGE_GL_INFO, 0, 4, &b->gen, &b->features, &end, &b->flags);
    if (kr || !(b->flags & 1u)) { IOServiceClose(b->conn); return kr ? (int)kr : -2; }
    {   uint32_t cnt = 0, ep = 0, probe[1];                                  /* kext with texture reclaim (RAGE_GL_TEX_BLOCKS)?  Older kexts reject the selector and keep the 1-input FREE / 0-output SUBMIT_EX */
        b->tex_reclaim = CALL(RAGE_GL_TEX_BLOCKS, 2, 2, (uint32_t)(uintptr_t)probe, 1u, &cnt, &ep) == 0;
        b->epoch = ep;
    }
    return 0;
}

void rgb_close(rgb_t *b) { if (b->conn) IOServiceClose(b->conn); b->conn = 0; }

int rgb_surface(rgb_t *b, uint32_t w, uint32_t h, uint32_t bpp, int with_z)
{
    uint32_t pitch = (w + 7u) & ~7u, bytes = pitch * h * bpp, zbytes = pitch * h * 2u, off, zoff = 0; kern_return_t kr;
    if (b->pot_pitch && pitch <= 1024u) { uint32_t pp = 8u; while (pp < pitch) pp <<= 1; pitch = pp; }   /* square power-of-two texture alias of the target (kernel textured-quad present) */
    bytes = pitch * h * bpp; zbytes = pitch * h * 2u;
    (void)rgb_gen(b);                                  /* refresh b->flags: the target format follows the scanout depth */
    rgb_overlay_off(b);                                 /* the scaler must stop reading before its blocks are freed */
    rgb_release(b);
    kr = rgb_alloc_raw(b, bytes, 0u, &off);
    if (kr) return (int)kr;
    if (with_z) {
        kr = rgb_alloc_raw(b, zbytes, 0u, &zoff);
        if (kr) { rgb_free_raw(b, off); return (int)kr; }
    }
    kr = CALL(RAGE_GL_SET_TARGET, 5, 0, off, pitch, bpp, w, h);
    if (!kr && with_z) kr = CALL(RAGE_GL_SET_Z, 2, 0, zoff, pitch);
    if (kr) { rgb_free_raw(b, off); if (zoff) rgb_free_raw(b, zoff); return (int)kr; }
    b->col_off = off; b->z_off = zoff; b->w = w; b->h = h; b->pitch = pitch; b->bpp = bpp;
    b->col_alt = 0;
    if (b->dbl) { uint32_t alt = 0; if (!rgb_alloc_raw(b, bytes, 0u, &alt)) b->col_alt = alt; }   /* no room for a second block: single buffered, the quad present is used */
    b->fmt555 = (bpp == 2 && (b->flags & RAGE_INFO_TGT555)) ? 1 : 0;
    return 0;
}

/* Front-buffer rendering (see RAGE_GL_SET_TARGET_SCANOUT): the colour target is the display block itself, so what is on screen stays and nothing has to be presented.  The Z buffer
 * is still ours (sized to the display).  Any failure leaves the previous surface state untouched except that old blocks are released first, like rgb_surface. */
int rgb_surface_scanout(rgb_t *b, int with_z)
{
    uint32_t g = 0, w = 0, h = 0, pitch = 0, bpp = 0, base = 0, zoff = 0; kern_return_t kr;
    (void)rgb_gen(b);
    kr = CALL(RAGE_GL_DISPLAY, 0, 6, &g, &w, &h, &pitch, &bpp, &base);
    if (kr) return (int)kr;
    if (!base || !w || !h || (bpp != 2 && bpp != 4) || (pitch & 7u) || pitch < w) return KERN_NOT_SUPPORTED;     /* base 0 would read as "no surface" everywhere */
    rgb_overlay_off(b);
    rgb_release(b);
    if (with_z) { kr = rgb_alloc_raw(b, pitch * h * 2u, 0u, &zoff); if (kr) return (int)kr; }
    kr = IOConnectMethodScalarIScalarO(b->conn, RAGE_GL_SET_TARGET_SCANOUT, 0, 0);
    if (!kr && with_z) kr = CALL(RAGE_GL_SET_Z, 2, 0, zoff, pitch);
    if (kr) { if (zoff) rgb_free_raw(b, zoff); return (int)kr; }
    b->col_off = base; b->z_off = zoff; b->w = w; b->h = h; b->pitch = pitch; b->bpp = bpp; b->direct = 1;
    b->fmt555 = (bpp == 2 && (b->flags & RAGE_INFO_TGT555)) ? 1 : 0;
    return 0;
}

uint32_t rgb_gen(rgb_t *b)
{ uint32_t g = 0, f = 0, e = 0, fl = 0; if (CALL(RAGE_GL_INFO, 0, 4, &g, &f, &e, &fl)) return 1u; b->features = f; b->flags = fl; return g; }
int rgb_display(rgb_t *b, uint32_t *w, uint32_t *h, uint32_t *bpp)
{ uint32_t g, ww, hh, pitch, bb, base; kern_return_t kr = CALL(RAGE_GL_DISPLAY, 0, 6, &g, &ww, &hh, &pitch, &bb, &base); if (kr) return (int)kr; if (w) *w = ww; if (h) *h = hh; if (bpp) *bpp = bb; return 0; }
int rgb_surf_rect(rgb_t *b, uint32_t id, uint32_t idx, int *x, int *y, int *w, int *h, uint32_t *count)
{
    uint32_t xy = 0, wh = 0, n = 0; kern_return_t kr = CALL(RAGE_GL_SURF_RECT, 2, 3, id, idx, &xy, &wh, &n);
    if (kr) return (int)kr;
    *x = (int)(int16_t)(xy & 0xffffu); *y = (int)(int16_t)(xy >> 16); *w = (int)(wh & 0xffffu); *h = (int)(wh >> 16); *count = n;
    return 0;
}
int rgb_surf_bounds(rgb_t *b, uint32_t id, uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h, uint32_t *gen)
{
    uint32_t xy = 0, wh = 0, g = 0; kern_return_t kr = CALL(RAGE_GL_SURF_BOUNDS, 1, 3, id, &xy, &wh, &g);
    if (kr) return (int)kr;
    *x = xy & 0xffffu; *y = xy >> 16; *w = wh & 0xffffu; *h = wh >> 16; *gen = g;
    return 0;
}
void rgb_release(rgb_t *b)
{
    rgb_overlay_off(b);
    if (b->col_alt) { rgb_free_raw(b, b->col_alt); b->col_alt = 0; }
    if (b->col_off && !b->direct) rgb_free_raw(b, b->col_real ? b->col_real : b->col_off);      /* a scanout target is the display's, not ours to free; a band target frees its real block */
    b->col_off = 0; b->direct = 0; b->col_real = 0;
    if (b->z_off) { rgb_free_raw(b, b->z_real ? b->z_real : b->z_off); b->z_off = 0; }
    b->z_real = 0; b->band_y0 = b->band_y1 = 0;
}
int rgb_band_rows_ok(const rgb_t *b, int first, int n)
{
    if (!b->band_y1) return 1;
    return first >= (int)b->band_y0 && n >= 0 && first + n <= (int)b->band_y1;
}
int rgb_surface_band(rgb_t *b, uint32_t w, uint32_t h, uint32_t bpp, uint32_t y0, uint32_t y1, int with_z)
{
    uint32_t pitch = (w + 7u) & ~7u, rows = y1 - y0, bytes, zbytes, off, zoff = 0; kern_return_t kr;
    if (y1 <= y0 || y1 > h) return -1;
    bytes = pitch * rows * bpp; zbytes = pitch * rows * 2u;
    (void)rgb_gen(b);
    rgb_overlay_off(b);
    rgb_release(b);
    kr = rgb_alloc_raw(b, bytes, 0u, &off);
    if (kr) return (int)kr;
    if (off < pitch * y0 * bpp) { rgb_free_raw(b, off); return -3; }                 /* the band's virtual origin would be below VRAM 0 */
    if (with_z) {
        kr = rgb_alloc_raw(b, zbytes, 0u, &zoff);
        if (kr) { rgb_free_raw(b, off); return (int)kr; }
        if (zoff < pitch * y0 * 2u) { rgb_free_raw(b, off); rgb_free_raw(b, zoff); return -3; }
    }
    kr = CALL(RAGE_GL_SET_TARGET_BAND, 4, 0, off, pitch | (bpp << 16), w | (h << 16), y0 | (y1 << 16));
    if (!kr && with_z) kr = CALL(RAGE_GL_SET_Z, 2, 0, zoff, pitch);
    if (kr) { rgb_free_raw(b, off); if (zoff) rgb_free_raw(b, zoff); return (int)kr; }
    b->col_real = off; b->col_off = off - pitch * y0 * bpp;
    b->z_real = zoff; b->z_off = zoff ? zoff - pitch * y0 * 2u : 0u;
    b->band_y0 = y0; b->band_y1 = y1;
    b->w = w; b->h = h; b->pitch = pitch; b->bpp = bpp; b->col_alt = 0;
    b->fmt555 = (bpp == 2 && (b->flags & RAGE_INFO_TGT555)) ? 1 : 0;
    return 0;
}
/* Lazy Z: a surface built with with_z = 0 (the QE compose target) gets its Z memory only when something first needs depth/stencil in the chip.  Same shape as the colour target (a band
 * target backs only its rows).  The planes' truth lives with the caller (gld_stencil.c) and starts uniform, so fresh memory needs no clear. */
int rgb_z_ensure(rgb_t *b)
{
    uint32_t rows, zoff = 0, y0 = b->band_y0; kern_return_t kr;
    if (b->z_off) return 0;
    if (!b->col_off || !b->w || !b->h) return -1;
    rows = b->band_y1 ? b->band_y1 - y0 : b->h;
    kr = rgb_alloc_raw(b, b->pitch * rows * 2u, 0u, &zoff);
    if (kr) return (int)kr;
    if (zoff < b->pitch * y0 * 2u) { rgb_free_raw(b, zoff); return -3; }
    kr = CALL(RAGE_GL_SET_Z, 2, 0, zoff, b->pitch);
    if (kr) { rgb_free_raw(b, zoff); return (int)kr; }
    b->z_real = b->band_y1 ? zoff : 0u; b->z_off = zoff - b->pitch * y0 * 2u;
    if (getenv("RAGE_SURF_LOG")) fprintf(stderr, "RAGE_SURF: lazy Z bound %ux%u band %u-%u at 0x%x\n", b->w, b->h, b->band_y0, b->band_y1, zoff);
    return 0;
}
int rgb_scissor(rgb_t *b, int l, int r, int t, int bt)
{ return (int)CALL(RAGE_GL_SET_SCISSOR, 4, 0, (uint32_t)l, (uint32_t)r, (uint32_t)t, (uint32_t)bt); }

/* Register routing, one byte per register (reg>>2): 0 = pass to the kernel as a {reg,val} pair, 1 = DP_PIX_WIDTH (texel formats), 2 = primary texture register (sent with the
 * submit), 3 = secondary texture offset, 4 = kernel-owned (dropped).  Replaces a chain of up to ten compares per word with one load; built once. */
#define RT_N 0x300u
static unsigned char rt_class[RT_N]; static int rt_ready;
static void rt_build(void)
{
    uint32_t r;
    for (r = 0; r < RT_N * 4u; r += 4u) {
        unsigned char c = 0;
        if (r == MACH64_DP_PIX_WIDTH) c = 1;
        else if (r >= MACH64_TEX_0_OFF && r <= MACH64_TEX_0_OFF + 40u) c = 2;
        else if (r == MACH64_SECONDARY_TEX_OFF) c = 3;
        else if (r == MACH64_CI_SEED_PSEUDO) c = 5;
        else if (r == MACH64_DST_OFF_PITCH || r == MACH64_Z_OFF_PITCH || r == MACH64_SC_LEFT_RIGHT || r == MACH64_SC_TOP_BOTTOM || r == MACH64_SRC_CNTL) c = 4;
        rt_class[r >> 2] = c;
    }
    rt_ready = 1;
}

/* Decode a host-order packet stream into {reg,val} pairs, routing the kernel-owned registers. */
/* Offset remap applied by rgb_flush to every TEX_n_OFF value (a replay after a reclaim: the textures were re-uploaded at new offsets). */
void rgb_set_remap(rgb_t *b, const rgb_remap *r, uint32_t n) { uint32_t i; if (n > RGB_REMAP_MAX) n = RGB_REMAP_MAX; for (i = 0; i < n; i++) b->remap[i] = r[i]; b->nremap = n; }
static uint32_t remap_off(const rgb_t *b, uint32_t v)
{
    uint32_t i;
    for (i = 0; i < b->nremap; i++) if (v >= b->remap[i].lo && v - b->remap[i].lo < b->remap[i].len) return b->remap[i].unbind ? 0xffffffffu : v + b->remap[i].delta;
    return v;
}
/* SUBMIT_EX with the reclaim protocol: 5 inputs + the status output.  *st != 0: refused (stale epoch / a texture no longer owned); nothing was bound or submitted. */
static int submit_ex(rgb_t *b, uint32_t addr, uint32_t n, uint32_t *tex, uint32_t ntex, uint32_t fm, uint32_t *st)
{
    (void)ntex; *st = 0;
    return (int)CALL(RAGE_GL_SUBMIT_EX, 5, 1, addr, n, (uint32_t)(uintptr_t)tex, fm, b->epoch, st);
}
int rgb_sprites(rgb_t *b, const void *blob, uint32_t len)
{
    int rc = (int)CALL(RAGE_GL_SPRITES, 2, 0, (uint32_t)(uintptr_t)blob, len);
    if (!rc) b->fence++; else b->last_err = rc;
    return rc;
}
uint32_t rgb_remapped(const rgb_t *b, uint32_t off) { return b->nremap ? remap_off(b, off) : off; }
int rgb_state_pairs(rgb_t *b, const m64_cmdbuf *cb, uint32_t *pairs, uint32_t cap, uint32_t *npairs, uint32_t *seed)
{
    size_t i = 0; uint32_t np = 0;
    (void)b; if (!rt_ready) rt_build();
    *seed = 0;
    while (i < cb->n) {
        uint32_t h = cb->buf[i++], idx = h & 0x1ffu, cnt = ((h >> 16) & 0x3ffu) + 1u, k;
        uint32_t reg = (idx & 0x100u) ? ((idx & 0xffu) << 2) : (0x400u + (idx << 2));
        for (k = 0; k < cnt && i < cb->n; k++, reg += 4u) {
            uint32_t v = cb->buf[i++];
            unsigned cls = (reg >> 2) < RT_N ? rt_class[reg >> 2] : 0u;
            if (cls == 5u) { if (v) *seed = v; continue; }
            if (cls && cls != 2u) continue;                    /* DP_PIX_WIDTH, target, scissor: the kernel's */
            if (np >= cap) return 0;
            pairs[2u * np] = reg; pairs[2u * np + 1u] = v; np++;
        }
    }
    *npairs = np;
    return 1;
}
int rgb_flush_ex(rgb_t *b, const m64_cmdbuf *cb, uint32_t *status)
{
    static uint32_t *stage; static size_t stage_cap;                                    /* one growing staging buffer: no malloc/free per flush */
    uint32_t *pairs, np = 0, tfmt = 0, tfmt2 = 0, tex[24], ntex = 0, st = 0, rec[13], have = 0; size_t i = 0; int rc = 0; uint32_t *base, *p; int first = 1;
    if (status) *status = 0;
    if (cb->direct && b->tex_reclaim) {                                                  /* the stream goes as it is (RAGE_SUBMIT_PACKETS) */
        const uint32_t *words = cb->buf; uint32_t n = (uint32_t)cb->n, ix, fm; uint64_t t0 = STAT_ON() ? st_now() : 0;
        if (!n) return 0;
        for (ix = 0; ix < 13u; ix++) rec[ix] = (cb->have & (1u << ix)) ? (b->nremap ? remap_off(b, cb->rec[ix]) : cb->rec[ix]) : 0u;
        for (ix = 0; ix < 13u; ix++) if ((cb->have & (1u << ix)) && ntex < 12u) { tex[2 * ntex] = ix; tex[2 * ntex + 1] = rec[ix]; ntex++; }
        if (b->nremap) {                                                                 /* a replay after a reclaim: a copy with the stream's texture offsets moved */
            uint32_t j = 0;
            if (stage_cap < n) { free(stage); stage_cap = n + 4096u; stage = (uint32_t *)malloc(sizeof(uint32_t) * stage_cap); if (!stage) { stage_cap = 0; return -1; } }
            memcpy(stage, cb->buf, n * 4u);
            while (j < n) {
                uint32_t h = stage[j], idx = h & 0x1ffu, cnt = ((h >> 16) & 0x3ffu) + 1u, reg = (idx & 0x100u) ? ((idx & 0xffu) << 2) : (0x400u + (idx << 2));
                if (cnt == 1u && reg >= MACH64_TEX_0_OFF && reg <= MACH64_TEX_0_OFF + 40u && j + 1u < n) {
                    uint32_t o = remap_off(b, stage[j + 1u]);
                    if (o == 0xffffffffu) { stage[j] = MACH64_ADRINDEX(MACH64_PAT_REG0); stage[j + 1u] = 0u; }      /* its texture is gone: a write that changes nothing drawn */
                    else stage[j + 1u] = o;
                }
                j += cnt + 1u;
            }
            words = stage;
        }
        fm = cb->tfmt | (cb->tfmt2 << 8) | (ntex << 16) | RAGE_SUBMIT_PACKETS;
        if (words == b->shared) fm |= RAGE_SUBMIT_SHARED;                                /* built in the kernel-mapped buffer: nothing to copy in */
        rc = submit_ex(b, (uint32_t)(uintptr_t)words, n, tex, ntex, fm, &st);
        if (status) *status = st;
        if (!st) { if (!rc) b->fence++; else b->last_err = rc; }
        if (t0) { uint64_t n2 = st_now(); g_st_flush_ns += n2 - t0; g_st_nfl++; g_st_pairs += n / 2u; st_report(n2); }
        return st ? 0 : rc;
    }
    if (stage_cap < 2u * (cb->n + 1u)) { free(stage); stage_cap = 2u * (cb->n + 1u) + 4096u; stage = (uint32_t *)malloc(sizeof(uint32_t) * stage_cap); if (!stage) { stage_cap = 0; return -1; } }
    pairs = base = stage; if (!rt_ready) rt_build();
    while (i < cb->n) {
        uint32_t h = cb->buf[i++], idx = h & 0x1ffu, cnt = ((h >> 16) & 0x3ffu) + 1u, k;
        uint32_t reg = (idx & 0x100u) ? ((idx & 0xffu) << 2) : (0x400u + (idx << 2));
        for (k = 0; k < cnt && i < cb->n; k++, reg += 4u) {
            uint32_t v = cb->buf[i++];
            unsigned cls = (reg >> 2) < RT_N ? rt_class[reg >> 2] : 0u;
            if (cls) {
                if (cls == 1u) { if (v >> 28) tfmt = v >> 28; if ((v >> 4) & 0xfu) tfmt2 = (v >> 4) & 0xfu; }   /* the last TEXTURED state's formats: an untextured state carries none */                                         /* kernel owns the width; texel formats go via SET_TEXTURE */
                else if (cls == 2u || cls == 3u) {   /* texture offset: one record per register index, sent with the submit (the last one wins) */
                    uint32_t ix = cls == 2u ? (reg - MACH64_TEX_0_OFF) >> 2 : 11u, o = b->nremap ? remap_off(b, v) : v;
                    rec[ix] = o; have |= 1u << ix;
                    if (cls == 2u && (b->features & RAGE_FBIT_TEXSTREAM) && o != 0xffffffffu) { pairs[2 * np] = reg; pairs[2 * np + 1] = o; np++; }   /* and in place, so one batch can change textures between triangles */
                }
                else if (cls == 5u) { if (v) { rec[12] = b->nremap ? remap_off(b, v) : v; have |= 1u << 12; } }   /* colour-index palette seed: texture record 12 */
                else b->dropped++;
                continue;
            }
            pairs[2 * np] = reg; pairs[2 * np + 1] = v; np++;
        }
    }
    {   uint32_t ix; for (ix = 0; ix < 13u; ix++) if ((have & (1u << ix)) && ntex < 12u) { tex[2 * ntex] = ix; tex[2 * ntex + 1] = rec[ix]; ntex++; } }
    uint64_t t_st = STAT_ON() ? st_now() : 0;
    p = base;
    if (b->tex_reclaim) {                                                                /* new kext: formats packed, the validated epoch passed, a status returned (refused = nothing bound or submitted) */
        uint32_t fm = tfmt | (tfmt2 << 8) | (ntex << 16);   /* 5 inputs + 1 output: the kernel shim passes at most 6 scalars in total */
        if (!np && (ntex || tfmt || tfmt2)) { (void)submit_ex(b, 0u, 0u, tex, ntex, fm, &st); }
        while (np && !rc && !st) {                                                       /* kernel cap 8192 pairs per batch */
            uint32_t n = np > 8000u ? 8000u : np;
            if (first) rc = submit_ex(b, (uint32_t)(uintptr_t)p, n, tex, ntex, fm, &st);
            else rc = (int)CALL(RAGE_GL_SUBMIT, 2, 0, (uint32_t)(uintptr_t)p, n);
            first = 0;
            if (st) break;                                                              /* refused: no fence for it, the caller replays */
            if (!rc) b->fence++; else b->last_err = rc;
            np -= n; p += 2u * n;
        }
        if (status) *status = st;
        if (st) { if (t_st) g_st_flush_ns += st_now() - t_st; return 0; }
    } else {
    if (!np && (ntex || tfmt || tfmt2)) CALL(RAGE_GL_SUBMIT_EX, 6, 0, 0u, 0u, (uint32_t)(uintptr_t)tex, ntex, tfmt, tfmt2);
    while (np && !rc) {                                                                  /* kernel cap 8192 pairs per batch */
        uint32_t n = np > 8000u ? 8000u : np;
        if (first) rc = (int)CALL(RAGE_GL_SUBMIT_EX, 6, 0, (uint32_t)(uintptr_t)p, n, (uint32_t)(uintptr_t)tex, ntex, tfmt, tfmt2);   /* textures + submit: one kernel call */
        else rc = (int)CALL(RAGE_GL_SUBMIT, 2, 0, (uint32_t)(uintptr_t)p, n);
        first = 0;
        if (!rc) b->fence++; else b->last_err = rc;
        np -= n; p += 2u * n;
    }
    }
    if (t_st) { uint64_t n2 = st_now(), n3; g_st_flush_ns += n2 - t_st;
        if (g_stats == 2) { uint32_t done; CALL(RAGE_GL_FENCE, 1, 1, b->fence, &done); n3 = st_now(); g_st_fence_ns += n3 - n2; n2 = n3; }       /* serialise: how long the chip still needed */ g_st_nfl++; g_st_pairs += (uint64_t)(p - base) / 2u; st_report(n2); }
    return rc;
}
int rgb_flush(rgb_t *b, const m64_cmdbuf *cb) { uint32_t st; return rgb_flush_ex(b, cb, &st); }   /* a refused (stale/reclaimed) batch is dropped here; the driver's own flush uses rgb_flush_ex and replays */


static int st_other(int rc, uint64_t t0, int kind) { if (t0) { uint64_t n = st_now(); g_st_other_ns += n - t0; g_st_nother++; g_st_kn[kind] += n - t0; g_st_kc[kind]++; st_report(n); } return rc; }
int rgb_fill(rgb_t *b, int x, int y, int w, int h, uint32_t c) { uint64_t t0 = STAT_ON() ? st_now() : 0; return st_other((int)CALL(RAGE_GL_FILL, 5, 0, (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, c), t0, 0); }
int rgb_clear_z_rect(rgb_t *b, int x, int y, int w, int h, uint32_t v) { uint64_t t0 = STAT_ON() ? st_now() : 0; return st_other((int)CALL(RAGE_GL_CLEAR_Z_RECT, 5, 0, (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, v), t0, 1); }
int rgb_clear_z(rgb_t *b, uint32_t v) { uint64_t t0 = STAT_ON() ? st_now() : 0; return st_other((int)CALL(RAGE_GL_CLEAR_Z, 1, 0, v), t0, 1); }
int rgb_fence(rgb_t *b) { uint32_t done; return (int)CALL(RAGE_GL_FENCE, 1, 1, b->fence, &done); }
int rgb_present_scaled(rgb_t *b, int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh, int bilinear)
{ return (int)CALL(RAGE_GL_PRESENT_SCALED, 5, 0, (uint32_t)sx | ((uint32_t)sy << 16), (uint32_t)sw | ((uint32_t)sh << 16), (uint32_t)dx | ((uint32_t)dy << 16), (uint32_t)dw | ((uint32_t)dh << 16), (uint32_t)bilinear); }
int mach64_frame_pace;                       /* set by rageFramePace (gld_sprites.c) */
int rgb_present(rgb_t *b, int sx, int sy, int w, int h, int dx, int dy) { static int pace; if (pace != mach64_frame_pace) { pace = mach64_frame_pace; (void)CALL(RAGE_GL_CONFIG, 2, 0, 40u, (uint32_t)pace); } uint64_t t0 = STAT_ON() ? st_now() : 0; g_st_frames++; return st_other((int)CALL(RAGE_GL_PRESENT, 6, 0, (uint32_t)sx, (uint32_t)sy, (uint32_t)w, (uint32_t)h, (uint32_t)dx, (uint32_t)dy), t0, 2); }
int rgb_copy_target(rgb_t *b, int sx, int sy, int w, int h, int dx, int dy) { return (int)CALL(RAGE_GL_COPY_TARGET, 6, 0, (uint32_t)sx, (uint32_t)sy, (uint32_t)w, (uint32_t)h, (uint32_t)dx, (uint32_t)dy); }
int rgb_copy_from_scanout(rgb_t *b, int sx, int sy, int w, int h, int dx, int dy) { return (int)CALL(RAGE_GL_COPY_FROM_SCANOUT, 6, 0, (uint32_t)sx, (uint32_t)sy, (uint32_t)w, (uint32_t)h, (uint32_t)dx, (uint32_t)dy); }
int rgb_tex_alloc(rgb_t *b, uint32_t bytes, uint32_t *off) { return rgb_alloc_raw(b, bytes, b->tex_reclaim ? RAGE_ALLOC_TEXTURE : 0u, off); }   /* b->epoch_seen != b->epoch afterwards: refresh (rgb_tex_blocks) before trusting any slot */
/* Returns RGB_STALE when the kernel's epoch for this client moved (a block of ours was reclaimed and `off` may now be another of our blocks): refresh with rgb_tex_blocks, then retry if the block is still ours. */
int rgb_tex_free(rgb_t *b, uint32_t off)
{
    int rc;
    if (!b->tex_reclaim) return (int)CALL(RAGE_GL_FREE, 1, 0, off);
    rc = (int)CALL(RAGE_GL_FREE, 2, 0, off, b->epoch);
    return rc == (int)kIOReturnNotReady ? RGB_STALE : rc;
}
/* The texture-class blocks this client still owns (ascending) and the epoch read with them.  Sets b->epoch. */
int rgb_tex_blocks(rgb_t *b, uint32_t *list, uint32_t cap, uint32_t *count)
{
    uint32_t n = 0, ep = 0; int rc;
    if (!b->tex_reclaim) { *count = 0; return -1; }
    rc = (int)CALL(RAGE_GL_TEX_BLOCKS, 2, 2, (uint32_t)(uintptr_t)list, cap, &n, &ep);
    if (rc == 0) { *count = n; b->epoch = ep; }
    return rc;
}
int rgb_upload(rgb_t *b, uint32_t off, const void *d, uint32_t len, int swap16) { return (int)CALL(RAGE_GL_VRAM_WRITE, 4, 0, off, (uint32_t)(uintptr_t)d, len, swap16 ? RAGE_XFER_SWAP16 : 0u); }
int rgb_upload2(rgb_t *b, uint32_t off, const void *d, uint32_t len, uint32_t fl) { return (int)CALL(RAGE_GL_VRAM_WRITE, 4, 0, off, (uint32_t)(uintptr_t)d, len, fl); }
int rgb_upload_rows(rgb_t *b, uint32_t off, const void *d, uint32_t rowbytes, uint32_t nrows, uint32_t sp, uint32_t dp, uint32_t fl) { return (int)CALL(RAGE_GL_VRAM_WRITE_ROWS, 6, 0, off, (uint32_t)(uintptr_t)d, rowbytes | (nrows << 16), sp, dp, fl); }
int rgb_readback2(rgb_t *b, uint32_t off, void *d, uint32_t len, uint32_t fl) { return (int)CALL(RAGE_GL_VRAM_READ, 4, 0, off, (uint32_t)(uintptr_t)d, len, fl); }
int rgb_readback(rgb_t *b, uint32_t off, void *d, uint32_t len) { return (int)CALL(RAGE_GL_VRAM_READ, 4, 0, off, (uint32_t)(uintptr_t)d, len, 0u); }

/* ---- hardware overlay scaler present (design: docs/re-notes/overlay-scaler-plan.md) ----
 * Double buffered: the engine draws into one block while the scaler shows the other; presenting = wait for the frame, point the scaler at it (OVL_ON the first time,
 * OVL_FLIP afterwards), then make the other block the render target.  The first/next frame is drawn into the block the scaler is NOT reading.  The scaler filters RGB
 * sources only by replication (measured), so this path is nearest-neighbour, unlike the bilinear quad; RAGE_GL_OVERLAY=0 selects the quad. */
int rgb_overlay_wanted(const rgb_t *b, uint32_t src_w)
{
    static int env = -1;
    if (env < 0) { const char *e = getenv("RAGE_GL_OVERLAY"); env = (e && e[0] == '0') ? 0 : 1; }
    return env && (b->features & RAGE_FBIT_OVERLAY) && src_w <= 720u;
}
void rgb_overlay_off(rgb_t *b)
{
    if (b->ovl_on) { (void)IOConnectMethodScalarIScalarO(b->conn, RAGE_GL_OVL_OFF, 0, 0); b->ovl_on = 0; }
}
int rgb_overlay_present(rgb_t *b, uint32_t dw, uint32_t dh)
{
    kern_return_t kr; uint32_t cur = b->col_off, alt = b->col_alt;
    if (!alt || b->ovl_fail) return -1;
    (void)rgb_fence(b);                                                    /* the frame must be complete before the scaler shows it */
    if (b->ovl_on) {
        kr = CALL(RAGE_GL_OVL_FLIP, 1, 0, cur);
        if (kr) b->ovl_on = 0;                                             /* disabled behind our back (mode change): enable it again below */
    }
    if (!b->ovl_on) {
        kr = CALL(RAGE_GL_OVL_ON, 6, 0, cur, b->pitch, b->w | (b->h << 16), 0u, dw | (dh << 16), b->bpp);
        if (kr) { b->ovl_fail = 1; return (int)kr; }                       /* refused (another client owns it, unsupported, ...): the quad takes over */
        b->ovl_on = 1;
    } else kr = 0;
    kr = CALL(RAGE_GL_SWAP_TARGET, 1, 0, alt);                             /* the other block receives the frame and becomes the target: it still holds the frame after a present (like the quad present); scissor and Z stay bound */
    if (kr) { rgb_overlay_off(b); b->ovl_fail = 1; return (int)kr; }       /* nothing was swapped: the old target is still bound */
    b->col_off = alt; b->col_alt = cur;
    return 0;
}
