/* config/features.h - build-time feature switches for the Rage LT Pro driver (docs/standalone-driver-design.md 3.2).
 * Override on the compiler line, e.g.  -DRAGE_FEAT_DVD=0.  A feature set to 0 removes its classes, selectors and plist keys.
 * 2D acceleration is NOT optional: software 2D is not acceptable (user, Nov 24), so RAGE_FEAT_2D_GA exists only so that
 * early skeleton builds can omit it; release builds must leave it 1 (checked by `make features-check`). */
#ifndef RAGE_FEATURES_H
#define RAGE_FEATURES_H

#ifndef RAGE_FEAT_PANIC_LOG
#define RAGE_FEAT_PANIC_LOG   1   /* RAM ring + file + UDP diagnostics                                   (Phase 2) */
#endif
#ifndef RAGE_FEAT_2D_GA
#define RAGE_FEAT_2D_GA       1   /* stock-compatible 2D context for ATIRageProGA.plugin                 (Phase 5) */
#endif
#ifndef RAGE_FEAT_SLEEPWAKE
#define RAGE_FEAT_SLEEPWAKE   1   /* power management; Lombard only, unverifiable on the G4 rig          (Phase 5) */
#endif
#ifndef RAGE_FEAT_DMA
#define RAGE_FEAT_DMA         1   /* bus-master ring for commands and texture upload; 0 = PIO only       (Phase 1+) */
#endif
#ifndef RAGE_FEAT_OVERLAY
#define RAGE_FEAT_OVERLAY     1   /* video overlay (stock has none)                                      (Phase 5) */
#endif
#ifndef RAGE_FEAT_SCALER
#define RAGE_FEAT_SCALER      1   /* hardware scaler / full-screen upscale                               (Phase 5) */
#endif
#ifndef RAGE_FEAT_DVD
#define RAGE_FEAT_DVD         1   /* DVD motion-compensation assist (stock has none)                     (Phase 5) */
#endif
#ifndef RAGE_FEAT_FS_SCALE
#define RAGE_FEAT_FS_SCALE    1   /* full-screen 32 bpp inside 8 MB VRAM (bug L4)                        (Phase 3/5) */
#endif
#ifndef RAGE_VRAM_WC
#define RAGE_VRAM_WC          1   /* second, write-combined VRAM mapping used only for texture-upload data stores (3.2x faster than the inhibited map; beats the DMA path end to end, Nov 27); registers stay on the inhibited map. 0 = single inhibited map */
#endif
#ifndef RAGE_VSYNC_DEFAULT
#define RAGE_VSYNC_DEFAULT    3   /* v-sync wait before a raw-copy present: 0 off, 1 poll (100% CPU), 3 sleep-then-spin (27% CPU); RAGE_GL_CONFIG key 9 overrides at run time (blind tearing test Nov 27: off tears, 1 and 3 do not) */
#endif
#ifndef RAGE_HANG_WATCHDOG
#define RAGE_HANG_WATCHDOG    0   /* DEBUG ONLY: kernel thread that logs (and after 12 s panics) when fLock stays held; the G4 no-panic hang it was written for turned out to be a platform issue.  Never in release. */
#endif
#ifndef RAGE_WD_NOPANIC
#define RAGE_WD_NOPANIC       0   /* DIAGNOSTIC builds: the watchdog logs to system.log and never panics.  Never in release. */
#endif
#ifndef RAGE_DMA_FIX
#define RAGE_DMA_FIX          0   /* CANDIDATE fixes for the Lombard DMA stall: wall-time wait bound, PCI abort clearing, fallback to PIO after repeated GUI-stream timeouts.  Off in release until proven. */
#endif
#ifndef RAGE_WAIT_MS_DEFAULT
#define RAGE_WAIT_MS_DEFAULT  1500 /* RAGE_DMA_FIX: every bounded engine wait lasts at least this many ms (it is otherwise 400000 register reads = 155 ms on a G4, ~100 ms on a Lombard) */
#endif
#ifndef RAGE_DMA_FAIL_LIMIT_DEFAULT
#define RAGE_DMA_FAIL_LIMIT_DEFAULT 3 /* RAGE_DMA_FIX: unforgiven GUI-stream timeouts (leaky: 1 forgiven per 16 good batches) after which the DMA command path is switched off (PIO).  0 = never */
#endif
#ifndef RAGE_DIAG
#define RAGE_DIAG             0   /* DIAGNOSTIC builds: DMA timeout reports (system.log), register-read timing, VRAM allocator snapshot, `ragelt dma on|off`.  Never in release. */
#endif
#ifndef RAGE_DEBUG_PANIC
#define RAGE_DEBUG_PANIC      0   /* DEBUG ONLY: a selector that panics on purpose, to test what the capture paths preserve. Never in release. */
#endif
#ifndef RAGE_DEBUG_ENGTEST
#define RAGE_DEBUG_ENGTEST    0   /* DEBUG ONLY: in-kernel engine self-test (scissor containment proof, E1). Writes engine registers; never in release. */
#endif
#ifndef RAGE_DEBUG_TRACE
#define RAGE_DEBUG_TRACE      0   /* verbose, fsync'd trace; off in release                                        */
#endif

/* feature bits as reported by the kext (values in common/rage_abi.h) */
#define RAGE_FEATURE_BITS ((RAGE_FEAT_PANIC_LOG ? 0x01u : 0u) | (RAGE_FEAT_2D_GA ? 0x02u : 0u) | (RAGE_FEAT_SLEEPWAKE ? 0x04u : 0u) | \
                           (RAGE_FEAT_DMA ? 0x08u : 0u) | (RAGE_FEAT_OVERLAY ? 0x10u : 0u) | (RAGE_FEAT_SCALER ? 0x20u : 0u) | \
                           (RAGE_FEAT_DVD ? 0x40u : 0u) | (RAGE_FEAT_FS_SCALE ? 0x80u : 0u))

/* The FPU is never used in the kernel (design 2). */
#define RAGE_KERNEL_NO_FP 1

#endif
