/* kext/RageLTDevice.cpp - Phase 1 skeleton.
 * Attaches to the Rage LT Pro, maps BAR0 uncached, builds the VRAM bookkeeping.  It reads and writes NO chip register in start():
 * a PPC read of an un-initialised chip blocks the CPU forever (docs/memory-map.md 6), so the chip is only touched once a later phase
 * establishes that the boot init (RageStubFB on the G4, Apple's ATY,264LTPro on the Lombard) has run.  No floating point anywhere. */
#include "RageLTDevice.h"
#include "RageLTChain.h"
#include "RageLTSurfaceClient.h"
#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>
#include <ppc/proc_reg.h>      /* eieio */
#include <kern/clock.h>
#include "RageLTLogClient.h"
#include "RageLTGLClient.h"
#include "RageLTPhase.h"
#include "RageLT2DClient.h"

#define super ATIRagePro
OSDefineMetaClassAndAbstractStructors(ATIRagePro, IOAccelerator)
OSDefineMetaClassAndStructors(RageLTDevice, ATIRagePro)

#define LOG(...) IOLog("RageLT: " __VA_ARGS__)

bool RageLTDevice::start(IOService *provider)
{
    if (!super::start(provider)) return false;
    setName("ATIRagePro");                       /* the framebuffer's IOAccelTypes path names this node (the stock accelerator has the same name); before modeStart publishes the path */
    fPCI = OSDynamicCast(IOPCIDevice, provider);
    if (!fPCI) return false;

    fPCI->setMemoryEnable(true);                 /* config-space command bits only; no chip access */
    {   /* B2 evidence (read-only, config space cannot hang): status/command, capability list (ID chain), PM capability and control/status */
        uint16_t st = fPCI->configRead16(kIOPCIConfigStatus), cmd = fPCI->configRead16(kIOPCIConfigCommand); uint8_t ptr = (st & 0x10) ? (uint8_t)(fPCI->configRead8(0x34) & 0xfc) : 0; int hops = 0;
        LOG("PCI: command 0x%x status 0x%x capabilities-list %s\n", cmd, st, (st & 0x10) ? "present" : "absent");
        while (ptr && hops++ < 8) { uint8_t id = fPCI->configRead8(ptr), nx = (uint8_t)(fPCI->configRead8(ptr + 1) & 0xfc); LOG("PCI: capability at 0x%x id 0x%x%s next 0x%x\n", ptr, id, id == 1 ? " (power management)" : id == 2 ? " (AGP)" : "", nx);
            if (id == 1) LOG("PCI: PM capabilities 0x%x control/status 0x%x\n", fPCI->configRead16(ptr + 2), fPCI->configRead16(ptr + 4));
            ptr = nx; }
    }
    fFB = fPCI->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!fFB) { LOG("no BAR0\n"); return false; }
    fFB->retain();
    fMap = fFB->map(kIOMapInhibitCache);          /* registers must never be cached on PPC */
    if (!fMap) { LOG("BAR0 map failed\n"); return false; }
    fWCMap = 0; fVsync = RAGE_VSYNC_DEFAULT; fVsyncCalls = fVsyncInVbl = fVsyncTimeouts = fVsyncSleeps = 0; fVsyncMarginUs = 2500; fVsyncNs = 0; fUpdT0 = 0; fUpdL0 = fUpdY0 = fUpdY1 = fUpdOpen = fUpdN = fUpdX = fUpdS = fUpdMaxUs = fUpdRing = 0; { int q; for (q = 0; q < 6; q++) fUpdHist[q] = 0; }
#if RAGE_VRAM_WC
    fWCMap = fFB->map(kIOMapWriteCombineCache);   /* data stores only; falls back to fMap if refused */
    LOG("VRAM write-combine mapping for uploads: %s\n", fWCMap ? "on" : "refused");
#endif
    fRegs = (volatile uint8_t *)(fMap->getVirtualAddress() + MACH64_REG_WINDOW);

    fLock = IOLockAlloc();
    if (!fLock) return false;
#if RAGE_FEAT_PANIC_LOG
    fLog = (struct rage_log *)IOMalloc(sizeof(struct rage_log));
    fLogLock = IOSimpleLockAlloc();
    if (!fLog || !fLogLock) { LOG("no memory for the event ring\n"); return false; }
    rage_log_init(fLog);
#endif
    rage_vram_init(&fVram); fDeadN = 0; fBindClock = 0; fLastBindNs = 0;
    fScratch = 0x770000u;          /* first word of the reserved top block (never engine-written): rewritten with its own value to flush the engine cache */
    fNextOwner = 1;
    { uint32_t k; for (k = 0; k < RAGE_MAX_SURF; k++) fSurf[k].used = 0; }
    fEngineLive = false;
    fRefused = 0;
    fDispReserved = false;
    { uint32_t k; for (k = 0; k < RAGE_MAX_CTX; k++) fCtx[k].owner = 0; }
    fFenceSubmitted = fFenceCompleted = 0;
    fQuadU = fQuadV = fQuadX = 0; fQuadBlend = false; fQuadTcXor = fQuadScXor = 0; fOvlOwner = fOvlPitch = fOvlH = fOvlBpp = fOvlOff = fOvlU = fOvlV = fOvlYuv = 0; fOvlSrcW = fOvlSrcH = 0; fOvlKeyed = fOvlDx = fOvlDy = fOvlDw = fOvlDh = 0;
    fScatterUp = false; fXferOverGui = false; fXferLastFb = fXferLastSt = 0; fXferTabBytes = 0; fPend = 0; fPendN = 0; fXferNoIdle = false; fMcDma = false; fDmaCmd = fDmaCmd2 = fDmaRing = 0; fDmaCur = 0; fDmaOk = fDmaUse = fDmaPending = false;
    (void)dmaInit();
    modeStart();

    logEvent(RAGE_EV_START, 0, RAGE_FEATURE_BITS, 0, 0, 0, 0);
    fPhase = 0; fPhaseSeq = 0; fWdStop = false; fWdDone = false;
#if RAGE_HANG_WATCHDOG
    if (!IOCreateThread((IOThreadFunc)&RageLTDevice::wdThunk, this)) fWdDone = true;
#else
    fWdDone = true;                                                  /* no watchdog thread in a release build */
#endif
    setProperty("RageLTFeatures", (unsigned long long)RAGE_FEATURE_BITS, 32);
    LOG("attached (skeleton, dormant): BAR0 %lu MB, engine off, no register access\n", (unsigned long)(fMap->getLength() >> 20));
    setProperty("IOAccelRevision", (unsigned long long)2, 32);
    registerService();
    return true;
}

/* Hang watchdog.  Runs on whichever CPU is free; touches NO chip register (a stalled bus access would stall it too). */
void RageLTDevice::wdThunk(void *p) { ((RageLTDevice *)p)->wdRun(); }
void RageLTDevice::wdRun(void)
{
    uint32_t busy = 0, lastSeq = 0xffffffffu, tick = 0;
    while (!fWdStop) {
        IOSleep(500); tick++;
        if (fWdStop || !fLock) break;
        if (IOLockTryLock(fLock)) { IOLockUnlock(fLock); busy = 0; lastSeq = 0xffffffffu; continue; }
        if (fPhaseSeq != lastSeq) { lastSeq = fPhaseSeq; busy = 1; continue; }      /* the holder is making progress: restart the count */
        busy++;
        if (busy == 6 || busy == 12 || busy == 20) {
            uint32_t fl = (fEngineLive ? 1u : 0u) | (fDmaPending ? 2u : 0u) | (fGuiPending ? 4u : 0u) | (fXferPending ? 8u : 0u) | (fPendN ? 16u : 0u) | ((fModeGen & 1u) ? 32u : 0u);
            logEvent(RAGE_EV_ERROR, 0, 0xdd010000u | (fPhase & 0xffffu), fFenceSubmitted, fFenceCompleted, fl, busy);
            logEvent(RAGE_EV_ERROR, 0, 0xdd020000u, fPhaseSeq, (uint32_t)(uintptr_t)fLock, tick, 0);
        }
        if (busy == 24) panic("RageLT watchdog: fLock held 12 s with no progress, phase %u fence %u/%u", (unsigned)fPhase, (unsigned)fFenceSubmitted, (unsigned)fFenceCompleted);
    }
    fWdDone = true;
}

void RageLTDevice::stop(IOService *provider)
{
    fWdStop = true; { uint32_t k; for (k = 0; k < 40 && !fWdDone; k++) IOSleep(100); }
    modeStop();
    if (fEngineLive) { IOLockLock(fLock); (void)dmaWait(); IOLockUnlock(fLock); }
    fEngineLive = false;
    logEvent(RAGE_EV_STOP, 0, 0, 0, 0, 0, 0);
    super::stop(provider);
}

void RageLTDevice::free(void)
{
    dmaFree();
    if (fWCMap) { fWCMap->release(); fWCMap = 0; }
    if (fMap) { fMap->release(); fMap = 0; }
    if (fFB)  { fFB->release();  fFB = 0; }
    if (fLock) { IOLockFree(fLock); fLock = 0; }
#if RAGE_FEAT_PANIC_LOG
    if (fLogLock) { IOSimpleLockFree(fLogLock); fLogLock = 0; }
    if (fLog) { IOFree(fLog, sizeof(struct rage_log)); fLog = 0; }
#endif
    super::free();
}

uint32_t RageLTDevice::newOwner(void)
{
    uint32_t o;
    IOLockLock(fLock);
    o = fNextOwner++;
    if (fNextOwner == 0) fNextOwner = 1;          /* 0 is the reserved owner */
    IOLockUnlock(fLock);
    logEvent(RAGE_EV_OWNER_NEW, o, 0, 0, 0, 0, 0);
    return o;
}

void RageLTDevice::releaseOwner(uint32_t owner)
{
    uint32_t n;
    IOLockLock(fLock);
    if (fEngineLive && (fDmaPending || g_ch_dw)) (void)dmaWait();            /* the engine may still be drawing into memory that is about to be reused */
    { struct rage_ctx *c = ctxFor(owner, false); if (c) c->owner = 0; }
    if (fOvlOwner && fOvlOwner == owner) { (void)ovlDisableLocked(); fOvlOwner = 0; }          /* the scaler must stop reading this client's VRAM before it is freed */
    if (fEngineLive) (void)idleWait();                          /* stock drains the engine before the client's memory is released */
    n = rage_vram_free_owner(&fVram, owner);
    IOLockUnlock(fLock);
    logEvent(RAGE_EV_OWNER_FREE, owner, n, 0, 0, 0, 0);
}

uint32_t RageLTDevice::reclaimClock(void)
{
    AbsoluteTime t; uint64_t ns;
    clock_get_uptime(&t); absolutetime_to_nanoseconds(t, &ns);
    return rage_vram_reclaim_clock(fBindClock, ns > fLastBindNs ? ns - fLastBindNs : 0);
}

IOReturn RageLTDevice::vramAlloc(uint32_t owner, uint32_t length, uint32_t align, uint32_t *offset, uint32_t *epoch)
{
    int rc; uint32_t flags = 0, nv = 0, k; struct rage_vram_victim vic[RAGE_RECLAIM_MAXV];
    if (align & RAGE_ALLOC_TEXTURE) { flags = RAGE_VX_TEXTURE; align &= ~RAGE_ALLOC_TEXTURE; }
    IOLockLock(fLock);
    if (flags && !ctxFor(owner, true)) flags = 0;                /* no context slot (all 16 in use): the block is simply not reclaimable */
    rc = rage_vram_alloc_ex(&fVram, length, align, owner, flags, fBindClock, offset);
    if (rc && fDeadN && fEngineLive && chipLive() && !idleWait())        /* room may be held by freed blocks: release them before evicting anybody */
        rc = rage_vram_alloc_ex(&fVram, length, align, owner, flags, fBindClock, offset);
    nv = 0;
    if (rc && rage_vram_plan_reclaim_ex(&fVram, length, align, owner, reclaimClock(), RAGE_RECLAIM_GRACE, vic, RAGE_RECLAIM_MAXV, &nv, flags == 0) != 0) nv = 0;
    if (rc && !nv && flags == 0 && rage_vram_plan_reclaim_ex3(&fVram, length, align, owner, reclaimClock(), RAGE_RECLAIM_GRACE, vic, RAGE_RECLAIM_MAXV, &nv, 1, 0) != 0) nv = 0;     /* second pass for a target: own textures of any age */
    /* Last resort: refusing is worse than taking a texture another client bound a moment ago.  The grace window only limits thrash; safety comes from the drain below and from the
     * epoch protocol (the victim's next batch is refused and replayed).  The window counts submits, so a client that batches more keeps its textures 'fresh' longer
     * (measured: Sonic R refused 512 KB with 1.2-1.7 MB of the compositor's textures inside the window). */
    if (rc && !nv && rage_vram_plan_reclaim_ex3(&fVram, length, align, owner, reclaimClock(), 0u, vic, RAGE_RECLAIM_MAXV, &nv, flags == 0, 0) != 0) nv = 0;
    if (rc && nv) {      /* a non-texture block (compose target, Z) may also displace the owner's own cold textures */
        /* Take cold texture blocks from other contexts (docs/re-notes/qe-vram-reclaim-design.md 3.2).  Drain the engine first, exactly as vramFree does: a queued
         * batch may still read a victim.  Each victim owner's epoch moves and its bindings into the span are cleared, so nothing it submits later reads freed VRAM. */
        if (fEngineLive && chipLive()) (void)idleWait();
        for (k = 0; k < nv; k++) {
            struct rage_ctx *c = ctxFor(vic[k].owner, false); uint32_t t;
            (void)rage_vram_free(&fVram, vic[k].off, vic[k].owner);
            if (c) {
                for (t = 0; t < 12u; t++) if ((c->tex_set & (1u << t)) && c->tex_off[t] >= vic[k].off && c->tex_off[t] - vic[k].off < vic[k].len) c->tex_set &= ~(1u << t);
                if (k == 0 || vic[k - 1].owner != vic[k].owner) c->epoch++;      /* once per owner per reclaim (victims are sorted by offset; an owner may reappear: an extra bump is harmless) */
            }
            logEvent(RAGE_EV_VRAM_FREE, vic[k].owner, vic[k].off, 2u, owner, 0, 0);    /* a = 2: reclaimed by `owner` */
        }
        rc = rage_vram_alloc_ex(&fVram, length, align, owner, flags, fBindClock, offset);
    }
    if (epoch) { struct rage_ctx *ec = ctxFor(owner, false); *epoch = ec ? ec->epoch : 0; }
    if (rc) {                                                   /* snapshot of how full VRAM was: free bytes and the biggest contiguous gap */
        uint32_t i, prev = 0, fr = 0, big = 0;
        for (i = 0; i <= fVram.n; i++) { uint32_t e = i < fVram.n ? fVram.e[i].off : RAGE_VRAM_USABLE_END; if (e > prev) { fr += e - prev; if (e - prev > big) big = e - prev; } if (i < fVram.n) prev = fVram.e[i].off + fVram.e[i].len; }
        fDiagAllocFail++; if (length >= 0x100000u) fDiagSurfFail++;     /* display-sized: a Quartz Extreme compose target or Z buffer that did not fit */
        IOLockUnlock(fLock);
        publishDiag(length, fr, big);
        logEvent(RAGE_EV_VRAM_ALLOC, owner, length, align, 0xffffffffu, 1u, nv);
        return kIOReturnNoSpace;
    }
    IOLockUnlock(fLock);
    logEvent(RAGE_EV_VRAM_ALLOC, owner, length, align, rc ? 0xffffffffu : *offset, rc ? 1u : 0u, nv);
    return rc ? kIOReturnNoSpace : kIOReturnSuccess;
}

IOReturn RageLTDevice::vramFree(uint32_t owner, uint32_t offset, uint32_t epoch)
{
    int rc;
    IOLockLock(fLock);
    if (epoch != RAGE_EPOCH_ANY) { struct rage_ctx *c = ctxFor(owner, false); if (c && c->epoch != epoch) { IOLockUnlock(fLock); return kIOReturnNotReady; } }   /* stale: the offset may now belong to another of this owner's blocks */
    /* A held or running stream, a present, fill or draw may still be reading or writing this block, so it cannot be reused yet.  Waiting here for that
     * made every texture delete drain the chip: the block is only marked dead, and idleWait() releases it once everything queued has finished. */
    if (fOvlOwner && fOvlOwner == owner && (fOvlOff == offset || (fOvlYuv && (fOvlU == offset || fOvlV == offset)))) {   /* the scaler must stop reading a block before it is freed */
        if (fEngineLive && chipLive()) (void)idleWait();
        (void)ovlDisableLocked(); fOvlOwner = 0;
        rc = rage_vram_free(&fVram, offset, owner);
    } else if (fEngineLive && chipLive()) {
        rc = rage_vram_kill(&fVram, offset, owner);
        if (!rc) fDeadN++;
    } else
        rc = rage_vram_free(&fVram, offset, owner);
    IOLockUnlock(fLock);
    logEvent(RAGE_EV_VRAM_FREE, owner, offset, rc ? 1u : 0u, 0, 0, 0);
    return rc ? kIOReturnBadArgument : kIOReturnSuccess;
}

/* RAGE_GL_TEX_BLOCKS: the caller's texture-class blocks (ascending offsets) and its epoch, read in one lock hold, so the list and the epoch agree. */
IOReturn RageLTDevice::texBlocks(uint32_t owner, uint32_t *list, uint32_t cap, uint32_t *count, uint32_t *epoch)
{
    uint32_t i, n = 0; struct rage_ctx *c;
    IOLockLock(fLock);
    for (i = 0; i < fVram.n; i++)
        if (fVram.e[i].owner == owner && (fVram.e[i].flags & RAGE_VX_TEXTURE)) { if (n < cap) list[n] = fVram.e[i].off; n++; }
    c = ctxFor(owner, false);
    *epoch = c ? c->epoch : 0;
    IOLockUnlock(fLock);
    *count = n;
    return n > cap ? kIOReturnNoSpace : kIOReturnSuccess;
}

/* ---- RAGE_FEAT_PANIC_LOG ---- */
#if RAGE_FEAT_PANIC_LOG
void RageLTDevice::logEvent(uint32_t id, uint32_t owner, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4)
{
    uint32_t sec = 0, usec = 0; IOInterruptState s;
    if (!fLog || !fLogLock) return;
    clock_get_system_microtime(&sec, &usec);
    s = IOSimpleLockLockDisableInterrupt(fLogLock);
    rage_log_put(fLog, sec * 1000u + usec / 1000u, id, owner, a0, a1, a2, a3, a4);
    IOSimpleLockUnlockEnableInterrupt(fLogLock, s);
}

IOReturn RageLTDevice::logInfo(uint32_t *head, uint32_t *capacity, uint32_t *refused, uint32_t *features)
{
    IOInterruptState s;
    if (!fLog) return kIOReturnNotReady;
    s = IOSimpleLockLockDisableInterrupt(fLogLock);
    *head = fLog->head;
    IOSimpleLockUnlockEnableInterrupt(fLogLock, s);
    *capacity = RAGE_LOG_ENTRIES; *refused = fRefused; *features = RAGE_FEATURE_BITS;
    return kIOReturnSuccess;
}

IOReturn RageLTDevice::logRead(uint32_t fromSeq, struct rage_log_read_out *out)
{
    IOInterruptState s; uint32_t i;
    if (!fLog) return kIOReturnNotReady;
    for (i = 0; i < sizeof *out / 4; i++) ((uint32_t *)out)[i] = 0;
    s = IOSimpleLockLockDisableInterrupt(fLogLock);                 /* copies at most 31 x 32 bytes: short */
    out->count = rage_log_read(fLog, fromSeq, out->ev, RAGE_LOG_READ_EVENTS, &out->lost);
    out->head = fLog->head;
    IOSimpleLockUnlockEnableInterrupt(fLogLock, s);
    out->capacity = RAGE_LOG_ENTRIES;
    return kIOReturnSuccess;
}

#else
void RageLTDevice::logEvent(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {}
IOReturn RageLTDevice::logInfo(uint32_t *, uint32_t *, uint32_t *, uint32_t *) { return kIOReturnUnsupported; }
IOReturn RageLTDevice::logRead(uint32_t, struct rage_log_read_out *) { return kIOReturnUnsupported; }
#endif

IOReturn RageLTDevice::newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler)
{
    IOUserClient *c;
    if (type == RAGE_CLIENT_LOG && RAGE_FEAT_PANIC_LOG) c = new RageLTLogClient;
    else if (type == RAGE_CLIENT_GL) c = new RageLTGLClient;
    else if (type == kIOAccelSurfaceClientType) c = new RageLTSurfaceClient;
#if RAGE_FEAT_2D_GA
    else if (type == 2) c = new RageLT2DClient;                 /* stock type 2 = the 2D context (ATIR32DContext) */
#endif
    else return kIOReturnUnsupported;
    if (!c) return kIOReturnNoMemory;
    /* As IOService::newUserClient does: a client that attached but failed to start must be DETACHED before the release.  Released while still attached it stayed linked into this device's
     * registry child set (a half-started entry, fDev = 0), and anything that walks the registry (IOServiceGetMatchingServices at every application launch) meets it. */
    if (!c->initWithTask(owningTask, securityID, type)) { c->release(); return kIOReturnError; }
    if (!c->attach(this)) { c->release(); return kIOReturnError; }
    if (!c->start(this)) { c->detach(this); c->release(); return kIOReturnError; }
    *handler = c;
    return kIOReturnSuccess;
}

/* Failure counters for intermittent Quartz Extreme glitches (a window drawn white after a mode change): readable from ioreg without a debugger.  RQfail = the last failed VRAM allocation
 * {request length, free bytes, biggest gap}; the counters are allocation failures, refused-stale submits, submits refused because the context had no target, and blocks revoked by a mode change. */
void RageLTDevice::publishDiag(uint32_t allocLen, uint32_t freeBytes, uint32_t bigGap)
{
    if (allocLen) {
        static uint32_t nlog;
        setProperty("RQfailLen", (unsigned long long)allocLen, 32); setProperty("RQfailFree", (unsigned long long)freeBytes, 32); setProperty("RQfailGap", (unsigned long long)bigGap, 32);
        if (nlog++ < 20u) IOLog("RageLT: VRAM alloc failed: %u bytes wanted, %u free, biggest gap %u (failure #%u)\n", (unsigned)allocLen, (unsigned)freeBytes, (unsigned)bigGap, (unsigned)fDiagAllocFail);
    }
    setProperty("RQsurfFail", (unsigned long long)fDiagSurfFail, 32); setProperty("RQallocFail", (unsigned long long)fDiagAllocFail, 32); setProperty("RQstale", (unsigned long long)fDiagStale, 32);
    setProperty("RQnotReady", (unsigned long long)fDiagNotReady, 32); setProperty("RQrevoked", (unsigned long long)fDiagRevoked, 32);
}
