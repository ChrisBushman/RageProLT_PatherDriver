/* mc_xfer.c - experiment E4: a system-to-VRAM transfer running while an MC stream runs (bus-master ring), disjoint buffers.
 * Each round: random source plane A, MC batch A -> B (zero residual, CPU model), then at once a 256 KB upload into C (goes through the transfer path); fence by reading back. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include "ragegl.h"
#define PW 704
#define PH 480
#define NCMD 3000
static ragegl_t c;
static uint32_t rs = 0x1234567u;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static double now(void) { struct timeval tv; gettimeofday(&tv, 0); return tv.tv_sec * 1e3 + tv.tv_usec / 1e3; }
static unsigned char A[PW * (PH + 3)], B[PW * (PH + 3)], R[PW * (PH + 3)], U[262144], V[262144];
static int pred(int x2, int y2, int i, int j)
{
    int ax = x2 >> 1, ay = y2 >> 1, fx = x2 & 1, fy = y2 & 1;
    int a = A[(ay + j) * PW + ax + i], b = fx ? A[(ay + j) * PW + ax + i + 1] : 0, cc = fy ? A[(ay + j + 1) * PW + ax + i] : 0, d = (fx && fy) ? A[(ay + j + 1) * PW + ax + i + 1] : 0;
    if (fx && fy) return (((a + b + 1) >> 1) + ((cc + d + 1) >> 1) + 1) >> 1;
    if (fx) return (a + b + 1) >> 1;
    if (fy) return (a + cc + 1) >> 1;
    return a;
}
int main(int argc, char **argv)
{
    static RageMcCmd cm[RAGE_MC_MAX_CMDS]; uint32_t offA, offB, offC; int round, rounds = argc > 1 ? atoi(argv[1]) : 20, badMC = 0, badXF = 0, i, n;
    int async = argc > 2 ? atoi(argv[2]) : 1;
    if (ragegl_open(&c)) { printf("open failed\n"); return 1; }
    if (ragegl_alloc(c, PW * (PH + 3), 8, &offA) || ragegl_alloc(c, PW * (PH + 3), 8, &offB) || ragegl_alloc(c, 262144, 16, &offC)) { printf("alloc failed\n"); return 2; }
    ragegl_config(c, 2, 1); ragegl_config(c, 11, 1); ragegl_config(c, 12, async);
    printf("A 0x%x B 0x%x C 0x%x  (xfer concurrent with the MC stream: %d)\n", offA, offB, offC, async);
    for (round = 0; round < rounds; round++) {
        int bx, by; double t0, t1, t2, t3;
        for (i = 0; i < (int)sizeof A; i++) { A[i] = (unsigned char)rnd(); B[i] = 0; R[i] = 0; }
        for (i = 0; i < (int)sizeof U; i++) U[i] = (unsigned char)rnd();
        n = 0;
        for (by = 0; by + 16 <= PH && n < NCMD; by += 16) for (bx = 0; bx + 16 <= PW && n < NCMD; bx += 16) {
            RageMcCmd *m = &cm[n]; int mvx = (int)(rnd() % 9) - 4, mvy = (int)(rnd() % 9) - 4, j, ii;
            if (mvx + 2 * bx < 0 || mvy + 2 * by < 0 || ((mvx + 2 * bx) >> 1) + 17 > PW || ((mvy + 2 * by) >> 1) + 17 > PH) { mvx = 0; mvy = 0; }
            memset(m, 0, sizeof *m);
            m->srcOff = offA; m->srcOff2 = offA; m->dstOff = offB; m->stride = PW; m->width = PW; m->rows = PH; m->size = 0; m->flags = 0;
            m->x = (int16_t)bx; m->y = (int16_t)by; m->mvx = (int16_t)mvx; m->mvy = (int16_t)mvy; n++;
            for (j = 0; j < 16; j++) for (ii = 0; ii < 16; ii++) R[(by + j) * PW + bx + ii] = (unsigned char)pred(mvx + 2 * bx, mvy + 2 * by, ii, j);
        }
        ragegl_vwrite(c, offA, A, sizeof A, 0); ragegl_vwrite(c, offB, B, sizeof B, 0);       /* fences by itself: idle before the CPU stores */
        t0 = now();
        { kern_return_t kr = RGL_CALL(RAGE_GL_MC_BATCH, 2, 0, (uint32_t)(uintptr_t)cm, (uint32_t)n); if (kr) { printf("MC_BATCH failed 0x%x\n", kr); return 3; } }
        t1 = now();
        { kern_return_t kr = ragegl_vwrite(c, offC, U, sizeof U, 0); if (kr) { printf("vwrite failed 0x%x\n", kr); return 4; } }
        t2 = now();
        ragegl_vread(c, offB, B, sizeof B, 0); ragegl_vread(c, offC, V, sizeof V, 0);          /* the reads fence both */
        t3 = now();
        { int mm = 0, mx = 0; for (by = 0; by + 16 <= PH && by < (n / (PW / 16)) * 16; by++) for (bx = 0; bx + 16 <= PW; bx++) if (B[by * PW + bx] != R[by * PW + bx]) mm++; (void)mx; if (mm) badMC++; if (round < 3 || mm) printf("round %d: MC mismatching bytes %d\n", round, mm); }
        { int mm = memcmp(U, V, sizeof U) != 0; if (mm) badXF++; if (round < 3 || mm) printf("round %d: transfer %s\n", round, mm ? "MISMATCH" : "ok"); }
        if (round < 3) printf("   timing: MC call %.2f ms, transfer call %.2f ms, fence %.2f ms\n", t1 - t0, t2 - t1, t3 - t2);
    }
    printf("%d rounds: MC bad %d, transfer bad %d\n", rounds, badMC, badXF);
    ragegl_config(c, 12, 0); ragegl_config(c, 11, 0);
    return 0;
}
