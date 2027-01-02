/* kext/RageLTGLClient.h - the new GL bundle's user client (RAGE_CLIENT_GL).  Selector contract: common/rage_abi.h.  No holds, no timers: close must stay trivial. */
#ifndef RAGELTGLCLIENT_H
#define RAGELTGLCLIENT_H

#include <IOKit/IOUserClient.h>
#include "rage_abi.h"

class RageLTDevice;
class IOBufferMemoryDescriptor;

class RageLTGLClient : public IOUserClient
{
    OSDeclareDefaultStructors(RageLTGLClient)

    RageLTDevice    *fDev;
    task_t           fTask;
    uint32_t         fOwner;
    uint32_t         fPace, fPendOn, fPend[6];   /* frame pacing (config key 40): a present is held until the client next draws, so the CPU does not wait for the chip at the swap */
    void             runPending(void);
    IOExternalMethod fMethods[RAGE_GL_SEL_COUNT];
    IOBufferMemoryDescriptor *fPackets;      /* the client-mapped packet buffer (RAGE_FBIT_SHARED), made on first map */

    IOReturn         userIn(uint32_t addr, uint8_t *dst, uint32_t len);       /* copy from the calling task */
    IOReturn         userOut(uint32_t addr, const uint8_t *src, uint32_t len);

public:
    virtual bool initWithTask(task_t owningTask, void *securityID, UInt32 type);
    virtual bool start(IOService *provider);
    virtual void free(void);
    virtual IOReturn clientClose(void);
    virtual IOReturn clientDied(void);
    virtual IOExternalMethod *getTargetAndMethodForIndex(IOService **target, UInt32 index);

    IOReturn selInfo(uint32_t *gen, uint32_t *features, uint32_t *usableEnd, uint32_t *flags);
    IOReturn selAlloc(uint32_t length, uint32_t align, uint32_t *offset, uint32_t *epoch);
    IOReturn selFree(uint32_t offset, uint32_t epoch);
    IOReturn selTexBlocks(uint32_t addr, uint32_t cap, uint32_t *count, uint32_t *epoch);
    IOReturn selSetTarget(uint32_t off, uint32_t pitch, uint32_t bpp, uint32_t w, uint32_t h);
    IOReturn selSetTargetBand(uint32_t off, uint32_t pitchbpp, uint32_t wh, uint32_t y01);
    IOReturn selSetTargetScanout(void);
    IOReturn selSurfRect(uint32_t id, uint32_t idx, uint32_t *xy, uint32_t *wh, uint32_t *count);
    IOReturn selSurfBounds(uint32_t id, uint32_t *xy, uint32_t *wh, uint32_t *gen);
    IOReturn selSetScissor(uint32_t l, uint32_t r, uint32_t t, uint32_t b);
    IOReturn selSetZ(uint32_t off, uint32_t pitch);
    IOReturn selFill(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color);
    IOReturn selSubmit(uint32_t addr, uint32_t npairs);
    IOReturn selSprites(uint32_t addr, uint32_t len);
    IOReturn selSubmitEx(uint32_t addr, uint32_t npairs, uint32_t texAddr, uint32_t fmts, uint32_t epoch, uint32_t *status);
    IOReturn selFence(uint32_t seq, uint32_t *completed);
    IOReturn selCopyTarget(uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t dx, uint32_t dy);
    IOReturn selCopyFromScanout(uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t dx, uint32_t dy);
    IOReturn selPresent(uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t dx, uint32_t dy);
    IOReturn selVramWrite(uint32_t off, uint32_t addr, uint32_t len, uint32_t flags);
    IOReturn selVramWriteRows(uint32_t off, uint32_t addr, uint32_t dims, uint32_t srcPitch, uint32_t dstPitch, uint32_t flags);
    IOReturn selVramRead(uint32_t off, uint32_t addr, uint32_t len, uint32_t flags);
    IOReturn selDisplay(uint32_t *gen, uint32_t *w, uint32_t *h, uint32_t *pitch, uint32_t *bpp, uint32_t *base);
    IOReturn selClearZ(uint32_t value);
    IOReturn selClearZRect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value);
    IOReturn selSetTexture(uint32_t index, uint32_t off, uint32_t fmt);
    IOReturn selConfig(uint32_t key, uint32_t value);
    IOReturn selSwapTarget(uint32_t dstOff);
    IOReturn selPresentScaled(uint32_t s, uint32_t sz, uint32_t d, uint32_t dsz, uint32_t filter);
    IOReturn selScanoutRead(uint32_t byteOff, uint32_t addr, uint32_t len);
    uint32_t fBenchOff, fBenchLen;                       /* RAGE_DEBUG_ENGTEST: block the last aperture benchmark used; map type 200 maps exactly that block */
    virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory);   /* debug only: type 200 */
    IOReturn selApertureBench(uint32_t off, uint32_t len, uint32_t mode, uint32_t *wns, uint32_t *rns);   /* RAGE_DEBUG_ENGTEST only */
    IOReturn selCopyPlane(uint32_t src, uint32_t dst, uint32_t pitch, uint32_t dims);                  /* RAGE_FEAT_DVD */
    IOReturn selSpBlend(uint32_t addr, uint32_t n, uint32_t base, uint32_t size);                       /* RAGE_FEAT_DVD */
    IOReturn selBlitRects(uint32_t addr, uint32_t n);
    IOReturn selVramWriteRects(uint32_t addr, uint32_t n);
    IOReturn selMcFix(uint32_t addr, uint32_t n);                                                      /* RAGE_FEAT_DVD */
    IOReturn selMcBatch(uint32_t addr, uint32_t n);                                                    /* RAGE_FEAT_DVD */
    IOReturn selMcExp(uint32_t src, uint32_t dst, uint32_t ph, uint32_t xy, uint32_t mv, uint32_t *out);   /* RAGE_DEBUG_ENGTEST only */
    IOReturn selTexProbe(uint32_t tex, uint32_t dst, uint32_t packed, uint32_t palData, uint32_t *r740, uint32_t *r77c);   /* RAGE_DEBUG_ENGTEST only */
    IOReturn selRegDump(uint32_t addr, uint32_t len);       /* debug builds only, read-only */
    IOReturn selOvlOn(uint32_t off, uint32_t pitch, uint32_t src, uint32_t dst, uint32_t dsz, uint32_t bpp);   /* RAGE_FEAT_OVERLAY */
    IOReturn selOvlOnYuv(uint32_t addr);                                                              /* RAGE_FEAT_OVERLAY */
    IOReturn selOvlFlipYuv(uint32_t offY, uint32_t offU, uint32_t offV);
    IOReturn selOvlOff(void);
    IOReturn selOvlSetDst(uint32_t xy, uint32_t wh);
    IOReturn selOvlFlip(uint32_t off);
    IOReturn selOvlB0(uint32_t *before, uint32_t *readback, uint32_t *after);   /* debug builds only: overlay step B0 */
};

#endif
