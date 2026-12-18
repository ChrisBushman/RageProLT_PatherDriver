/* kext/RageLTDma.cpp - RAGE_FEAT_DMA: bus-master submission of validated batches (design 3.5).  The kernel owns the command buffer and the ring;
 * clients never see a bus address.  The stream is built here from the already-validated pairs plus the kernel prologue, as GUI register-write
 * packets (ADRINDEX header + value), chained over 4092-byte descriptors (the byte count is 12 bits wide, HW-proven), terminated by SRC_CNTL=0.
 * Completion = BM_GUI_TABLE reached the table end AND the engine idle for several reads (the kick can read idle for ~1 us).  Submit returns without
 * waiting; the next engine operation (any path) first drains via idleWait().  Two buffers (the established single-thread engine of the SonicR plugin, gld_engine.c):
 * submit N+1 BUILDS its stream in the free buffer while the engine still draws N, and only then waits for N and kicks; no thread, no interrupt.
 * Anything that fails to allocate or time out falls back to PIO / resets the engine.  No floating point. */
#include "RageLTDevice.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#if RAGE_DIAG
#include <IOKit/pci/IOPCIBridge.h>
#include <stdarg.h>
#include <sys/systm.h>
#endif
#include <ppc/proc_reg.h>
#include "rage_guard.h"
#include "RageLTEngine.h"
#include "RageLTPhase.h"

#define LOG(...) IOLog("RageLT: " __VA_ARGS__)

#define PEND_PAIRS_SMALL    8000u
#define DMA_CMD_BYTES_SMALL 0x12000u     /* 8192 pairs * 8 + prologue + terminator, rounded */
#define PEND_PAIRS_BIG      40000u       /* one whole P/B picture's MC + blit stream (about 3000-4000 blocks x 7 pairs + blits), so a picture is ONE ring stream and the CPU never waits between its parts */
#define DMA_CMD_BYTES_BIG   0x50000u     /* 40000 pairs * 8 + prologue + terminator, rounded up to pages (each of the two buffers) */
static uint32_t dmaCmdBytes = DMA_CMD_BYTES_SMALL, pendCap = PEND_PAIRS_SMALL, pendAlloc = 0;    /* the size actually obtained: big streams when two contiguous 320 KB blocks exist, else the old small ones */
#define DMA_RING_BYTES  0xc000u          /* two 16 KB-aligned tables picked inside (physical alignment of the request is not honoured, measured earlier: up to 16 KB lost to alignment) */
#define DMA_TABLE_STRIDE 0x4000u         /* table b = ring base + b * stride */
#define DMA_CHUNK       4092u
#if RAGE_DIAG
/* The kernel message buffer is only a few KB and syslogd needs a moment to drain it: a burst of diagnostic lines (the first-timeout report is ~70) loses its beginning.  Pace every line. */
#define DGLOG(...) dgLog(__VA_ARGS__)
#ifndef RAGE_DG_FORCE_LADDER
#define RAGE_DG_FORCE_LADDER 0           /* test builds only: pretend steps 0-4 failed so the whole recovery ladder runs on a machine that recovers by itself */
#endif
#define DG_TWO (fDmaCmd2 && !fDgSingle)          /* build 3: single-buffer knob */
#else
#define DG_TWO (fDmaCmd2 != 0)
#endif

#if RAGE_FEAT_DMA
/* two command buffers of `bytes` each, prepared, physically contiguous and below 2 GB (all or nothing: on any failure both are released and 0 is returned) */
static bool cmdPair(IOOptionBits o, uint32_t bytes, IOBufferMemoryDescriptor **pa, IOBufferMemoryDescriptor **pb)
{
    IOBufferMemoryDescriptor *a = IOBufferMemoryDescriptor::withOptions(o, bytes, PAGE_SIZE), *b = IOBufferMemoryDescriptor::withOptions(o, bytes, PAGE_SIZE);
    IOByteCount sa = 0, sb = 0; IOPhysicalAddress qa = 0, qb = 0; bool pa_ = false, pb_ = false;
    if (a && b) {
        pa_ = a->prepare(kIODirectionOutIn) == kIOReturnSuccess; pb_ = pa_ && b->prepare(kIODirectionOutIn) == kIOReturnSuccess;
        if (pa_ && pb_) { qa = a->getPhysicalSegment(0, &sa); qb = b->getPhysicalSegment(0, &sb); }
        if (pa_ && pb_ && sa >= bytes && sb >= bytes && qa && qb && qa < 0x80000000u && qb < 0x80000000u && a->getBytesNoCopy() && b->getBytesNoCopy()) { *pa = a; *pb = b; return true; }
    }
    if (pb_) b->complete(kIODirectionOutIn);
    if (pa_) a->complete(kIODirectionOutIn);
    if (a) a->release();
    if (b) b->release();
    return false;
}

/* write back + invalidate every cache line of [p, p+len), then order it before the register writes that start the engine */
static void dmaFlush(volatile uint8_t *p, uint32_t len)
{
    uint32_t a = (uint32_t)p & ~31u, e = (uint32_t)p + len;
    for (; a < e; a += 32) __asm__ volatile("dcbf 0,%0" :: "r"(a) : "memory");
    __asm__ volatile("sync; eieio" ::: "memory");
}

bool RageLTDevice::dmaInit(void)
{
    IOOptionBits o = kIOMemoryPhysicallyContiguous | kIODirectionOutIn;
    IOByteCount seg; IOPhysicalAddress pc, pr;
    fDmaOk = false; fDmaUse = false; fDmaPending = false; fGuiPending = false;
    fXferOk = false; fXferUse = false; fXferPending = false; fXferStage = 0; fXferTab = 0; fStageLock = 0;
    bool cmdsReady = false;
    fDmaCmd = fDmaCmd2 = 0; dmaCmdBytes = DMA_CMD_BYTES_SMALL; pendCap = PEND_PAIRS_SMALL;
    if (cmdPair(o, DMA_CMD_BYTES_BIG, &fDmaCmd, &fDmaCmd2)) { dmaCmdBytes = DMA_CMD_BYTES_BIG; pendCap = PEND_PAIRS_BIG; cmdsReady = true; LOG("big DMA streams: 2 x %u KB, %u pairs\n", (unsigned)(dmaCmdBytes >> 10), (unsigned)pendCap); }
    else {
        LOG("big DMA streams not available: small streams (%u pairs)\n", (unsigned)pendCap);
        fDmaCmd = IOBufferMemoryDescriptor::withOptions(o, dmaCmdBytes, PAGE_SIZE);
        fDmaCmd2 = IOBufferMemoryDescriptor::withOptions(o, dmaCmdBytes, PAGE_SIZE);        /* optional: without it submits stay strictly serial */
    }
    fDmaRing = IOBufferMemoryDescriptor::withOptions(o, DMA_RING_BYTES, 0x4000);
    if (!fDmaCmd || !fDmaRing) { LOG("DMA buffers not allocated: PIO only\n"); dmaFree(); return false; }
    if (!cmdsReady && fDmaCmd2 && fDmaCmd2->prepare(kIODirectionOutIn) != kIOReturnSuccess) { fDmaCmd2->release(); fDmaCmd2 = 0; }
    if ((!cmdsReady && fDmaCmd->prepare(kIODirectionOutIn) != kIOReturnSuccess) || fDmaRing->prepare(kIODirectionOutIn) != kIOReturnSuccess) { dmaFree(); return false; }
    pc = fDmaCmd->getPhysicalSegment(0, &seg);
    if (seg < dmaCmdBytes) { LOG("command buffer not contiguous\n"); dmaFree(); return false; }
    pr = fDmaRing->getPhysicalSegment(0, &seg);
    if (seg < DMA_RING_BYTES) { LOG("ring not contiguous\n"); dmaFree(); return false; }
    if (!pc || !pr || pc >= 0x80000000u || pr >= 0x80000000u) { LOG("implausible bus addresses 0x%x 0x%x\n", (unsigned)pc, (unsigned)pr); dmaFree(); return false; }
    /* The kernel's own (cached) addresses are used and flushed with dcbf before each kick: an uncached second mapping does not help, because the
     * allocation's zero-fill can still sit dirty in the cache and be what the (coherent) bus master reads (measured: ring never walked). */
    fDmaCmdKva = (volatile uint8_t *)fDmaCmd->getBytesNoCopy();
    fDmaRingKva0 = (volatile uint8_t *)fDmaRing->getBytesNoCopy();
    if (!fDmaCmdKva || !fDmaRingKva0) { dmaFree(); return false; }
    if (fDmaCmd2) {
        IOPhysicalAddress p2 = fDmaCmd2->getPhysicalSegment(0, &seg);
        fDmaCmdKva2 = (volatile uint8_t *)fDmaCmd2->getBytesNoCopy();
        if (seg < dmaCmdBytes || !p2 || p2 >= 0x80000000u || !fDmaCmdKva2) { fDmaCmd2->complete(kIODirectionOutIn); fDmaCmd2->release(); fDmaCmd2 = 0; }
        else fDmaCmdBus2 = (uint32_t)p2;
    }
    fDmaCmdBus = (uint32_t)pc;
    fDmaRingBus = ((uint32_t)pr + 0x3fffu) & ~0x3fffu;
    fDmaRingKva = fDmaRingKva0 + (fDmaRingBus - (uint32_t)pr);
    fDmaUse = true;                                                     /* default on; RAGE_GL_CONFIG key 1 selects PIO */
#if RAGE_DIAG
    fDgChunk = DMA_CHUNK; fDgSingle = 0; fDgSettleUs = 0; fDgBusClr = 0; fDgBusSet = 0; fDgSubmits = 0; fDgOpN = 0; fDgT0Ns = 0; fDgLastB = 0;
    fDgRepLen = 0; if (!fDgRep) fDgRep = (char *)IOMalloc(8192); if (fDgRep) fDgRep[0] = 0;
    fDgParse[0] = fDgParse[1] = 1; fDgSum[0] = fDgSum[1] = fDgBytes[0] = fDgBytes[1] = 0; dgPublishKnobs();
#endif
    fPCI->setBusMasterEnable(true);                                    /* PCI command bit 2: without it the engine never fetches the ring (measured) */
    fDmaOk = true;
    xferInit();
    logEvent(RAGE_EV_MARK, 0, 0xd0010000u, fDmaCmdBus, fDmaRingBus, 0, 0);
    return true;
}

void RageLTDevice::dmaFree(void)
{
    fPendN = 0; if (fPend) { IOFree(fPend, pendAlloc); fPend = 0; pendAlloc = 0; }
#if RAGE_DIAG
    if (fDgRep) { IOFree(fDgRep, 8192); fDgRep = 0; }
#endif
    fDmaOk = false; fXferOk = false;
    if (fXferStage) { fXferStage->complete(kIODirectionOutIn); fXferStage->release(); fXferStage = 0; }
    if (fXferTab) { fXferTab->complete(kIODirectionOutIn); fXferTab->release(); fXferTab = 0; }
    if (fStageLock) { IOLockFree(fStageLock); fStageLock = 0; }
    if (fDmaCmd) { fDmaCmd->complete(kIODirectionOutIn); fDmaCmd->release(); fDmaCmd = 0; }
    if (fDmaCmd2) { fDmaCmd2->complete(kIODirectionOutIn); fDmaCmd2->release(); fDmaCmd2 = 0; }
    if (fDmaRing) { fDmaRing->complete(kIODirectionOutIn); fDmaRing->release(); fDmaRing = 0; }
}

extern uint32_t pf_err;
/* ---- texture/pixel upload by system transfer (docs/re-notes/texture-dma-upload-standalone.md) ---- */
#define XFER_MAX_BYTES  0x100000u        /* preferred staging size = the largest single upload (1 MB); halved down to 64 KB if the contiguous allocation fails */
#define XFER_DESC       4096u

void RageLTDevice::xferInit(void)
{
    IOOptionBits o = kIOMemoryPhysicallyContiguous | kIODirectionOutIn;
    IOByteCount seg; IOPhysicalAddress ps, pt; uint32_t sz;
    fXferOk = false; fXferUse = false; fXferPending = false;
    fStageLock = IOLockAlloc();
    if (!fStageLock) return;
    for (sz = XFER_MAX_BYTES; sz >= 0x10000u && !fXferStage; sz >>= 1) {
        fXferStage = IOBufferMemoryDescriptor::withOptions(o, sz, PAGE_SIZE);
        if (fXferStage && fXferStage->prepare(kIODirectionOutIn) != kIOReturnSuccess) { fXferStage->release(); fXferStage = 0; }
        if (fXferStage) { ps = fXferStage->getPhysicalSegment(0, &seg); if (seg < sz || !ps || ps >= 0x80000000u || ((uint32_t)ps & 0xfffu)) { fXferStage->complete(kIODirectionOutIn); fXferStage->release(); fXferStage = 0; } else fXferStageBytes = sz; }
    }
    for (fXferTabBytes = 4u * PAGE_SIZE; fXferTabBytes >= PAGE_SIZE && !fXferTab; fXferTabBytes >>= 1) {        /* 1024 descriptors for the row-scatter upload; one page (256) is enough for the plain transfer */
        fXferTab = IOBufferMemoryDescriptor::withOptions(o, fXferTabBytes, PAGE_SIZE);
        if (fXferTab && fXferTab->prepare(kIODirectionOutIn) != kIOReturnSuccess) { fXferTab->release(); fXferTab = 0; }
        if (fXferTab) { addr64_t pt0 = fXferTab->getPhysicalSegment(0, &seg); if (seg < fXferTabBytes || !pt0 || pt0 >= 0x80000000u) { fXferTab->complete(kIODirectionOutIn); fXferTab->release(); fXferTab = 0; } }
        if (fXferTab) break;
    }
    if (!fXferStage || !fXferTab) { LOG("upload staging not allocated: CPU uploads only\n"); return; }
    ps = fXferStage->getPhysicalSegment(0, &seg); pt = fXferTab->getPhysicalSegment(0, &seg);
    fXferStageKva = (volatile uint8_t *)fXferStage->getBytesNoCopy(); fXferTabKva = (volatile uint8_t *)fXferTab->getBytesNoCopy();
    if (!pt || pt >= 0x80000000u || seg < fXferTabBytes || ((uint32_t)pt & 0xfu) || !fXferStageKva || !fXferTabKva) { LOG("upload table not usable\n"); return; }
    fXferStageBus = (uint32_t)ps; fXferTabBus = (uint32_t)pt;
    fXferOk = true; fXferUse = !RAGE_VRAM_WC;      /* with the write-combine upload mapping the CPU path is faster end to end (3.7 ms vs 7.6 ms for 256 KB, Nov 27): DMA upload stays available via RAGE_GL_CONFIG key 2 */
    logEvent(RAGE_EV_MARK, 0, 0xd0070000u, fXferStageBus, fXferTabBus, fXferStageBytes, 0);
}

IOReturn RageLTDevice::xferReserve(uint8_t **stage, uint32_t *maxBytes)
{
    IOReturn rc = kIOReturnSuccess;
    if (!fXferOk || !fXferUse || !fEngineLive) return kIOReturnUnsupported;
    if (!chipOK() || fAperEndianBad) return kIOReturnNotReady;
    IOLockLock(fStageLock);
    IOLockLock(fLock);
    if (fXferPending) rc = xferWait();                                  /* the stage is rewritten only after the previous transfer has finished */
    IOLockUnlock(fLock);
    if (rc || !fXferUse) { IOLockUnlock(fStageLock); return rc ? rc : kIOReturnUnsupported; }
    *stage = (uint8_t *)fXferStageKva; *maxBytes = fXferStageBytes;
    return kIOReturnSuccess;
}

void RageLTDevice::xferAbort(void) { IOLockUnlock(fStageLock); }

IOReturn RageLTDevice::xferKick(uint32_t owner, uint32_t off, uint32_t len, uint32_t flags)
{
    uint32_t nd, i; IOReturn rc;
    if ((off | len) & 3u || !len || len > fXferStageBytes || (flags & ~3u)) { IOLockUnlock(fStageLock); return kIOReturnBadArgument; }
    if (flags) rage_xfer_inplace((uint8_t *)fXferStageKva, len, flags);   /* cached stores; the stage is ours alone (stage lock) and no transfer is in flight */
    nd = (len + XFER_DESC - 1u) / XFER_DESC;
    IOLockLock(fLock);
    if (!chipOK() || fAperEndianBad) { IOLockUnlock(fLock); IOLockUnlock(fStageLock); return kIOReturnNotReady; }      /* before idleWait, whose failure would switch DMA upload off for good */
    if (!rage_vram_owns(&fVram, off, len, owner)) { IOLockUnlock(fLock); IOLockUnlock(fStageLock); return kIOReturnBadArgument; }
    rc = fXferNoIdle ? kIOReturnSuccess : idleWait();                   /* engine idle: the destination may be in use by a draw; also finishes any GUI stream (key 12 = experiment: the caller guarantees a destination no running stream touches) */
    if (rc) { fXferUse = false; IOLockUnlock(fLock); IOLockUnlock(fStageLock); return rc; }
    for (i = 0; i < nd; i++) {
        uint32_t cnt = (i == nd - 1u) ? len - i * XFER_DESC : XFER_DESC; volatile uint8_t *d = fXferTabKva + 16u * i;
        OSWriteLittleInt32((void *)d, 0, off + i * XFER_DESC);          /* frame buffer offset (explicit per descriptor) */
        OSWriteLittleInt32((void *)d, 4, fXferStageBus + i * XFER_DESC);
        OSWriteLittleInt32((void *)d, 8, cnt | ((i == nd - 1u) ? MACH64_DMA_EOL : 0u));
        OSWriteLittleInt32((void *)d, 12, 0);
    }
    dmaFlush(fXferStageKva, len); dmaFlush(fXferTabKva, 16u * nd);
    fXferDst = off; fXferLen = len; fXferEnd = fXferTabBus + 16u * nd; fXferLastFb = off + len - 4u; fXferLastSt = len - 4u; fXferOverGui = false;
#if RAGE_DIAG
    dgOp(5, off, len, nd);
#endif
    fXferSaveBus = eng_rd(fRegs, MACH64_BUS_CNTL);
    eng_wr(fRegs, MACH64_BUS_CNTL, (fXferSaveBus & ~MACH64_BUS_MASTER_DIS) | MACH64_BUS_EXT_REG_EN);
    fXferPending = true; fDmaPending = true;
    eng_wr(fRegs, MACH64_BM_SYSTEM_TABLE, fXferTabBus);                 /* SYSTEM_TRIGGER 0: memory -> frame buffer, starts now */
    logEvent(RAGE_EV_MARK, owner, 0xd0071000u, off, len, nd, flags);
    IOLockUnlock(fLock);
    IOLockUnlock(fStageLock);
    return kIOReturnSuccess;
}

/* Row-scatter upload (DVD residual rectangles): the caller has filled the stage with the rows back to back; one descriptor per row carries its own frame-buffer offset.  No engine fence: the
 * caller guarantees the destination rows are not touched by the GUI stream that may be running (its own band's rows only); the stream's completion is awaited before any aperture read. */
IOReturn RageLTDevice::scatterBegin(uint8_t **stage, uint32_t *maxBytes, uint32_t *maxRows)
{
    IOReturn rc = kIOReturnSuccess;
    if (!scatterOK()) return kIOReturnUnsupported;
    if (!chipOK() || fAperEndianBad) return kIOReturnNotReady;
    IOLockLock(fStageLock);
    IOLockLock(fLock);
    if (fXferPending) rc = xferWait();                                  /* the stage is rewritten only after the previous transfer has finished */
    IOLockUnlock(fLock);
    if (rc) { IOLockUnlock(fStageLock); return rc; }
    *stage = (uint8_t *)fXferStageKva; *maxBytes = fXferStageBytes; *maxRows = fXferTabBytes / 16u;
    return kIOReturnSuccess;
}

IOReturn RageLTDevice::scatterKick(uint32_t owner, const uint32_t *fb, const uint32_t *ln, uint32_t nr)
{
    uint32_t i, total = 0; IOReturn rc = kIOReturnSuccess;
    if (!nr || nr > fXferTabBytes / 16u) { IOLockUnlock(fStageLock); return kIOReturnBadArgument; }
    for (i = 0; i < nr; i++) { if ((fb[i] | ln[i]) & 3u || !ln[i] || ln[i] > XFER_DESC) { IOLockUnlock(fStageLock); return kIOReturnBadArgument; } total += ln[i]; }
    if (total > fXferStageBytes) { IOLockUnlock(fStageLock); return kIOReturnBadArgument; }
    IOLockLock(fLock);
    if (!chipOK() || fAperEndianBad || !fEngineLive || fXferPending) { IOLockUnlock(fLock); IOLockUnlock(fStageLock); return kIOReturnNotReady; }
    for (i = 0; i < nr && rc == kIOReturnSuccess; i++) if (!rage_vram_owns(&fVram, fb[i], ln[i], owner)) rc = kIOReturnBadArgument;
    if (rc) { IOLockUnlock(fLock); IOLockUnlock(fStageLock); return rc; }
    { uint32_t at = 0;
      for (i = 0; i < nr; i++) {
        volatile uint8_t *d = fXferTabKva + 16u * i;
        OSWriteLittleInt32((void *)d, 0, fb[i]);
        OSWriteLittleInt32((void *)d, 4, fXferStageBus + at);
        OSWriteLittleInt32((void *)d, 8, ln[i] | ((i == nr - 1u) ? MACH64_DMA_EOL : 0u));
        OSWriteLittleInt32((void *)d, 12, 0);
        at += ln[i];
      } }
    dmaFlush(fXferStageKva, total); dmaFlush(fXferTabKva, 16u * nr);
    fXferDst = fb[0]; fXferLen = total; fXferEnd = fXferTabBus + 16u * nr; fXferLastFb = fb[nr - 1u] + ln[nr - 1u] - 4u; fXferLastSt = total - 4u; fXferOverGui = fGuiPending;
    fXferSaveBus = eng_rd(fRegs, MACH64_BUS_CNTL);
    eng_wr(fRegs, MACH64_BUS_CNTL, (fXferSaveBus & ~MACH64_BUS_MASTER_DIS) | MACH64_BUS_EXT_REG_EN);
    fXferPending = true; fDmaPending = true;
    eng_wr(fRegs, MACH64_BM_SYSTEM_TABLE, fXferTabBus);                 /* memory -> frame buffer, starts now */
    logEvent(RAGE_EV_MARK, owner, 0xd0074000u, fb[0], total, nr, fGuiPending ? 1u : 0u);
    IOLockUnlock(fLock);
    IOLockUnlock(fStageLock);
    return kIOReturnSuccess;
}

/* caller holds fLock.  Done = descriptors consumed (BM_COMMAND EOL, table pointer at the end) AND the last word reads back from VRAM as staged. */
IOReturn RageLTDevice::xferWait(void)
{
    volatile uint8_t *vram = (volatile uint8_t *)fMap->getVirtualAddress(); uint32_t spins, last, want; bool done = false;
    if (!fXferPending) return kIOReturnSuccess;
    if (!chipLive()) return kIOReturnNotReady;
    if (fGuiPending) { IOReturn gr = guiWait(false); if (gr) return gr; }       /* never read the aperture under a running engine */
    if (!fXferPending) return kIOReturnSuccess;
    last = fXferLastFb;
    want = OSReadLittleInt32((void *)fXferStageKva, fXferLastSt);
    for (spins = 0; spins < RAGE_WAIT_SPINS; spins++) {
        if (eng_rd(fRegs, MACH64_BM_COMMAND) == 0x80000000u && (eng_rd(fRegs, MACH64_BM_SYSTEM_TABLE) & ~0xfu) == fXferEnd) { done = true; break; }
    }
    if (done) { done = false; for (spins = 0; spins < RAGE_WAIT_SPINS; spins++) if (OSReadLittleInt32((void *)vram, last) == want) { done = true; break; } }
    fXferPending = false; fDmaPending = fGuiPending;
    if (!done) {
        pf_err++; fXferUse = false;                                    /* never trust it again this session: the CPU path from now on */
        logEvent(RAGE_EV_ERROR, 0, 0xd0072000u, eng_rd(fRegs, MACH64_BM_SYSTEM_TABLE), eng_rd(fRegs, MACH64_BM_COMMAND), fXferDst, fXferLen);
        logEvent(RAGE_EV_ERROR, 0, 0xd0073000u, eng_rd(fRegs, MACH64_BUS_CNTL), OSReadLittleInt32((void *)vram, last), want, fPCI->configRead32(kIOPCIConfigCommand));
        eng_reset(fRegs, 1);
        eng_wr(fRegs, MACH64_BUS_CNTL, fXferOverGui ? fDmaSaveBus : fXferSaveBus); fXferOverGui = false;
        fFenceCompleted = fFenceSubmitted;
        return kIOReturnTimeout;
    }
    eng_wr(fRegs, MACH64_BUS_CNTL, fXferOverGui ? fDmaSaveBus : fXferSaveBus);      /* bus mastering exactly as found (before the GUI stream this transfer overlapped, if any) */
    fXferOverGui = false;
    return kIOReturnSuccess;
}

/* PROFILE (always compiled, a few mftb reads per submit): ticks spent building the stream, waiting for the previous stream, waiting for engine idle before the kick, and in idleWait() from
 * every other path (clear/fill/present/readback...: dma part and engine-idle part).  Logged as marks 0xd0060000 / 0xd0061000 every 256 submits (raw mftb ticks). */
uint32_t pf2[20];
uint32_t pf_user, pf_valid, pf_tex, pf_err;   /* pf_err: cumulative engine timeouts/resets (dmaWait, idle before kick, waitFence) */
uint32_t pf_dummy_;                       /* GL client: userIn of the pairs, rage_batch_ok, tex-record handling (ticks) */
static uint32_t pf_starved, pf_have, pf_build, pf_prev, pf_idle, pf_oth_dma, pf_oth_idle, pf_n, pf_oth_n, pf_total;   /* cumulative since load, in units of 4 mftb ticks (96 ns): the event log drops records, so the last surviving mark holds the totals */

/* Waits (bounded) for the pending stream.  Caller holds fLock.  On timeout the engine is reset and the work abandoned. */
/* A kernel-built MC / blit stream may be held until the next call appends to it, so one ring stream carries a whole band (a second stream would wait for the first to finish before it could be kicked). */
IOReturn RageLTDevice::pendKick(void)
{
    uint32_t n = fPendN, t0 = tbl32(); IOReturn r_; if (!n) return kIOReturnSuccess;
    fPendN = 0;                                                        /* before dmaSubmit: it calls dmaWait */
    r_ = dmaSubmit(0, fPend, n); pf2[17] += (tbl32() - t0) >> 2;
    return r_;
}
IOReturn RageLTDevice::pendPush(const uint32_t *pr, uint32_t np, bool hold)
{
    IOReturn rc;
    if (np > pendCap) return kIOReturnBadArgument;
    if (!fPend) { fPend = (uint32_t *)IOMalloc(pendCap * 8u); if (!fPend) return kIOReturnNoMemory; pendAlloc = pendCap * 8u; fPendN = 0; }
    if (fPendN + np > pendCap) { rc = pendKick(); if (rc) return rc; }
    { uint32_t tc = tbl32(); bcopy(pr, fPend + 2u * fPendN, np * 8u); fPendN += np; pf2[16] += (tbl32() - tc) >> 2; }
    return hold ? kIOReturnSuccess : pendKick();
}

/* Wait for the GUI stream in flight.  restore: put BUS_CNTL back (not while a transfer still needs bus mastering). */
IOReturn RageLTDevice::guiWait(bool restore)
{
    RAGE_PHASE(3); uint32_t spins, idle = 0, end = fDmaEnd;                           /* table end of the stream in flight (set at its kick) */
#if RAGE_DIAG
    uint64_t dgT0 = dgNow();
#endif
    for (spins = 0; spins < RAGE_WAIT_SPINS; spins++) {
        uint32_t tbl = eng_rd(fRegs, MACH64_BM_GUI_TABLE) & ~0xfu;
        if (tbl == end && !(eng_rd(fRegs, MACH64_GUI_STAT) & MACH64_GUI_ACTIVE)) { if (++idle >= 8) break; } else idle = 0;
    }
    fGuiPending = false; fDmaPending = fXferPending;
    if (idle < 8) {
        pf_err++;
#if RAGE_DIAG
        dgDmaTimeout("guiWait", dgT0);
#endif
        logEvent(RAGE_EV_ERROR, 0, 0xd0020000u, eng_rd(fRegs, MACH64_BM_GUI_TABLE), eng_rd(fRegs, MACH64_GUI_STAT), eng_rd(fRegs, MACH64_FIFO_STAT), fDmaNDesc);
        logEvent(RAGE_EV_ERROR, 0, 0xd0021000u, eng_rd(fRegs, MACH64_BUS_CNTL), eng_rd(fRegs, MACH64_SRC_CNTL), eng_rd(fRegs, MACH64_BM_GUI_TABLE_CMD), fPCI->configRead32(kIOPCIConfigCommand));
        logEvent(RAGE_EV_ERROR, 0, 0xd0022000u, OSReadLittleInt32((void *)fDmaRingKva, 0), OSReadLittleInt32((void *)fDmaRingKva, 4), OSReadLittleInt32((void *)fDmaRingKva, 8), OSReadLittleInt32((void *)fDmaCmdKva, 0));
        eng_reset(fRegs, 1);
        eng_wr(fRegs, MACH64_BUS_CNTL, fDmaSaveBus);
        fXferPending = false; fXferOverGui = false; fDmaPending = false;      /* the reset killed a transfer in flight too */
        fFenceCompleted = fFenceSubmitted;
#if RAGE_DIAG
        dgAfterReset();                                                    /* does the standard reset really recover the chip?  ladder of stronger steps + a PIO probe (first timeouts, then every 50th) */
#endif
        return kIOReturnTimeout;
    }
    if (restore) eng_wr(fRegs, MACH64_BUS_CNTL, fDmaSaveBus);          /* bus mastering off again between batches */
    fFenceCompleted = fFenceSubmitted;
    return kIOReturnSuccess;
}

IOReturn RageLTDevice::dmaWait(void)
{
    if (fPendN) { IOReturn pr_ = pendKick(); if (pr_) return pr_; }      /* a held MC / blit stream goes out before anything waits for the engine */
    if (!fDmaPending) return kIOReturnSuccess;
    if (!chipLive()) return kIOReturnNotReady;
    if (fGuiPending) { IOReturn gr = guiWait(!fXferPending); if (gr) return gr; }       /* the GUI stream first: the transfer's read-back below must never touch the aperture under a running engine */
    if (fXferPending) { IOReturn xr = xferWait(); if (xr) { fDmaPending = fGuiPending; return xr; } }   /* a texture/pixel upload in flight is always finished first */
    fDmaPending = false;
    return kIOReturnSuccess;
}

/* pairs already validated by the caller; c = the owner's context (copied under fLock).
 * Order (the established double-buffer engine): build into the buffer the engine is NOT reading -> wait for the stream in flight -> engine idle -> kick. */
IOReturn RageLTDevice::dmaSubmit(const struct rage_ctx *c, const uint32_t *pairs, uint32_t npairs)
{
    RAGE_PHASE(9); uint32_t n = 0, i, bytes, off, nd = 0, b = DG_TWO ? fDmaCur : 0u, chunk = DMA_CHUNK, cmdBus, ringBus, t_a = tbl32(), t_b, t_c; IOReturn rc;
    volatile uint32_t *w = (volatile uint32_t *)(b ? fDmaCmdKva2 : fDmaCmdKva); volatile uint8_t *tab = fDmaRingKva + b * DMA_TABLE_STRIDE;
#if RAGE_DIAG
    if (!fDgCalDone) dgCalibrate();
    chunk = fDgChunk;
#endif
    if (!chipOK()) return kIOReturnNotReady;
    cmdBus = b ? fDmaCmdBus2 : fDmaCmdBus; ringBus = fDmaRingBus + b * DMA_TABLE_STRIDE;
    if (!DG_TWO) { rc = dmaWait(); if (rc) return rc; }              /* single buffer: the previous stream must be finished before its memory is rewritten */
#define PUT(reg, val) do { OSWriteLittleInt32((void *)w, 4u * n, MACH64_ADRINDEX(reg)); OSWriteLittleInt32((void *)w, 4u * n + 4u, (val)); n += 2; } while (0)
    if (c) { uint32_t pp[64], np = prologuePairs(c, pp), k; for (k = 0; k < np; k++) PUT(pp[2 * k], pp[2 * k + 1]); }      /* c == 0: a kernel-built stream (MC / blit) that carries its own state */
    /* Consecutive registers (reg, reg+4, ...) leave as ONE packet: the burst form is what latches per-vertex colour into the interpolator (a vertex
     * written as individual register packets gives flat colour, docs/re-notes/bus-master-ring.md), so a client's {S,T,W,SPEC,Z,ARGB,X_Y} run must stay a run. */
    for (i = 0; i < npairs; ) {
        uint32_t reg = pairs[2 * i], run = 1, k;
        while (i + run < npairs && run < 32u && pairs[2 * (i + run)] == reg + 4u * run && (reg < 0x400u) == (reg + 4u * run < 0x400u)) run++;
        OSWriteLittleInt32((void *)w, 4u * n, MACH64_ADRINDEX(reg) | ((run - 1u) << 16)); n++;
        for (k = 0; k < run; k++) {
            uint32_t val = pairs[2 * (i + k) + 1];
            if (c && pairs[2 * (i + k)] == MACH64_Z_CNTL && !c->z_set) val = 0;
            OSWriteLittleInt32((void *)w, 4u * n, val); n++;
        }
        i += run;
    }
    PUT(MACH64_SRC_CNTL, 0);                                           /* terminator: leaves SRC_CNTL as the PIO path expects */
#undef PUT
    bytes = 4u * n;
#if RAGE_DIAG
    dgStreamNote(w, n, b, bytes, chunk);
#endif
    for (off = 0; off < bytes; off += chunk, nd++) {
        uint32_t len = bytes - off > chunk ? chunk : bytes - off;
        volatile uint8_t *d = tab + 16u * nd;
        OSWriteLittleInt32((void *)d, 0, MACH64_APERTURE_OFFSET + MACH64_BM_ADDR);
        OSWriteLittleInt32((void *)d, 4, cmdBus + off);
        OSWriteLittleInt32((void *)d, 8, len | MACH64_DMA_HOLD_OFFSET | ((off + len >= bytes) ? MACH64_DMA_EOL : 0));
        OSWriteLittleInt32((void *)d, 12, 0);
    }
    dmaFlush((volatile uint8_t *)w, bytes);
    dmaFlush(tab, 16u * nd);
    t_b = tbl32();
    if (fGuiPending) { pf_have++; if ((eng_rd(fRegs, MACH64_BM_GUI_TABLE) & ~0xfu) == fDmaEnd && !(eng_rd(fRegs, MACH64_GUI_STAT) & MACH64_GUI_ACTIVE)) pf_starved++; }   /* PROFILE: was the previous stream already finished (chip starved by the CPU)? */
    rc = dmaWait();                                                    /* the stream on the other buffer (if any) must be finished before the engine is reprogrammed */
    if (rc) return rc;
    t_c = tbl32();
    if (eng_wait_idle(fRegs)) { pf_err++; return kIOReturnTimeout; }
    pf_build += (t_b - t_a) >> 2; pf_prev += (t_c - t_b) >> 2; pf_idle += (tbl32() - t_c) >> 2; pf_total++;
    if (++pf_n >= 256u) { logEvent(RAGE_EV_MARK, 0, 0xd0060000u, pf_build, pf_prev, pf_idle, pf_total); logEvent(RAGE_EV_MARK, 0, 0xd0061000u, pf_oth_dma, pf_oth_idle, pf_oth_n, 0); logEvent(RAGE_EV_MARK, 0, 0xd0062000u, pf_user, pf_valid, pf_tex, 0); logEvent(RAGE_EV_MARK, 0, 0xd0064000u, pf2[0], pf2[1], pf2[2], pf2[3]); logEvent(RAGE_EV_MARK, 0, 0xd0065000u, pf2[4], pf2[5], pf2[6], pf2[7]); logEvent(RAGE_EV_MARK, 0, 0xd0066000u, pf2[8], pf2[9], pf2[10], pf2[11]); logEvent(RAGE_EV_MARK, 0, 0xd0067000u, pf2[12], pf2[13], pf2[14], pf2[15]); logEvent(RAGE_EV_MARK, 0, 0xd0068000u, pf2[16], pf2[17], 0, 0); { uint32_t vi, used = 0; for (vi = 0; vi < fVram.n; vi++) used += fVram.e[vi].len; logEvent(RAGE_EV_MARK, 0, 0xd0063000u, pf_starved, pf_have, pf_err, used); }  pf_n = 0; }
    fDmaNDesc = nd; fDmaEnd = ringBus + 16u * nd;
    fDmaSaveBus = eng_rd(fRegs, MACH64_BUS_CNTL);
#if RAGE_DIAG
    eng_wr(fRegs, MACH64_BUS_CNTL, (((fDmaSaveBus & ~MACH64_BUS_MASTER_DIS) | MACH64_BUS_EXT_REG_EN) & ~fDgBusClr) | fDgBusSet);
    if (fDgSettleUs) IODelay(fDgSettleUs);
#else
    eng_wr(fRegs, MACH64_BUS_CNTL, (fDmaSaveBus & ~MACH64_BUS_MASTER_DIS) | MACH64_BUS_EXT_REG_EN);
#endif
    eng_wq(fRegs, MACH64_BM_GUI_TABLE_CMD, ringBus | MACH64_CIRCULAR_BUF_SIZE_16KB);
    eng_wq(fRegs, MACH64_SRC_CNTL, MACH64_SRC_BM_ENABLE | MACH64_SRC_BM_SYNC | MACH64_SRC_BM_OP_SYSTEM_TO_REG);
    fDmaPending = true; fGuiPending = true;
    eng_wq(fRegs, MACH64_DST_HEIGHT_WIDTH, 0);                         /* kick */
    if (DG_TWO) fDmaCur ^= 1u;                                         /* the next stream is built in the twin while this one draws */
#if RAGE_DIAG
    fDgLastB = b; if (!fDgSubmits++) fDgT0Ns = dgNow(); dgOp(1, bytes, nd, npairs);
#endif
    logEvent(RAGE_EV_MARK, 0, 0xd0030000u, bytes, nd, npairs, b);
    return kIOReturnSuccess;
}

#if RAGE_DEBUG_ENGTEST
/* DEBUG: the minimal proven stream (bm_dma_test): DMA two pattern registers.  variant bit0: skip eng_reset-style prep; returns 1 on success. */
uint32_t RageLTDevice::dmaMinimalTest(uint32_t variant)
{
    volatile uint32_t *w = (volatile uint32_t *)fDmaCmdKva; uint32_t sb, r0, r1, t0, t1, spins, ci0 = 0, ciK = 0, ciD = 0, ciE = 0;
    /* variant bit1: EOL interrupt probe, stage A (docs/re-notes/dma-async-queue.md): polling only, NO IRQ registered.  Does BUSMASTER_EOL_INT (CRTC_INT_CNTL bit 25) set when this
     * GUI-master list ends?  The register reads status at the bit positions where writes acknowledge, so a write keeps ONLY the enable bits (1,3,7,9,12,14,16,18,20,22,24,26,29)
     * plus the one acknowledge bit we mean (25). */
    const uint32_t ci_en = (1u<<1)|(1u<<3)|(1u<<7)|(1u<<9)|(1u<<12)|(1u<<14)|(1u<<16)|(1u<<18)|(1u<<20)|(1u<<22)|(1u<<24)|(1u<<26)|(1u<<29);
    if (!fDmaOk || (!fEngineLive && !(variant & 1u))) return 0xffff0000u;
    IOLockLock(fLock); (void)dmaWait();
    OSWriteLittleInt32((void *)w, 0, MACH64_ADRINDEX(0x680) | (1u << 16)); OSWriteLittleInt32((void *)w, 4, 0x22222222u); OSWriteLittleInt32((void *)w, 8, 0xaaaaaaaau);
    OSWriteLittleInt32((void *)w, 12, MACH64_ADRINDEX(MACH64_SRC_CNTL)); OSWriteLittleInt32((void *)w, 16, 0);
    OSWriteLittleInt32((void *)fDmaRingKva, 0, MACH64_APERTURE_OFFSET + MACH64_BM_ADDR); OSWriteLittleInt32((void *)fDmaRingKva, 4, fDmaCmdBus);
    OSWriteLittleInt32((void *)fDmaRingKva, 8, 20u | MACH64_DMA_HOLD_OFFSET | MACH64_DMA_EOL); OSWriteLittleInt32((void *)fDmaRingKva, 12, 0);
    dmaFlush(fDmaCmdKva, 32); dmaFlush(fDmaRingKva, 16);
    eng_wq(fRegs, MACH64_SRC_CNTL, 0); eng_wq(fRegs, 0x680, 0x11111111u); eng_wq(fRegs, 0x684, 0x11111111u);
    (void)eng_wait_idle(fRegs);
    sb = eng_rd(fRegs, MACH64_BUS_CNTL); t0 = eng_rd(fRegs, MACH64_BM_GUI_TABLE);
    if (variant & 2u) { ci0 = eng_rd(fRegs, MACH64_CRTC_INT_CNTL); eng_wr(fRegs, MACH64_CRTC_INT_CNTL, (ci0 & ci_en) | (1u << 25) | (1u << 24)); ciE = eng_rd(fRegs, MACH64_CRTC_INT_CNTL); }   /* ack any stale EOL, enable it */
    eng_wr(fRegs, MACH64_BUS_CNTL, (sb & ~MACH64_BUS_MASTER_DIS) | MACH64_BUS_EXT_REG_EN);
    eng_wq(fRegs, MACH64_BM_GUI_TABLE_CMD, fDmaRingBus);
    eng_wq(fRegs, MACH64_SRC_CNTL, MACH64_SRC_BM_ENABLE | MACH64_SRC_BM_SYNC | MACH64_SRC_BM_OP_SYSTEM_TO_REG);
    eng_wq(fRegs, MACH64_DST_HEIGHT_WIDTH, 0);
    for (spins = 0; spins < 200000; spins++) if (eng_rd(fRegs, MACH64_BM_GUI_TABLE) != t0) break;
    t1 = eng_rd(fRegs, MACH64_BM_GUI_TABLE);
    if (variant & 2u) ciK = eng_rd(fRegs, MACH64_CRTC_INT_CNTL);
    (void)eng_wait_idle(fRegs);
    if (variant & 2u) { ciD = eng_rd(fRegs, MACH64_CRTC_INT_CNTL); eng_wr(fRegs, MACH64_CRTC_INT_CNTL, (ci0 & ci_en & ~(1u << 24)) | (1u << 25)); }   /* disable EOL, ack it: back to the state we found */
    r0 = eng_rd(fRegs, 0x680); r1 = eng_rd(fRegs, 0x684);
    logEvent(RAGE_EV_MARK, 0, 0xd0040000u, t0, t1, r0, r1);
    if (variant & 2u) logEvent(RAGE_EV_MARK, 0, 0xd0050000u, ci0, ciE, ciK, ciD);      /* CRTC_INT_CNTL: found, after enable+ack, right after the walk moved, after idle */
    eng_wq(fRegs, MACH64_SRC_CNTL, 0); eng_wr(fRegs, MACH64_BUS_CNTL, sb);
    IOLockUnlock(fLock);
    return (r0 == 0x22222222u && r1 == 0xaaaaaaaau ? 1u : 0u) | (t1 != t0 ? 2u : 0u) | ((variant & 2u) && (ciD & (1u << 25)) ? 4u : 0u);
}
#endif
#else
bool RageLTDevice::dmaInit(void) { fDmaOk = false; fDmaUse = false; fDmaPending = false; fGuiPending = false; fXferOk = false; fXferUse = false; fXferPending = false; return false; }
void RageLTDevice::dmaFree(void) {}
IOReturn RageLTDevice::pendKick(void) { return kIOReturnSuccess; }
IOReturn RageLTDevice::guiWait(bool) { return kIOReturnSuccess; }
IOReturn RageLTDevice::scatterBegin(uint8_t **, uint32_t *, uint32_t *) { return kIOReturnUnsupported; }
IOReturn RageLTDevice::scatterKick(uint32_t, const uint32_t *, const uint32_t *, uint32_t) { IOLockUnlock(fStageLock); return kIOReturnUnsupported; }
IOReturn RageLTDevice::pendPush(const uint32_t *, uint32_t, bool) { return kIOReturnUnsupported; }
IOReturn RageLTDevice::dmaWait(void) { return kIOReturnSuccess; }
IOReturn RageLTDevice::xferReserve(uint8_t **, uint32_t *) { return kIOReturnUnsupported; }
void RageLTDevice::xferAbort(void) {}
IOReturn RageLTDevice::xferKick(uint32_t, uint32_t, uint32_t, uint32_t) { return kIOReturnUnsupported; }
IOReturn RageLTDevice::xferWait(void) { return kIOReturnSuccess; }
void RageLTDevice::xferInit(void) {}
IOReturn RageLTDevice::dmaSubmit(const struct rage_ctx *, const uint32_t *, uint32_t) { return kIOReturnUnsupported; }
#endif

/* Everything that touches the engine or the aperture from the CPU first calls this (caller holds fLock). */
IOReturn RageLTDevice::idleWait(void)
{
    uint32_t t0, t1; IOReturn rc; RAGE_PHASE(1);
    if (!chipLive()) return kIOReturnNotReady;    /* asleep: never read a suspended chip (sleep/wake plan, risk 1) */
    __asm__ volatile("sync" ::: "memory");        /* B1g-5: drain any write-combined CPU stores into VRAM (e.g. WindowServer's) before the engine reads or overwrites it */
    t0 = tbl32(); rc = dmaWait();
    t1 = tbl32(); pf_oth_dma += (t1 - t0) >> 2; pf_oth_n++;
    if (rc) return rc;
    { RAGE_PHASE(2); rc = eng_wait_idle(fRegs) ? kIOReturnTimeout : kIOReturnSuccess; }
    pf_oth_idle += (tbl32() - t1) >> 2;
    return rc;
}

void RageLTDevice::dmaConfig(uint32_t key, uint32_t value)
{
    IOLockLock(fLock);
    if (key == 1) { (void)dmaWait(); fDmaUse = fDmaOk && value; }
    if (key == 13) { (void)dmaWait(); fScatterUp = fXferOk && value != 0; }  /* DMA upload of the DVD residual rectangles (one descriptor per row), concurrent with the engine */
    if (key == 12) { (void)dmaWait(); fXferNoIdle = value != 0; }           /* experiment E4: system transfer without waiting for a running GUI stream */
    if (key == 11) { (void)dmaWait(); fMcDma = value != 0; }                /* DVD MC / blit streams through the GUI-master ring (default off) */
    if (key == 2) { (void)dmaWait(); fXferUse = fXferOk && value; }       /* texture/pixel upload by system transfer on/off */
#if RAGE_DIAG
    if (key >= 20 && key <= 24) { (void)dmaWait(); dgKnob(key, value); }
#endif
    IOLockUnlock(fLock);
}

#if RAGE_DIAG
/* ---- DIAGNOSTIC build: what the DMA wait really costs, and why it timed out -------------------------------------------------------------------------------------------- */
uint64_t RageLTDevice::dgNow(void) { AbsoluteTime t; uint64_t ns; clock_get_uptime(&t); absolutetime_to_nanoseconds(t, &ns); return ns; }

/* RAGE_WAIT_SPINS is a count of register reads, so the wall time of every bounded wait is spins x (cost of one PCI register read) and differs per machine.  Time 2000 reads of a status register once. */
void RageLTDevice::dgCalibrate(void)
{
    uint32_t i, sink = 0; uint64_t t0, t1;
    if (fDgCalDone || !fRegs || !chipOK()) return;
    fDgCalDone = 1;
    t0 = dgNow(); for (i = 0; i < 2000; i++) sink += eng_rd(fRegs, MACH64_GUI_STAT); t1 = dgNow();
    fDgNsPerRead = (uint32_t)((t1 - t0) / 2000u); (void)sink;
    setProperty("RQdgNsPerRead", (unsigned long long)fDgNsPerRead, 32);
    setProperty("RQdgWaitSpinsMs", (unsigned long long)(((uint64_t)RAGE_WAIT_SPINS * fDgNsPerRead) / 1000000ull), 32);
    DGLOG("RageLT: DIAG: one register read = %u ns, so RAGE_WAIT_SPINS (%u) = %u ms per bounded wait\n", (unsigned)fDgNsPerRead, (unsigned)RAGE_WAIT_SPINS, (unsigned)(((uint64_t)RAGE_WAIT_SPINS * fDgNsPerRead) / 1000000ull));
}

/* Called from guiWait on a timeout, before the engine reset.  Reports to system.log (first 20, then every 100th), counts whether the engine was still drawing or idle, and clears the PCI status abort bits
 * (write-1-to-clear) after reading them so a later abort can be tied to the batch that caused it. */
void RageLTDevice::dgDmaTimeout(const char *where, uint64_t t0ns)
{
    uint32_t cmd32 = fPCI->configRead32(kIOPCIConfigCommand), st = cmd32 >> 16, ab = st & 0xf900u;     /* 15 parity, 14 SERR, 13 master abort, 12 target abort rcvd, 11 target abort sig, 8 data parity */
    uint32_t gui = eng_rd(fRegs, MACH64_GUI_STAT), tbl = eng_rd(fRegs, MACH64_BM_GUI_TABLE), tcmd = eng_rd(fRegs, MACH64_BM_GUI_TABLE_CMD), bus = eng_rd(fRegs, MACH64_BUS_CNTL);
    uint32_t ms = (uint32_t)((dgNow() - t0ns) / 1000000ull), busy = (gui & MACH64_GUI_ACTIVE) ? 1u : 0u, n = ++fDgDmaTimeouts;
    uint32_t tA = tbl & ~0xfu, tB, bf = fDgLastB, d, nd = fDmaNDesc;
    if (busy) fDgDmaBusy++;
    IODelay(2000); tB = eng_rd(fRegs, MACH64_BM_GUI_TABLE) & ~0xfu;           /* 2 ms later: did the chip's table pointer move?  moving = slow, frozen = wedged */
    if (n <= 8u) {
        volatile uint8_t *tab = fDmaRingKva + bf * DMA_TABLE_STRIDE;
        DGLOG("RageLT: DIAG   table pointer 0x%x -> 0x%x after 2 ms (%s); stream was buffer %u, ring bus 0x%x, %u descriptors; BM_ADDR-side regs: BM_GUI_TABLE_CMD 0x%x\n", (unsigned)tA, (unsigned)tB,
              tA == tB ? "FROZEN" : "still moving", (unsigned)bf, (unsigned)(fDmaRingBus + bf * DMA_TABLE_STRIDE), (unsigned)nd, (unsigned)tcmd);
        for (d = 0; d < nd && d < 12u; d++) {
            volatile uint8_t *e = tab + 16u * d;
            DGLOG("RageLT: DIAG   desc %u: reg 0x%x  bus 0x%x  count|flags 0x%x  pad 0x%x\n", (unsigned)d, (unsigned)OSReadLittleInt32((void *)e, 0), (unsigned)OSReadLittleInt32((void *)e, 4),
                  (unsigned)OSReadLittleInt32((void *)e, 8), (unsigned)OSReadLittleInt32((void *)e, 12));
        }
    }
    if (n == 1u) {
        uint32_t since = fDgT0Ns ? (uint32_t)((dgNow() - fDgT0Ns) / 1000000ull) : 0u;
        DGLOG("RageLT: DIAG FIRST TIMEOUT after %u DMA submits, %u ms after the first one; knobs: chunk %u, single-buffer %u, settle %u us, BUS_CNTL clear 0x%x set 0x%x\n",
              (unsigned)fDgSubmits, (unsigned)since, (unsigned)fDgChunk, (unsigned)fDgSingle, (unsigned)fDgSettleUs, (unsigned)fDgBusClr, (unsigned)fDgBusSet);
        setProperty("RQdgFirstTimeoutSubmits", (unsigned long long)fDgSubmits, 32); setProperty("RQdgFirstTimeoutMs", (unsigned long long)since, 32);
        dgSnapshot("FIRST TIMEOUT, before any recovery", true);
    }
    if (n <= 3u) { dgDumpOps(); dgStreamCheck(bf, tA, fDmaRingBus + bf * DMA_TABLE_STRIDE); }
    if (ab) { fDgDmaAborts++; fPCI->configWrite32(kIOPCIConfigCommand, (cmd32 & 0xffffu) | (ab << 16)); }
    if (n <= 20u || (n % 100u) == 0u)
        DGLOG("RageLT: DIAG DMA timeout #%u in %s after %u ms: engine %s, GUI_STAT 0x%x, table 0x%x (expected end 0x%x), TABLE_CMD 0x%x, BUS_CNTL 0x%x, PCI status 0x%x%s, submitted/completed fence %u/%u, %u descriptors\n",
              (unsigned)n, where, (unsigned)ms, busy ? "STILL BUSY" : "idle", (unsigned)gui, (unsigned)tbl, (unsigned)fDmaEnd, (unsigned)tcmd, (unsigned)bus, (unsigned)st, ab ? " (abort bits cleared)" : "",
              (unsigned)fFenceSubmitted, (unsigned)fFenceCompleted, (unsigned)fDmaNDesc);
    setProperty("RQdgDmaTimeouts", (unsigned long long)n, 32); setProperty("RQdgDmaBusyAtTimeout", (unsigned long long)fDgDmaBusy, 32);
    setProperty("RQdgPciAborts", (unsigned long long)fDgDmaAborts, 32); setProperty("RQdgLastTimeoutMs", (unsigned long long)ms, 32);
    if (n <= 3u) dgPublishReport();
}
#endif

#if RAGE_DIAG
/* ---- DIAGNOSTIC build 3: operation ring, stream integrity check, register/PCI/host-bridge snapshots, recovery ladder, PIO probe, tuning knobs ----------------------------------- */

/* print one diagnostic line (paced), and keep the first ~7 KB of all lines in fDgRep so the first-timeout report survives even if the kernel log buffer drops it */
void RageLTDevice::dgLog(const char *fmt, ...)
{
    char line[420]; va_list ap; uint32_t l;
    va_start(ap, fmt); vsnprintf(line, sizeof(line), fmt, ap); va_end(ap);
    IOLog("%s", line); IOSleep(15);
    l = strlen(line);
    if (fDgRep && fDgRepLen + l < 7600u) { bcopy(line, fDgRep + fDgRepLen, l); fDgRepLen += l; fDgRep[fDgRepLen] = 0; }
}
void RageLTDevice::dgPublishReport(void) { if (fDgRep && fDgRepLen) setProperty("RQdgReport", fDgRep); }

void RageLTDevice::dgOp(uint32_t kind, uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t i = fDgOpN++ & 15u;
    fDgOps[i][0] = (kind << 24) | (uint32_t)((dgNow() / 1000000ull) & 0xffffffu); fDgOps[i][1] = a; fDgOps[i][2] = b; fDgOps[i][3] = c;
}

void RageLTDevice::dgDumpOps(void)
{
    static const char *nm[8] = { "?", "dma-stream (bytes, descriptors, pairs)", "?", "upload-by-CPU (VRAM offset, bytes)", "upload-rows-by-CPU (VRAM offset, bytes)", "upload-by-system-transfer (VRAM offset, bytes, descriptors)", "?", "?" };
    uint32_t cnt = fDgOpN > 16u ? 16u : fDgOpN, i, first = fDgOpN - cnt, newest;
    if (!cnt) return;
    newest = fDgOps[(fDgOpN - 1u) & 15u][0] & 0xffffffu;
    DGLOG("RageLT: DIAG last %u operations before this timeout, oldest first (time = ms before the newest):\n", (unsigned)cnt);
    for (i = 0; i < cnt; i++) {
        uint32_t *o = fDgOps[(first + i) & 15u]; uint32_t k = o[0] >> 24;
        DGLOG("RageLT: DIAG   -%u ms  %s  0x%x 0x%x 0x%x\n", (unsigned)((newest - (o[0] & 0xffffffu)) & 0xffffffu), nm[k < 8u ? k : 0u], (unsigned)o[1], (unsigned)o[2], (unsigned)o[3]);
    }
}

/* walk the stream as the chip does (header dword with the burst length in bits 16.., then that many data dwords) and checksum it */
void RageLTDevice::dgStreamNote(volatile uint32_t *w, uint32_t n, uint32_t b, uint32_t bytes, uint32_t chunk)
{
    uint32_t i = 0, sum = 0, ok = 1, npk = 0;
    while (i < n) { uint32_t h = OSReadLittleInt32((void *)w, 4u * i); if ((h & 0xffffu) > 0x1ffu) ok = 0; i += 1u + (((h >> 16) & 0x1fu) + 1u); npk++; }
    if (i != n) ok = 0;
    for (i = 0; i < n; i++) sum = ((sum << 1) | (sum >> 31)) ^ OSReadLittleInt32((void *)w, 4u * i);
    fDgSum[b] = sum; fDgBytes[b] = bytes; fDgChunkUsed[b] = chunk; fDgParse[b] = ok; fDgNPk[b] = npk;
    if (!ok) { static uint32_t seen; if (seen++ < 5u) DGLOG("RageLT: DIAG: a built stream is NOT well-formed (packet walk ended at dword %u of %u)\n", (unsigned)i, (unsigned)n); }
}

void RageLTDevice::dgStreamCheck(uint32_t b, uint32_t ptr, uint32_t ringBase)
{
    volatile uint32_t *w = (volatile uint32_t *)(b ? fDmaCmdKva2 : fDmaCmdKva);
    uint32_t bytes = fDgBytes[b], n = bytes / 4u, i, sum = 0, chunk = fDgChunkUsed[b] ? fDgChunkUsed[b] : DMA_CHUNK, nd = fDmaNDesc;
    if (!bytes) return;
    dmaFlush((volatile uint8_t *)w, bytes);                                   /* drop our cached copy: the reads below come from memory, which is what the chip reads */
    for (i = 0; i < n; i++) sum = ((sum << 1) | (sum >> 31)) ^ OSReadLittleInt32((void *)w, 4u * i);
    DGLOG("RageLT: DIAG   stream (buffer %u): %u bytes = %u dwords in %u packets, descriptors of %u bytes; walked as register packets it is %s; memory re-read checksum 0x%x vs built 0x%x: %s\n",
          (unsigned)b, (unsigned)bytes, (unsigned)n, (unsigned)fDgNPk[b], (unsigned)chunk, fDgParse[b] ? "WELL-FORMED" : "NOT well-formed", (unsigned)sum, (unsigned)fDgSum[b], sum == fDgSum[b] ? "memory intact" : "MEMORY CHANGED");
    if (ptr >= ringBase && ptr <= ringBase + 16u * nd) {
        uint32_t k = (ptr - ringBase) / 16u;
        if (k < nd) {
            uint32_t di = (k * chunk) / 4u, h = 0, run = 0, lo, hi;
            for (i = 0; i < n; ) { h = OSReadLittleInt32((void *)w, 4u * i); run = ((h >> 16) & 0x1fu) + 1u; if (di < i + 1u + run) break; i += 1u + run; }
            if (di == i) DGLOG("RageLT: DIAG   the chip had taken %u descriptors and stalled fetching descriptor %u, which starts at dword %u: the HEADER of a packet (0x%x)\n", (unsigned)k, (unsigned)k, (unsigned)di, (unsigned)h);
            else DGLOG("RageLT: DIAG   the chip had taken %u descriptors and stalled fetching descriptor %u, which starts at dword %u: INSIDE a packet whose header (0x%x, %u data dwords) is dword %u, so a data dword %u comes first\n",
                       (unsigned)k, (unsigned)k, (unsigned)di, (unsigned)h, (unsigned)run, (unsigned)i, (unsigned)(di - i));
            lo = di >= 4u ? di - 4u : 0u; hi = di + 4u < n ? di + 4u : n;
            DGLOG("RageLT: DIAG   dwords %u..%u of the stream:", (unsigned)lo, (unsigned)(hi - 1u));
            for (i = lo; i < hi; i++) IOLog(" %08x", (unsigned)OSReadLittleInt32((void *)w, 4u * i));
            IOLog("\n");
        } else DGLOG("RageLT: DIAG   the chip had taken all %u descriptors of this stream\n", (unsigned)nd);
    } else DGLOG("RageLT: DIAG   table pointer 0x%x is OUTSIDE this stream's table (base 0x%x, %u descriptors): the chip's pointer was overwritten\n", (unsigned)ptr, (unsigned)ringBase, (unsigned)nd);
}

bool RageLTDevice::dgIdleNow(void) { return !(eng_rd(fRegs, MACH64_GUI_STAT) & MACH64_GUI_ACTIVE) && !(eng_rd(fRegs, MACH64_FIFO_STAT) & 0xffffu); }

void RageLTDevice::dgSnapshot(const char *tag, bool full)
{
    uint32_t bus = eng_rd(fRegs, MACH64_BUS_CNTL), i;
    DGLOG("RageLT: DIAG SNAPSHOT [%s]: BUS_CNTL 0x%x GEN_TEST_CNTL 0x%x MEM_CNTL 0x%x CRTC_GEN_CNTL 0x%x GUI_STAT 0x%x FIFO_STAT 0x%x SRC_CNTL 0x%x BM_GUI_TABLE 0x%x BM_SYSTEM_TABLE 0x%x BM_COMMAND 0x%x\n", tag,
          (unsigned)bus, (unsigned)eng_rd(fRegs, RAGE_R_GEN_TEST_CNTL), (unsigned)eng_rd(fRegs, RAGE_R_MEM_CNTL), (unsigned)eng_rd(fRegs, RAGE_R_CRTC_GEN_CNTL), (unsigned)eng_rd(fRegs, MACH64_GUI_STAT),
          (unsigned)eng_rd(fRegs, MACH64_FIFO_STAT), (unsigned)eng_rd(fRegs, MACH64_SRC_CNTL), (unsigned)eng_rd(fRegs, MACH64_BM_GUI_TABLE), (unsigned)eng_rd(fRegs, MACH64_BM_SYSTEM_TABLE), (unsigned)eng_rd(fRegs, 0x0188));
    DGLOG("RageLT: DIAG   BUS_CNTL fields (positions inferred from the register reference's diagram): DBL_RESYNC %u, BUS_MASTER_DIS %u, PCI_RD_RETRY_EN %u, PCI_WRT_RETRY_EN %u, RETRY_WS %u, MSTR_RD_MULT %u, MSTR_RD_LINE %u, MSTR_WS %u, MSTR_DISCONNECT_EN %u, WRT_BURST %u, READ_BURST %u\n",
          (unsigned)(bus & 1u), (unsigned)((bus >> 6) & 1u), (unsigned)((bus >> 14) & 1u), (unsigned)((bus >> 15) & 1u), (unsigned)((bus >> 16) & 15u), (unsigned)((bus >> 20) & 1u), (unsigned)((bus >> 21) & 1u),
          (unsigned)((bus >> 26) & 1u), (unsigned)((bus >> 28) & 1u), (unsigned)((bus >> 29) & 1u), (unsigned)((bus >> 30) & 1u));
    if (!full) return;
    for (i = 0; i < 0x40u; i += 16u)
        DGLOG("RageLT: DIAG   card PCI config 0x%02x: %08x %08x %08x %08x\n", (unsigned)i, (unsigned)fPCI->configRead32(i), (unsigned)fPCI->configRead32(i + 4u), (unsigned)fPCI->configRead32(i + 8u), (unsigned)fPCI->configRead32(i + 12u));
    {
        IOPCIBridge *br = OSDynamicCast(IOPCIBridge, fPCI->getProvider());
        if (br) {
            IOPCIAddressSpace sp; uint32_t id, o;
            bzero(&sp, sizeof(sp));                                           /* bus 0, device 0, function 0: the host bridge (Grackle on a Lombard, UniNorth on the MDD) */
            id = br->configRead32(sp, 0);
            DGLOG("RageLT: DIAG   host bridge 0:0.0: id 0x%08x, command/status 0x%08x, class/rev 0x%08x\n", (unsigned)id, (unsigned)br->configRead32(sp, 4), (unsigned)br->configRead32(sp, 8));
            if ((id & 0xffffu) == 0x1057u) {                                   /* Motorola MPC106 (Grackle): PCI/memory configuration and error registers */
                for (o = 0x70; o <= 0x7c; o += 16u) DGLOG("RageLT: DIAG   Grackle 0x%02x: %08x %08x %08x %08x\n", (unsigned)o, (unsigned)br->configRead32(sp, o), (unsigned)br->configRead32(sp, o + 4u), (unsigned)br->configRead32(sp, o + 8u), (unsigned)br->configRead32(sp, o + 12u));
                for (o = 0xa0; o <= 0xfc; o += 16u) DGLOG("RageLT: DIAG   Grackle 0x%02x: %08x %08x %08x %08x\n", (unsigned)o, (unsigned)br->configRead32(sp, o), (unsigned)br->configRead32(sp, o + 4u), (unsigned)br->configRead32(sp, o + 8u), (unsigned)br->configRead32(sp, o + 12u));
            }
        } else DGLOG("RageLT: DIAG   host bridge: the card's provider is not an IOPCIBridge\n");
    }
}

/* Called right after the driver's own engine reset in the timeout path (first 3 timeouts, then every 50th).  Did the reset really recover the chip?  If not, try stronger steps one at a time and say which one works. */
void RageLTDevice::dgAfterReset(void)
{
    uint32_t n = fDgDmaTimeouts, bus, gt; bool ok;
    if (!(n <= 3u || (n % 50u) == 0u)) return;
#define DG_STEP(num, label) do { ok = dgIdleNow() && !(RAGE_DG_FORCE_LADDER && (num) < 5); DGLOG("RageLT: DIAG RECOVER step %d (%s): GUI_STAT 0x%x FIFO_STAT 0x%x BM_GUI_TABLE 0x%x BUS_CNTL 0x%x -> %s\n", num, label, \
        (unsigned)eng_rd(fRegs, MACH64_GUI_STAT), (unsigned)eng_rd(fRegs, MACH64_FIFO_STAT), (unsigned)eng_rd(fRegs, MACH64_BM_GUI_TABLE), (unsigned)eng_rd(fRegs, MACH64_BUS_CNTL), ok ? "engine idle" : "STILL BUSY"); } while (0)
    DG_STEP(0, "the driver's own reset");
    if (!ok) {
        bus = eng_rd(fRegs, MACH64_BUS_CNTL);                                  /* 1: the same reset with long settle times */
        eng_wr(fRegs, MACH64_BUS_CNTL, bus | MACH64_BUS_MASTER_DIS); IODelay(5000);
        gt = eng_rd(fRegs, RAGE_R_GEN_TEST_CNTL); eng_wr(fRegs, RAGE_R_GEN_TEST_CNTL, gt & ~(1u << 8)); IODelay(5000); eng_wr(fRegs, RAGE_R_GEN_TEST_CNTL, gt | (1u << 8)); IODelay(5000);
        eng_wr(fRegs, MACH64_BUS_CNTL, eng_rd(fRegs, MACH64_BUS_CNTL) | 0x00a00000u); eng_wr(fRegs, MACH64_SRC_CNTL, 0); eng_wr(fRegs, MACH64_BUS_CNTL, bus); IODelay(5000);
        DG_STEP(1, "GUI reset again with 5 ms settle times");
    }
    if (!ok) {                                                                 /* 2: BUS_MSTR_RESET and BUS_FLUSH_BUF, both one-shot bits of BUS_CNTL (register reference 4.1.3) */
        eng_wr(fRegs, MACH64_BUS_CNTL, eng_rd(fRegs, MACH64_BUS_CNTL) | (1u << 1) | (1u << 2)); IODelay(5000);
        DG_STEP(2, "BUS_MSTR_RESET + BUS_FLUSH_BUF");
    }
    if (!ok) {                                                                 /* 3: the card's PCI bus-master enable off and on */
        uint32_t cmd = fPCI->configRead32(kIOPCIConfigCommand) & 0xffffu;
        fPCI->configWrite32(kIOPCIConfigCommand, cmd & ~4u); IODelay(5000); fPCI->configWrite32(kIOPCIConfigCommand, cmd); IODelay(5000);
        DG_STEP(3, "PCI command register: bus master off, then on");
    }
    if (!ok) {                                                                 /* 4: point the descriptor table register back at the ring */
        eng_wr(fRegs, MACH64_BM_GUI_TABLE_CMD, fDmaRingBus | MACH64_CIRCULAR_BUF_SIZE_16KB); eng_wr(fRegs, MACH64_SRC_CNTL, 0); IODelay(5000);
        DG_STEP(4, "BM_GUI_TABLE_CMD re-pointed at the ring, SRC_CNTL 0");
    }
    if (!ok) {                                                                 /* 5: reset + the full engine context, as at start-up */
        (void)eng_reset(fRegs, 1); eng_init_context(fRegs, 8); eng_wq(fRegs, 0x0304, 0); IODelay(5000);
        DG_STEP(5, "full engine re-initialisation");
    }
    if (!ok) DGLOG("RageLT: DIAG RECOVER: none of the steps brought the engine back\n");
#undef DG_STEP
    dgPioProbe();
    if (n <= 3u) { dgSnapshot("after the recovery attempts", false); dgPublishReport(); }
    eng_wr(fRegs, MACH64_BUS_CNTL, fDmaSaveBus);
}

/* After a timeout: does a register write through the FIFO (what the PIO path does) still get through and does the engine go idle? */
void RageLTDevice::dgPioProbe(void)
{
    uint32_t old = eng_rd(fRegs, MACH64_DP_FRGD_CLR), i, rb, drained = 0;
    eng_wr(fRegs, MACH64_DP_FRGD_CLR, 0x5a5aa5a5u);
    for (i = 0; i < 20000u; i++) if (!(eng_rd(fRegs, MACH64_FIFO_STAT) & 0xffffu)) { drained = 1; break; }
    rb = eng_rd(fRegs, MACH64_DP_FRGD_CLR);
    { int idle = eng_wait_idle(fRegs) == 0;
      eng_wr(fRegs, MACH64_DP_FRGD_CLR, old);
      DGLOG("RageLT: DIAG PIO PROBE: a register write through the FIFO %s (after %u reads), read back 0x%x (%s), engine %s afterwards\n",
            drained ? "drained" : "did NOT drain", (unsigned)i, (unsigned)rb, rb == 0x5a5aa5a5u ? "correct" : "WRONG", idle ? "idle" : "STILL BUSY"); }
}

void RageLTDevice::dgKnob(uint32_t key, uint32_t value)
{
    switch (key) {
    case 20: if (value >= 8u && value <= DMA_CHUNK && !(value & 7u)) fDgChunk = value; break;         /* descriptor size in bytes (multiple of 8) */
    case 21: fDgSingle = value ? 1u : 0u; break;                                                       /* one command buffer instead of two */
    case 22: fDgSettleUs = value > 10000u ? 10000u : value; break;                                      /* microseconds between the stream being built and the kick */
    case 23: fDgBusClr = value & 0x000fc001u; break;                                                   /* BUS_CNTL bits to clear while a stream runs (only bit 0 and bits 14..19 are allowed) */
    case 24: fDgBusSet = value & 0x000fc001u; break;                                                   /* BUS_CNTL bits to set while a stream runs */
    }
    dgPublishKnobs();
}

void RageLTDevice::dgPublishKnobs(void)
{
    setProperty("RQdgKnobChunk", (unsigned long long)fDgChunk, 32); setProperty("RQdgKnobSingleBuffer", (unsigned long long)fDgSingle, 32); setProperty("RQdgKnobSettleUs", (unsigned long long)fDgSettleUs, 32);
    setProperty("RQdgKnobBusClr", (unsigned long long)fDgBusClr, 32); setProperty("RQdgKnobBusSet", (unsigned long long)fDgBusSet, 32); setProperty("RQdgSubmits", (unsigned long long)fDgSubmits, 32);
}
#endif
