/* rect_scatter.c - experiment E5: residual rectangles uploaded by the row-scatter transfer (RAGE_GL_VRAM_WRITE_RECTS with bit 31), checked byte for byte,
 * (mode 0) engine idle, (mode 1) while an MC ring stream runs on other buffers.  usage: rect_scatter ROUNDS MODE */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include "ragegl.h"
#define PW 704
#define PH 480
#define NCMD 1300
static ragegl_t c;
static uint32_t rs = 0x2468aceu;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static double now(void) { struct timeval tv; gettimeofday(&tv, 0); return tv.tv_sec * 1e3 + tv.tv_usec / 1e3; }
static unsigned char A[PW * (PH + 3)], B[PW * (PH + 3)], H[PW * PH], V[PW * PH], X[PW * PH];
int main(int argc, char **argv)
{
    static RageMcCmd cm[NCMD]; static RageRectUp ul[600];
    uint32_t offA, offB, offC; int rounds = argc > 1 ? atoi(argv[1]) : 20, mode = argc > 2 ? atoi(argv[2]) : 0, round, bad = 0, i, n, nr;
    if (ragegl_open(&c)) { printf("open failed\n"); return 1; }
    if (ragegl_alloc(c, PW * (PH + 3), 8, &offA) || ragegl_alloc(c, PW * (PH + 3), 8, &offB) || ragegl_alloc(c, PW * PH, 16, &offC)) { printf("alloc failed\n"); return 2; }
    ragegl_config(c, 11, mode); ragegl_config(c, 13, 1);
    for (round = 0; round < rounds; round++) {
        double t0, t1, t2; int by, bx, bytes = 0;
        for (i = 0; i < (int)sizeof A; i++) { A[i] = (unsigned char)rnd(); B[i] = 0; }
        for (i = 0; i < PW * PH; i++) { H[i] = (unsigned char)rnd(); X[i] = 0; }
        ragegl_vwrite(c, offA, A, sizeof A, 0); ragegl_vwrite(c, offB, B, sizeof B, 0); ragegl_vwrite(c, offC, X, sizeof X, 0);
        n = 0;
        for (by = 0; by + 16 <= PH && n < NCMD; by += 16) for (bx = 0; bx + 16 <= PW && n < NCMD; bx += 16) {
            RageMcCmd *m = &cm[n++]; memset(m, 0, sizeof *m);
            m->srcOff = offA; m->srcOff2 = offA; m->dstOff = offB; m->stride = PW; m->width = PW; m->rows = PH; m->size = 0; m->flags = 0; m->x = (int16_t)bx; m->y = (int16_t)by;
        }
        nr = 0;
        while (nr < 500) {                                   /* random rectangles, non-overlapping not required: later rows overwrite the same data, expected image built in the same order */
            int w = 4 * (1 + (int)(rnd() % 120)), x0 = 4 * (int)(rnd() % ((PW - w) / 4 + 1)), rows = 1 + (int)(rnd() % 32), l0 = (int)(rnd() % (PH - rows + 1)), j;
            ul[nr].dstOff = offC + (uint32_t)(l0 * PW + x0); ul[nr].srcAddr = (uint32_t)(uintptr_t)(H + l0 * PW + x0); ul[nr].dims = (uint32_t)w | ((uint32_t)rows << 16); ul[nr].pitch = PW;
            for (j = 0; j < rows; j++) memcpy(X + (l0 + j) * PW + x0, H + (l0 + j) * PW + x0, w);
            bytes += w * rows; nr++;
        }
        t0 = now();
        if (mode) { kern_return_t kr = RGL_CALL(RAGE_GL_MC_BATCH, 2, 0, (uint32_t)(uintptr_t)cm, (uint32_t)n); if (kr) { printf("MC_BATCH failed 0x%x\n", kr); return 3; } }
        t1 = now();
        { kern_return_t kr = RGL_CALL(RAGE_GL_VRAM_WRITE_RECTS, 2, 0, (uint32_t)(uintptr_t)ul, (uint32_t)nr | 0x80000000u); if (kr) { printf("RECTS failed 0x%x\n", kr); return 4; } }
        t2 = now();
        memset(V, 0xa5, sizeof V);
        ragegl_vread(c, offC, V, sizeof V, 0);               /* fences everything */
        { int mm = memcmp(V, X, sizeof V) != 0; if (mm) { int k, cnt = 0; for (k = 0; k < PW * PH; k++) if (V[k] != X[k]) cnt++; printf("round %d: MISMATCH %d bytes\n", round, cnt); bad++; } else if (round < 3) printf("round %d: ok (%d rect bytes, %d rects)  MC call %.2f ms, rects call %.2f ms\n", round, bytes, nr, t1 - t0, t2 - t1); }
        if (mode) { ragegl_vread(c, offB, B, sizeof B, 0); { int mm = 0; (void)mm; } }
    }
    printf("%d rounds, mode %d: %d bad\n", rounds, mode, bad);
    ragegl_config(c, 13, 0); ragegl_config(c, 11, 0);
    return 0;
}
