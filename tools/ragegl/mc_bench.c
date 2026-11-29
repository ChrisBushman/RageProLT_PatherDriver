/* mc_bench.c - engine cost per MC command class (RAGE_GL_MC_BATCH): block size, half-pel kind, one/two-way, add vs write mode.  Times a batch of tiled blocks over a 704x480 plane. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include "ragegl.h"
#define PW 704
#define PH 480
static ragegl_t c;
static const int BW[4] = { 16, 16, 8, 8 }, BH[4] = { 16, 8, 8, 4 };
static double now(void) { struct timeval tv; gettimeofday(&tv, 0); return tv.tv_sec * 1e6 + tv.tv_usec; }
int main(void)
{
    static RageMcCmd cm[RAGE_MC_MAX_CMDS]; static unsigned char A[PW * (PH + 3)];
    uint32_t offA, offB, offC; int sz, mvk, two, wr, i;
    static const int mvs[4][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 1 } }; static const char *mvn[4] = { "int", "half-x", "half-y", "half-xy" };
    if (ragegl_open(&c)) { printf("open failed\n"); return 1; }
    if (ragegl_alloc(c, PW * (PH + 3), 8, &offA) || ragegl_alloc(c, PW * (PH + 3), 8, &offB) || ragegl_alloc(c, PW * (PH + 3), 8, &offC)) { printf("alloc failed\n"); return 2; }
    for (i = 0; i < (int)sizeof A; i++) A[i] = (unsigned char)(i * 7);
    ragegl_vwrite(c, offA, A, sizeof A, 0); ragegl_vwrite(c, offC, A, sizeof A, 0);
    printf("class                          cmds   us/cmd  Mpix/s\n");
    for (sz = 0; sz < 4; sz++) for (two = 0; two < 2; two++) for (mvk = 0; mvk < 4; mvk++) for (wr = 0; wr < 2; wr++) {
        int n = 0, bx, by, rep; double best = 1e9;
        if (two && mvk != 0 && mvk != 3) continue;
        if (sz > 1 && mvk == 1) continue;
        for (by = 0; by + BH[sz] <= PH - 2 && n < RAGE_MC_MAX_CMDS; by += BH[sz]) for (bx = 0; bx + BW[sz] <= PW - 2 && n < RAGE_MC_MAX_CMDS; bx += BW[sz]) {
            RageMcCmd *m = &cm[n++]; memset(m, 0, sizeof *m);
            m->srcOff = offA; m->srcOff2 = offC; m->dstOff = offB; m->stride = PW; m->width = PW; m->rows = PH; m->size = (uint8_t)sz; m->flags = (uint8_t)((two ? RAGE_MC_TWOWAY : 0) | (wr ? RAGE_MC_WRITE : 0));
            m->x = (int16_t)bx; m->y = (int16_t)by; m->mvx = (int16_t)(mvs[mvk][0]); m->mvy = (int16_t)(mvs[mvk][1]); m->mv2x = m->mvx; m->mv2y = m->mvy;
            if (bx + 2 * 0 < 0) m->mvx = 0;
        }
        for (rep = 0; rep < 4; rep++) {
            double t0 = now(); kern_return_t kr = RGL_CALL(RAGE_GL_MC_BATCH, 2, 0, (uint32_t)(uintptr_t)cm, (uint32_t)n); double t1 = now();
            if (kr) { printf("batch failed 0x%x (sz %d two %d mv %d wr %d)\n", kr, sz, two, mvk, wr); break; }
            if (t1 - t0 < best) best = t1 - t0;
        }
        printf("sz%d %s %-7s %-5s %6d %8.2f %7.1f\n", sz, two ? "two" : "one", mvn[mvk], wr ? "write" : "add", n, best / n, (double)BW[sz] * BH[sz] * n / best);
    }
    return 0;
}
