/* kext/RageLTPhase.h - RAII phase marker for the hang watchdog (RageLTDevice::fPhase). */
#ifndef RAGE_LT_PHASE_H
#define RAGE_LT_PHASE_H
struct RagePhaseScope {
    RageLTDevice *d; uint32_t prev;
    RagePhaseScope(RageLTDevice *dev, uint32_t p) : d(dev), prev(dev->fPhase) { dev->phaseSet(p); }
    ~RagePhaseScope() { d->phaseSet(prev); }
};
#define RAGE_PHASE(code) RagePhaseScope rage_ph_(this, (code))
/* codes: 1 idleWait/dmaWait  2 eng_wait_idle  3 guiWait  4 xferWait  5 vsyncWait  6 vramCopyIn  7 vramCopyRows  8 vramCopyOut  9 dmaSubmit  10 presentEx kick */
#endif
