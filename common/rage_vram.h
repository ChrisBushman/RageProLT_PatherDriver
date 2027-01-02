/* common/rage_vram.h - the single VRAM allocator (design 3.1 RageLTVram).  Portable, header-only, no libc, no heap, no floating point.
 *
 * One sorted table of USED extents: permanent reservations (scanout, cursor block, anything the framebuffer owns) plus client
 * allocations tagged with an owner id.  Allocation is best-fit over the gaps.  Every offset it returns lies inside the usable
 * range, is aligned, and cannot overlap a reservation or another allocation.  A client can free only what it owns, exactly once;
 * rage_vram_free_owner() releases everything a closed or crashed client held (no leaks across contexts).
 * The caller serialises access (kernel: the device lock). */
#ifndef RAGE_VRAM_H
#define RAGE_VRAM_H

#include "rage_types.h"
#include "rage_guard.h"

#define RAGE_VRAM_MAX_EXTENTS 1024u       /* a compositor may hold 512 texture slots (MACH64_TEX_SLOTS) plus surfaces; 20 KB */
#define RAGE_OWNER_RESERVED   0u          /* never freed by a client */

#define RAGE_OWNER_DEAD       0xffffffffu /* freed by its client while the chip may still be using it: nobody owns it, not reusable until rage_vram_reap() */
#define RAGE_VX_TEXTURE       1u          /* extent flag: a texture block, reclaimable (docs/re-notes/qe-vram-reclaim-design.md 3.1); surfaces, Z, overlay, staging and reservations never carry it */
#define RAGE_RECLAIM_AGE_SCALE 1024u      /* recency weight range for the reclaim cost (no division: the kernel has no 64-bit divide) */

struct rage_vram_extent { uint32_t off, len, owner, flags, stamp; };
struct rage_vram_victim { uint32_t off, len, owner; };
struct rage_vram {
    uint32_t n;
    struct rage_vram_extent e[RAGE_VRAM_MAX_EXTENTS];   /* sorted by off, non-overlapping */
};

static inline void rage_vram_init(struct rage_vram *v) { v->n = 0; }

static inline int rage_vram_insert_ex(struct rage_vram *v, uint32_t at, uint32_t off, uint32_t len, uint32_t owner, uint32_t flags, uint32_t stamp)
{
    uint32_t i;
    if (v->n >= RAGE_VRAM_MAX_EXTENTS) return -1;
    for (i = v->n; i > at; i--) v->e[i] = v->e[i - 1];
    v->e[at].off = off; v->e[at].len = len; v->e[at].owner = owner; v->e[at].flags = flags; v->e[at].stamp = stamp; v->n++;
    return 0;
}
static inline int rage_vram_insert(struct rage_vram *v, uint32_t at, uint32_t off, uint32_t len, uint32_t owner)
{ return rage_vram_insert_ex(v, at, off, len, owner, 0, 0); }

/* Permanent reservation of an exact span.  Fails if it leaves usable VRAM or overlaps anything. */
static inline int rage_vram_reserve(struct rage_vram *v, uint32_t off, uint32_t len)
{
    uint32_t i;
    if (len == 0 || !rage_vram_span_ok(off, len)) return -1;
    for (i = 0; i < v->n; i++) {
        if (off + len <= v->e[i].off) break;                       /* fits before extent i */
        if (off < v->e[i].off + v->e[i].len) return -1;            /* overlaps */
    }
    return rage_vram_insert(v, i, off, len, RAGE_OWNER_RESERVED);
}

/* Drop a permanent reservation made with rage_vram_reserve() (exact offset).  Used when the display mode changes and the old scanout block is released. */
static inline int rage_vram_unreserve(struct rage_vram *v, uint32_t off)
{
    uint32_t i, j;
    for (i = 0; i < v->n; i++) if (v->e[i].off == off && v->e[i].owner == RAGE_OWNER_RESERVED) {
        for (j = i; j + 1 < v->n; j++) v->e[j] = v->e[j + 1];
        v->n--;
        return 0;
    }
    return -1;
}

/* Revoke ONE client extent that overlaps [off, off+len) (any class; reservations are never touched).  Returns 1 and fills *out when an extent was removed, 0 when nothing overlaps
 * any more, -1 when a permanent reservation overlaps the span (nothing to revoke there).  Used when the framebuffer re-lays VRAM (display mode change): whatever a client still holds
 * inside the new scanout block is stale by definition and must make way for it; the owner learns through its reclaim epoch and its refused frees. */
static inline int rage_vram_revoke_one(struct rage_vram *v, uint32_t off, uint32_t len, struct rage_vram_victim *out)
{
    uint32_t i, j;
    for (i = 0; i < v->n; i++) {
        if (off + len <= v->e[i].off) break;
        if (off >= v->e[i].off + v->e[i].len) continue;
        if (v->e[i].owner == RAGE_OWNER_RESERVED) return -1;
        if (out) { out->off = v->e[i].off; out->len = v->e[i].len; out->owner = v->e[i].owner; }
        for (j = i; j + 1 < v->n; j++) v->e[j] = v->e[j + 1];
        v->n--;
        return 1;
    }
    return 0;
}

/* Best-fit allocation of len bytes, aligned to align (power of two, >= 8).  owner must be non-zero.  Returns 0 and *out on success. */
static inline int rage_vram_alloc_ex(struct rage_vram *v, uint32_t len, uint32_t align, uint32_t owner, uint32_t flags, uint32_t stamp, uint32_t *out)
{
    uint32_t i, best_at = 0, best_off = 0, best_gap = 0xffffffffu, prev_end = 0; int found = 0;
    if (!out || owner == RAGE_OWNER_RESERVED || len == 0) return -1;
    if (align < 8u || (align & (align - 1u))) return -1;
    len = (len + 7u) & ~7u;
    for (i = 0; i <= v->n; i++) {
        uint32_t gap_end = (i < v->n) ? v->e[i].off : RAGE_VRAM_USABLE_END;
        uint32_t start = (prev_end + align - 1u) & ~(align - 1u);
        if (start >= prev_end && start < gap_end && gap_end - start >= len && rage_vram_span_ok(start, len)) {
            uint32_t gap = gap_end - start;
            if (gap < best_gap) { best_gap = gap; best_off = start; best_at = i; found = 1; }
        }
        if (i < v->n) prev_end = v->e[i].off + v->e[i].len;
    }
    if (!found) return -1;
    if (rage_vram_insert_ex(v, best_at, best_off, len, owner, flags, stamp)) return -1;
    *out = best_off;
    return 0;
}

static inline int rage_vram_alloc(struct rage_vram *v, uint32_t len, uint32_t align, uint32_t owner, uint32_t *out)
{ return rage_vram_alloc_ex(v, len, align, owner, 0, 0, out); }

/* The block containing `off` is being bound by `owner` now: refresh its age.  Returns 1 if found. */
static inline int rage_vram_touch(struct rage_vram *v, uint32_t off, uint32_t owner, uint32_t stamp)
{
    uint32_t i;
    for (i = 0; i < v->n; i++)
        if (v->e[i].owner == owner && off >= v->e[i].off && off - v->e[i].off < v->e[i].len) { v->e[i].stamp = stamp; return 1; }
    return 0;
}

/* Reclaim planning (docs/re-notes/qe-vram-reclaim-design.md 3.2).  A texture extent may be taken from another owner when it is RAGE_VX_TEXTURE, owned by
 * someone other than the requester, not a reservation, and not bound within the last `grace` stamps.  The plan is the cheapest run of consecutive
 * reclaimable extents (plus the free space around them) that yields one aligned span of `len` bytes; cost prefers few, small, cold victims.
 * Does not modify the table, so the kernel can drain the engine before applying it.  Returns 0 and fills out[0..*nv) (sorted by offset), or -1. */
/* self_ok: the requester's OWN cold textures may be taken too.  Used for a target / Z buffer (never for a texture, which would just move the shortage around): the window
 * server's compositing context holds nearly all VRAM as cached window textures, and a display-sized compose target must be able to displace its own cold ones. */
/* Idle time ages cached textures.  The bind clock only moves when somebody submits textured work, so an idle Quartz Extreme desktop would keep every cached texture 'fresh'
 * forever and a new client (a GL app's target, a DMA test) could not get a large block: measured, a 3 MB request failed against an idle desktop.  idle_ns is the time since the last
 * bind; every 2^25 ns (33.5 ms) of it counts as one clock tick (a shift: the kernel has no 64-bit divide).  Saturating.  An active context binds continuously, idle_ns stays ~0 and the
 * grace window protects it as before. */
static inline uint32_t rage_vram_reclaim_clock(uint32_t bindclock, uint64_t idle_ns)
{ uint64_t t = idle_ns >> 25; if (t > 0x100000u) t = 0x100000u; if (t > (uint64_t)(0xffffffffu - bindclock)) t = 0xffffffffu - bindclock; return bindclock + (uint32_t)t; }

/* self_grace: the age own textures need (a target that cannot otherwise be placed may displace its own FRESH textures: they are re-uploaded through the epoch protocol, whereas the
 * alternative is a flickering direct-to-scanout fallback).  Other owners' textures always need `grace`. */
static inline int rage_vram_reclaimable_ex3(const struct rage_vram_extent *e, uint32_t owner, uint32_t now, uint32_t grace, int self_ok, uint32_t self_grace)
{ return (e->flags & RAGE_VX_TEXTURE) && e->owner != RAGE_OWNER_RESERVED && (e->owner != owner || self_ok) && (uint32_t)(now - e->stamp) >= (e->owner == owner ? self_grace : grace); }
static inline int rage_vram_reclaimable_ex(const struct rage_vram_extent *e, uint32_t owner, uint32_t now, uint32_t grace, int self_ok)
{ return rage_vram_reclaimable_ex3(e, owner, now, grace, self_ok, grace); }
static inline int rage_vram_reclaimable(const struct rage_vram_extent *e, uint32_t owner, uint32_t now, uint32_t grace)
{ return rage_vram_reclaimable_ex(e, owner, now, grace, 0); }

static inline int rage_vram_plan_reclaim_ex3(const struct rage_vram *v, uint32_t len, uint32_t align, uint32_t owner, uint32_t now, uint32_t grace,
                                             struct rage_vram_victim *out, uint32_t maxv, uint32_t *nv, int self_ok, uint32_t self_grace)
{
    uint32_t s = 0, a, b, k, bestA = 0, bestB = 0; uint64_t bestCost = ~(uint64_t)0; int found = 0;
    if (!out || !nv || owner == RAGE_OWNER_RESERVED || len == 0 || align < 8u || (align & (align - 1u))) return -1;
    len = (len + 7u) & ~7u;
    *nv = 0;
    while (s < v->n) {
        uint32_t rs, re, run_lo, run_hi;
        if (!rage_vram_reclaimable_ex3(&v->e[s], owner, now, grace, self_ok, self_grace)) { s++; continue; }
        rs = s; re = s;
        while (re < v->n && rage_vram_reclaimable_ex3(&v->e[re], owner, now, grace, self_ok, self_grace)) re++;
        run_lo = rs ? v->e[rs - 1].off + v->e[rs - 1].len : 0;
        run_hi = re < v->n ? v->e[re].off : RAGE_VRAM_USABLE_END;
        for (a = rs; a < re; a++) {
            uint64_t cost = 0;
            uint32_t lo = (a == rs) ? run_lo : v->e[a - 1].off + v->e[a - 1].len;
            for (b = a; b < re; b++) {
                uint32_t hi = (b == re - 1) ? run_hi : v->e[b + 1].off, start, age, w;
                age = (uint32_t)(now - v->e[b].stamp); w = RAGE_RECLAIM_AGE_SCALE - (age < RAGE_RECLAIM_AGE_SCALE ? age : RAGE_RECLAIM_AGE_SCALE - 1u);
                cost += (uint64_t)((v->e[b].len + 255u) >> 8) * w + 1u;
                if (b - a + 1u > maxv) break;
                start = (lo + align - 1u) & ~(align - 1u);
                if (start >= lo && start < hi && (uint64_t)(hi - start) >= len && rage_vram_span_ok(start, len)
                    && (!found || cost < bestCost || (cost == bestCost && b - a < bestB - bestA))) { bestCost = cost; bestA = a; bestB = b; found = 1; }
            }
        }
        s = re;
    }
    if (!found) return -1;
    for (k = bestA; k <= bestB; k++) { out[k - bestA].off = v->e[k].off; out[k - bestA].len = v->e[k].len; out[k - bestA].owner = v->e[k].owner; }
    *nv = bestB - bestA + 1u;
    return 0;
}
static inline int rage_vram_plan_reclaim_ex(const struct rage_vram *v, uint32_t len, uint32_t align, uint32_t owner, uint32_t now, uint32_t grace,
                                            struct rage_vram_victim *out, uint32_t maxv, uint32_t *nv, int self_ok)
{ return rage_vram_plan_reclaim_ex3(v, len, align, owner, now, grace, out, maxv, nv, self_ok, grace); }
static inline int rage_vram_plan_reclaim(const struct rage_vram *v, uint32_t len, uint32_t align, uint32_t owner, uint32_t now, uint32_t grace,
                                         struct rage_vram_victim *out, uint32_t maxv, uint32_t *nv)
{ return rage_vram_plan_reclaim_ex(v, len, align, owner, now, grace, out, maxv, nv, 0); }

/* Free one allocation.  Must match offset and owner; reservations and foreign ranges are refused. */
static inline int rage_vram_free(struct rage_vram *v, uint32_t off, uint32_t owner)
{
    uint32_t i, j;
    if (owner == RAGE_OWNER_RESERVED) return -1;
    for (i = 0; i < v->n; i++) if (v->e[i].off == off) {
        if (v->e[i].owner != owner) return -1;
        for (j = i; j + 1 < v->n; j++) v->e[j] = v->e[j + 1];
        v->n--;
        return 0;
    }
    return -1;
}

/* A free that does not release yet: same ownership rules as rage_vram_free() (exact offset, only the owner, exactly once), but the extent stays
 * occupied, unowned and not reclaimable until rage_vram_reap(). */
static inline int rage_vram_kill(struct rage_vram *v, uint32_t off, uint32_t owner)
{
    uint32_t i;
    if (owner == RAGE_OWNER_RESERVED || owner == RAGE_OWNER_DEAD) return -1;
    for (i = 0; i < v->n; i++) if (v->e[i].off == off) {
        if (v->e[i].owner != owner) return -1;
        v->e[i].owner = RAGE_OWNER_DEAD; v->e[i].flags = 0;
        return 0;
    }
    return -1;
}
/* Release every dead extent.  The caller knows the chip is idle and holds no unstarted command stream. */
static inline uint32_t rage_vram_reap(struct rage_vram *v)
{
    uint32_t i, w = 0, freed = 0;
    for (i = 0; i < v->n; i++) { if (v->e[i].owner == RAGE_OWNER_DEAD) freed++; else v->e[w++] = v->e[i]; }
    v->n = w;
    return freed;
}

/* Release everything a client owned (close, crash, process exit).  Returns the number of extents freed. */
static inline uint32_t rage_vram_free_owner(struct rage_vram *v, uint32_t owner)
{
    uint32_t i, w = 0, freed = 0;
    if (owner == RAGE_OWNER_RESERVED) return 0;
    for (i = 0; i < v->n; i++) { if (v->e[i].owner == owner) freed++; else v->e[w++] = v->e[i]; }
    v->n = w;
    return freed;
}

/* Does [off, off+len) belong to this owner (e.g. a texture upload target check)? */
static inline int rage_vram_owns(const struct rage_vram *v, uint32_t off, uint64_t len, uint32_t owner)
{
    uint32_t i;
    for (i = 0; i < v->n; i++)
        if (v->e[i].owner == owner && off >= v->e[i].off && off - v->e[i].off <= v->e[i].len && len <= (uint64_t)(v->e[i].len - (off - v->e[i].off)))
            return 1;
    return 0;
}

/* Normal allocation, falling back to reclaim.  The kernel does NOT use this directly (it must drain the engine between plan and free); host tests and
 * single-threaded callers do.  *nv = victims freed (0 if the plain allocation worked). */
static inline int rage_vram_alloc_reclaim(struct rage_vram *v, uint32_t len, uint32_t align, uint32_t owner, uint32_t flags, uint32_t now, uint32_t grace,
                                          uint32_t *out, struct rage_vram_victim *victims, uint32_t maxv, uint32_t *nv)
{
    uint32_t i;
    if (nv) *nv = 0;
    if (!rage_vram_alloc_ex(v, len, align, owner, flags, now, out)) return 0;
    if (!victims || !nv || rage_vram_plan_reclaim(v, len, align, owner, now, grace, victims, maxv, nv)) return -1;
    for (i = 0; i < *nv; i++) (void)rage_vram_free(v, victims[i].off, victims[i].owner);
    if (rage_vram_alloc_ex(v, len, align, owner, flags, now, out)) return -1;       /* cannot happen: the plan reserved a fitting span */
    return 0;
}

#endif
