/* Sub-picture (SP) and button state of the Rage DVD bundle (docs/re-notes/r128-dvd-driver/C_setup_ring_overlay.md sections 1.10-1.18, 6).
 * The framework writes raw SP data and the decoded 2 bpp bitmap A into buffers this module owns (DVDDriverGetSPBuffer), then drives the display
 * control sequence commands through DVDDriverApplySPDCSQ.  Integer only. */
#ifndef RAGE_SP_H
#define RAGE_SP_H
#include <stddef.h>
#define SP_NBUF 8
#define SP_A_BYTES 0x1b000u     /* bitmap A: 192 bytes/line x 576 lines */
#define SP_B_BYTES 0x9000u      /* colour-change map B: 576 lines x 8 entries x 8 bytes */
#define SP_D_BYTES 0xe000u      /* raw SP packet */
typedef struct { unsigned off; unsigned short len; unsigned char alpha, val; } SpSpan;      /* same layout as RageSpSpan (kernel) */
typedef struct { SpSpan *v; int n, cap; } SpList;
typedef struct Sp {
    unsigned char *pool, *A[SP_NBUF], *B[SP_NBUF], *D[SP_NBUF];
    int enabled, display, cur, btn_on;
    unsigned top, bottom, left, right;          /* display area of the current picture (SET_DAREA / ShowSPBuffer rect) */
    unsigned colors, contr;                     /* reg 0x151: palette indices (bits 31:16) and contrast (15:0), 4 nibbles each */
    unsigned pal[16];                           /* 0x00YYCrCb as the framework passes it */
    unsigned btn_rect[4], btn_param;
    unsigned long n_dcsq, n_show;
    SpList lst[3];                              /* composite spans for Y, Cb, Cr (offsets relative to the plane) */
    int dirty, b_w, b_h, b_py, b_pc, any;       /* lst is valid for this video geometry when !dirty */
} Sp;
Sp *sp_new(void);
void sp_free(Sp *s);
void sp_clear(Sp *s, int idx);
int sp_dcsq(Sp *s, int idx, unsigned off, unsigned size);
int sp_build(Sp *s, int vw, int vh, int pitchY, int pitchC);   /* (re)build the span lists if needed; returns 1 when something is to be drawn */
#endif
