/* kext/RageLTSprite.cpp - sprite-list experiment (RAGE_GL_SPRITES): 32-byte sprite records -> the chip's bus-master command stream in one pass.
 * A record carries only vertex values and 1/area, none of which can address memory; the scissor and target come from the kernel's prologue.  Register
 * setups are checked like any batch (rage_batch_ok + ownership of texture offsets).  A palette change is a seed draw INSIDE the stream; the chip needs no wait
 * around it (tools/ragegl/sprite_bench).  No floating point. */
#include "RageLTDevice.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <ppc/proc_reg.h>
#include "rage_guard.h"
#include "rage_abi.h"
#include "RageLTEngine.h"
#include "RageLTChain.h"

#define SPR_STREAM_BYTES 0x11000u        /* fits both the small (0x12000) and big command buffers */
#define SPR_SEED_PAIRS   80u

static void spr_flush(volatile uint8_t *p, uint32_t len)
{
    uint32_t a = (uint32_t)p & ~31u, e = (uint32_t)p + len;
    for (; a < e; a += 32) __asm__ volatile("dcbf 0,%0" :: "r"(a) : "memory");
    __asm__ volatile("sync; eieio" ::: "memory");
}

/* The stream in command buffer b (ndw dwords, terminator included): wait for the previous one, then start the engine.  As the tail of dmaSubmit. */
IOReturn RageLTDevice::spriteKick(uint32_t b, uint32_t ndw)
{
    uint32_t bytes = 4u * ndw, off, nd = 0, cmdBus = b ? fDmaCmdBus2 : fDmaCmdBus, ringBus = fDmaRingBus + b * 0x4000u; IOReturn rc;
    volatile uint8_t *tab = fDmaRingKva + b * 0x4000u, *w = b ? fDmaCmdKva2 : fDmaCmdKva;
    for (off = 0; off < bytes; off += 4092u, nd++) {
        uint32_t len = bytes - off > 4092u ? 4092u : bytes - off;
        volatile uint8_t *d = tab + 16u * nd;
        OSWriteLittleInt32((void *)d, 0, MACH64_APERTURE_OFFSET + MACH64_BM_ADDR);
        OSWriteLittleInt32((void *)d, 4, cmdBus + off);
        OSWriteLittleInt32((void *)d, 8, len | MACH64_DMA_HOLD_OFFSET | ((off + len >= bytes) ? MACH64_DMA_EOL : 0));
        OSWriteLittleInt32((void *)d, 12, 0);
    }
    spr_flush(w, bytes);
    spr_flush(tab, 16u * nd);
    rc = dmaWait(); if (rc) return rc;
    if (eng_wait_idle(fRegs)) return kIOReturnTimeout;
    fDmaNDesc = nd; fDmaEnd = ringBus + 16u * nd;
    fDmaSaveBus = eng_rd(fRegs, MACH64_BUS_CNTL);
    eng_wr(fRegs, MACH64_BUS_CNTL, (fDmaSaveBus & ~MACH64_BUS_MASTER_DIS) | MACH64_BUS_EXT_REG_EN);
    eng_wq(fRegs, MACH64_BM_GUI_TABLE_CMD, ringBus | MACH64_CIRCULAR_BUF_SIZE_16KB);
    eng_wq(fRegs, MACH64_SRC_CNTL, MACH64_SRC_BM_ENABLE | MACH64_SRC_BM_SYNC | MACH64_SRC_BM_OP_SYSTEM_TO_REG);
    fDmaPending = true; fGuiPending = true;
    eng_wq(fRegs, MACH64_DST_HEIGHT_WIDTH, 0);
    if (fDmaCmd2) fDmaCur ^= 1u;
    return kIOReturnSuccess;
}

#define SW(v)      do { OSWriteLittleInt32((void *)w, 4u * n, (v)); n++; } while (0)
#define SPUT(r, v) do { SW(MACH64_ADRINDEX(r)); SW(v); } while (0)
/* one vertex: the 7-register burst {S,T,W,SPEC,Z,ARGB,X_Y}; X_Y last latches the slot */
#define SVTX(slot, s, t, xy) do { SW(MACH64_ADRINDEX(0x0240u + (slot) * 0x20u) | (6u << 16)); SW(s); SW(t); SW(0x3f800000u); SW(0u); SW(0u); SW(0xffffffffu); SW(xy); } while (0)

IOReturn RageLTDevice::spriteSubmit(uint32_t owner, const uint8_t *blob, uint32_t len)
{
    const RageSpriteHdr *h = (const RageSpriteHdr *)blob; const RageSpriteState *st; const RageSprite *sp;
    uint32_t cap = 0, limit = 0;
    uint32_t i, k, n = 0, cur = 0xffffffffu, b = 0, dpw, *seed; struct rage_ctx c; IOReturn rc = kIOReturnSuccess; volatile uint32_t *w = 0;
    if (h->nstate == 0 || h->nstate > RAGE_SPRITE_MAX_STATES || h->nsprite > RAGE_SPRITE_MAX_BYTES / sizeof(RageSprite)
        || len != sizeof *h + h->nstate * sizeof(RageSpriteState) + h->nsprite * sizeof(RageSprite)) return kIOReturnBadArgument;
    st = (const RageSpriteState *)(blob + sizeof *h); sp = (const RageSprite *)(st + h->nstate);
    for (i = 0; i < h->nstate; i++) if (st[i].npairs > RAGE_SPRITE_PAIRS || !rage_batch_ok(st[i].pairs, st[i].npairs)) return kIOReturnBadArgument;
    for (i = 0; i < h->nsprite; i++) if (sp[i].state >= h->nstate) return kIOReturnBadArgument;
    if (!fEngineLive || (fModeGen & 1u) || !dmaActive()) return kIOReturnNotReady;
    seed = (uint32_t *)IOMalloc(SPR_SEED_PAIRS * 8u);
    if (!seed) return kIOReturnNoMemory;
    IOLockLock(fLock);
    { struct rage_ctx *p = ctxFor(owner, false); if (!p || !p->tgt_bpp) { rc = kIOReturnNotReady; goto out; } c = *p; }
    for (i = 0; i < h->nstate; i++) {
        if (!rage_vram_owns(&fVram, st[i].seed_off, 4096u, owner)) { rc = kIOReturnBadArgument; goto out; }
        for (k = 0; k < st[i].npairs; k++) { uint32_t reg = st[i].pairs[2u * k];
            if (reg >= MACH64_TEX_0_OFF && reg <= MACH64_TEX_0_OFF + 40u && !rage_vram_owns(&fVram, st[i].pairs[2u * k + 1u], 8u, owner)) { rc = kIOReturnBadArgument; goto out; } }
    }
    c.tex_fmt = 2u; c.tex2_fmt = 0; c.tex_set = 0;      /* every sprite texture is colour index; offsets come from the states */
    dpw = c.tgt_bpp == 2 ? (c.tgt_555 ? RAGE_PIXW_555 : RAGE_PIXW_565) : RAGE_PIXW_8888;
    cap = chCap(); limit = cap ? cap : SPR_STREAM_BYTES;
    if (!cap) { rc = chKick(); if (rc) goto out; }
    for (i = 0; i < h->nsprite; i++) {
        const RageSprite *s = &sp[i]; uint32_t xy10, xy01;
        /* room for a full state change + this sprite + the terminator; a new stream starts with its state again */
        if (w && 4u * (n + 2u * (SPR_SEED_PAIRS + 32u + RAGE_SPRITE_PAIRS) + 64u) > limit) {
            if (cap) { g_ch_dw = n; rc = chKick(); if (rc) goto out; }
            else { SPUT(MACH64_SRC_CNTL, 0); rc = spriteKick(b, n); if (rc) goto out; }
            w = 0;
        }
        if (!w) {
            if (cap && 4u * (g_ch_dw + 2u * (SPR_SEED_PAIRS + 32u + RAGE_SPRITE_PAIRS) + 2048u) > cap) { rc = chKick(); if (rc) goto out; }
            b = fDmaCmd2 ? fDmaCur : 0u;
            if (!fDmaCmd2) { rc = dmaWait(); if (rc) goto out; }
            w = (volatile uint32_t *)(b ? fDmaCmdKva2 : fDmaCmdKva); n = cap ? g_ch_dw : 0; cur = 0xffffffffu;
        }
        if (s->state != cur) {
            const RageSpriteState *ss = &st[s->state]; uint32_t pp[64], np, restore = cur == 0xffffffffu;
            if (ss->seed_off != g_rage_pal_at) {                 /* load the palette: the kernel's own seed draw, recorded instead of written */
                g_eng_sink = seed; g_eng_sink_n = 0; g_eng_texquad_wmask = 0u;
                (void)eng_texquad(fRegs, dpw, c.tgt_off, c.tgt_pitch, 6u, ss->seed_off, 5u, 0, 0, 128, 128, 0, 0, 32 * 256, 32 * 256, (127u << 16), (127u << 16), RAGE_SCALE3D_TEX_NEAREST, 0u);
                g_eng_texquad_wmask = 0xffffffffu; g_eng_sink = 0;
                for (k = 0; k < g_eng_sink_n && k < SPR_SEED_PAIRS; ) {      /* consecutive registers leave as one packet (the vertex colour latches only that way) */
                    uint32_t reg = seed[2u * k], run = 1, j;
                    while (k + run < g_eng_sink_n && run < 32u && seed[2u * (k + run)] == reg + 4u * run && reg < 0x400u && reg + 4u * run < 0x400u) run++;
                    SW(MACH64_ADRINDEX(reg) | ((run - 1u) << 16));
                    for (j = 0; j < run; j++) SW(seed[2u * (k + j) + 1u]);
                    k += run;
                }
                g_rage_pal_at = ss->seed_off; restore = 1;
            }
            if (restore) { np = prologuePairs(&c, pp); for (k = 0; k < np; k++) SPUT(pp[2u * k], pp[2u * k + 1u]); }
            for (k = 0; k < ss->npairs; k++) SPUT(ss->pairs[2u * k], (ss->pairs[2u * k] == MACH64_Z_CNTL) ? 0u : ss->pairs[2u * k + 1u]);
            cur = s->state;
        }
        /* the diagonal and vertex order of the driver's own quad path: (TL, TR, BR), (TL, BR, BL) */
        xy10 = (s->xy1 & 0xffff0000u) | (s->xy0 & 0xffffu); xy01 = (s->xy0 & 0xffff0000u) | (s->xy1 & 0xffffu);
        SVTX(0u, s->s0, s->t0, s->xy0); SVTX(1u, s->s1, s->t0, xy10); SVTX(2u, s->s1, s->t1, s->xy1);
        SPUT(MACH64_ONE_OVER_AREA_UC, s->ooa);
        if (h->flags & RAGE_SPRITE_SHARED) { SVTX(1u, s->s0, s->t1, xy01); SPUT(MACH64_ONE_OVER_AREA_UC, s->ooa ^ 0x80000000u); }   /* slot order TL, BL, BR: the opposite winding */
        else { SVTX(0u, s->s0, s->t0, s->xy0); SVTX(1u, s->s1, s->t1, s->xy1); SVTX(2u, s->s0, s->t1, xy01); SPUT(MACH64_ONE_OVER_AREA_UC, s->ooa); }
    }
    if (w) { if (cap) { g_ch_dw = n; } else { SPUT(MACH64_SRC_CNTL, 0); rc = spriteKick(b, n); } }
    if (rc == kIOReturnSuccess) ++fFenceSubmitted;
out:
    if (rc) rage_pal_invalidate();
    IOLockUnlock(fLock);
    IOFree(seed, SPR_SEED_PAIRS * 8u);
    return rc;
}
