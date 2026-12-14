/* tools/ragegl/reclaim_test.c - hardware test of the texture reclaim protocol between two kernel GL clients (docs/re-notes/qe-vram-reclaim-design.md 3.2-3.3, ABI in common/rage_abi.h).
 * Two connections = two owners.  A fills VRAM with texture blocks; B asks for more.  Checks: young blocks are not taken, cold ones are, the victim's epoch moves and its block list shrinks,
 * a stale epoch refuses SUBMIT_EX (nothing bound, nothing submitted) and FREE, an unowned texture offset is reported in the mask, a block bound by a recent submit survives, surfaces are never taken.
 * Build/run on the Panther host: make -C tools/ragegl reclaim_test; ./reclaim_test */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <IOKit/IOKitLib.h>
#include "rage_backend.h"
#include "rage_abi.h"

static int fails, checks;
#define CHECK(name, cond) do { checks++; if (cond) printf("PASS  %s\n", name); else { fails++; printf("FAIL  %s\n", name); } } while (0)
#define BLK (256u * 1024u)

/* SUBMIT_EX without register pairs: texture records only.  Returns the IOReturn, *status = the kernel's status word. */
static int submit_tex(rgb_t *b, const uint32_t *rec, uint32_t ntex, uint32_t epoch, uint32_t *status)
{
    uint32_t st = 0; int rc;
    rc = (int)IOConnectMethodScalarIScalarO(b->conn, RAGE_GL_SUBMIT_EX, 5, 1, 0u, 0u, (uint32_t)(uintptr_t)rec, ntex << 16, epoch, &st);
    *status = st; return rc;
}
static int has(const uint32_t *l, uint32_t n, uint32_t off) { uint32_t i; for (i = 0; i < n; i++) if (l[i] == off) return 1; return 0; }

int main(void)
{
    rgb_t A, B; uint32_t offs[600], n = 0, i, o = 0, cnt = 0, ep0, st = 0, listA[RAGE_TEX_BLOCKS_MAX], rec[2]; int rc;
    if (rgb_open(&A) || rgb_open(&B)) { printf("cannot open two kernel GL clients\n"); return 99; }
    CHECK("kext has texture reclaim (RAGE_GL_TEX_BLOCKS)", A.tex_reclaim && B.tex_reclaim);
    if (!A.tex_reclaim) return 98;
    CHECK("A surface", rgb_surface(&A, 64, 64, 2, 0) == 0);
    CHECK("B surface", rgb_surface(&B, 64, 64, 2, 0) == 0);

    /* ---- fill VRAM with A's texture blocks ---- */
    while (n < 600 && rgb_tex_alloc(&A, BLK, &offs[n]) == 0) n++;
    printf("      A holds %u blocks of %u KB\n", n, BLK / 1024u);
    CHECK("A filled VRAM with texture blocks", n >= 4);
    CHECK("TEX_BLOCKS lists them", rgb_tex_blocks(&A, listA, RAGE_TEX_BLOCKS_MAX, &cnt) == 0 && cnt == n);
    CHECK("surface blocks are not in the texture list", !has(listA, cnt, A.col_off));
    ep0 = A.epoch;

    /* ---- young blocks are protected ---- */
    CHECK("full VRAM + young blocks: B's texture alloc is refused", rgb_tex_alloc(&B, BLK, &o) != 0);
    CHECK("... and A's epoch did not move", (rgb_tex_blocks(&A, listA, RAGE_TEX_BLOCKS_MAX, &cnt), A.epoch == ep0 && cnt == n));

    /* ---- age the blocks: every SUBMIT_EX ticks the bind clock ---- */
    for (i = 0; i < 12; i++) { rc = submit_tex(&B, 0, 0, RAGE_EPOCH_ANY, &st); if (rc || st) break; }
    CHECK("B: 12 empty SUBMIT_EX calls ok, status 0", i == 12);

    /* ---- cold blocks are reclaimed ---- */
    rc = rgb_tex_alloc(&B, BLK, &o);
    CHECK("B's texture alloc now succeeds by reclaiming a cold block of A", rc == 0);
    CHECK("... the kernel reported A's epoch moved (B's own epoch_seen unchanged: B was not a victim)", B.epoch_seen == B.epoch);
    A.epoch = ep0;                                                       /* A has not refreshed yet: simulate the stale view */
    CHECK("A: FREE with the stale epoch is refused (RGB_STALE)", rgb_tex_free(&A, offs[0]) == RGB_STALE || rgb_tex_free(&A, offs[1]) == RGB_STALE);
    rec[0] = 0; rec[1] = offs[n - 1];
    rc = submit_tex(&A, rec, 1, ep0, &st);
    CHECK("A: SUBMIT_EX with the stale epoch returns RAGE_SUBMIT_STALE and binds/submits nothing", rc == 0 && (st & RAGE_SUBMIT_STALE));
    CHECK("A refreshes: fewer blocks, a newer epoch", rgb_tex_blocks(&A, listA, RAGE_TEX_BLOCKS_MAX, &cnt) == 0 && A.epoch != ep0 && cnt < n);
    { uint32_t lost = 0xffffffffu; for (i = 0; i < n; i++) if (!has(listA, cnt, offs[i])) lost = offs[i];
      CHECK("exactly one of A's blocks was taken", cnt == n - 1 && lost != 0xffffffffu);
      rec[0] = 0; rec[1] = lost;
      rc = submit_tex(&A, rec, 1, A.epoch, &st);
      CHECK("A: binding the reclaimed offset is reported in the mask (bit 0) and nothing is submitted", rc == 0 && (st & 1u) && !(st & RAGE_SUBMIT_STALE));
      CHECK("A: FREE of the reclaimed offset fails (not its block any more)", rgb_tex_free(&A, lost) != 0 && rgb_tex_free(&A, lost) != RGB_STALE); }
    for (i = 0; i < n && has(listA, cnt, offs[i]) == 0; i++) {}
    CHECK("A: binding an owned block with the current epoch is accepted", (rec[0] = 0, rec[1] = listA[cnt - 1], submit_tex(&A, rec, 1, A.epoch, &st) == 0 && st == 0));

    /* ---- a block bound by a recent submit survives; it is the youngest ---- */
    { uint32_t bound = listA[cnt - 1], before = cnt, o2 = 0;
      rc = rgb_tex_alloc(&B, BLK, &o2);                                  /* needs one more block: takes the coldest one that is NOT the bound one */
      (void)rgb_tex_blocks(&A, listA, RAGE_TEX_BLOCKS_MAX, &cnt);
      CHECK("B's next alloc succeeds", rc == 0);
      CHECK("the block A just bound was not the victim", has(listA, cnt, bound));
      CHECK("exactly one more block was taken", cnt == before - 1); }

    /* ---- surfaces are never reclaimed ---- */
    for (i = 0; i < 60; i++) { uint32_t tmp; if (rgb_tex_alloc(&B, BLK, &tmp)) break; }
    { uint8_t px[64]; CHECK("A's colour target block still readable after B took everything it could", rgb_readback(&A, A.col_off, px, sizeof px) == 0); }
    (void)rgb_tex_blocks(&A, listA, RAGE_TEX_BLOCKS_MAX, &cnt);
    CHECK("A's surface blocks are still A's (target readback/Z) and not in the texture list", !has(listA, cnt, A.col_off));

    rgb_release(&A); rgb_release(&B); rgb_close(&A); rgb_close(&B);
    printf("\nreclaim_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
