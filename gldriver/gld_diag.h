/* gld_diag.h - DIAGNOSTIC build instrumentation (compile with -DGLD_DIAG).  Release builds compile every macro here to nothing.
 * A heartbeat thread appends one line per second to ~/Library/Logs/RageGLDiag.log: frames presented, kernel calls and the time spent inside them,
 * texture uploads / allocation failures / evictions / CPU-sampled draws / replays, and the last phase the process entered.  It marks a line STALL when
 * no frame was presented for 2+ seconds, and then shows whether the process is inside a kernel call (which one, for how long) or in its own code. */
#ifndef GLD_DIAG_H
#define GLD_DIAG_H
#include <stdint.h>
enum { GD_FRAME, GD_SUBMIT, GD_REFUSED, GD_UPLOAD, GD_ALLOCFAIL, GD_EVICT, GD_CPUDRAW, GD_REPLAY, GD_PRESENT, GD_KCALL, GD_NCNT };
#ifdef GLD_DIAG
extern volatile uint32_t gd_cnt[GD_NCNT];
extern int gd_kr_;
void gd_start(void);                 /* idempotent: starts the heartbeat thread */
void gd_kenter(uint32_t sel);
void gd_kleave(void);
void gd_where(const char *w);        /* last phase entered (string literal) */
#define GD_INC(i)      (gd_cnt[i]++)
#define GD_WHERE(w)    gd_where(w)
#define GD_START()     gd_start()
#else
#define GD_INC(i)      ((void)0)
#define GD_WHERE(w)    ((void)0)
#define GD_START()     ((void)0)
#endif
#endif
