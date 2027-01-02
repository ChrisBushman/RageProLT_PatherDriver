#include <IOKit/IOBufferMemoryDescriptor.h>
#include "RageLTGLClient.h"
#include "RageLTDevice.h"
#include "rage_guard.h"
#include "RageLTEngine.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
extern "C" { task_t current_task(void); int copyin(const char *udaddr, void *kaddr, unsigned int nbytes); }

#define super IOUserClient
OSDefineMetaClassAndStructors(RageLTGLClient, IOUserClient)

#define XFER_CHUNK 16384u
#define XFER_DMA_MIN 8192u         /* below this the CPU path costs less than the DMA set-up */

bool RageLTGLClient::initWithTask(task_t owningTask, void *securityID, UInt32 type)
{
    fPace = fPendOn = 0;
    if (type != RAGE_CLIENT_GL) return false;
    if (!super::initWithTask(owningTask, securityID, type)) return false;
    fTask = owningTask; fDev = 0; fOwner = 0; fPackets = 0;
    return true;
}

bool RageLTGLClient::start(IOService *provider)
{
    if (!super::start(provider)) return false;
    fDev = OSDynamicCast(RageLTDevice, provider);
    if (!fDev) return false;
    fBenchOff = fBenchLen = 0;
    /* The first GL client is the point where the chip is first READ (it is known to be initialised by the framebuffer by now). */
    if (!fDev->chipOK() || fDev->engineEnable() != kIOReturnSuccess) { fDev = 0; return false; }       /* not while asleep or changing mode */
    if (fDev->reserveDisplay() != kIOReturnSuccess) { fDev = 0; return false; }
    fOwner = fDev->newOwner();
/* The kernel's scalar shim (shim_io_connect_method_scalarI_scalarO, xnu 517) passes at most 6 scalars in TOTAL (inputs + output pointers): a 7th argument is whatever the register holds, which for 6 inputs is the
 * target object itself - a write through it zeroed the user client's vtable (panic Dec 13).  Refuse an over-wide shape at compile time. */
#define M(i, fn, kind, nin, nout) do { (void)sizeof(char[((nin) + (nout) <= 6) ? 1 : -1]); IOExternalMethod e = { (IOService *)0, (IOMethod)&RageLTGLClient::fn, kind, nin, nout }; fMethods[i] = e; } while (0)
    M(RAGE_GL_INFO,        selInfo,       kIOUCScalarIScalarO, 0, 4);
    M(RAGE_GL_ALLOC,       selAlloc,      kIOUCScalarIScalarO, 2, 2);
    M(RAGE_GL_FREE,        selFree,       kIOUCScalarIScalarO, 2, 0);
    M(RAGE_GL_SET_TARGET,  selSetTarget,  kIOUCScalarIScalarO, 5, 0);
    M(RAGE_GL_SET_TARGET_BAND, selSetTargetBand, kIOUCScalarIScalarO, 4, 0);
    M(RAGE_GL_SET_TARGET_SCANOUT, selSetTargetScanout, kIOUCScalarIScalarO, 0, 0);
    M(RAGE_GL_SURF_BOUNDS, selSurfBounds, kIOUCScalarIScalarO, 1, 3);
    M(RAGE_GL_SURF_RECT,   selSurfRect,   kIOUCScalarIScalarO, 2, 3);
    M(RAGE_GL_SET_SCISSOR, selSetScissor, kIOUCScalarIScalarO, 4, 0);
    M(RAGE_GL_SET_Z,       selSetZ,       kIOUCScalarIScalarO, 2, 0);
    M(RAGE_GL_FILL,        selFill,       kIOUCScalarIScalarO, 5, 0);
    M(RAGE_GL_SPRITES,     selSprites,    kIOUCScalarIScalarO, 2, 0);
    M(RAGE_GL_SUBMIT,      selSubmit,     kIOUCScalarIScalarO, 2, 0);
    M(RAGE_GL_SUBMIT_EX,   selSubmitEx,   kIOUCScalarIScalarO, 5, 1);
    M(RAGE_GL_TEX_BLOCKS,  selTexBlocks,  kIOUCScalarIScalarO, 2, 2);
    M(RAGE_GL_FENCE,       selFence,      kIOUCScalarIScalarO, 1, 1);
    M(RAGE_GL_PRESENT,     selPresent,    kIOUCScalarIScalarO, 6, 0);
    M(RAGE_GL_COPY_FROM_SCANOUT, selCopyFromScanout, kIOUCScalarIScalarO, 6, 0);
    M(RAGE_GL_COPY_TARGET, selCopyTarget, kIOUCScalarIScalarO, 6, 0);
    M(RAGE_GL_VRAM_WRITE,  selVramWrite,  kIOUCScalarIScalarO, 4, 0);
    M(RAGE_GL_VRAM_READ,   selVramRead,   kIOUCScalarIScalarO, 4, 0);
    M(RAGE_GL_VRAM_WRITE_ROWS, selVramWriteRows, kIOUCScalarIScalarO, 6, 0);
    M(RAGE_GL_DISPLAY,     selDisplay,    kIOUCScalarIScalarO, 0, 6);
    M(RAGE_GL_SET_TEXTURE, selSetTexture, kIOUCScalarIScalarO, 3, 0);
    M(RAGE_GL_CLEAR_Z,     selClearZ,     kIOUCScalarIScalarO, 1, 0);
    M(RAGE_GL_CLEAR_Z_RECT, selClearZRect, kIOUCScalarIScalarO, 5, 0);
    M(RAGE_GL_CONFIG,      selConfig,     kIOUCScalarIScalarO, 2, 0);
    M(RAGE_GL_SWAP_TARGET, selSwapTarget,     kIOUCScalarIScalarO, 1, 0);
    M(RAGE_GL_PRESENT_SCALED, selPresentScaled, kIOUCScalarIScalarO, 5, 0);
    M(RAGE_GL_SCANOUT_READ, selScanoutRead, kIOUCScalarIScalarO, 3, 0);
    M(RAGE_GL_REG_DUMP,    selRegDump,    kIOUCScalarIScalarO, 2, 0);
    M(RAGE_GL_OVL_B0,      selOvlB0,      kIOUCScalarIScalarO, 0, 3);
    M(RAGE_GL_OVL_ON,      selOvlOn,      kIOUCScalarIScalarO, 6, 0);
    M(RAGE_GL_OVL_ON_YUV,  selOvlOnYuv,   kIOUCScalarIScalarO, 1, 0);
    M(RAGE_GL_OVL_FLIP_YUV, selOvlFlipYuv, kIOUCScalarIScalarO, 3, 0);
    M(RAGE_GL_OVL_OFF,     selOvlOff,     kIOUCScalarIScalarO, 0, 0);
    M(RAGE_GL_OVL_SET_DST, selOvlSetDst,  kIOUCScalarIScalarO, 2, 0);
    M(RAGE_GL_OVL_FLIP,    selOvlFlip,    kIOUCScalarIScalarO, 1, 0);
    M(RAGE_GL_APERTURE_BENCH, selApertureBench, kIOUCScalarIScalarO, 3, 2);
    M(RAGE_GL_MC_EXP,      selMcExp,      kIOUCScalarIScalarO, 5, 1);
    M(RAGE_GL_TEX_PROBE,   selTexProbe,   kIOUCScalarIScalarO, 4, 2);
#if RAGE_FEAT_DVD
    M(RAGE_GL_MC_BATCH,    selMcBatch,    kIOUCScalarIScalarO, 2, 0);
    M(RAGE_GL_COPY_PLANE,  selCopyPlane,  kIOUCScalarIScalarO, 4, 0);
    M(RAGE_GL_SP_BLEND,    selSpBlend,    kIOUCScalarIScalarO, 4, 0);
    M(RAGE_GL_MC_FIX,      selMcFix,      kIOUCScalarIScalarO, 2, 0);
    M(RAGE_GL_BLIT_RECTS, selBlitRects, kIOUCScalarIScalarO, 2, 0);
    M(RAGE_GL_VRAM_WRITE_RECTS, selVramWriteRects, kIOUCScalarIScalarO, 2, 0);
#endif
#undef M
    fDev->logEvent(RAGE_EV_CLIENT_OPEN, fOwner, RAGE_CLIENT_GL, 0, 0, 0, 0);
    return true;
}

IOExternalMethod *RageLTGLClient::getTargetAndMethodForIndex(IOService **target, UInt32 index)
{
    if (!fDev || index >= RAGE_GL_SEL_COUNT) return 0;
    if ((index == RAGE_GL_SCANOUT_READ || index == RAGE_GL_REG_DUMP || index == RAGE_GL_OVL_B0 || index == RAGE_GL_APERTURE_BENCH || index == RAGE_GL_MC_EXP || index == RAGE_GL_TEX_PROBE) && !RAGE_DEBUG_ENGTEST) return 0;
    *target = this;
    return &fMethods[index];
}

void RageLTGLClient::free(void)
{
    if (fPackets) { fPackets->release(); fPackets = 0; }        /* a mapping still in place holds its own reference */
    super::free();
}

IOReturn RageLTGLClient::clientClose(void)
{
    if (fDev) { fDev->logEvent(RAGE_EV_CLIENT_CLOSE, fOwner, RAGE_CLIENT_GL, 0, 0, 0, 0); fDev->releaseOwner(fOwner); fDev = 0; }
    if (!isInactive()) terminate();
    return kIOReturnSuccess;
}
IOReturn RageLTGLClient::clientDied(void) { return clientClose(); }

IOReturn RageLTGLClient::userIn(uint32_t addr, uint8_t *dst, uint32_t len)
{
    /* External methods run on the caller's own thread: when that task is the client's, a plain copyin() does the job (no memory descriptor to build, no page wiring per submit). */
    if (fTask == current_task()) return copyin((const char *)addr, (void *)dst, len) ? kIOReturnVMError : kIOReturnSuccess;
    IOMemoryDescriptor *d = IOMemoryDescriptor::withAddress((vm_address_t)addr, len, kIODirectionOut, fTask);
    IOReturn rc;
    if (!d) return kIOReturnBadArgument;
    rc = d->prepare();
    if (rc == kIOReturnSuccess) { if (d->readBytes(0, dst, len) != len) rc = kIOReturnVMError; d->complete(); }
    d->release();
    return rc;
}

IOReturn RageLTGLClient::userOut(uint32_t addr, const uint8_t *src, uint32_t len)
{
    IOMemoryDescriptor *d = IOMemoryDescriptor::withAddress((vm_address_t)addr, len, kIODirectionIn, fTask);
    IOReturn rc;
    if (!d) return kIOReturnBadArgument;
    rc = d->prepare();
    if (rc == kIOReturnSuccess) { if (d->writeBytes(0, src, len) != len) rc = kIOReturnVMError; d->complete(); }
    d->release();
    return rc;
}

void RageLTGLClient::runPending(void)
{
    if (!fPendOn) return;
    fPendOn = 0;
    if (fDev) (void)fDev->present(fOwner, fPend[0], fPend[1], fPend[2], fPend[3], fPend[4], fPend[5]);
}

IOReturn RageLTGLClient::selInfo(uint32_t *gen, uint32_t *features, uint32_t *usableEnd, uint32_t *flags)
{
    if (!fDev) return kIOReturnNotAttached;
    *gen = fDev->modeGen(); *features = RAGE_FEATURE_BITS | RAGE_FBIT_CI8 | RAGE_FBIT_CIKEY | RAGE_FBIT_TEXSTREAM | RAGE_FBIT_PACKETS | RAGE_FBIT_SHARED | RAGE_FBIT_SPRITES; *usableEnd = RAGE_VRAM_USABLE_END; *flags = (fDev->engineLive() ? RAGE_INFO_ENGINE : 0u) | (fDev->dmaActive() ? RAGE_INFO_DMA : 0u) | (fDev->scanout555() ? RAGE_INFO_TGT555 : 0u) | (fDev->ovlActive() ? RAGE_INFO_OVL : 0u);
    return kIOReturnSuccess;
}
IOReturn RageLTGLClient::selAlloc(uint32_t length, uint32_t align, uint32_t *offset, uint32_t *epoch)
{
    if (!fDev) return kIOReturnNotAttached;
    if (fDev->modeGen() & 1u) return kIOReturnNotReady;
    return fDev->vramAlloc(fOwner, length, align, offset, epoch);
}
IOReturn RageLTGLClient::selFree(uint32_t offset, uint32_t epoch) { runPending(); return fDev ? fDev->vramFree(fOwner, offset, epoch) : kIOReturnNotAttached; }
IOReturn RageLTGLClient::selTexBlocks(uint32_t addr, uint32_t cap, uint32_t *count, uint32_t *epoch)
{
    uint32_t *buf; IOReturn rc;
    if (!fDev) return kIOReturnNotAttached;
    if (!cap || cap > RAGE_TEX_BLOCKS_MAX) return kIOReturnBadArgument;
    buf = (uint32_t *)IOMalloc(cap * 4u);
    if (!buf) return kIOReturnNoMemory;
    rc = fDev->texBlocks(fOwner, buf, cap, count, epoch);
    if (rc == kIOReturnSuccess && *count) rc = userOut(addr, (const uint8_t *)buf, *count * 4u);
    IOFree(buf, cap * 4u);
    return rc;
}
IOReturn RageLTGLClient::selSetTarget(uint32_t off, uint32_t pitch, uint32_t bpp, uint32_t w, uint32_t h)
{ runPending(); return fDev ? fDev->setRenderTarget(fOwner, off, pitch, bpp, w, h) : kIOReturnNotAttached; }
IOReturn RageLTGLClient::selSetTargetBand(uint32_t off, uint32_t pitchbpp, uint32_t wh, uint32_t y01)
{ runPending(); return fDev ? fDev->setRenderTargetBand(fOwner, off, pitchbpp & 0xffffu, pitchbpp >> 16, wh & 0xffffu, wh >> 16, y01 & 0xffffu, y01 >> 16) : kIOReturnNotAttached; }
IOReturn RageLTGLClient::selSetTargetScanout(void) { runPending(); return fDev ? fDev->setScanoutTarget(fOwner) : kIOReturnNotAttached; }
IOReturn RageLTGLClient::selSurfRect(uint32_t id, uint32_t idx, uint32_t *xy, uint32_t *wh, uint32_t *count)
{ return fDev ? fDev->surfRectById(id, idx, xy, wh, count) : kIOReturnNotAttached; }
IOReturn RageLTGLClient::selSurfBounds(uint32_t id, uint32_t *xy, uint32_t *wh, uint32_t *gen)
{ return fDev ? fDev->surfBoundsById(id, xy, wh, gen) : kIOReturnNotAttached; }
IOReturn RageLTGLClient::selSetScissor(uint32_t l, uint32_t r, uint32_t t, uint32_t b)
{ return fDev ? fDev->setScissor(fOwner, (int32_t)l, (int32_t)r, (int32_t)t, (int32_t)b) : kIOReturnNotAttached; }
IOReturn RageLTGLClient::selSetZ(uint32_t off, uint32_t pitch) { return fDev ? fDev->setZBuffer(fOwner, off, pitch) : kIOReturnNotAttached; }
IOReturn RageLTGLClient::selFill(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color)
{ runPending(); return fDev ? fDev->fillRect(fOwner, (int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h, color) : kIOReturnNotAttached; }

IOReturn RageLTGLClient::selClearZ(uint32_t value)
{ return fDev ? fDev->clearZ(fOwner, value) : kIOReturnNotAttached; }

IOReturn RageLTGLClient::selClearZRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value)
{ runPending(); return fDev ? fDev->clearZRect(fOwner, (int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h, value) : kIOReturnNotAttached; }

IOReturn RageLTGLClient::selSprites(uint32_t addr, uint32_t len)
{ runPending();
    uint8_t *buf; IOReturn rc;
    if (!fDev) return kIOReturnNotAttached;
    if (len < sizeof(RageSpriteHdr) || len > RAGE_SPRITE_MAX_BYTES || (len & 3u)) return kIOReturnBadArgument;
    buf = (uint8_t *)IOMalloc(len);
    if (!buf) return kIOReturnNoMemory;
    rc = userIn(addr, buf, len);
    if (rc == kIOReturnSuccess) rc = fDev->spriteSubmit(fOwner, buf, len);
    IOFree(buf, len);
    return rc;
}

IOReturn RageLTGLClient::selSubmit(uint32_t addr, uint32_t npairs)
{ runPending();
    uint32_t *buf; uint32_t bytes; IOReturn rc;
    if (!fDev) return kIOReturnNotAttached;
    if (!npairs || npairs > RAGE_BATCH_MAX_PAIRS) return kIOReturnBadArgument;
    bytes = npairs * 8u;
    buf = (uint32_t *)IOMalloc(bytes);
    if (!buf) return kIOReturnNoMemory;
    { uint32_t t0 = tbl32(); rc = userIn(addr, (uint8_t *)buf, bytes); pf_user += (tbl32() - t0) >> 2; }
    if (rc == kIOReturnSuccess) rc = fDev->submitBatch(fOwner, buf, npairs);
    IOFree(buf, bytes);
    return rc;
}

IOReturn RageLTGLClient::selSubmitEx(uint32_t addr, uint32_t npairs, uint32_t texAddr, uint32_t fmts, uint32_t epoch, uint32_t *status)
{ runPending();
    uint32_t tex[24], t_t = tbl32(), tfmt = fmts & 0xffu, tfmt2 = (fmts >> 8) & 0xffu, ntex = (fmts >> 16) & 0xffu, *buf = 0, packets = fmts & RAGE_SUBMIT_PACKETS, shared = fmts & RAGE_SUBMIT_SHARED, bytes = npairs * (packets ? 4u : 8u); IOReturn rc = kIOReturnSuccess;   /* packets: npairs counts dwords */
    *status = 0;
    if (!fDev) return kIOReturnNotAttached;
    if (ntex > 12u || npairs > (packets ? RAGE_PACKET_MAX_DW : RAGE_BATCH_MAX_PAIRS)) return kIOReturnBadArgument;
    if (ntex) { rc = userIn(texAddr, (uint8_t *)tex, ntex * 8u); if (rc != kIOReturnSuccess) return rc; }
    if (shared) {                                              /* the stream is already in this connection's buffer; the client can still write it, so each word is read once (rage_packets_build) */
        if (!packets || !fPackets || !npairs) return kIOReturnBadArgument;
        rc = fDev->submitPackets(fOwner, (const uint32_t *)fPackets->getBytesNoCopy(), npairs, tex, ntex, tfmt, tfmt2, epoch, status);
        pf_tex += (tbl32() - t_t) >> 2;
        return rc;
    }
    if (npairs) {
        buf = (uint32_t *)IOMalloc(bytes);
        if (!buf) return kIOReturnNoMemory;
        { uint32_t t0 = tbl32(); rc = userIn(addr, (uint8_t *)buf, bytes); pf_user += (tbl32() - t0) >> 2; }
    }
    if (rc == kIOReturnSuccess) rc = (packets && npairs) ? fDev->submitPackets(fOwner, buf, npairs, tex, ntex, tfmt, tfmt2, epoch, status)
                                                          : fDev->submitBatchEx(fOwner, buf, npairs, tex, ntex, tfmt, tfmt2, epoch, status);   /* validate + bind + submit under one lock; a refused texture binds and submits nothing */
    if (buf) IOFree(buf, bytes);
    pf_tex += (tbl32() - t_t) >> 2;
    return rc;
}

IOReturn RageLTGLClient::selFence(uint32_t seq, uint32_t *completed)
{ runPending();
    IOReturn rc;
    if (!fDev) return kIOReturnNotAttached;
    rc = fDev->fenceWait(seq);
    *completed = fDev->fenceCompleted();
    return rc;
}

IOReturn RageLTGLClient::selPresent(uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t dx, uint32_t dy)
{
    if (!fDev) return kIOReturnNotAttached;
    runPending();
    if (!fPace) return fDev->present(fOwner, sx, sy, w, h, dx, dy);
    fPend[0] = sx; fPend[1] = sy; fPend[2] = w; fPend[3] = h; fPend[4] = dx; fPend[5] = dy; fPendOn = 1;
    return fDev->chStart();
}

IOReturn RageLTGLClient::selCopyFromScanout(uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t dx, uint32_t dy)
{ runPending(); return fDev ? fDev->copyFromScanout(fOwner, sx, sy, w, h, dx, dy) : kIOReturnNotAttached; }

IOReturn RageLTGLClient::selCopyTarget(uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t dx, uint32_t dy)
{ runPending(); return fDev ? fDev->copyTarget(fOwner, sx, sy, w, h, dx, dy) : kIOReturnNotAttached; }

IOReturn RageLTGLClient::selVramWrite(uint32_t off, uint32_t addr, uint32_t len, uint32_t flags)
{
    uint8_t *buf; IOReturn rc = kIOReturnSuccess; uint32_t done = 0;
    if (!fDev) return kIOReturnNotAttached;
    if (fDev->modeGen() & 1u) return kIOReturnNotReady;
    if (!len || (len & 3u) || len > 0x100000u || (flags & ~3u) || (off & 3u)) return kIOReturnBadArgument;
    /* Large uploads: user data -> kernel staging -> system transfer (returns after the kick; the device fences it before any dependent use). */
    while (len - done >= XFER_DMA_MIN && !((off + done) & 15u) && fDev->xferActive()) {   /* 16-byte aligned destinations only (the proven transfers); others use the CPU path */
        uint8_t *stage; uint32_t max, n;
        rc = fDev->xferReserve(&stage, &max);
        if (rc == kIOReturnUnsupported || (rc == kIOReturnTimeout && !fDev->xferActive())) { rc = kIOReturnSuccess; break; }   /* not available (or just disabled by a timeout): the CPU path */
        if (rc) return rc;
        n = len - done > max ? max : len - done;
        rc = userIn(addr + done, stage, n);
        if (rc) { fDev->xferAbort(); return rc; }
        rc = fDev->xferKick(fOwner, off + done, n, flags);
        if (rc) return rc;
        done += n;
    }
    if (done == len) return kIOReturnSuccess;
    buf = (uint8_t *)IOMalloc(XFER_CHUNK);
    if (!buf) return kIOReturnNoMemory;
    while (done < len && rc == kIOReturnSuccess) {
        uint32_t n = len - done > XFER_CHUNK ? XFER_CHUNK : len - done;
        rc = userIn(addr + done, buf, n);
        if (rc == kIOReturnSuccess) rc = fDev->vramCopyIn(fOwner, off + done, buf, n, flags);
        done += n;
    }
    IOFree(buf, XFER_CHUNK);
    return rc;
}

/* Strided upload (video frames): rows come straight from the application's buffer, land at the texture's pitch, and the pad the chip may sample (the last macropixel of each row, one more row) is
 * produced here, so the user side needs neither a padded copy nor the padding bytes.  Rows are staged through a kernel buffer in batches, so no user page is touched under the device lock. */
IOReturn RageLTGLClient::selVramWriteRows(uint32_t off, uint32_t addr, uint32_t dims, uint32_t srcPitch, uint32_t dstPitch, uint32_t flags)
{
    uint32_t rowbytes = dims & 0xffffu, nrows = dims >> 16, padb = (flags >> 8) & 0x1fu, extra = (flags >> 16) & 3u, swap = flags & 3u;
    uint32_t rowtot, per, r = 0, batch; uint8_t *buf; IOReturn rc = kIOReturnSuccess; const uint32_t BUFBYTES = 32768u;
    if (!fDev) return kIOReturnNotAttached;
    if (fDev->modeGen() & 1u) return kIOReturnNotReady;
    if ((flags & ~(0x3u | 0x1f00u | 0x30000u)) || !rowbytes || (rowbytes & 3u) || rowbytes > 4096u || !nrows || nrows > 1024u || (padb & 3u) || padb > 16u || (padb && rowbytes < padb)) return kIOReturnBadArgument;
    if ((off & 3u) || (dstPitch & 3u) || dstPitch < rowbytes + padb || dstPitch > 0x100000u || srcPitch > 0x100000u) return kIOReturnBadArgument;
    rowtot = rowbytes + padb; per = BUFBYTES / rowtot;                     /* rows per batch (>= 7 for the largest row) */
    buf = (uint8_t *)IOMalloc(BUFBYTES);
    if (!buf) return kIOReturnNoMemory;
    while (r < nrows && rc == kIOReturnSuccess) {
        uint32_t i; batch = nrows - r > per ? per : nrows - r;
        for (i = 0; i < batch && rc == kIOReturnSuccess; i++) {
            uint8_t *row = buf + i * rowtot;
            rc = userIn(addr + (r + i) * srcPitch, row, rowbytes);
            if (rc == kIOReturnSuccess && padb) bcopy(row + rowbytes - padb, row + rowbytes, padb);
        }
        if (rc == kIOReturnSuccess) rc = fDev->vramCopyRows(fOwner, off + r * dstPitch, buf, rowtot, batch, dstPitch, swap);
        r += batch;
    }
    if (rc == kIOReturnSuccess && extra) {                                   /* rows below the picture: copies of the last one (still in the buffer: the final batch ended with it) */
        uint32_t e; const uint8_t *last = buf + ((nrows - 1u) % per) * rowtot;
        for (e = 0; e < extra && rc == kIOReturnSuccess; e++) rc = fDev->vramCopyRows(fOwner, off + (nrows + e) * dstPitch, last, rowtot, 1, dstPitch, swap);
    }
    IOFree(buf, BUFBYTES);
    return rc;
}

IOReturn RageLTGLClient::selVramRead(uint32_t off, uint32_t addr, uint32_t len, uint32_t flags)
{ runPending();
    uint8_t *buf; IOReturn rc = kIOReturnSuccess; uint32_t done = 0;
    if (!fDev) return kIOReturnNotAttached;
    if (fDev->modeGen() & 1u) return kIOReturnNotReady;
    if (!len || (len & 3u) || len > 0x100000u) return kIOReturnBadArgument;
    buf = (uint8_t *)IOMalloc(XFER_CHUNK);
    if (!buf) return kIOReturnNoMemory;
    while (done < len && rc == kIOReturnSuccess) {
        uint32_t n = len - done > XFER_CHUNK ? XFER_CHUNK : len - done;
        rc = fDev->vramCopyOut(fOwner, off + done, buf, n, flags);
        if (rc == kIOReturnSuccess) rc = userOut(addr + done, buf, n);
        done += n;
    }
    IOFree(buf, XFER_CHUNK);
    return rc;
}

IOReturn RageLTGLClient::selSetTexture(uint32_t index, uint32_t off, uint32_t fmt)
{ return fDev ? fDev->setTexture(fOwner, index, off, fmt) : kIOReturnNotAttached; }

IOReturn RageLTGLClient::selSwapTarget(uint32_t dstOff) { runPending(); return fDev ? fDev->swapTarget(fOwner, dstOff) : kIOReturnNotAttached; }

IOReturn RageLTGLClient::selPresentScaled(uint32_t s, uint32_t sz, uint32_t d, uint32_t dsz, uint32_t filter)
{ runPending(); return fDev ? fDev->presentEx(fOwner, s & 0xffffu, s >> 16, sz & 0xffffu, sz >> 16, d & 0xffffu, d >> 16, dsz & 0xffffu, dsz >> 16, filter) : kIOReturnNotAttached; }

IOReturn RageLTGLClient::selConfig(uint32_t key, uint32_t value)
{
    if (!fDev) return kIOReturnNotAttached;
#if RAGE_DEBUG_ENGTEST
    if (key == 30) { extern uint32_t g_rage_ci_dbg; g_rage_ci_dbg = value; return kIOReturnSuccess; }
    if (key >= 31 && key <= 33) { extern uint32_t g_rage_cmp_dbg[3]; g_rage_cmp_dbg[key - 31] = value; return kIOReturnSuccess; }
    if (key == 20) { fDev->simEvent(value & 0xffu, value >> 8); return kIOReturnSuccess; }          /* debug: inject a framebuffer notification (event | info << 8), e.g. 3|1<<8 = system will sleep */
#endif
    if (key == 40) { runPending(); fPace = value != 0; return kIOReturnSuccess; }
    if (key == 9 || key == 10) { fDev->vsyncConfig(key, value); return kIOReturnSuccess; }   /* v-sync experiment */
    if (key >= 3 && key <= 8) { fDev->quadConfig(key, value); return kIOReturnSuccess; }   /* textured-quad present biases (experiment) */
    if (key != 1 && key != 2 && key != 11 && key != 12 && key != 13) return kIOReturnBadArgument;      /* 1 = DMA batch submission, 2 = DMA texture/pixel upload, 11 = DVD MC/blit streams through the ring */
    fDev->dmaConfig(key, value);
    return kIOReturnSuccess;
}

IOReturn RageLTGLClient::selDisplay(uint32_t *gen, uint32_t *w, uint32_t *h, uint32_t *pitch, uint32_t *bpp, uint32_t *base)
{
    struct rage_display d; uint32_t g;
    if (!fDev) return kIOReturnNotAttached;
    fDev->displayInfo(&d, &g);
    *gen = g; *w = d.w; *h = d.h; *pitch = d.pitch_px; *bpp = d.bpp; *base = d.base;
    return kIOReturnSuccess;
}

IOReturn RageLTGLClient::selOvlOn(uint32_t off, uint32_t pitch, uint32_t src, uint32_t dst, uint32_t dsz, uint32_t bpp)
{
    if (!fDev) return kIOReturnNotAttached;
    return fDev->ovlOn(fOwner, off, pitch, src & 0xffffu, src >> 16, dst & 0xffffu, dst >> 16, dsz & 0xffffu, dsz >> 16, bpp & 0xffu, bpp >> 8);
}
IOReturn RageLTGLClient::selOvlOnYuv(uint32_t addr)
{
    RageOvlYuv a; IOReturn rc;
    if (!fDev) return kIOReturnNotAttached;
    rc = userIn(addr, (uint8_t *)&a, (uint32_t)sizeof a);
    return rc == kIOReturnSuccess ? fDev->ovlOnYuv(fOwner, &a) : rc;
}
IOReturn RageLTGLClient::selOvlFlipYuv(uint32_t offY, uint32_t offU, uint32_t offV)
{
    if (!fDev) return kIOReturnNotAttached;
    return fDev->ovlFlipYuv(fOwner, offY, offU, offV);
}
IOReturn RageLTGLClient::selOvlSetDst(uint32_t xy, uint32_t wh)
{
    if (!fDev) return kIOReturnNotAttached;
    return fDev->ovlSetDst(fOwner, xy & 0xffffu, xy >> 16, wh & 0xffffu, wh >> 16);
}
IOReturn RageLTGLClient::selOvlOff(void)
{
    if (!fDev) return kIOReturnNotAttached;
    return fDev->ovlOff(fOwner);
}
IOReturn RageLTGLClient::selOvlFlip(uint32_t off)
{
    if (!fDev) return kIOReturnNotAttached;
    return fDev->ovlFlip(fOwner, off);
}
IOReturn RageLTGLClient::clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory)
{
#if RAGE_DEBUG_ENGTEST
    if (type == 200 && fDev && fBenchLen) { *options = 0; *memory = fDev->apertureMemory(fOwner, fBenchOff, fBenchLen); return *memory ? kIOReturnSuccess : kIOReturnBadArgument; }
#endif
    if (type == RAGE_MEM_PACKETS && fDev) {
        if (!fPackets) fPackets = IOBufferMemoryDescriptor::withOptions(kIODirectionOutIn | kIOMemoryKernelUserShared, RAGE_PACKET_MAX_DW * 4u, page_size);
        if (!fPackets) return kIOReturnNoMemory;
        fPackets->retain();                                     /* the caller releases one */
        *options = 0; *memory = fPackets;
        return kIOReturnSuccess;
    }
    return kIOReturnUnsupported;
}
#if RAGE_FEAT_DVD
IOReturn RageLTGLClient::selMcBatch(uint32_t addr, uint32_t n)
{
    RageMcCmd *buf; uint32_t bytes; IOReturn rc; bool hold = (n & 0x80000000u) != 0;      /* bit 31: the blit call that follows continues this ring stream */
    n &= 0x7fffffffu;
    if (!fDev) return kIOReturnNotAttached;
    if (!n || n > RAGE_MC_MAX_CMDS) return kIOReturnBadArgument;
    bytes = n * (uint32_t)sizeof(RageMcCmd);
    uint32_t pa = tbl32(), pb, pc, pd;
    buf = (RageMcCmd *)IOMalloc(bytes);
    if (!buf) return kIOReturnNoMemory;
    pb = tbl32();
    rc = userIn(addr, (uint8_t *)buf, bytes);
    pc = tbl32();
    if (rc == kIOReturnSuccess) rc = fDev->mcBatch(fOwner, buf, n, hold);
    pd = tbl32();
    IOFree(buf, bytes);
    pf2[6] += ((pb - pa) + (tbl32() - pd)) >> 2; pf2[7] += (pc - pb) >> 2;
    return rc;
}

IOReturn RageLTGLClient::selCopyPlane(uint32_t src, uint32_t dst, uint32_t pitch, uint32_t dims)
{
    if (!fDev) return kIOReturnNotAttached;
    return fDev->copyPlane(fOwner, src, dst, pitch, dims & 0xffffu, dims >> 16);
}

IOReturn RageLTGLClient::selSpBlend(uint32_t addr, uint32_t n, uint32_t base, uint32_t size)
{
    RageSpSpan *buf; uint32_t bytes; IOReturn rc;
    if (!fDev) return kIOReturnNotAttached;
    if (!n || n > RAGE_SP_MAX_SPANS) return kIOReturnBadArgument;
    bytes = n * (uint32_t)sizeof(RageSpSpan);
    buf = (RageSpSpan *)IOMalloc(bytes);
    if (!buf) return kIOReturnNoMemory;
    rc = userIn(addr, (uint8_t *)buf, bytes);
    if (rc == kIOReturnSuccess) rc = fDev->spBlend(fOwner, buf, n, base, size);
    IOFree(buf, bytes);
    return rc;
}

IOReturn RageLTGLClient::selBlitRects(uint32_t addr, uint32_t n)
{
    RageBlit *lst; uint32_t bytes; IOReturn rc; bool hold = (n & 0x80000000u) != 0;       /* bit 31: more blits follow, keep the stream held (not kicked) */
    n &= 0x7fffffffu;
    if (!fDev) return kIOReturnNotAttached;
    if (!n || n > RAGE_BLIT_MAX) return kIOReturnBadArgument;
    bytes = n * (uint32_t)sizeof(RageBlit);
    uint32_t pa = tbl32(), pb, pc, pd;
    lst = (RageBlit *)IOMalloc(bytes);
    if (!lst) return kIOReturnNoMemory;
    pb = tbl32();
    rc = userIn(addr, (uint8_t *)lst, bytes);
    pc = tbl32();
    if (rc == kIOReturnSuccess) rc = fDev->blitRects(fOwner, lst, n, hold);
    pd = tbl32();
    IOFree(lst, bytes);
    pf2[14] += ((pb - pa) + (tbl32() - pd)) >> 2; pf2[15] += (pc - pb) >> 2;
    return rc;
}

IOReturn RageLTGLClient::selVramWriteRects(uint32_t addr, uint32_t n)
{
    RageRectUp *lst; uint32_t bytes, i; IOReturn rc; uint8_t *buf, *buf2; const uint32_t BUFBYTES = 32768u, BUFBYTES2 = 32768u;
    bool async = (n & 0x80000000u) != 0;                                /* bit 31: row-scatter transfer that runs concurrently with the engine (the caller guarantees disjoint rows); falls back to the CPU path */
    n &= 0x7fffffffu;
    if (!fDev) return kIOReturnNotAttached;
    if (fDev->modeGen() & 1u) return kIOReturnNotReady;
    if (!n || n > RAGE_RECT_MAX) return kIOReturnBadArgument;
    bytes = n * (uint32_t)sizeof(RageRectUp);
    lst = (RageRectUp *)IOMalloc(bytes);
    if (!lst) return kIOReturnNoMemory;
    buf = (uint8_t *)IOMalloc(BUFBYTES);
    buf2 = (uint8_t *)IOMalloc(BUFBYTES2);
    if (!buf || !buf2) { if (buf) IOFree(buf, BUFBYTES); if (buf2) IOFree(buf2, BUFBYTES2); IOFree(lst, bytes); return kIOReturnNoMemory; }
    rc = userIn(addr, (uint8_t *)lst, bytes);
    if (rc == kIOReturnSuccess && async && fDev->scatterOK()) {
        uint32_t *fbl = (uint32_t *)IOMalloc(2u * 1024u * 4u), *lnl = fbl ? fbl + 1024u : 0; uint8_t *stage; uint32_t maxB, maxR, used = 0, nr = 0; IOReturn sr;
        if (fbl) {
            sr = fDev->scatterBegin(&stage, &maxB, &maxR);
            if (sr == kIOReturnSuccess) {
                if (maxR > 1024u) maxR = 1024u;
                for (i = 0; i < n && sr == kIOReturnSuccess; i++) {
                    uint32_t w = lst[i].dims & 0xffffu, nrows = lst[i].dims >> 16, r = 0;
                    if (!w || (w & 3u) || w > 4096u || !nrows || nrows > 1024u || (lst[i].dstOff & 3u) || (lst[i].pitch & 3u) || lst[i].pitch < w || lst[i].pitch > 0x100000u) { fDev->scatterAbort(); sr = kIOReturnBadArgument; break; }
                    while (r < nrows && sr == kIOReturnSuccess) {
                        uint32_t j, batch = nrows - r, span;
                        if (nr >= maxR || used + w > maxB) {            /* table or stage full: send what is staged, then start a new one */
                            sr = fDev->scatterKick(fOwner, fbl, lnl, nr); used = nr = 0;
                            if (sr == kIOReturnSuccess) sr = fDev->scatterBegin(&stage, &maxB, &maxR);
                            if (sr != kIOReturnSuccess) break;
                            if (maxR > 1024u) maxR = 1024u;
                        }
                        if (batch > maxR - nr) batch = maxR - nr;
                        if (batch > (maxB - used) / w) batch = (maxB - used) / w;
                        if (batch > 1 && (batch - 1u) * lst[i].pitch + w > BUFBYTES2) { batch = (BUFBYTES2 - w) / lst[i].pitch + 1u; if (batch < 1) batch = 1; }
                        span = (batch - 1u) * lst[i].pitch + w;
                        if (batch > 1) {
                            sr = userIn(lst[i].srcAddr + r * lst[i].pitch, buf2, span);
                            if (sr == kIOReturnSuccess) for (j = 0; j < batch; j++) bcopy(buf2 + j * lst[i].pitch, stage + used + j * w, w);
                        } else sr = userIn(lst[i].srcAddr + r * lst[i].pitch, stage + used, w);
                        if (sr != kIOReturnSuccess) { fDev->scatterAbort(); break; }
                        for (j = 0; j < batch; j++) { fbl[nr + j] = lst[i].dstOff + (r + j) * lst[i].pitch; lnl[nr + j] = w; }
                        nr += batch; used += batch * w; r += batch;
                    }
                }
                if (sr == kIOReturnSuccess && nr) sr = fDev->scatterKick(fOwner, fbl, lnl, nr);
                else if (sr == kIOReturnSuccess) fDev->scatterAbort();
            }
            IOFree(fbl, 2u * 1024u * 4u);
            if (sr != kIOReturnUnsupported && sr != kIOReturnNotReady) { IOFree(buf2, BUFBYTES2); IOFree(buf, BUFBYTES); IOFree(lst, bytes); return sr; }
        }
    }
    for (i = 0; i < n && rc == kIOReturnSuccess; i++) {
        uint32_t w = lst[i].dims & 0xffffu, nrows = lst[i].dims >> 16, per, r = 0;
        if (!w || (w & 3u) || w > 4096u || !nrows || nrows > 1024u || (lst[i].dstOff & 3u) || (lst[i].pitch & 3u) || lst[i].pitch < w || lst[i].pitch > 0x100000u) { rc = kIOReturnBadArgument; break; }
        per = BUFBYTES / w;
        while (r < nrows && rc == kIOReturnSuccess) {
            uint32_t j, batch = nrows - r > per ? per : nrows - r;
            uint32_t span = (batch - 1u) * lst[i].pitch + w;
            if (batch > 1 && span <= BUFBYTES2) {                      /* one copy-in for the whole strided block, then compact the rows inside the kernel (a user copy per 16-byte row dominates otherwise) */
                rc = userIn(lst[i].srcAddr + r * lst[i].pitch, buf2, span);
                for (j = 0; j < batch && rc == kIOReturnSuccess; j++) bcopy(buf2 + j * lst[i].pitch, buf + j * w, w);
            } else
            for (j = 0; j < batch && rc == kIOReturnSuccess; j++) rc = userIn(lst[i].srcAddr + (r + j) * lst[i].pitch, buf + j * w, w);
            if (rc == kIOReturnSuccess) rc = fDev->vramCopyRows(fOwner, lst[i].dstOff + r * lst[i].pitch, buf, w, batch, lst[i].pitch, 0);
            r += batch;
        }
    }
    IOFree(buf2, BUFBYTES2); IOFree(buf, BUFBYTES); IOFree(lst, bytes);
    return rc;
}

IOReturn RageLTGLClient::selMcFix(uint32_t addr, uint32_t n)
{
    RageMcFix *buf; uint32_t bytes; IOReturn rc;
    if (!fDev) return kIOReturnNotAttached;
    if (!n || n > RAGE_MC_MAX_FIX) return kIOReturnBadArgument;
    bytes = n * (uint32_t)sizeof(RageMcFix);
    buf = (RageMcFix *)IOMalloc(bytes);
    if (!buf) return kIOReturnNoMemory;
    rc = userIn(addr, (uint8_t *)buf, bytes);
    if (rc == kIOReturnSuccess) rc = fDev->mcFix(fOwner, buf, n);
    IOFree(buf, bytes);
    return rc;
}
#endif

IOReturn RageLTGLClient::selMcExp(uint32_t src, uint32_t dst, uint32_t ph, uint32_t xy, uint32_t mv, uint32_t *out)
{
#if RAGE_DEBUG_ENGTEST
    if (!fDev) return kIOReturnNotAttached;
    return fDev->mcExp(fOwner, src, dst, ph, xy, mv, out);
#else
    (void)src; (void)dst; (void)ph; (void)xy; (void)mv; (void)out; return kIOReturnUnsupported;
#endif
}
IOReturn RageLTGLClient::selTexProbe(uint32_t tex, uint32_t dst, uint32_t packed, uint32_t palData, uint32_t *r740, uint32_t *r77c)
{
#if RAGE_DEBUG_ENGTEST
    uint32_t out[2] = { 0, 0 }; IOReturn rc;
    if (!fDev) return kIOReturnNotAttached;
    rc = fDev->texProbe(fOwner, tex, dst, packed, palData, out);
    *r740 = out[0]; *r77c = out[1];
    return rc;
#else
    (void)tex; (void)dst; (void)packed; (void)palData; (void)r740; (void)r77c; return kIOReturnUnsupported;
#endif
}
IOReturn RageLTGLClient::selApertureBench(uint32_t off, uint32_t len, uint32_t mode, uint32_t *wns, uint32_t *rns)
{
#if RAGE_DEBUG_ENGTEST
    if (!fDev) return kIOReturnNotAttached;
    fBenchOff = off; fBenchLen = len;
    return fDev->apertureBench(fOwner, off, len, mode, wns, rns);
#else
    (void)off; (void)len; (void)mode; (void)wns; (void)rns; return kIOReturnUnsupported;     /* debug builds only (the selector is not even reachable: getTargetAndMethodForIndex refuses it) */
#endif
}
#if RAGE_DEBUG_ENGTEST
IOReturn RageLTGLClient::selScanoutRead(uint32_t byteOff, uint32_t addr, uint32_t len)
{ runPending();
    uint8_t *buf; IOReturn rc = kIOReturnSuccess; uint32_t done = 0;
    if (!fDev) return kIOReturnNotAttached;
    buf = (uint8_t *)IOMalloc(XFER_CHUNK);
    if (!buf) return kIOReturnNoMemory;
    while (done < len && rc == kIOReturnSuccess) {
        uint32_t n = len - done > XFER_CHUNK ? XFER_CHUNK : len - done;
        rc = fDev->scanoutCopyOut(byteOff + done, buf, n);
        if (rc == kIOReturnSuccess) rc = userOut(addr + done, buf, n);
        done += n;
    }
    IOFree(buf, XFER_CHUNK);
    return rc;
}
IOReturn RageLTGLClient::selRegDump(uint32_t addr, uint32_t len)
{
    enum { kDumpPairs = 48 };
    uint32_t pairs[2 * kDumpPairs], n = 0; IOReturn rc;                  /* a pair is TWO words: the first version sized this in words and overran the kernel stack (panic Nov 25 22:2x) */
    if (!fDev) return kIOReturnNotAttached;
    rc = fDev->regDump(pairs, kDumpPairs, &n);
    if (rc != kIOReturnSuccess || n > kDumpPairs) return rc != kIOReturnSuccess ? rc : kIOReturnOverrun;
    if (len > n * 8) len = n * 8;
    return userOut(addr, (const uint8_t *)pairs, len & ~3u);
}
IOReturn RageLTGLClient::selOvlB0(uint32_t *before, uint32_t *readback, uint32_t *after)
{
    if (!fDev) return kIOReturnNotAttached;
    return fDev->ovlB0(before, readback, after);
}
#else
IOReturn RageLTGLClient::selScanoutRead(uint32_t, uint32_t, uint32_t) { return kIOReturnUnsupported; }
IOReturn RageLTGLClient::selRegDump(uint32_t, uint32_t) { return kIOReturnUnsupported; }
IOReturn RageLTGLClient::selOvlB0(uint32_t *, uint32_t *, uint32_t *) { return kIOReturnUnsupported; }
#endif
