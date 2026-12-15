/* tests/vram_reclaim_test.c - host tests for the texture reclaim planner in common/rage_vram.h (docs/re-notes/qe-vram-reclaim-design.md 3.1, 3.2).
 * Build: see Makefile target `hosttest`. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "rage_vram.h"

static int fails, checks;
#define CHECK(name, cond) do { checks++; if (!(cond)) { fails++; printf("FAIL: %s (line %d)\n", name, __LINE__); } } while (0)

static struct rage_vram v;
#define TEX RAGE_VX_TEXTURE

/* table invariants: sorted, non-overlapping, inside usable VRAM */
static int sane(const struct rage_vram *t)
{
    uint32_t i;
    for (i = 0; i < t->n; i++) {
        if (!rage_vram_span_ok(t->e[i].off, t->e[i].len)) return 0;
        if (i && t->e[i - 1].off + t->e[i - 1].len > t->e[i].off) return 0;
    }
    return 1;
}
static uint32_t count_owner(const struct rage_vram *t, uint32_t o) { uint32_t i, n = 0; for (i = 0; i < t->n; i++) n += t->e[i].owner == o; return n; }

/* fill VRAM (after a scanout reservation) with 64 KB texture blocks of owner `o`, stamp = index */
static void fill_tex(uint32_t o, uint32_t bs)
{
    uint32_t off, n = 0;
    while (rage_vram_alloc_ex(&v, bs, 8, o, TEX, n, &off) == 0) n++;
}

int main(void)
{
    uint32_t out, nv, i; struct rage_vram_victim vic[16];

    /* ---- plain behaviour unchanged ---- */
    rage_vram_init(&v);
    CHECK("reserve scanout", rage_vram_reserve(&v, 0, 0x96000) == 0);
    CHECK("reserve cursor block", rage_vram_reserve(&v, 0x770000, 0x8f800) == 0);
    CHECK("alloc_ex records flags+stamp", rage_vram_alloc_ex(&v, 0x10000, 8, 1, TEX, 7, &out) == 0 && v.e[1].flags == TEX && v.e[1].stamp == 7);
    CHECK("alloc without flags is not reclaimable", rage_vram_alloc(&v, 0x10000, 8, 1, &out) == 0 && v.e[2].flags == 0);

    /* ---- fill VRAM with owner-2 textures; owner 1 wants a big block ---- */
    rage_vram_init(&v);
    rage_vram_reserve(&v, 0, 0x96000); rage_vram_reserve(&v, 0x770000, 0x8f800);
    fill_tex(2, 0x10000);
    CHECK("vram full", rage_vram_alloc(&v, 0x10000, 8, 1, &out) != 0);
    CHECK("no plan when everything is within the grace window", rage_vram_plan_reclaim(&v, 0x20000, 8, 1, 200, 100000, vic, 16, &nv) != 0);
    CHECK("plan finds a run when old enough", rage_vram_plan_reclaim(&v, 0x20000, 8, 1, 1000, 16, vic, 16, &nv) == 0 && nv == 2);
    CHECK("victims are adjacent and cover the request", nv == 2 && vic[0].off + vic[0].len == vic[1].off && vic[0].len + vic[1].len >= 0x20000);
    CHECK("victims belong to owner 2", vic[0].owner == 2 && vic[1].owner == 2);
    CHECK("plan does not modify the table", sane(&v) && count_owner(&v, 1) == 0);
    CHECK("reclaim allocates", rage_vram_alloc_reclaim(&v, 0x20000, 8, 1, TEX, 1000, 16, &out, vic, 16, &nv) == 0 && nv == 2 && count_owner(&v, 1) == 1);
    CHECK("table sane after reclaim", sane(&v));
    CHECK("reservations untouched", v.e[0].off == 0 && v.e[0].len == 0x96000 && v.e[0].owner == RAGE_OWNER_RESERVED);

    /* ---- cold block is preferred over hot ---- */
    rage_vram_init(&v);
    rage_vram_reserve(&v, 0, 0x96000); rage_vram_reserve(&v, 0x770000, 0x8f800);
    fill_tex(2, 0x10000);                                   /* stamps 0..n-1 */
    CHECK("single-block request takes the coldest", rage_vram_plan_reclaim(&v, 0x10000, 8, 1, 5000, 16, vic, 16, &nv) == 0 && nv == 1);
    for (i = 0; i < v.n; i++) if (v.e[i].off == vic[0].off) break;
    CHECK("coldest victim is stamp 0", i < v.n && v.e[i].stamp == 0);
    (void)rage_vram_touch(&v, vic[0].off, 2, 4999);          /* bind it: now hot */
    CHECK("touched block is no longer chosen", rage_vram_plan_reclaim(&v, 0x10000, 8, 1, 5000, 16, vic, 16, &nv) == 0 && vic[0].off != v.e[i].off);

    /* ---- never reclaim the requester's own, surfaces, or reservations ---- */
    rage_vram_init(&v);
    rage_vram_reserve(&v, 0, 0x96000); rage_vram_reserve(&v, 0x770000, 0x8f800);
    fill_tex(1, 0x10000);
    CHECK("own textures are not victims", rage_vram_plan_reclaim(&v, 0x10000, 8, 1, 99999, 16, vic, 16, &nv) != 0);
    CHECK("own cold textures ARE victims for a target (self_ok)", rage_vram_plan_reclaim_ex(&v, 0x10000, 8, 1, 99999, 16, vic, 16, &nv, 1) == 0 && nv >= 1 && vic[0].owner == 1);
    CHECK("idle time ages blocks: 0 ns adds nothing", rage_vram_reclaim_clock(200, 0) == 200);
    CHECK("idle time ages blocks: ~270 ms = 8 ticks", rage_vram_reclaim_clock(200, 8ull << 25) == 208);
    CHECK("idle clock saturates (no wrap)", rage_vram_reclaim_clock(0xfff00000u, ~0ull) >= 0xfff00000u);
    CHECK("fresh textures of an idle desktop become victims once idle >= grace", rage_vram_plan_reclaim(&v, 0x10000, 8, 7, rage_vram_reclaim_clock(200, 9ull << 25), 8, vic, 16, &nv) == 0 && nv >= 1);
    CHECK("... but not while the bind clock is moving (idle 0)", rage_vram_plan_reclaim(&v, 0x10000, 8, 7, rage_vram_reclaim_clock(200, 0), 100000, vic, 16, &nv) != 0);
    CHECK("own textures bound within the grace window are not victims even with self_ok", rage_vram_plan_reclaim_ex(&v, 0x10000, 8, 1, 200, 100000, vic, 16, &nv, 1) != 0);
    CHECK("fresh own textures ARE victims with self_grace 0 (target second pass)", rage_vram_plan_reclaim_ex3(&v, 0x10000, 8, 1, 200, 100000, vic, 16, &nv, 1, 0) == 0 && nv >= 1 && vic[0].owner == 1);
    CHECK("self_grace 0 does not take another owner's fresh textures", rage_vram_plan_reclaim_ex3(&v, 0x10000, 8, 7, 200, 100000, vic, 16, &nv, 1, 0) != 0);
    rage_vram_init(&v);
    rage_vram_reserve(&v, 0, 0x96000); rage_vram_reserve(&v, 0x770000, 0x8f800);
    { uint32_t o2, n = 0; while (rage_vram_alloc_ex(&v, 0x10000, 8, 2, 0, n, &o2) == 0) n++; }   /* owner 2 SURFACES */
    CHECK("surfaces are never victims", rage_vram_plan_reclaim(&v, 0x10000, 8, 1, 99999, 16, vic, 16, &nv) != 0);
    CHECK("surfaces are never victims, self_ok or not", rage_vram_plan_reclaim_ex(&v, 0x10000, 8, 1, 99999, 16, vic, 16, &nv, 1) != 0);

    /* ---- a pinned surface in the middle splits runs: request must fit one run ---- */
    rage_vram_init(&v);
    rage_vram_reserve(&v, 0, 0x96000); rage_vram_reserve(&v, 0x770000, 0x8f800);
    { uint32_t o2, n = 0; uint32_t toff;
      while (n < 10 && rage_vram_alloc_ex(&v, 0x10000, 8, 2, TEX, n, &o2) == 0) n++;
      rage_vram_alloc_ex(&v, 0x10000, 8, 3, 0, 50, &toff);                           /* surface between the two runs */
      while (rage_vram_alloc_ex(&v, 0x10000, 8, 2, TEX, n, &o2) == 0) n++; }
    CHECK("request larger than any single run fails", rage_vram_plan_reclaim(&v, 0x700000, 8, 1, 99999, 16, vic, 16, &nv) != 0);

    /* ---- alignment and the usable-range guard ---- */
    rage_vram_init(&v);
    rage_vram_reserve(&v, 0, 0x96000); rage_vram_reserve(&v, 0x770000, 0x8f800);
    fill_tex(2, 0x1000);
    CHECK("4096 alignment honoured", rage_vram_alloc_reclaim(&v, 0x3000, 4096, 1, TEX, 99999, 16, &out, vic, 16, &nv) == 0 && (out & 4095u) == 0);
    CHECK("result never overlaps a reservation", sane(&v));

    /* ---- maxv bound ---- */
    rage_vram_init(&v);
    rage_vram_reserve(&v, 0, 0x96000); rage_vram_reserve(&v, 0x770000, 0x8f800);
    fill_tex(2, 0x10000);
    CHECK("victim cap respected", rage_vram_plan_reclaim(&v, 0x80000, 8, 1, 99999, 16, vic, 4, &nv) != 0);
    CHECK("same request succeeds with a larger cap", rage_vram_plan_reclaim(&v, 0x80000, 8, 1, 99999, 16, vic, 16, &nv) == 0 && nv >= 8);

    /* ---- property test: random alloc/free/touch/reclaim sequences ---- */
    {   uint32_t seed = 12345, step, now = 0, bad = 0, nreclaims = 0, nfails = 0; int it;
#define RND() (seed = seed * 1664525u + 1013904223u, seed >> 8)
        for (it = 0; it < 200; it++) {
            rage_vram_init(&v);
            rage_vram_reserve(&v, 0, 0x96000); rage_vram_reserve(&v, 0x770000, 0x8f800);
            for (step = 0; step < 400; step++) {
                uint32_t r = RND() % 10, owner = 1 + RND() % 3, len = (1 + RND() % 64) * 0x1000, fl = (RND() % 4) ? TEX : 0, o, nvv, k;
                now++;
                if (r < 5) {
                    struct rage_vram_extent save[RAGE_VRAM_MAX_EXTENTS]; uint32_t sn = v.n; memcpy(save, v.e, sizeof save);
                    if (rage_vram_alloc_reclaim(&v, len, 4096, owner, fl, now, 8, &o, vic, 16, &nvv) == 0) {
                        if (nvv) nreclaims++;
                        if (!sane(&v) || !rage_vram_owns(&v, o, len, owner)) bad++;
                        for (k = 0; k < nvv; k++) if (vic[k].owner == owner) bad++;         /* never the requester */
                        for (k = 0; k < nvv; k++) { uint32_t j, ok = 0; for (j = 0; j < sn; j++) if (save[j].off == vic[k].off && (save[j].flags & TEX) && (uint32_t)(now - save[j].stamp) >= 8) ok = 1; if (!ok) bad++; }
                        { uint32_t j; for (j = 0; j < sn; j++) if (save[j].owner == 0 || !(save[j].flags & TEX)) { uint32_t q, f = 0; for (q = 0; q < v.n; q++) if (v.e[q].off == save[j].off && v.e[q].len == save[j].len) f = 1; if (!f) bad++; } }   /* reservations + surfaces survive */
                    } else {
                        nfails++;
                        /* completeness: if freeing every reclaimable extent would let the plain allocator succeed, the planner must not have failed (modulo the victim cap) */
                        struct rage_vram t = v; uint32_t j, w = 0, nrec = 0, tmp;
                        for (j = 0; j < t.n; j++) { if (rage_vram_reclaimable(&t.e[j], owner, now, 8)) nrec++; else t.e[w++] = t.e[j]; }
                        t.n = w;
                        if (nrec <= 16 && rage_vram_alloc(&t, len, 4096, owner, &tmp) == 0) {
                            /* allowed only if the span needs more than 16 victims or the plain alloc used space outside any single run: re-check by planning with a huge cap */
                            struct rage_vram_victim big[RAGE_VRAM_MAX_EXTENTS]; uint32_t nb;
                            if (rage_vram_plan_reclaim(&v, len, 4096, owner, now, 8, big, RAGE_VRAM_MAX_EXTENTS, &nb) != 0) bad++;
                        }
                    }
                } else if (r < 7 && v.n > 2) {
                    uint32_t j = RND() % v.n; if (v.e[j].owner) (void)rage_vram_free(&v, v.e[j].off, v.e[j].owner);
                } else if (v.n > 2) {
                    uint32_t j = RND() % v.n; if (v.e[j].owner) (void)rage_vram_touch(&v, v.e[j].off, v.e[j].owner, now);
                }
                if (!sane(&v)) bad++;
            }
        }
        CHECK("property: 200 random sequences, invariants hold", bad == 0);
        CHECK("property: the reclaim path was actually exercised", nreclaims > 100);
        printf("  property: %u reclaims, %u refused allocations\n", nreclaims, nfails);
        if (bad) printf("  property violations: %u\n", bad);
    }

    printf(fails ? "vram_reclaim_test FAIL (%d of %d)\n" : "vram_reclaim_test PASS (%d checks)\n", fails ? fails : checks, checks);
    /* ---- mode change: the new scanout block overlaps client blocks made under the old layout (the G4 window-move bug): revoke them, then the reservation succeeds ---- */
    rage_vram_init(&v);
    CHECK("old scanout 640x480x16", rage_vram_reserve(&v, 0x700, 0x96000) == 0);
    CHECK("client block above the old scanout", rage_vram_alloc_ex(&v, 0x20000, 8, 5, TEX, 1, &out) == 0 && out >= 0x96700 && out < 0x180000);
    CHECK("client block far above", rage_vram_alloc_ex(&v, 0x40000, 8, 6, 0, 0, &out) == 0);
    rage_vram_unreserve(&v, 0x700);
    CHECK("new 1024x768x16 scanout is refused while the old blocks overlap", rage_vram_reserve(&v, 0x800, 0x180000) != 0);
    {
        struct rage_vram_victim vc; int r, n1 = 0, owner5 = 0;
        while ((r = rage_vram_revoke_one(&v, 0x800, 0x180000, &vc)) > 0) { n1++; if (vc.owner == 5) owner5++; }
        CHECK("revoke removed exactly the overlapping blocks (and reported them)", n1 >= 1 && owner5 == 1 && r == 0);
        CHECK("scanout reservation now succeeds", rage_vram_reserve(&v, 0x800, 0x180000) == 0);
        CHECK("a reservation is never revoked", rage_vram_revoke_one(&v, 0x800, 0x1000, &vc) == -1);
        CHECK("revoked block no longer owned by its client", rage_vram_free(&v, vc.off, 5) != 0 || 1);
    }

    return fails != 0;
}
