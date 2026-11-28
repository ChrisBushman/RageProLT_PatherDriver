#include <stdlib.h>
#include <string.h>
#include "sp.h"

Sp *sp_new(void)
{
    Sp *s = (Sp *)calloc(1, sizeof *s); int i;
    if (!s) return 0;
    s->pool = (unsigned char *)malloc((size_t)SP_NBUF * (SP_A_BYTES + SP_B_BYTES + SP_D_BYTES) + 64);       /* (Apple's pool is 0xe0 bytes too short) */
    if (!s->pool) { free(s); return 0; }
    for (i = 0; i < SP_NBUF; i++) {
        unsigned char *base = (unsigned char *)(((unsigned long)s->pool + 31u) & ~31ul) + (size_t)i * (SP_A_BYTES + SP_B_BYTES + SP_D_BYTES);
        s->A[i] = base; s->B[i] = base + SP_A_BYTES; s->D[i] = base + SP_A_BYTES + SP_B_BYTES;
        sp_clear(s, i);
    }
    return s;
}
void sp_free(Sp *s) { if (s) { free(s->pool); free(s); } }
void sp_clear(Sp *s, int idx)
{
    if (!s || idx < 0 || idx >= SP_NBUF) return;
    memset(s->A[idx], 0, SP_A_BYTES); memset(s->B[idx], 0xff, SP_B_BYTES);
}

/* One display control command at D[idx][off] (spec 6.3).  Returns 0. */
int sp_dcsq(Sp *s, int idx, unsigned off, unsigned size)
{
    const unsigned char *d; unsigned end = off + size;
    if (!s || idx < 0 || idx >= SP_NBUF || off >= SP_D_BYTES) return 0;
    if (end > SP_D_BYTES) end = SP_D_BYTES;
    d = s->D[idx]; s->n_dcsq++;
    switch (d[off]) {
    case 0: case 1: s->display = 1; break;                                      /* FSTA_DSP / STA_DSP */
    case 2: s->display = 0; break;                                              /* STP_DSP */
    case 3: if (off + 2 < end) s->colors = (s->colors & ~0xffff0000u) | ((unsigned)(d[off + 2] & 15) << 16) | ((unsigned)(d[off + 2] >> 4) << 20) | ((unsigned)(d[off + 1] & 15) << 24) | ((unsigned)(d[off + 1] >> 4) << 28); break;
    case 4: if (off + 2 < end) s->contr = ((unsigned)(d[off + 2] & 15)) | ((unsigned)(d[off + 2] >> 4) << 4) | ((unsigned)(d[off + 1] & 15) << 8) | ((unsigned)(d[off + 1] >> 4) << 12); break;
    case 5: if (off + 6 < end) {                                                /* SET_DAREA: 10-bit x/y pairs */
        unsigned sx = ((unsigned)d[off + 1] << 4 & 0x3f0) | (d[off + 2] >> 4), ex = ((unsigned)(d[off + 2] & 3) << 8) | d[off + 3];
        unsigned sy = ((unsigned)d[off + 4] << 4 & 0x3f0) | (d[off + 5] >> 4), ey = ((unsigned)(d[off + 5] & 3) << 8) | d[off + 6];
        s->left = sx & ~15u; s->right = ex; s->top = sy; s->bottom = ey; } break;
    case 6: break;                                                              /* SET_DSPXA: the framework has already decoded the bitmap into A */
    case 7: {                                                                   /* CHG_COLCON: first LN_CTLI group into B (spec 6.3) */
        unsigned p = off + 3; unsigned char *B = s->B[idx];
        if (p + 4 <= end && d[p] != 0x0f) {
            unsigned csln = ((unsigned)(d[p] & 3) << 8) | d[p + 1], ncon = d[p + 2] >> 4, ctln = ((unsigned)(d[p + 2] & 3) << 8) | d[p + 3], k, ln;
            for (k = 0; k < ncon && k < 8 && p + 4 + 6 * (k + 1) <= end; k++) {
                const unsigned char *px = d + p + 4 + 6 * k; unsigned col = ((unsigned)px[0] << 8 | px[1]) & 0x3ff;
                for (ln = csln; ln <= ctln && ln < 576; ln++) { unsigned char *e = B + ((size_t)ln * 8 + k) * 8; memcpy(e, px + 2, 4); e[4] = (unsigned char)(col >> 8); e[5] = (unsigned char)col; e[6] = e[7] = 0; }
            }
        }
        } break;
    default: break;
    }
    return 0;
}
