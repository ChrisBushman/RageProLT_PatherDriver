/* kext/RageLTDevice.h - the chip: PCI attach, BAR0 map, VRAM bookkeeping, validated command submission (design 3.1). */
#ifndef RAGELTDEVICE_H
#define RAGELTDEVICE_H

#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/graphics/IOAccelerator.h>
#include <IOKit/graphics/IOAccelSurfaceConnect.h>
#include "features.h"
#include "rage_vram.h"
#include "rage_pm.h"
#include "rage_abi.h"

/* Per-client drawing context (design 3.1 RageLTEngine).  The KERNEL owns all of it: a client can only ask for values that are checked against what it
 * owns, and the scissor is always clamped to the target, so the hardware clip (proven, design 11.11-11.12) contains every primitive. */
struct rage_ctx {
    uint32_t owner;                    /* 0 = slot free */
    uint32_t tgt_off, tgt_pitch, tgt_bpp, tgt_w, tgt_h;   /* tgt_bpp 0 = no target set */
    uint32_t tgt_y0, tgt_y1;           /* rows [y0, y1) of the target exist in VRAM and are the only ones the context may touch; a normal target has 0 and tgt_h.  A band target (setRenderTargetBand) has tgt_off = the real start - y0 rows */
    uint32_t tgt_scan;                 /* the target IS the live display block (setScanoutTarget): present/swap are no-ops/refused */
    uint32_t tgt_555;                  /* 16 bpp target is ARGB1555 (the scanout is 15 bit) rather than RGB565; fixed when the target is set */
    uint32_t sc_l, sc_r, sc_t, sc_b;
    uint32_t z_off, z_pitch, z_set;
    uint32_t epoch;                    /* reclaim epoch: bumped whenever another context reclaims one of this owner's texture blocks (qe-vram-reclaim-design.md 3.3) */
    uint32_t tex_off[12], tex_set, tex_fmt, tex2_fmt;   /* TEX_0..10_OFF, SECONDARY_TEX_OFF (index 11); tex_set = bitmask of bound ones; texel formats (DP_PIX_WIDTH) */
};
#define RAGE_MAX_CTX 16u
#define RAGE_MAX_FB  4u

/* One WindowServer surface (RageLTSurfaceClient, client type 0): id and mode from set_id_mode, bounds and visible rectangles from set_shape. */
#define RAGE_MAX_SURF  32u
#define RAGE_SURF_RECTS 24u
struct rage_surface {
    uint32_t used, id, mode, gen;          /* gen increments on every shape change */
    IOAccelBounds bounds;                  /* unclipped surface rectangle in device coordinates */
    uint32_t nrects;                       /* 0 = the bounds are the visible rectangle */
    IOAccelBounds rects[RAGE_SURF_RECTS];
    IOAccelBounds *rgn;                    /* the FULL visible region of the last set_shape (rgnN rectangles, device coordinates), IOMalloc'd; 0 = none stored (also when it exceeded RAGE_SURF_RGN_MAX) */
    uint32_t rgnN;                         /* rectangles in rgn; rgnAll = the bounds are the visible rectangle (set_shape sent no rectangles) */
    uint32_t rgnAll;
};
#define RAGE_SURF_RGN_MAX 512u

struct rage_display { uint32_t base, pitch_px, w, h, bpp, depth; };   /* live scanout as read from the CRTC (kernel-owned copy) */

/* The stock ATIRageProGA plugin's Start does IOObjectConformsTo(accelerator, "ATIRagePro") and fails with 0x2c7 otherwise (ga-2d-client-decode.md); that tests the CLASS chain,
 * not the registry name, so the chain contains a class literally named ATIRagePro (it cannot coexist with the stock kext's metaclass of that name: the installer sets stock aside). */
class ATIRagePro : public IOAccelerator
{
    OSDeclareAbstractStructors(ATIRagePro)
};

struct rage2d_op;

class RageLTDevice : public ATIRagePro
{
    OSDeclareDefaultStructors(RageLTDevice)

    IOPCIDevice         *fPCI;
    IODeviceMemory      *fFB;          /* BAR0: 8 MB VRAM + the register file in its top 2 KB */
    IOMemoryMap         *fMap;
    /* QE update timing probe (beam vs dirty rectangle): start = shape set, end = flush after the engine is idle */
    uint64_t            fUpdT0; uint32_t fUpdL0, fUpdY0, fUpdY1, fUpdOpen, fUpdN, fUpdX, fUpdS, fUpdMaxUs, fUpdHist[6], fUpdRing;
    void                updBegin(int32_t y0, int32_t h);
    void                updEnd(void);
    uint32_t            fVsync, fVsyncCalls, fVsyncInVbl, fVsyncTimeouts, fVsyncSleeps, fVsyncMarginUs; uint64_t fVsyncNs;   /* v-sync experiment (RAGE_GL_CONFIG key 9: 0 off, 1 poll for the start of vertical blank before a present) */
    void                vsyncWait(void);                  /* fLock held */
    IOMemoryMap         *fWCMap;            /* RAGE_VRAM_WC (default 1, config/features.h): second, write-combined mapping of VRAM used only for vramCopyIn's data stores; registers stay in fMap */
    volatile uint8_t      *fRegs;        /* BAR0 + 0x7FF800: real register byte offsets 0..0x7FC */
    IOLock              *fLock;
    struct rage_vram     fVram;        /* the only VRAM allocator (design 3.1) */
    uint32_t               fNextOwner;
    bool                 fEngineLive;  /* false until a later phase turns the engine on; the validated write path is dormant until then */
    uint32_t               fRefused;     /* batches refused by the guard (diagnostic) */
    uint32_t               fDiagSurfFail, fDiagAllocFail, fDiagStale, fDiagNotReady, fDiagRevoked;   /* failure counters published as RQ* ioreg properties (diagnostics for intermittent QE glitches) */
    void                   publishDiag(uint32_t allocLen, uint32_t freeBytes, uint32_t bigGap);
#if RAGE_DIAG
    /* DIAGNOSTIC build only (RAGE_DIAG): DMA timeout reporting, register-read timing, allocator snapshot */
    uint32_t               fDgDmaTimeouts, fDgDmaBusy, fDgDmaAborts, fDgNsPerRead, fDgCalDone, fDgVramTick;
    uint64_t               fDgLastWaitNs;
    uint64_t               dgNow(void);
    void                   dgCalibrate(void);
    void                   dgDmaTimeout(const char *where, uint64_t t0ns);
    void                   dgPublishVram(void);
    /* build 3: knobs the tester flips live (ragelt tune), the op ring, stream check, snapshots, recovery ladder */
    uint32_t               fDgChunk, fDgSingle, fDgSettleUs, fDgBusClr, fDgBusSet;
    uint32_t               fDgSubmits, fDgLastB, fDgOpN, fDgOps[16][4], fDgSum[2], fDgBytes[2], fDgChunkUsed[2], fDgParse[2], fDgNPk[2];
    uint64_t               fDgT0Ns;
    void                   dgOp(uint32_t kind, uint32_t a, uint32_t b, uint32_t c);
    void                   dgStreamNote(volatile uint32_t *w, uint32_t n, uint32_t b, uint32_t bytes, uint32_t chunk);
    void                   dgStreamCheck(uint32_t b, uint32_t ptr, uint32_t ringBase);
    void                   dgSnapshot(const char *tag, bool full);
    void                   dgDumpOps(void);
    bool                   dgIdleNow(void);
    void                   dgAfterReset(void);
    void                   dgPioProbe(void);
    void                   dgKnob(uint32_t key, uint32_t value);
    void                   dgPublishKnobs(void);
    char                  *fDgRep; uint32_t fDgRepLen;           /* the first ~7 KB of diagnostic lines, kept in the registry (RQdgReport) because the kernel log buffer drops bursts */
    void                   dgLog(const char *fmt, ...);
    void                   dgPublishReport(void);
#endif
    bool                 fDispReserved; /* scanout + cursor block reserved in the allocator (done once, permanent) */
    struct rage_ctx      fCtx[RAGE_MAX_CTX];
    struct rage_display  fDisp;
    struct rage_surface  fSurf[RAGE_MAX_SURF];
    uint32_t               fModeGen, fModeDepth;               /* odd gen = a mode change is in progress; all targets invalid (fModeDepth is unused: the nesting lives in fPm) */
    struct rage_pm         fPm;                                 /* will/did nesting + the system-sleep flag (common/rage_pm.h, host-tested) */
    IOLock                *fPmLock;                             /* guards fPm only; side effects run outside it */
    bool                   fAperEndianBad;                      /* MEM_CNTL LOWER_APER_ENDIAN (bits 25:24) is non-zero: the byte-image paths (vramCopyIn/Out, scanoutCopyOut, xferKick) refuse (byte-order-reconcile.md item 1) */
    IONotifier          *fFBPublish;
    IOFramebuffer       *fFBs[RAGE_MAX_FB];
    IONotifier          *fFBNotify[RAGE_MAX_FB];
    uint32_t               fNumFB;
    uint32_t               fQuadTcXor, fQuadScXor;   /* experiment: bits flipped in TEX_CNTL / SCALE_3D_CNTL of the quad */
    bool                   fQuadBlend;   /* experiment: add TEX_BLEND_FCN = 2 to the bilinear present */
    int32_t                fQuadU, fQuadV, fQuadX;   /* textured-quad present biases (S/T texel Q8, vertex Q2); experiment knobs, default 0 */
    uint32_t               fFenceSubmitted, fFenceCompleted;   /* PIO phase: completes before submit returns; DMA keeps the same counters */
    /* RAGE_FEAT_DMA (RageLTDma.cpp) */
    class IOBufferMemoryDescriptor *fDmaCmd, *fDmaCmd2, *fDmaRing;       /* two command buffers (the stream being drawn and the one being built), one ring block holding a 16 KB table for each */
    IOMemoryMap         *fDmaCmdMap, *fDmaRingMap;
    volatile uint8_t      *fDmaCmdKva, *fDmaCmdKva2, *fDmaRingKva, *fDmaRingKva0;
    uint32_t               fDmaCmdBus, fDmaCmdBus2, fDmaRingBus, fDmaNDesc, fDmaSaveBus, fDmaEnd, fDmaCur;   /* fDmaEnd = table end the walk of the stream in flight must reach; fDmaCur = buffer the next stream is built in */
    bool                 fScatterUp, fXferOverGui; uint32_t fXferLastFb, fXferLastSt, fXferTabBytes;
    uint32_t            *fPend; uint32_t fPendN;                  /* held kernel-built stream (pairs) */
    bool                 fXferNoIdle;
    bool                 fMcDma;                                 /* RAGE_GL_CONFIG key 11: DVD MC and blit batches go through the ring (asynchronous) */
    bool                 fDmaOk, fDmaUse, fDmaPending, fGuiPending;   /* fDmaPending: ANYTHING in flight (GUI stream or system transfer); fGuiPending: the GUI stream only */
    /* texture/pixel upload by system transfer (design: docs/re-notes/texture-dma-upload-standalone.md) */
    class IOBufferMemoryDescriptor *fXferStage, *fXferTab;
    volatile uint8_t      *fXferStageKva, *fXferTabKva;
    uint32_t               fXferStageBus, fXferTabBus, fXferStageBytes, fXferSaveBus, fXferEnd, fXferDst, fXferLen;
    bool                 fXferOk, fXferUse, fXferPending;
    IOLock              *fStageLock;     /* serialises the stage fill + kick; taken before fLock, never after */
    uint32_t               fScratch;     /* a word the engine never writes: rewriting it with its own value (CPU) flushes the engine pixel cache before a CPU read of VRAM */
    struct rage_log     *fLog;         /* event ring (RAGE_FEAT_PANIC_LOG), allocated at start */
    IOSimpleLock        *fLogLock;     /* short spin lock: logging must be safe from any context, including an interrupt filter */

public:
    /* hang watchdog (debug): a kernel thread try-locks fLock every 0.5 s; a lock held across 6 polls with no phase change is logged (and panics at 12 s).  fPhase = the coarse code of what the lock holder is doing. */
    volatile uint32_t fPhase, fPhaseSeq; volatile bool fWdStop, fWdDone;
    void           wdRun(void);
    static void    wdThunk(void *p);
    void           phaseSet(uint32_t p) { fPhase = p; fPhaseSeq++; }
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual void free(void);

    /* A client must obtain an owner id; closing the client calls releaseOwner() so nothing leaks. */
    int          surfAcquire(void);                                  /* slot or -1 */
    void         surfRelease(int slot);
    void         surfSetIDMode(int slot, uint32_t id, uint32_t mode);
    IOReturn     surfSetShape(int slot, const IOAccelDeviceRegion *rgn, uint32_t size);
    void         publishFramebuffer(IOFramebuffer *fb, uint32_t index);   /* IOAccelTypes / IOAccelIndex / IOAccelRevision on the framebuffer */
    uint32_t       newOwner(void);
    struct rage_ctx *ctxFor(uint32_t owner, bool create);   /* caller holds fLock */
    void         releaseOwner(uint32_t owner);
    IOReturn     vramAlloc(uint32_t owner, uint32_t length, uint32_t align, uint32_t *offset, uint32_t *epoch = 0);
    IOReturn     vramFree(uint32_t owner, uint32_t offset, uint32_t epoch = RAGE_EPOCH_ANY);
    IOReturn     surfRectById(uint32_t id, uint32_t idx, uint32_t *xy, uint32_t *wh, uint32_t *count);   /* RAGE_GL_SURF_RECT */
    IOReturn     surfBoundsById(uint32_t id, uint32_t *xy, uint32_t *wh, uint32_t *gen);   /* RAGE_GL_SURF_BOUNDS */
    IOReturn     texBlocks(uint32_t owner, uint32_t *list, uint32_t cap, uint32_t *count, uint32_t *epoch);   /* RAGE_GL_TEX_BLOCKS */
    uint64_t     fLastBindNs;                                                                                /* uptime of the last bind-clock tick (idle time ages cached textures)  */
    uint32_t     reclaimClock(void);                                                                         /* fBindClock plus idle ticks: the `now` of the reclaim planner         */
    uint32_t     fBindClock;                                                                                 /* counts SUBMIT_EX calls: the age unit of the reclaim planner */

    /* ---- engine (RageLTEngine.cpp).  All checked against what `owner` owns; refused calls change nothing. ---- */
    IOReturn     engineEnable(void);                 /* reads the chip: only once the boot init is known to have run (BUS_EXT_REG_EN, CRTC on); resets + initialises the engine */
    IOReturn     reserveDisplay(void);               /* reserves the scanout buffer (from the live CRTC) and the cursor/framebuffer block at the top */
    IOReturn     setRenderTarget(uint32_t owner, uint32_t off, uint32_t pitch_px, uint32_t bpp, uint32_t w, uint32_t h);
    IOReturn     setRenderTargetBand(uint32_t owner, uint32_t off, uint32_t pitch_px, uint32_t bpp, uint32_t w, uint32_t h, uint32_t y0, uint32_t y1);   /* RAGE_GL_SET_TARGET_BAND */
    IOReturn     setScanoutTarget(uint32_t owner);
    IOReturn     setScissor(uint32_t owner, int32_t l, int32_t r, int32_t t, int32_t b);
    IOReturn     setZBuffer(uint32_t owner, uint32_t off, uint32_t pitch_px);
    IOReturn     setTexture(uint32_t owner, uint32_t index, uint32_t off, uint32_t fmt);   /* index 0..10 = TEX_n_OFF, 11 = SECONDARY_TEX_OFF; off 0xffffffff unbinds */
    static uint32_t prologuePairs(const struct rage_ctx *c, uint32_t *out);                  /* kernel-owned state as {reg,val} pairs (max 32 pairs) */
    IOReturn     clearZ(uint32_t owner, uint32_t value);
    IOReturn     clearZRect(uint32_t owner, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t value);
    IOReturn     fillRect(uint32_t owner, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color565);
    IOReturn     present(uint32_t owner, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t dx, uint32_t dy);
    IOReturn     swapTarget(uint32_t owner, uint32_t dstOff);
    IOReturn     copyFromScanout(uint32_t owner, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t dx, uint32_t dy);   /* RAGE_GL_COPY_FROM_SCANOUT */
    IOReturn     presentEx(uint32_t owner, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh, uint32_t filter);
    void                vsyncConfig(uint32_t key, uint32_t v) { if (key == 10) fVsyncMarginUs = v; else fVsync = v; }       /* v-sync experiment, RAGE_GL_CONFIG key 9 */
    void         quadConfig(uint32_t key, uint32_t value);
    IOReturn     vramCopyIn(uint32_t owner, uint32_t off, const uint8_t *src, uint32_t len, uint32_t flags);     /* src = kernel buffer */
    IOReturn     vramCopyRows(uint32_t owner, uint32_t off, const uint8_t *src, uint32_t rowBytes, uint32_t nrows, uint32_t dstPitch, uint32_t flags);   /* src = kernel buffer of nrows packed rows; row r lands at off + r * dstPitch */
    IOReturn     vramCopyOut(uint32_t owner, uint32_t off, uint8_t *dst, uint32_t len, uint32_t flags);
    IOReturn     scanoutCopyOut(uint32_t byteOff, uint8_t *dst, uint32_t len);                                    /* debug */
    IOReturn     regDump(uint32_t *pairs, uint32_t maxPairs, uint32_t *n);
    IOReturn     ovlOn(uint32_t owner, uint32_t off, uint32_t pitch_px, uint32_t sw, uint32_t sh, uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh, uint32_t bpp, uint32_t flags);   /* RAGE_FEAT_OVERLAY; flags: bit0 = SCALE_HORZ_MODE, bit1 = SCALE_VERT_MODE (debug builds only, hypothesis test) */
    IOReturn     ovlOnYuv(uint32_t owner, const RageOvlYuv *a);                                                     /* planar YUV 4:2:0 source (docs/re-notes/overlay-yuv-plan.md) */
    IOReturn     ovlFlipYuv(uint32_t owner, uint32_t offY, uint32_t offU, uint32_t offV);
    IOReturn     ovlSetDst(uint32_t owner, uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh);
    void         ovlKeyRefresh(void);                                            /* a video surface (WindowServer mode 0x24) changed shape or went away: key the running YUV overlay to its visible region (takes fLock) */
    void         ovlKeyApplyLocked(void);                                        /* fLock held */
    uint32_t     fOvlKeyed, fOvlDx, fOvlDy, fOvlDw, fOvlDh;                      /* keyed mode live; the YUV overlay's destination rectangle */   /* move/resize the running YUV overlay */
    IOReturn     ovlOff(uint32_t owner);
    IOReturn     ovlFlip(uint32_t owner, uint32_t off);
    IOReturn     ovlDisableLocked(void);                                                                          /* KEY_CNTL hidden, then SCALE_CNTL 0 (fLock held) */
    bool         ovlActive(void) const { return fOvlOwner != 0; }
    uint32_t     fOvlOwner, fOvlPitch, fOvlH, fOvlBpp, fOvlOff, fOvlU, fOvlV, fOvlYuv;                                                            /* owner of the enabled overlay (0 = none) and its source geometry */
    uint32_t               fOvlSrcW, fOvlSrcH;          /* YUV overlay source size (for the scale increments of ovlSetDst) */
    IOReturn     blitRects(uint32_t owner, const RageBlit *b, uint32_t n, bool hold = false);   /* RAGE_GL_BLIT_RECTS */
    IOReturn     copyPlane(uint32_t owner, uint32_t src, uint32_t dst, uint32_t pitch, uint32_t width, uint32_t rows);   /* RAGE_GL_COPY_PLANE */
    IOReturn     spBlend(uint32_t owner, const RageSpSpan *sp, uint32_t n, uint32_t base, uint32_t size);   /* RAGE_GL_SP_BLEND */
    IOReturn     mcFix(uint32_t owner, const RageMcFix *fx, uint32_t n);                               /* RAGE_GL_MC_FIX */
    IOReturn     mcBatch(uint32_t owner, const RageMcCmd *cmds, uint32_t n, bool hold = false);                           /* RAGE_GL_MC_BATCH */
    IOReturn     mcExp(uint32_t owner, uint32_t srcOff, uint32_t dstOff, uint32_t pitchH, uint32_t xy, uint32_t mv, uint32_t *out);   /* debug: MC experiment stage 1 */
    IOReturn     ovlB0(uint32_t *before, uint32_t *readback, uint32_t *after);                                     /* debug: overlay plan step B0 (the only write) */                                        /* debug, READ-ONLY fixed register list */
    IOReturn     displayInfo(struct rage_display *out, uint32_t *gen);
    IOReturn     exec2D(const struct rage2d_op *ops, uint32_t n);                 /* B1b: validated abstract 2D ops on the scanout (RageLT2D.cpp) */
    IOReturn     finish2D(void);                                                    /* wait until the engine is idle (type-2 client 'finish') */
    uint32_t       modeGen(void) const { return fModeGen; }
    /* chip gate: may the chip (registers or aperture) be touched now?  False during a mode change (gen odd) and while the chip is asleep (a read of a suspended chip hangs the CPU) */
    bool           chipOK(void) const { return rage_pm_chip_ok(&fPm, fModeGen) != 0; }
    bool           chipLive(void) const { return !fPm.asleep; }                /* weaker: only 'not asleep'; for waits that must still be able to finish a mode change's drain */
    void           systemWillSleep(void);                                       /* (WillSleep, info != 0): RageLTPower.cpp */
    void           systemDidWake(void);                                         /* (DidWake, info != 0) */
    void           simEvent(uint32_t event, uint32_t info) { (void)fbEvent(0, (IOIndex)event, (void *)(uintptr_t)info); }   /* debug: run the notifier path without IOGraphics (RAGE_GL_CONFIG key 20) */
    /* mode changes (RageLTMode.cpp) */
    void         modeWillChange(void);
    void         modeDidChange(void);
    bool         fbPublished(IOService *svc);
    IOReturn     fbEvent(IOFramebuffer *fb, IOIndex event, void *info);
    void         modeStop(void);
    void         modeStart(void);
    IOReturn     modeRegsRead(void);                 /* reads the CRTC into fDisp */
    uint32_t       fenceSubmitted(void) const { return fFenceSubmitted; }
    uint32_t       fenceCompleted(void) const { return fFenceCompleted; }
    IOReturn     fenceWait(uint32_t seq);            /* takes fLock; for clients */
    IOReturn     waitFence(uint32_t seq);            /* bounded; kIOReturnTimeout on a stuck engine (which is reset) */

    bool         dmaInit(void);
    void         dmaFree(void);
    IOReturn     pendPush(const uint32_t *pr, uint32_t np, bool hold);
    IOReturn     pendKick(void);
    IOReturn     guiWait(bool restore);
    IOReturn     scatterBegin(uint8_t **stage, uint32_t *maxBytes, uint32_t *maxRows);
    IOReturn     scatterKick(uint32_t owner, const uint32_t *fb, const uint32_t *ln, uint32_t nr);      /* releases the stage lock */
    void         scatterAbort(void) { xferAbort(); }
    bool         scatterOK(void) const { return fScatterUp && fXferOk && fEngineLive; }
    IOReturn     dmaWait(void);                      /* caller holds fLock */
    IOReturn     dmaSubmit(const struct rage_ctx *c, const uint32_t *pairs, uint32_t npairs);
    IOReturn     setTextures(uint32_t owner, const uint32_t *rec, uint32_t n, uint32_t tfmt, uint32_t tfmt2);   /* n {index,offset} records + the two texel formats under one lock (SUBMIT_EX) */
    IOReturn     idleWait(void);                     /* drain DMA, then engine idle: before any CPU/PIO use of the engine or the aperture */
    uint32_t       dmaMinimalTest(uint32_t variant);   /* DEBUG ONLY */
    void         dmaConfig(uint32_t key, uint32_t value);
    bool         mcViaDma(void) const { return fMcDma && fDmaOk && fDmaUse && fDmaCmd2 && fEngineLive; }
    bool         dmaActive(void) const { return fDmaOk && fDmaUse; }
    void         xferInit(void);
    bool         xferActive(void) const { return fXferOk && fXferUse; }
    IOReturn     xferReserve(uint8_t **stage, uint32_t *maxBytes);                 /* takes the stage lock; kIOReturnUnsupported = use the CPU path */
    void         xferAbort(void);                                                    /* releases the stage lock without a kick */
    IOReturn     xferKick(uint32_t owner, uint32_t off, uint32_t len, uint32_t flags);   /* consumes the stage lock; returns after the kick */
    IOReturn     xferWait(void);                     /* caller holds fLock: finish the transfer in flight (bounded) */
    /* pairs[2*i] = register byte offset, pairs[2*i+1] = value.  Validated as a whole by rage_batch_ok(); refused batches change nothing. */
    IOReturn     submitBatch(uint32_t owner, const uint32_t *pairs, uint32_t npairs);
    IOReturn     submitBatchEx(uint32_t owner, const uint32_t *pairs, uint32_t npairs, const uint32_t *tex, uint32_t ntex, uint32_t tfmt, uint32_t tfmt2, uint32_t epoch, uint32_t *status);   /* validate + bind textures + submit in ONE lock hold; on a stale epoch or an unowned texture: nothing bound, nothing submitted, *status says why */

    /* RAGE_FEAT_PANIC_LOG: all of these are no-ops (return success / do nothing) when the feature is compiled out */
    void         logEvent(uint32_t id, uint32_t owner, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4);
    IOReturn     logInfo(uint32_t *head, uint32_t *capacity, uint32_t *refused, uint32_t *features);
    IOReturn     logRead(uint32_t fromSeq, struct rage_log_read_out *out);
    virtual IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler);

    /* DEBUG ONLY (RAGE_DEBUG_ENGTEST): see RageLTSelfTest.cpp */
    IOMemoryDescriptor *apertureMemory(uint32_t owner, uint32_t off, uint32_t len);   /* B1g-5 debug: the caller's own VRAM block as a user-mappable descriptor (caller releases) */
    IOReturn     apertureBench(uint32_t owner, uint32_t off, uint32_t len, uint32_t mode, uint32_t *wns, uint32_t *rns);   /* B1g-4 */
    IOReturn     engineSelfTest(uint32_t mask, uint32_t *passmask, uint32_t *outside, uint32_t *inside, uint32_t *status);

    uint32_t       refusedCount(void) const { return fRefused; }
    bool         engineLive(void) const { return fEngineLive; }
    bool         scanout555(void) const { return fDisp.depth == 3; }
};

/* byte-swap a buffer in place the way vramCopyIn would (RageLTMode.cpp) */
void rage_xfer_inplace(uint8_t *p, uint32_t len, uint32_t flags);

#endif
