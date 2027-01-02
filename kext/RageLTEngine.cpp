/* kext/RageLTEngine.cpp - the engine class (design 3.1): per-client contexts, kernel-owned render target / Z / scissor, validated command
 * submission, 2D fill, fence.  PIO phase: every submit drains through the FIFO and waits (bounded) for idle before it returns, so the fence is
 * complete on return; the DMA phase (RAGE_FEAT_DMA) keeps the same counters but returns earlier.  No floating point. */
#include "RageLTDevice.h"
#include <IOKit/IOLib.h>
#include "rage_guard.h"
#include "RageLTEngine.h"
#include "RageLTChain.h"

#define LOG(...) IOLog("RageLT: " __VA_ARGS__)

struct rage_ctx *RageLTDevice::ctxFor(uint32_t owner, bool create)
{
    uint32_t k; struct rage_ctx *freeSlot = 0;
    if (!owner) return 0;
    for (k = 0; k < RAGE_MAX_CTX; k++) {
        if (fCtx[k].owner == owner) return &fCtx[k];
        if (!fCtx[k].owner && !freeSlot) freeSlot = &fCtx[k];
    }
    if (create && freeSlot) {
        uint8_t *b = (uint8_t *)freeSlot; uint32_t i;
        for (i = 0; i < sizeof *freeSlot; i++) b[i] = 0;
        freeSlot->owner = owner;
        return freeSlot;
    }
    return 0;
}

/* Reads the chip.  Only call when the boot init is known to have run: on an uninitialised chip a PPC read blocks forever. */
IOReturn RageLTDevice::engineEnable(void)
{
    uint32_t bus, gen;
    if (fEngineLive) return kIOReturnSuccess;
    bus = eng_rd(fRegs, MACH64_BUS_CNTL); gen = eng_rd(fRegs, RAGE_R_CRTC_GEN_CNTL);
    if (!(bus & (1u << 27)) || !(gen & (1u << 25))) { logEvent(RAGE_EV_ERROR, 0, 0xe0010000u, bus, gen, 0, 0); return kIOReturnNotReady; }
    if (eng_reset(fRegs, 0)) { logEvent(RAGE_EV_ERROR, 0, 0xe0020000u, 0, 0, 0, 0); return kIOReturnNotReady; }
    /* Z_SWITCH_EN, as ATI's Windows 98 3D library sets it.  The boot value leaves it clear, and Z-tested triangle batches can then
       lock up the whole machine (PIO) or time out the engine (DMA); seen on a Lombard PowerBook.  Here, so that boot, mode change
       and wake all get it. */
    eng_wr(fRegs, MACH64_HW_DEBUG, eng_rd(fRegs, MACH64_HW_DEBUG) | MACH64_HW_DEBUG_Z_SWITCH_EN);
    LOG("HW_DEBUG %08x\n", (unsigned)eng_rd(fRegs, MACH64_HW_DEBUG));
    {   /* aperture byte-order guard (byte-order-reconcile.md item 1): LOWER_APER_ENDIAN (MEM_CNTL bits 25:24) non-zero means the lower view is byte-swapped, so the byte-image paths would silently corrupt data: refuse them (loud in the log) */
        uint32_t mem = eng_rd(fRegs, RAGE_R_MEM_CNTL); fAperEndianBad = ((mem >> 24) & 3u) != 0;
        logEvent(RAGE_EV_MARK, 0, 0xe0040000u, mem, fAperEndianBad ? 1u : 0u, (mem >> 26) & 3u, (mem >> 24) & 3u);
        if (fAperEndianBad) LOG("MEM_CNTL 0x%x: LOWER_APER_ENDIAN is %u, the byte-image paths (texture upload / readback) are refused\n", mem, (mem >> 24) & 3u);
    }
    eng_init_context(fRegs, 8);
    eng_wq(fRegs, 0x0304, 0);                                  /* SETUP_CNTL: plain integer coordinates (design 11.11) */
    if (idleWait()) return kIOReturnNotReady;
    fEngineLive = true;
    logEvent(RAGE_EV_MARK, 0, 0xe0030000u, bus, gen, 0, 0);
    return kIOReturnSuccess;
}

IOReturn RageLTDevice::reserveDisplay(void)
{
    uint32_t bytes; int rc = 0;
    IOLockLock(fLock);
    if (fDispReserved) { IOLockUnlock(fLock); return kIOReturnSuccess; }
    IOLockUnlock(fLock);
    modeRegsRead();
    bytes = (fDisp.pitch_px * fDisp.h * fDisp.bpp + 0xfffu) & ~0xfffu;
    IOLockLock(fLock);
    if (!fDispReserved) {
      uint32_t attempt, nrev = 0;
      for (attempt = 0; attempt < 2u; attempt++) {
        rc = rage_vram_reserve(&fVram, fDisp.base, bytes) || rage_vram_reserve(&fVram, 0x770000u, RAGE_VRAM_USABLE_END - 0x770000u);
        if (rc) rage_vram_unreserve(&fVram, fDisp.base);
        else if (fDisp.base && rage_vram_reserve(&fVram, 0, fDisp.base)) { rage_vram_unreserve(&fVram, 0x770000u); rage_vram_unreserve(&fVram, fDisp.base); rc = -1; }
        if (!rc) break;
        if (attempt) break;
        /* The new scanout block overlaps client allocations made under the old layout (e.g. WindowServer's Quartz Extreme blocks placed above a small display, now inside a bigger one).
         * They are stale by definition: take them, as a mode change always has to (without this the reservation failed for good, fDispReserved stayed false, and every 2D and GL
         * request was refused: window moves silently did nothing, docs/re-notes/ga-2d-client-decode.md section 13).  Drain first: a queued batch may still read a block. */
        if (fEngineLive && chipLive()) (void)idleWait();
        {
            struct { uint32_t off, len; } span[3]; uint32_t ns = 0, s; int r;
            span[ns].off = fDisp.base; span[ns].len = bytes; ns++;
            span[ns].off = 0x770000u; span[ns].len = RAGE_VRAM_USABLE_END - 0x770000u; ns++;
            if (fDisp.base) { span[ns].off = 0; span[ns].len = fDisp.base; ns++; }
            for (s = 0; s < ns; s++) {
                struct rage_vram_victim vic;
                while ((r = rage_vram_revoke_one(&fVram, span[s].off, span[s].len, &vic)) > 0) {
                    struct rage_ctx *c = ctxFor(vic.owner, false); uint32_t t;
                    if (c) {
                        for (t = 0; t < 12u; t++) if ((c->tex_set & (1u << t)) && c->tex_off[t] >= vic.off && c->tex_off[t] - vic.off < vic.len) c->tex_set &= ~(1u << t);
                        c->epoch++;
                    }
                    logEvent(RAGE_EV_VRAM_FREE, vic.owner, vic.off, 3u, 0, 0, 0);    /* a = 3: revoked by a mode change */
                    nrev++; fDiagRevoked++;
                }
            }
        }
      }
      if (nrev) IOLog("RageLT: mode change: revoked %u client VRAM blocks that overlapped the new display layout (reserve %s)\n", (unsigned)nrev, rc ? "FAILED" : "ok");
      if (!rc) fDispReserved = true;     /* everything below the frame buffer is the framebuffer driver's (the hardware-cursor image at 0x40..0x440 under Apple's NDRV layout) */
    }
    IOLockUnlock(fLock);
    logEvent(RAGE_EV_MARK, 0, 0xe0040000u, fDisp.base, fDisp.pitch_px, (fDisp.w << 16) | (fDisp.h & 0xffffu), fDisp.bpp);
    return rc ? kIOReturnNoSpace : kIOReturnSuccess;
}

IOReturn RageLTDevice::setRenderTarget(uint32_t owner, uint32_t off, uint32_t pitch_px, uint32_t bpp, uint32_t w, uint32_t h)
{
    struct rage_ctx *c; IOReturn r = kIOReturnBadArgument;
    uint64_t len = (uint64_t)pitch_px * h * bpp;
    if (fModeGen & 1u) return kIOReturnNotReady;
    IOLockLock(fLock);
    if ((bpp == 2 || bpp == 4) && w && h && w <= pitch_px && !(pitch_px & 7u) && pitch_px <= 8184u && !(off & 7u) && h <= 8191u &&
        rage_vram_owns(&fVram, off, (uint32_t)len, owner) && len < 0x800000u && (c = ctxFor(owner, true)) != 0) {
        c->tgt_off = off; c->tgt_pitch = pitch_px; c->tgt_bpp = bpp; c->tgt_w = w; c->tgt_h = h; c->tgt_scan = 0; c->tgt_y0 = 0; c->tgt_y1 = h;
        c->tgt_555 = (bpp == 2 && fDisp.depth == 3) ? 1u : 0u;
        c->sc_l = 0; c->sc_r = w - 1; c->sc_t = 0; c->sc_b = h - 1;      /* default scissor = the whole target */
        c->z_set = 0;
        r = kIOReturnSuccess;
    }
    IOLockUnlock(fLock);
    logEvent(RAGE_EV_MARK, owner, 0xe0050000u, off, (pitch_px << 8) | bpp, (w << 16) | (h & 0xffffu), r == kIOReturnSuccess ? 0u : 1u);
    return r;
}

/* A band target: the context's target looks like a display-sized one (same pitch, same row numbers) but only rows [y0, y1) have memory behind them, at `off` (the real start).  The
 * engine is given the VIRTUAL base off - y0 rows, so row y lands at off + (y - y0) rows for the rows that exist.  Everything that could address another row is clamped to the band
 * below (scissor, Z clear, present, copy from scanout) or refused (swap, scaled present), so the virtual part of the address space is never touched. */
IOReturn RageLTDevice::setRenderTargetBand(uint32_t owner, uint32_t off, uint32_t pitch_px, uint32_t bpp, uint32_t w, uint32_t h, uint32_t y0, uint32_t y1)
{
    struct rage_ctx *c; IOReturn r = kIOReturnBadArgument;
    uint64_t len = (uint64_t)pitch_px * (y1 > y0 ? y1 - y0 : 0u) * bpp, skip = (uint64_t)pitch_px * y0 * bpp;
    if (fModeGen & 1u) return kIOReturnNotReady;
    IOLockLock(fLock);
    if ((bpp == 2 || bpp == 4) && w && h && w <= pitch_px && !(pitch_px & 7u) && pitch_px <= 8184u && !(off & 7u) && h <= 8191u && y0 < y1 && y1 <= h && (uint64_t)off >= skip &&
        rage_vram_owns(&fVram, off, (uint32_t)len, owner) && len < 0x800000u && (c = ctxFor(owner, true)) != 0) {
        c->tgt_off = off - (uint32_t)skip; c->tgt_pitch = pitch_px; c->tgt_bpp = bpp; c->tgt_w = w; c->tgt_h = h; c->tgt_scan = 0; c->tgt_y0 = y0; c->tgt_y1 = y1;
        c->tgt_555 = (bpp == 2 && fDisp.depth == 3) ? 1u : 0u;
        c->sc_l = 0; c->sc_r = w - 1; c->sc_t = y0; c->sc_b = y1 - 1;      /* default scissor = the whole band */
        c->z_set = 0;
        r = kIOReturnSuccess;
    }
    IOLockUnlock(fLock);
    logEvent(RAGE_EV_MARK, owner, 0xe0050002u, off, (pitch_px << 8) | bpp, (w << 16) | (h & 0xffffu), r == kIOReturnSuccess ? ((y0 << 16) | y1) : 1u);
    return r;
}

/* Front-buffer rendering: the target is the display block itself.  The block is reserved in the allocator for the display (reserveDisplay), so no client can own it; it is
 * therefore not checked with rage_vram_owns but taken from the live CRTC values (fDisp), exactly what the mode tracking maintains.  A client can already put any pixels on the
 * scanout with RAGE_GL_PRESENT, so this grants nothing new; the hardware clip (scissor, clamped to the target) keeps every primitive inside the display.  Mode changes clear
 * every context's target (modeWillChange), so a stale scanout target can never survive a re-layout. */
IOReturn RageLTDevice::setScanoutTarget(uint32_t owner)
{
    struct rage_ctx *c; IOReturn r = kIOReturnUnsupported;
    if (fModeGen & 1u) return kIOReturnNotReady;
    IOLockLock(fLock);
    if (!fDispReserved) r = kIOReturnNotReady;
    else if ((fDisp.depth == 3 || fDisp.depth == 4 || fDisp.depth == 6) && fDisp.w && fDisp.h && fDisp.pitch_px && !(fDisp.pitch_px & 7u) && fDisp.pitch_px <= 8184u && !(fDisp.base & 7u) &&
             (c = ctxFor(owner, true)) != 0) {
        c->tgt_off = fDisp.base; c->tgt_pitch = fDisp.pitch_px; c->tgt_bpp = fDisp.depth == 6 ? 4u : 2u; c->tgt_w = fDisp.w; c->tgt_h = fDisp.h; c->tgt_scan = 1; c->tgt_y0 = 0; c->tgt_y1 = fDisp.h;
        c->tgt_555 = fDisp.depth == 3 ? 1u : 0u;
        c->sc_l = 0; c->sc_r = c->tgt_w - 1; c->sc_t = 0; c->sc_b = c->tgt_h - 1;
        c->z_set = 0;
        r = kIOReturnSuccess;
    }
    IOLockUnlock(fLock);
    logEvent(RAGE_EV_MARK, owner, 0xe0050001u, fDisp.base, (fDisp.pitch_px << 8) | fDisp.bpp, (fDisp.w << 16) | (fDisp.h & 0xffffu), r == kIOReturnSuccess ? 0u : 1u);
    return r;
}

IOReturn RageLTDevice::setScissor(uint32_t owner, int32_t l, int32_t r, int32_t t, int32_t b)
{
    struct rage_ctx *c; IOReturn rc = kIOReturnNotReady;
    IOLockLock(fLock);
    c = ctxFor(owner, false);
    if (c && c->tgt_bpp) {                                    /* clamp to the target: the hardware clip then keeps every primitive inside it */
        if (l < 0) l = 0;
        if (t < (int32_t)c->tgt_y0) t = (int32_t)c->tgt_y0;                   /* a band target only has rows [y0, y1) */
        if (r > (int32_t)c->tgt_w - 1) r = (int32_t)c->tgt_w - 1;
        if (b > (int32_t)c->tgt_y1 - 1) b = (int32_t)c->tgt_y1 - 1;
        c->sc_l = (uint32_t)l; c->sc_r = (uint32_t)r; c->sc_t = (uint32_t)t; c->sc_b = (uint32_t)b;   /* l > r etc.: stored as-is, draws nothing (proven) */
        if (r < 0) c->sc_r = 0, c->sc_l = 1;                  /* entirely off the target on the negative side: make it an empty (inverted) box */
        if (b < 0) c->sc_b = 0, c->sc_t = 1;
        rc = kIOReturnSuccess;
    }
    IOLockUnlock(fLock);
    return rc;
}

IOReturn RageLTDevice::setZBuffer(uint32_t owner, uint32_t off, uint32_t pitch_px)
{
    struct rage_ctx *c; IOReturn rc = kIOReturnBadArgument;
    IOLockLock(fLock);
    c = ctxFor(owner, false);
    if (c && c->tgt_bpp && !(off & 7u) && !(pitch_px & 7u) && pitch_px >= c->tgt_w && pitch_px <= 8184u &&
        (uint64_t)off >= (uint64_t)pitch_px * c->tgt_y0 * 2u &&
        rage_vram_owns(&fVram, off, pitch_px * (c->tgt_y1 - c->tgt_y0) * 2u, owner)) {         /* 16-bit Z, same rows as the target (a band target: only its rows, `off` is their real start) */
        c->z_off = off - pitch_px * c->tgt_y0 * 2u; c->z_pitch = pitch_px; c->z_set = 1; rc = kIOReturnSuccess;
    }
    IOLockUnlock(fLock);
    return rc;
}

IOReturn RageLTDevice::setTexture(uint32_t owner, uint32_t index, uint32_t off, uint32_t fmt)
{
    struct rage_ctx *c; IOReturn rc = kIOReturnBadArgument;
    if (index > 11u || !(fmt == 0 || fmt == 3 || fmt == 4 || fmt == 2 || fmt == 6 || fmt == 7 || fmt == 8 || fmt == 9 || fmt == 11 || fmt == 12 || fmt == 15)) return rc;
    IOLockLock(fLock);
    c = ctxFor(owner, false);
    if (c) {
        if (off == 0xfffffffeu) {                                                      /* format only */
            if (fmt) { if (index == 11u) c->tex2_fmt = fmt; else c->tex_fmt = fmt; }
            rc = kIOReturnSuccess;
        }
        else if (off == 0xffffffffu) { c->tex_set &= ~(1u << index); rc = kIOReturnSuccess; }
        else if (!(off & 7u) && rage_vram_owns(&fVram, off, 8u, owner)) {            /* only the start is checked: the engine READS beyond it, never writes */
            c->tex_off[index] = off; c->tex_set |= 1u << index;
            if (fmt) { if (index == 11u) c->tex2_fmt = fmt; else c->tex_fmt = fmt; }
            rc = kIOReturnSuccess;
        }
    }
    IOLockUnlock(fLock);
    return rc;
}

IOReturn RageLTDevice::setTextures(uint32_t owner, const uint32_t *rec, uint32_t n, uint32_t tfmt, uint32_t tfmt2)
{
    struct rage_ctx *c; uint32_t k;
    if (!n && !tfmt && !tfmt2) return kIOReturnSuccess;
    IOLockLock(fLock);
    c = ctxFor(owner, false);
    if (c) {
        for (k = 0; k < n; k++) {                                                      /* as setTexture(owner, index, off, 0) */
            uint32_t index = rec[2 * k], off = rec[2 * k + 1];
            if (index == 12u) { if (off == 0xffffffffu) c->ci_seed = 0; else if (!(off & 7u) && rage_vram_owns(&fVram, off, 4096u, owner)) c->ci_seed = off; continue; }      /* the colour-index palette seed texture */
            if (index > 11u) continue;
            if (off == 0xfffffffeu) continue;
            if (off == 0xffffffffu) c->tex_set &= ~(1u << index);
            else if (!(off & 7u) && rage_vram_owns(&fVram, off, 8u, owner)) { c->tex_off[index] = off; c->tex_set |= 1u << index; }
        }
        if (tfmt && (tfmt == 3 || tfmt == 4 || tfmt == 2 || tfmt == 6 || tfmt == 7 || tfmt == 8 || tfmt == 9 || tfmt == 11 || tfmt == 12 || tfmt == 15)) c->tex_fmt = tfmt;     /* 6 (ARGB8888) is a format like any other: the stored value is sticky, so skipping it left the previous 16-bit texture's format in force for the next ARGB8888 texture */
        if (tfmt2 && (tfmt2 == 3 || tfmt2 == 4 || tfmt2 == 6 || tfmt2 == 8 || tfmt2 == 11 || tfmt2 == 12 || tfmt2 == 15)) c->tex2_fmt = tfmt2;
    }
    IOLockUnlock(fLock);
    return kIOReturnSuccess;
}

/* The kernel's own prologue: everything that decides WHERE the engine writes or reads. */
uint32_t RageLTDevice::prologuePairs(const struct rage_ctx *c, uint32_t *o)
{
    uint32_t n = 0, k, dpw = c->tgt_bpp == 2 ? (c->tgt_555 ? RAGE_PIXW_555 : RAGE_PIXW_565) : RAGE_PIXW_8888;
    if (c->tex_fmt) dpw = (dpw & ~0xf0000000u) | (c->tex_fmt << 28);
    if (c->tex2_fmt) dpw = (dpw & ~0xf0u) | (c->tex2_fmt << 4);
#define PR(r, v) do { o[n++] = (r); o[n++] = (v); } while (0)
    PR(RAGE_R_DST_CNTL, 3u);
    PR(MACH64_DP_PIX_WIDTH, dpw);
    PR(MACH64_DST_OFF_PITCH, ((c->tgt_pitch / 8u) << 22) | (c->tgt_off >> 3));
    PR(MACH64_SC_LEFT_RIGHT, (c->sc_r << 16) | c->sc_l);
    PR(MACH64_SC_TOP_BOTTOM, (c->sc_b << 16) | c->sc_t);
    if (c->z_set) PR(MACH64_Z_OFF_PITCH, ((c->z_pitch / 8u) << 22) | (c->z_off >> 3));
    for (k = 0; k < 11u; k++) if (c->tex_set & (1u << k)) PR(MACH64_TEX_0_OFF + 4u * k, c->tex_off[k]);
    if (c->tex_set & (1u << 11)) PR(MACH64_SECONDARY_TEX_OFF, c->tex_off[11]);
#undef PR
    return n / 2;
}

static void eng_prologue(volatile uint8_t *regs, const struct rage_ctx *c)
{
    uint32_t p[64], n = RageLTDevice::prologuePairs(c, p), i;
    for (i = 0; i < n; i++) eng_wq(regs, p[2 * i], p[2 * i + 1]);
}

/* Fills, Z clears and presents return once the engine has been programmed: every later engine use (the next submit's kick, a CPU read or upload, a mode change, FENCE) drains first, so the
 * CPU builds the next batches while the engine runs the operation.  -DRAGE_SYNC_OPS restores the wait for completion. */
#ifdef RAGE_SYNC_OPS
#define RAGE_OP_DONE(seq) waitFence(seq)
#else
#define RAGE_OP_DONE(seq) ((void)(seq), kIOReturnSuccess)
#endif

IOReturn RageLTDevice::fenceWait(uint32_t seq)
{
    IOReturn rc;
    IOLockLock(fLock);
    rc = waitFence(seq);
    IOLockUnlock(fLock);
    return rc;
}

IOReturn RageLTDevice::waitFence(uint32_t seq)
{
    if ((g_ch_dw || fGuiPending) && chipLive() && dmaWait()) return kIOReturnTimeout;   /* a held or running chain may carry work already counted as done */
    if ((int32_t)(fFenceCompleted - seq) >= 0) return kIOReturnSuccess;
    if (!chipLive()) return kIOReturnNotReady;
    if (fDmaPending && dmaWait()) return kIOReturnTimeout;
    if (idleWait()) {
        pf_err++;
        logEvent(RAGE_EV_ERROR, 0, 0xe0060000u, seq, eng_rd(fRegs, MACH64_FIFO_STAT), eng_rd(fRegs, MACH64_GUI_STAT), 0);
        eng_reset(fRegs, 1);
        fFenceCompleted = fFenceSubmitted;                     /* the stuck work is abandoned */
        return kIOReturnTimeout;
    }
    fFenceCompleted = fFenceSubmitted;
    return kIOReturnSuccess;
}

IOReturn RageLTDevice::submitBatch(uint32_t owner, const uint32_t *pairs, uint32_t npairs)
{ uint32_t st = 0; IOReturn rc = submitBatchEx(owner, pairs, npairs, 0, 0, 0, 0, RAGE_EPOCH_ANY, &st); return (rc == kIOReturnSuccess && st) ? kIOReturnBadArgument : rc; }

/* Validate + bind textures + submit in ONE lock hold (qe-vram-reclaim-design.md 3.3).  The check and the bind used to be two lock holds with the submit
 * a third, and their results were ignored: a texture block reclaimed in between drew with a stale or missing binding and nobody knew.  Now, if the owner's
 * epoch moved or any offset is no longer owned, NOTHING is bound or submitted and *status tells the caller (RAGE_SUBMIT_STALE | failed-index mask). */
#if RAGE_DEBUG_ENGTEST
static void ci_pal_log(volatile uint8_t *regs, const char *what)
{
    static uint32_t n = 0; uint32_t i, z = 0, sum = 0, v[8];
    if (n++ >= 12u) return;
    for (i = 0; i < 256u; i++) { uint32_t e; eng_wq(regs, 0x740, i); e = eng_rd(regs, 0x77c); if (!e) z++; sum += e * (i + 1u); if (i < 8u) v[i] = e; }
    IOLog("RageCI: pal %s: zero %u sum %08x e0..7 %08x %08x %08x %08x %08x %08x %08x %08x\n", what, z, sum, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
}

#else
#define ci_pal_log(r, w) ((void)0)
#endif
#if RAGE_DEBUG_ENGTEST
uint32_t g_rage_cmp_dbg[3] = { 0, 0, 0xffffffffu };      /* debug knob (RAGE_DEBUG_ENGTEST builds, RAGE_GL_CONFIG keys 31..33): texel-source colour compare for eng_texquad (experiment E1) */
#endif
uint32_t g_rage_pal_at = RAGE_PAL_NONE;
uint32_t g_rage_ci_dbg = 0;      /* debug knob (RAGE_GL_CONFIG key 30, RAGE_DEBUG_ENGTEST builds): bit3 no seed draw, bit10 log the palette RAM readback */

IOReturn RageLTDevice::submitBatchEx(uint32_t owner, const uint32_t *pairs, uint32_t npairs, const uint32_t *tex, uint32_t ntex, uint32_t tfmt, uint32_t tfmt2, uint32_t epoch, uint32_t *status)
{
    uint32_t i, seq, k, bad = 0, stale = 0; IOReturn rc; struct rage_ctx c; struct rage_texuse use;
    *status = 0; use.n = use.overflow = use.mask = 0;
    if (npairs) {
        uint32_t t_v = tbl32(), t_v2; int ok_ = rage_batch_scan(pairs, npairs, &use); t_v2 = tbl32(); pf_valid += (t_v2 - t_v) >> 2;
        if (!ok_) {                                               /* whole batch dropped */
            fRefused++;
            logEvent(RAGE_EV_BATCH_REFUSED, owner, npairs, pairs ? pairs[0] : 0, pairs ? pairs[1] : 0, fRefused, 0);
            return kIOReturnBadArgument;
        }
    }
    if (npairs && (!fEngineLive || (fModeGen & 1u))) return kIOReturnNotReady;
    IOLockLock(fLock);
    {   struct rage_ctx *p = ctxFor(owner, false);
        if (!p || (npairs && !p->tgt_bpp)) { fDiagNotReady++; IOLockUnlock(fLock); publishDiag(0, 0, 0); return kIOReturnNotReady; }
        if (epoch != RAGE_EPOCH_ANY && p->epoch != epoch) stale = 1;
        for (k = 0; k < ntex; k++) {                               /* an unbind (0xffffffff) and a format-only record (0xfffffffe) never fail */
            uint32_t index = tex[2 * k], off = tex[2 * k + 1];
            if (index > 12u || off == 0xfffffffeu || off == 0xffffffffu) continue;
            if ((off & 7u) || !rage_vram_owns(&fVram, off, index == 12u ? 4096u : 8u, owner)) bad |= 1u << index;
        }
        for (k = 0; k < use.n; k++) {                              /* texture offsets carried in the stream (RAGE_FBIT_TEXSTREAM): each must be a block of the caller's */
            uint32_t off = use.off[k];
            if ((off & 7u) || !rage_vram_owns(&fVram, off, 8u, owner)) bad |= 1u << use.idx[k];
        }
        if (use.overflow) for (k = 0; k < npairs; k++) {           /* more distinct offsets than the table holds: every write */
            uint32_t reg = pairs[2 * k], off = pairs[2 * k + 1];
            if (reg < MACH64_TEX_0_OFF || reg > MACH64_TEX_0_OFF + 40u) continue;
            if ((off & 7u) || !rage_vram_owns(&fVram, off, 8u, owner)) bad |= 1u << ((reg - MACH64_TEX_0_OFF) >> 2);
        }
        if (stale || bad) { *status = (stale ? RAGE_SUBMIT_STALE : 0u) | bad; fDiagStale++; IOLockUnlock(fLock); publishDiag(0, 0, 0); return kIOReturnSuccess; }
        ++fBindClock; { AbsoluteTime bt; clock_get_uptime(&bt); absolutetime_to_nanoseconds(bt, &fLastBindNs); }
        for (k = 0; k < ntex; k++) {                               /* same effect as setTextures, plus the age stamp the reclaim planner reads */
            uint32_t index = tex[2 * k], off = tex[2 * k + 1];
            if (index > 12u || off == 0xfffffffeu) continue;
            if (index == 12u) { p->ci_seed = off == 0xffffffffu ? 0u : off; if (off != 0xffffffffu) (void)rage_vram_touch(&fVram, off, owner, fBindClock); continue; }
            if (off == 0xffffffffu) p->tex_set &= ~(1u << index);
            else { p->tex_off[index] = off; p->tex_set |= 1u << index; (void)rage_vram_touch(&fVram, off, owner, fBindClock); }
        }
        if (tfmt && (tfmt == 3 || tfmt == 4 || tfmt == 2 || tfmt == 6 || tfmt == 7 || tfmt == 8 || tfmt == 9 || tfmt == 11 || tfmt == 12 || tfmt == 15)) p->tex_fmt = tfmt;
        if (tfmt2 && (tfmt2 == 3 || tfmt2 == 4 || tfmt2 == 6 || tfmt2 == 8 || tfmt2 == 11 || tfmt2 == 12 || tfmt2 == 15)) p->tex2_fmt = tfmt2;
        if (!npairs) { IOLockUnlock(fLock); return kIOReturnSuccess; }
        c = *p;                                                    /* the prologue of THIS batch; the stream then moves the offsets on, and a later chunk or batch starts from where it ends */
        for (k = 0; k < use.n; k++) (void)rage_vram_touch(&fVram, use.off[k], owner, fBindClock);
        for (k = 0; k < 11u; k++) if (use.mask & (1u << k)) { p->tex_off[k] = use.last[k]; p->tex_set |= 1u << k; }   /* the context ends where the stream does */
        if (use.overflow) for (k = 0; k < npairs; k++) {
            uint32_t reg = pairs[2 * k], index, off = pairs[2 * k + 1];
            if (reg < MACH64_TEX_0_OFF || reg > MACH64_TEX_0_OFF + 40u) continue;
            index = (reg - MACH64_TEX_0_OFF) >> 2;
            p->tex_off[index] = off; p->tex_set |= 1u << index; (void)rage_vram_touch(&fVram, off, owner, fBindClock);
        }
    }
    logEvent(RAGE_EV_BATCH, owner, npairs, pairs[0], pairs[1], 0, 0);
    const bool ci = (tfmt ? tfmt : c.tex_fmt) == 2u && c.ci_seed;      /* a batch without a state block draws with the format the context already holds */
    if ((tfmt ? tfmt : c.tex_fmt) != 2u) rage_pal_invalidate();        /* a batch that can draw with another texel format overwrites the texture cache */
    const bool seed = ci && (g_rage_pal_at != c.ci_seed || ovlActive());   /* the overlay scaler keeps disturbing the cache while it is on */
    if (seed && dmaActive() && npairs + 8u <= 8192u + 8u
#if RAGE_DEBUG_ENGTEST
        && !(g_rage_ci_dbg & 0x20000u)                   /* debug knob (key 30): bit 17 forces the programmed-I/O path (A/B) */
#endif
        ) {                                              /* colour index by bus master: the palette seed draw and the batch that samples it are ONE stream (the seed draw's register writes first, then the kernel's state, then the batch) */
        static uint32_t *seedbuf; uint32_t *sb, ns, np2, k, dpw = c.tgt_bpp == 2 ? (c.tgt_555 ? RAGE_PIXW_555 : RAGE_PIXW_565) : RAGE_PIXW_8888;
        if (!seedbuf) seedbuf = (uint32_t *)IOMalloc((8192u + 160u) * 8u);
        if (seedbuf) {
            sb = seedbuf; g_eng_sink = sb; g_eng_sink_n = 0; g_eng_texquad_wmask = 0u;
            (void)eng_texquad(fRegs, dpw, c.tgt_off, c.tgt_pitch, 6u, c.ci_seed, 5u, 0, 0, 128, 128, 0, 0, 32 * 256, 32 * 256, (127u << 16), (127u << 16), RAGE_SCALE3D_TEX_NEAREST, 0u);
            g_eng_texquad_wmask = 0xffffffffu; g_eng_sink = 0; ns = g_eng_sink_n;
            np2 = prologuePairs(&c, sb + 2u * ns);
            ns += np2;
            for (k = 0; k < npairs; k++) { sb[2u * (ns + k)] = pairs[2u * k]; sb[2u * (ns + k) + 1u] = (pairs[2u * k] == MACH64_Z_CNTL && !c.z_set) ? 0u : pairs[2u * k + 1u]; }
            g_ch_allow = 1; rc = dmaSubmit(0, sb, ns + npairs); g_ch_allow = 0;
            if (rc == kIOReturnSuccess) { g_rage_pal_at = c.ci_seed; ++fFenceSubmitted; IOLockUnlock(fLock); return rc; }
            rage_pal_invalidate(); IOLockUnlock(fLock); return rc;
        }
    }
    if (!seed && dmaActive() && npairs + 8u <= 8192u + 8u) {       /* everything that needs no palette load, including colour-index batches whose palette is still in the cache */
        g_ch_allow = 1; rc = dmaSubmit(&c, pairs, npairs); g_ch_allow = 0;
        if (rc == kIOReturnSuccess) { ++fFenceSubmitted; IOLockUnlock(fLock); return rc; }   /* returns without waiting: the next engine operation drains */
        IOLockUnlock(fLock); return rc;
    }
    if (idleWait()) { IOLockUnlock(fLock); return kIOReturnTimeout; }
    if (seed) {                                       /* load the palette: the seed draw, immediately before the batch, under the same lock */
        uint32_t dpw = c.tgt_bpp == 2 ? (c.tgt_555 ? RAGE_PIXW_555 : RAGE_PIXW_565) : RAGE_PIXW_8888;
#if RAGE_DEBUG_ENGTEST
        if (g_rage_ci_dbg & 8u) goto no_seed;                          /* debug knob (RAGE_GL_CONFIG key 30): bit3 skip the seed draw, bit10 log the texture-cache RAM readback (TEX_PALETTE_INDEX/TEX_PALETTE) around it */
#endif
        g_eng_texquad_wmask = 0u;
        rc = eng_texquad(fRegs, dpw, c.tgt_off, c.tgt_pitch, 6u, c.ci_seed, 5u, 0, 0, 128, 128, 0, 0, 32 * 256, 32 * 256, (127u << 16), (127u << 16), RAGE_SCALE3D_TEX_NEAREST, 0u) ? kIOReturnTimeout : kIOReturnSuccess;
        g_eng_texquad_wmask = 0xffffffffu;
#if RAGE_DEBUG_ENGTEST
        if ((g_rage_ci_dbg & 1024u) && !eng_wait_idle(fRegs)) ci_pal_log(fRegs, "after seed");
#endif
        if (rc || eng_wait_idle(fRegs)) { (void)eng_reset(fRegs, 1); IOLockUnlock(fLock); return kIOReturnTimeout; }
        g_rage_pal_at = c.ci_seed;
    }
#if RAGE_DEBUG_ENGTEST
no_seed:
#endif
    eng_prologue(fRegs, &c);
    for (i = 0; i < npairs; i++) {
        uint32_t reg = pairs[2 * i], val = pairs[2 * i + 1];
        if (reg == MACH64_Z_CNTL && !c.z_set) val = 0;         /* no Z buffer of its own: depth test off, so Z_OFF_PITCH is never used */
        eng_wq(fRegs, reg, val);
    }
    seq = ++fFenceSubmitted;
    rc = waitFence(seq);
#if RAGE_DEBUG_ENGTEST
    if (ci && (g_rage_ci_dbg & 1024u)) ci_pal_log(fRegs, "after batch");
#endif
   
    IOLockUnlock(fLock);
    return rc;
}

/* A packet-stream submit (RAGE_SUBMIT_PACKETS): the stream is checked and written to the chip's buffer in one pass, unchanged.  Colour-index batches (palette seeding) and a
 * machine without bus mastering take the pair path instead. */
IOReturn RageLTDevice::submitPackets(uint32_t owner, const uint32_t *words, uint32_t ndw, const uint32_t *tex, uint32_t ntex, uint32_t tfmt, uint32_t tfmt2, uint32_t epoch, uint32_t *status)
{
    uint32_t k, bad = 0, stale = 0, used = 0, *w, t_a; IOReturn rc; struct rage_ctx n; struct rage_texuse use; bool pairsPath = false;
    *status = 0;
    if (!ndw || ndw > RAGE_PACKET_MAX_DW) return kIOReturnBadArgument;
    if (!fEngineLive || (fModeGen & 1u)) return kIOReturnNotReady;
    IOLockLock(fLock);
    {   struct rage_ctx *p = ctxFor(owner, false);
        if (!p || !p->tgt_bpp) { fDiagNotReady++; IOLockUnlock(fLock); publishDiag(0, 0, 0); return kIOReturnNotReady; }
        if (epoch != RAGE_EPOCH_ANY && p->epoch != epoch) stale = 1;
        n = *p;                                                    /* the context as it will be; committed only when the whole stream is accepted */
        for (k = 0; k < ntex; k++) {
            uint32_t index = tex[2 * k], off = tex[2 * k + 1];
            if (index > 12u || off == 0xfffffffeu) continue;
            if (off != 0xffffffffu && ((off & 7u) || !rage_vram_owns(&fVram, off, index == 12u ? 4096u : 8u, owner))) bad |= 1u << index;
            if (index == 12u) n.ci_seed = off == 0xffffffffu ? 0u : off;
            else if (off == 0xffffffffu) n.tex_set &= ~(1u << index);
            else { n.tex_off[index] = off; n.tex_set |= 1u << index; }
        }
        if (tfmt && (tfmt == 3 || tfmt == 4 || tfmt == 2 || tfmt == 6 || tfmt == 7 || tfmt == 8 || tfmt == 9 || tfmt == 11 || tfmt == 12 || tfmt == 15)) n.tex_fmt = tfmt;
        if (tfmt2 && (tfmt2 == 3 || tfmt2 == 4 || tfmt2 == 6 || tfmt2 == 8 || tfmt2 == 11 || tfmt2 == 12 || tfmt2 == 15)) n.tex2_fmt = tfmt2;
        if (!dmaActive() || (n.tex_fmt == 2u && n.ci_seed)) pairsPath = true;
        else {
            t_a = tbl32();
            g_ch_allow = 1;
            if (!(w = dmaBegin(&n, ndw, &used))) { g_ch_allow = 0; IOLockUnlock(fLock); return kIOReturnTimeout; }
            if (!rage_packets_build_at(words, ndw, w, used, 1, n.z_set, &use)) {     /* nothing committed: the held chain does not advance */
                g_ch_allow = 0;
                fRefused++; logEvent(RAGE_EV_BATCH_REFUSED, owner, ndw, words[0], words[1], fRefused, 0); IOLockUnlock(fLock); return kIOReturnBadArgument;
            }
            if (use.overflow) { pairsPath = true; g_ch_allow = 0; }
            else {
                for (k = 0; k < use.n; k++) if ((use.off[k] & 7u) || !rage_vram_owns(&fVram, use.off[k], 8u, owner)) bad |= 1u << use.idx[k];
                if (stale || bad) { g_ch_allow = 0; *status = (stale ? RAGE_SUBMIT_STALE : 0u) | bad; fDiagStale++; IOLockUnlock(fLock); publishDiag(0, 0, 0); return kIOReturnSuccess; }
                ++fBindClock; { AbsoluteTime bt; clock_get_uptime(&bt); absolutetime_to_nanoseconds(bt, &fLastBindNs); }
                for (k = 0; k < ntex; k++) if (tex[2 * k] <= 12u && tex[2 * k + 1] != 0xffffffffu && tex[2 * k + 1] != 0xfffffffeu) (void)rage_vram_touch(&fVram, tex[2 * k + 1], owner, fBindClock);
                for (k = 0; k < use.n; k++) (void)rage_vram_touch(&fVram, use.off[k], owner, fBindClock);
                for (k = 0; k < 11u; k++) if (use.mask & (1u << k)) { n.tex_off[k] = use.last[k]; n.tex_set |= 1u << k; }
                *p = n;
                rage_pal_invalidate();
                rc = dmaFinish(used + ndw, t_a, ndw / 2u);
                g_ch_allow = 0;
                if (rc == kIOReturnSuccess) ++fFenceSubmitted;
                IOLockUnlock(fLock);
                return rc;
            }
        }
    }
    IOLockUnlock(fLock);
    if (pairsPath) {
        uint32_t *pairs = (uint32_t *)IOMalloc(ndw * 8u), np;
        if (!pairs) return kIOReturnNoMemory;
        np = rage_packets_to_pairs(words, ndw, pairs, ndw);
        rc = (np && np <= RAGE_BATCH_MAX_PAIRS) ? submitBatchEx(owner, pairs, np, tex, ntex, tfmt, tfmt2, epoch, status) : kIOReturnBadArgument;
        IOFree(pairs, ndw * 8u);
        return rc;
    }
    return kIOReturnError;
}

/* Z clear: the Z buffer is 16 bits per pixel with the target's size and pitch, so it is an RGB565-width solid fill of the bound Z block. */
IOReturn RageLTDevice::clearZ(uint32_t owner, uint32_t value)
{
    struct rage_ctx c; IOReturn rc; uint32_t seq;
    if (!fEngineLive || (fModeGen & 1u)) return kIOReturnNotReady;
    IOLockLock(fLock);
    { struct rage_ctx *p = ctxFor(owner, false); if (!p || !p->z_set || !p->tgt_bpp) { IOLockUnlock(fLock); return kIOReturnNotReady; } c = *p; }
    if (idleWait()) { IOLockUnlock(fLock); return kIOReturnTimeout; }
    rc = (IOReturn)eng_fill16(fRegs, c.z_off, c.z_pitch, 0, c.tgt_y0, c.tgt_w, c.tgt_y1 - c.tgt_y0, value & 0xffffu,
                              ((c.tgt_w - 1u) << 16), ((c.tgt_y1 - 1u) << 16) | c.tgt_y0, 3u);
    if (rc) { IOLockUnlock(fLock); return kIOReturnTimeout; }
    seq = ++fFenceSubmitted;
    rc = RAGE_OP_DONE(seq);
    IOLockUnlock(fLock);
    return rc;
}

/* A rectangle of the Z buffer (glClear under GL_SCISSOR_TEST): the same engine fill as clearZ over [x, x + w) x [y, y + h), clipped to the target. Nothing to do (success) when the clip is empty. */
IOReturn RageLTDevice::clearZRect(uint32_t owner, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t value)
{
    struct rage_ctx c; IOReturn rc; uint32_t seq; int32_t x1, y1;
    if (!fEngineLive || (fModeGen & 1u)) return kIOReturnNotReady;
    IOLockLock(fLock);
    { struct rage_ctx *p = ctxFor(owner, false); if (!p || !p->z_set || !p->tgt_bpp) { IOLockUnlock(fLock); return kIOReturnNotReady; } c = *p; }
    if (w <= 0 || h <= 0) { IOLockUnlock(fLock); return kIOReturnSuccess; }
    x1 = x + w; y1 = y + h;
    if (x < 0) x = 0;
    if (y < (int32_t)c.tgt_y0) y = (int32_t)c.tgt_y0;
    if (x1 > (int32_t)c.tgt_w) x1 = (int32_t)c.tgt_w;
    if (y1 > (int32_t)c.tgt_y1) y1 = (int32_t)c.tgt_y1;
    if (x1 <= x || y1 <= y) { IOLockUnlock(fLock); return kIOReturnSuccess; }
    if (idleWait()) { IOLockUnlock(fLock); return kIOReturnTimeout; }
    rc = (IOReturn)eng_fill16(fRegs, c.z_off, c.z_pitch, (uint32_t)x, (uint32_t)y, (uint32_t)(x1 - x), (uint32_t)(y1 - y), value & 0xffffu,
                              ((c.tgt_w - 1u) << 16), ((c.tgt_y1 - 1u) << 16) | c.tgt_y0, 3u);
    if (rc) { IOLockUnlock(fLock); return kIOReturnTimeout; }
    seq = ++fFenceSubmitted;
    rc = RAGE_OP_DONE(seq);
    IOLockUnlock(fLock);
    return rc;
}

/* colour: RGB565 for a 16 bpp target, ARGB8888 (0xAARRGGBB) for a 32 bpp target */
IOReturn RageLTDevice::fillRect(uint32_t owner, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color565)
{
    struct rage_ctx c; IOReturn rc; uint32_t seq; int32_t x1, y1;
    if (!fEngineLive || (fModeGen & 1u)) return kIOReturnNotReady;
    IOLockLock(fLock);
    { struct rage_ctx *p = ctxFor(owner, false); if (!p || (p->tgt_bpp != 2 && p->tgt_bpp != 4)) { IOLockUnlock(fLock); return kIOReturnNotReady; } c = *p; }
    if (w <= 0 || h <= 0) { IOLockUnlock(fLock); return kIOReturnSuccess; }
    x1 = x + w; y1 = y + h;                                    /* clip to the scissor (already inside the target) in the kernel too */
    if (x < (int32_t)c.sc_l) x = (int32_t)c.sc_l;
    if (y < (int32_t)c.sc_t) y = (int32_t)c.sc_t;
    if (x1 > (int32_t)c.sc_r + 1) x1 = (int32_t)c.sc_r + 1;
    if (y1 > (int32_t)c.sc_b + 1) y1 = (int32_t)c.sc_b + 1;
    if (x1 <= x || y1 <= y) { IOLockUnlock(fLock); return kIOReturnSuccess; }
    if (c.tgt_bpp == 2 && c.tgt_555) color565 = ((color565 >> 1) & 0x7fe0u) | (color565 & 0x1fu);     /* RGB565 -> 1555: drop the green LSB, red/green move down one bit (the fill writes the raw 16 bits) */
    if (idleWait()) { IOLockUnlock(fLock); return kIOReturnTimeout; }
    rc = (IOReturn)eng_fill(fRegs, c.tgt_bpp == 4 ? RAGE_PIXW_8888 : c.tgt_555 ? RAGE_PIXW_555 : RAGE_PIXW_565, c.tgt_off, c.tgt_pitch, (uint32_t)x, (uint32_t)y, (uint32_t)(x1 - x), (uint32_t)(y1 - y),
                            c.tgt_bpp == 4 ? color565 : (color565 & 0xffffu), (c.sc_r << 16) | c.sc_l, (c.sc_b << 16) | c.sc_t, 3u);
    if (rc) { IOLockUnlock(fLock); return kIOReturnTimeout; }
    seq = ++fFenceSubmitted;
    rc = RAGE_OP_DONE(seq);
    IOLockUnlock(fLock);
    return rc;
}
