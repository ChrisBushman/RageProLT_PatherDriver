/*
 * gld_texture.c - texture upload/bind and the per-draw state translation (blend, fog, alpha, logic-op, filters, mip LOD) on the standalone client.
 *
 * Texture memory comes from the kernel allocator (one process-wide connection owns it); texels are converted on the CPU into a staging image and
 * copied into VRAM by the kernel (rgb_upload: validated span, engine drained first, byte-order flags).  Offsets reach the engine only through
 * rgb_flush, which routes TEX_n_OFF / the texel formats to the kernel's SET_TEXTURE.  GLEngine's texobj/state layouts and the gli offsets are the
 * recovered ones of the old bundle (docs/re-notes/).  Single-threaded by design (design 3.3): no locks.
 */
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#include "gld.h"
#include "rage_abi.h"

#define TEX_LOCK()
#define TEX_UNLOCK()
#define GLD_TRACE(...) ((void)0)
#define MACH64_TEX_SLOTS      512             /* live GL textures per process (was 64: the 65th texture got no slot and drew white/garbage; games bind 60-70 textures per frame) */
#define MACH64_BLIT_MAX       768u            /* (kept: largest texture width the hardware path was proven for) */

/* rsize = bytes actually reserved for this region (>= w*h*4, 32B-aligned).
 * Tracked separately from w/h so a texture re-uploaded SMALLER still frees its
 * full original region instead of leaking the tail.  has_alpha = the texture has
 * a real (GL_RGBA) alpha channel, so TEX_MAP_AEN should be set when it's bound.
 * mip_off[r] = VRAM offset of the mip level whose maxLog2 == r (the register
 * TEX_r_OFF); nlevels = number of loaded mip levels (1 = base only).  clamp_s/t =
 * the app's GL_TEXTURE_WRAP_S/T is a clamp mode (not GL_REPEAT). */
typedef struct {
    uint32_t key, off, w, h, rsize, has_alpha, alpha_only;
    uint32_t mip_off[12];
    int      nlevels;
    uint32_t clamp_s, clamp_t;
    int      noinset;                      /* bordered CLAMP texture: the coordinates are already exact texel positions, skip the texel-centre inset */
    float    wscale[2], wbias[2];          /* S/T coordinate map (s' = s * scale + bias) for wrap modes the chip lacks (mirrored repeat, mirror clamp, clamp to border) */
    uint32_t bilinear_mag, bilinear_min;   /* GL_LINEAR mag / linear-within-level min filter */
    uint32_t min_filter;                   /* GL_TEXTURE_MIN_FILTER enum */
    uint32_t mipmapped;                    /* MIN filter is one of the four *_MIPMAP_* modes and >1 level is loaded */
    uint32_t lvl_off[12], lvl_w[12], lvl_h[12];   /* per level L (0 = base): VRAM offset and size */
    uint32_t hwfmt, bpt;                   /* hardware texel datatype (6 ARGB8888, 4 RGB565, 3 ARGB1555, 15 ARGB4444) and bytes per texel */
    uint32_t tick;                         /* last-use stamp (LRU eviction) */
    uint32_t *cpul[12];                    /* decoded levels 1.. (mipmapped CPU sampling), same lifetime as cpu */
    uint32_t *cpu;                         /* lazily decoded ARGB8888 copy of level 0 for the CPU rasteriser (mach64_cpu_env); freed on re-upload/delete */
    uint32_t h1, h2, hlen;                 /* content hash of the source image(s) at the last upload: an unchanged re-upload is skipped */
    uint32_t soft_alpha, var_fail;         /* soft (not 0/255) 8-bit alpha in a small ARGB8888 texture -> eligible for the software-upsampled variant; var_fail: the variant could not be built (until the next upload) */
    uint32_t gen;                          /* owner->bgen when last bound: still referenced by that context's pending (unsubmitted) batch if equal (slot_pending) */
    void    *texobj;                       /* GLEngine texobj, for re-upload after eviction */
    rgb_t   *owner;                        /* the context connection that owns the kernel allocation (0 = none) */
    uint32_t cpu_only;                     /* no VRAM could be had: the levels live in cpu/cpul as ARGB8888 and the draw takes the CPU rasteriser (docs/re-notes/qe-vram-reclaim-design.md 3.4) */
    uint32_t cpu_retry;                    /* binds left before the next attempt to get VRAM for a cpu_only slot */
    uint32_t cpu_wait;                     /* the interval that countdown started from: 1 after the first refusal, doubled after each further one */
    int32_t  ckey;                         /* colour-index texture: the index of its one transparent palette entry (-1 none) */
    uint32_t ci_exp;                       /* a colour-index image stored expanded through its table (ph1 / ph2 = that table's hash): a table change means a re-upload */
    uint32_t seed_pgen;                    /* pool generation seed_cur belongs to (0 = the texture's own seed) */
    uint32_t seed_cur;                     /* the seed the batches name: seed_off, or a block of the shared seed pool (palette changed after the upload) */
    uint32_t seed_off, ph1, ph2;           /* colour-index (hwfmt 2) texture: VRAM offset of its 32x32 ARGB8888 palette seed texture (inside the same block, after the levels), and the hash of the palette it was built from */
    uint16_t pal[256];                     /* colour-index texture: the palette as RGB565 (what the chip's texel cache holds after the seed draw) */
    uint32_t pinned;                       /* a reclaim replay is running and the batch being replayed refers to this slot's block: never an eviction victim */
} mach64_tex_slot;
static mach64_tex_slot g_slots[MACH64_TEX_SLOTS];
static mach64_tex_slot *g_bound_slot[2];
uint32_t mach64_gen_next = 1;    /* source of rgb_t.bgen values: one per context and batch, never reused (one counter for the whole process let another context's submit make a pending batch look sent) */
/* A slot is stamped with its OWNER's batch; it is pending while that context has not submitted the batch. */
static void slot_stamp(mach64_tex_slot *s) { s->gen = s->owner ? s->owner->bgen : 0u; }
static int slot_pending(const mach64_tex_slot *s) { return s->rsize && s->owner && s->gen == s->owner->bgen; }
static int             g_evict_used = 0;
static uint32_t        g_tick = 0;
static uint32_t        g_protect[2] = { 0, 0 };
static uint32_t        g_nevict = 0;

/* ---- texture VRAM: the kernel allocator.  A block belongs to the context connection that allocated it (the kernel validates TEX offsets against the
 * owner), so a texture is resident for ONE context at a time: a draw from another context re-uploads it into that context's own block. ---- */
static rgb_t *g_cur;                       /* the connection of the context being served */
static int tex_conn(void) { return g_cur != 0; }
/* ---- reclaim bookkeeping (docs/re-notes/qe-vram-reclaim-design.md 3.3).  Another context may take cold texture blocks of ours; the kernel then bumps our epoch.  We learn it from the
 * epoch returned by ALLOC (and FREE refusing a stale epoch, and SUBMIT_EX refusing the batch), refresh the list of blocks we still own, and drop the slots whose block is gone: they keep
 * key + texobj and re-upload on their next bind, like an LRU eviction.  A dropped slot that the PENDING batch already refers to is recorded so the flush can re-upload it and remap the offset. ---- */
#define REPLAY_MAX 512
typedef struct { rgb_t *rb; uint32_t key, off, len, hwfmt, w, h; } replay_ent;
static replay_ent g_replay[REPLAY_MAX]; static uint32_t g_replay_n;
static uint32_t g_blk[RAGE_TEX_BLOCKS_MAX]; static uint32_t g_nblk;
static uint32_t g_nreclaim_refresh, g_nreplay_lost;
static uint32_t g_nallocfail;
static uint32_t g_ncpu_slots, g_ncpu_draws, g_ncpu_retry_ok, g_ncpu_multi_skip, g_ncpu_fail;   /* CPU-sampled (no VRAM) textures, design 3.4 */
extern uint32_t mach64_nreplay, mach64_nreplay_dropped;
__attribute__((destructor)) static void reclaim_report(void)
{ if (getenv("RAGE_RECLAIM_STATS")) fprintf(stderr, "reclaim: refreshes %u, replays %u, batches dropped %u, textures lost in replay %u, final alloc failures %u, evictions %u, cpu-only textures %u, cpu-sampled binds %u, cpu retries ok %u, cpu build failures %u, multitexture skipped %u\n", g_nreclaim_refresh, mach64_nreplay, mach64_nreplay_dropped, g_nreplay_lost, g_nallocfail, g_nevict, g_ncpu_slots, g_ncpu_draws, g_ncpu_retry_ok, g_ncpu_fail, g_ncpu_multi_skip); }
static uint32_t g_tex_epoch;      /* (defined below with its comment) */
static int blk_has(uint32_t off)
{
    uint32_t lo = 0, hi = g_nblk;
    while (lo < hi) { uint32_t m = (lo + hi) >> 1; if (g_blk[m] == off) return 1; if (g_blk[m] < off) lo = m + 1; else hi = m; }
    return 0;
}
static uint32_t g_moved;
int mach64_tex_cpu2d;                          /* the 2D texture bound on unit 0 has no VRAM: the CPU shades it (set by every bind) */
#define CPU_RETRY_BINDS 200u
uint32_t mach64_cpu_binds(void);
int mach64_force_cpu_tex = -1;                 /* test knob: nonzero = every texture takes the no-VRAM path (RAGE_FORCE_CPU_TEX=1 sets it at first use; tests may set it directly) */
uint32_t mach64_tex_moved(void) { return g_moved; }
uint32_t mach64_cpu_binds(void) { return g_ncpu_draws; }
static void tex_refresh(rgb_t *rb, uint32_t just_allocated)
{
    int i;
    if (rgb_tex_blocks(rb, g_blk, RAGE_TEX_BLOCKS_MAX, &g_nblk)) { g_nblk = 0; return; }
    g_nreclaim_refresh++; g_tex_epoch++;
    for (i = 0; i < MACH64_TEX_SLOTS; i++) {
        mach64_tex_slot *c = &g_slots[i];
        if (!c->key || c->owner != rb || !c->rsize) continue;
        if (blk_has(c->off) && !(just_allocated && c->off == just_allocated)) continue;                /* still ours */
        if (c->gen == rb->bgen && g_replay_n < REPLAY_MAX) {                                    /* the pending batch refers to it */
            replay_ent *e = &g_replay[g_replay_n++]; e->rb = rb; e->key = c->key; e->off = c->off; e->len = c->rsize; e->hwfmt = c->hwfmt; e->w = c->w; e->h = c->h;
        }
        c->off = 0; c->rsize = 0; c->owner = 0; c->h1 = c->h2 = c->hlen = 0; g_moved++;
    }
}
static uint32_t heap_alloc(uint32_t size)
{
    uint32_t off = 0;
    if (!g_cur) return 0;
    if (rgb_tex_alloc(g_cur, size, &off)) return 0;
    if (g_cur->epoch_seen != g_cur->epoch) tex_refresh(g_cur, off);          /* blocks of ours were reclaimed: `off` may be an offset one of our stale slots still claims */
    return off;
}
static gld_context *g_flush_ctx;        /* the context of the latest bind or upload */
/* A block a pending batch names (a batch may name several textures: RAGE_FBIT_TEXSTREAM) is about to be freed or rewritten: submit THAT batch first, whichever context it
 * belongs to.  Freed first, the kernel would refuse the whole batch; rewritten first, its triangles would sample the new image.  The flush may upload (a replay) for the other
 * context, so the current connection is put back afterwards. */
static void release_vram(const mach64_tex_slot *v)
{
    rgb_t *cur = g_cur; gld_context *fc = g_flush_ctx;
    if (!slot_pending(v) || !v->owner->ctx) return;
    mach64_flush_batch((gld_context *)v->owner->ctx);
    g_cur = cur; g_flush_ctx = fc;
}
/* As release_vram for a palette change: a pending sprite list carries its own palettes and may keep gathering (mach64_flush_pairs). */
static void release_vram_pairs(const mach64_tex_slot *v)
{
    rgb_t *cur = g_cur; gld_context *fc = g_flush_ctx;
    if (!slot_pending(v) || !v->owner->ctx) return;
    mach64_flush_pairs((gld_context *)v->owner->ctx);
    g_cur = cur; g_flush_ctx = fc;
}
static void heap_free(rgb_t *owner, uint32_t off)
{
    if (off && owner && rgb_tex_free(owner, off) == RGB_STALE) {
        tex_refresh(owner, 0);
        if (blk_has(off)) (void)rgb_tex_free(owner, off);                    /* still ours after the refresh */
    }
}

/* a context is going away: the kernel frees its blocks; its textures become non-resident (key + texobj kept) */
void mach64_tex_ctx_gone(rgb_t *rb)
{
    int i;
    for (i = 0; i < MACH64_TEX_SLOTS; i++)
        if (g_slots[i].key && g_slots[i].owner == rb) { g_slots[i].off = 0; g_slots[i].rsize = 0; g_slots[i].owner = 0; g_slots[i].h1 = g_slots[i].h2 = g_slots[i].hlen = 0; }
    if (g_cur == rb) g_cur = 0;
}

/* A context has noticed a display mode change: ITS resident textures are evicted (key + texobj kept) and re-upload on their next bind.  Only its own: every context notices at
 * its own next draw, and one that notices late must not free blocks another has just uploaded and named in an unsent batch (the kernel keeps texture blocks across a mode
 * change; one it does revoke is reported through the reclaim epoch). */
static uint32_t g_tex_epoch;      /* bumped by everything that changes a slot, an upload or the pending queue: the bind memo (mach64_bind_texture) is valid only for one epoch */
void mach64_tex_invalidate(const rgb_t *rb)
{
    g_tex_epoch++;
    int i;
    for (i = 0; i < MACH64_TEX_SLOTS; i++)
        if (g_slots[i].key && g_slots[i].owner == rb) { heap_free(g_slots[i].owner, g_slots[i].off); g_slots[i].off = 0; g_slots[i].rsize = 0; g_slots[i].owner = 0; g_slots[i].h1 = g_slots[i].h2 = g_slots[i].hlen = 0; }
}

#define M64_PENDING_MAX 1024   /* Quartz Extreme dirties dozens of layer textures between two draws (22 sub-image updates on one texture, 67 live textures in a dock hover): a 16-entry queue silently dropped the rest and their VRAM copies stayed stale */
static void           *g_pending[M64_PENDING_MAX];   /* texobjs image-dirtied, to upload next draw */
static void           *g_pending_ctx[M64_PENDING_MAX]; /* the context that queued each one: only that context's draws take it (GL serialises a context, not the process; another context's thread must never touch a texture that may be deleted under it) */
static int             g_npending;

static uint32_t tex_align(uint32_t bytes) { return (bytes + 31u) & ~31u; }

static uint32_t tex_key(const void *texobj)
{
    return texobj ? *(const uint32_t *)((const unsigned char *)texobj + 0x30) : 0;
}
static void cpu_free(mach64_tex_slot *s);
static uint32_t g_nslotevict; static int g_slot_fail;    /* slots reclaimed from live textures; set when an allocation found no slot at all */
/* Every slot is in use: take back the least recently used one (already-evicted ones, which hold no VRAM, first), VRAM and all.  Its texture keeps living in GLEngine; the next
 * draw that binds it finds no slot and re-uploads it from GLEngine's own copy (the "never uploaded" path of mach64_draw).  Never the textures this draw is about to bind. */
static mach64_tex_slot *slot_reclaim(void)
{
    mach64_tex_slot *v = 0; int i, pass;
    for (pass = 0; pass < 2 && !v; pass++)
        for (i = 0; i < MACH64_TEX_SLOTS; i++) {
            mach64_tex_slot *c = &g_slots[i];
            if (!c->key || c->key == g_protect[0] || c->key == g_protect[1] || c->pinned) continue;
            if (pass == 0 && c->rsize) continue;
            if (!v || c->tick < v->tick) v = c;
        }
    if (!v) return 0;
    if (slot_pending(v)) g_evict_used = 1;       /* the pending batch may still read its VRAM: the caller flushes it before the upload */
    release_vram(v); heap_free(v->owner, v->off); v->off = 0; v->rsize = 0; v->owner = 0; v->key = 0; v->texobj = 0; v->h1 = v->h2 = v->hlen = 0;
    cpu_free(v); g_nslotevict++;
    return v;
}
static uint16_t g_slot_hint[128];           /* key hash -> slot index of the last hit: the table is scanned only on a miss (the hint is always verified against the slot's key) */
static mach64_tex_slot *slot_find(uint32_t key)
{
    int i; unsigned h;
    if (!key) return 0;
    h = (key >> 4) & 127u;
    i = g_slot_hint[h]; if (i < MACH64_TEX_SLOTS && g_slots[i].key == key) return &g_slots[i];
    for (i = 0; i < MACH64_TEX_SLOTS; i++) if (g_slots[i].key == key) { g_slot_hint[h] = (uint16_t)i; return &g_slots[i]; }
    return 0;
}

/* Find or allocate a 32-byte-aligned VRAM region of `nbytes` for `key` (a base
 * w*h texture, or a whole mip chain -- caller sizes it).  w/h are the BASE dims
 * stored for the texture registers.  A re-upload reuses its region if the new one
 * still fits; if it grew, the old region is freed before a fresh one is taken. */
static mach64_tex_slot *slot_alloc_locked(uint32_t key, uint32_t w, uint32_t h, uint32_t nbytes)
{
    g_tex_epoch++;
    uint32_t sz = tex_align(nbytes);
    uint32_t off;
    mach64_tex_slot *s = slot_find(key);
    if (s) {
        if (s->rsize >= sz && s->owner == g_cur) { s->w = w; s->h = h; return s; }  /* still fits, and ours */
        release_vram(s); heap_free(s->owner, s->off); s->off = 0; s->rsize = 0; s->owner = 0;       /* grew or another context's: reclaim */
    } else {
        int i;
        for (i = 0; i < MACH64_TEX_SLOTS; i++) if (!g_slots[i].key) { s = &g_slots[i]; break; }
        if (!s) s = slot_reclaim();     /* table full: the slots are a cache of GLEngine's images, not a hard limit (a texture past the 512th used to stay untextured for good) */
        if (!s) { g_slot_fail = 1; return 0; }
    }
    {   int was_new = !s->key; if (was_new) { s->key = key; s->rsize = 0; }
    off = heap_alloc(sz);
    /* Heap full: evict least-recently-used resident textures (never this slot, never the textures the current draw is about to bind) until the request fits.
     * An evicted slot keeps its metadata (key, texobj) with rsize 0; bind_texture re-uploads it from GLEngine's own copy when it is bound again. */
    while (!off) {
        mach64_tex_slot *v = 0; int i;
        for (i = 0; i < MACH64_TEX_SLOTS; i++) {
            mach64_tex_slot *c = &g_slots[i];
            if (!c->key || c == s || !c->rsize || c->pinned) continue;
            if (c->key == g_protect[0] || c->key == g_protect[1]) continue;
            if (!v || c->tick < v->tick) v = c;
        }
        if (!v) break;
        if (slot_pending(v)) g_evict_used = 1;
        release_vram(v); heap_free(v->owner, v->off); v->off = 0; v->rsize = 0; v->owner = 0; g_nevict++;
        off = heap_alloc(sz);
    }
    if (!off) { g_nallocfail++; GLD_TRACE("tex: heap alloc FAILED %u bytes (heap 0x%x-0x%x next 0x%x)\n", sz, g_heap_base, g_heap_end, g_heap_next); if (was_new || s->key != key) s->key = 0; return 0; }
    }
    s->key = key; s->off = off; s->w = w; s->h = h; s->rsize = sz; s->owner = g_cur;
    return s;
}

/* Locking wrapper around slot_alloc_locked (single critical section over the slot table
 * + heap).  The returned slot is used unlocked by the caller, which is safe because a slot
 * belongs to one texture key: concurrent uploads target different keys/slots (two threads
 * modifying the SAME bound texture is a GL user error). */
/* A slot with no VRAM block, for a texture the heap cannot hold even after reclaim and eviction: its levels live host-side (cpu/cpul) and the CPU rasteriser samples them. */
static mach64_tex_slot *slot_cpu_only(uint32_t key)
{
    mach64_tex_slot *s; int i;
    TEX_LOCK();
    s = slot_find(key);
    if (s) { if (s->rsize) { release_vram(s); heap_free(s->owner, s->off); } }
    else {
        for (i = 0; i < MACH64_TEX_SLOTS; i++) if (!g_slots[i].key) { s = &g_slots[i]; break; }
        if (!s) s = slot_reclaim();
    }
    if (s) { s->key = key; s->off = 0; s->rsize = 0; s->owner = 0; }
    TEX_UNLOCK();
    return s;
}
static mach64_tex_slot *slot_alloc(uint32_t key, uint32_t w, uint32_t h, uint32_t nbytes)
{
    mach64_tex_slot *s;
    TEX_LOCK();
    s = slot_alloc_locked(key, w, h, nbytes);
    TEX_UNLOCK();
    return s;
}

/* GLEngine records the currently-bound texture's texobj (our gldCreateTexture
 * result) as a gli field at +0x15748 (recovered by a within-process gli-region
 * diff across two differently-bound draws, tools/mach64_texmulti).  bind_texture
 * reads it to select the right VRAM region. */
#define GLI_BOUND_TEXOBJ  0x15748

/* gldModifyTexture(a3&0x80): queue this texobj for upload at the next draw (its
 * state object isn't populated until then).  gldModifyTexture is NOT a bind hook
 * -- binding is read from the gli at draw time. */
void mach64_texture_dirtied(void *ctx, void *texobj)
{
    int i;
    if (!texobj) return;
    TEX_LOCK();
    for (i = 0; i < g_npending; i++) if (g_pending[i] == texobj) { g_pending_ctx[i] = ctx; TEX_UNLOCK(); return; }
    if (g_npending < M64_PENDING_MAX) { g_pending_ctx[g_npending] = ctx; g_pending[g_npending++] = texobj; }
    TEX_UNLOCK();
}
/* a texture that is deleted must not stay queued: the next draw would read the freed object (DVD Player crash, mach64_upload+0x26c, garbage state pointer) */
static void pending_purge(void *texobj)
{
    int i, j = 0;
    TEX_LOCK();
    for (i = 0; i < g_npending; i++) if (g_pending[i] != texobj) { g_pending[j] = g_pending[i]; g_pending_ctx[j] = g_pending_ctx[i]; j++; }
    g_npending = j;
    TEX_UNLOCK();
}
void mach64_texture_bound(void *texobj) { (void)texobj; }   /* no bind hook; see gli */
static void cube_cache_drop(uint32_t state);
static void vol_cache_drop(uint32_t state);

static void cpu_free(mach64_tex_slot *s) { int k; g_tex_epoch++; rage_freelog("cpu", s->cpu); free(s->cpu); s->cpu = 0; for (k = 0; k < 12; k++) { free(s->cpul[k]); s->cpul[k] = 0; } }
void mach64_texture_deleted(gld_context *ctx, void *texobj)
{
    pending_purge(texobj);
    g_tex_epoch++;
    mach64_tex_slot *s;
    (void)ctx;
    /* A draw that sampled this texture may still sit in the unsubmitted batch: submit it before the VRAM is returned (the kernel validates texture offsets against the
     * owner's live allocations, so a batch naming a freed block samples garbage -- found with probes that delete the texture before reading the frame back). */
    TEX_LOCK(); s = slot_find(tex_key(texobj)); if (s) release_vram(s); TEX_UNLOCK();
    TEX_LOCK();
    s = slot_find(tex_key(texobj));
    cube_cache_drop(tex_key(texobj)); vol_cache_drop(tex_key(texobj));
    if (s) { heap_free(s->owner, s->off); s->key = 0; s->owner = 0; s->rsize = 0; cpu_free(s); }   /* reclaim VRAM + slot */
    TEX_UNLOCK();
}

static mach64_tex_slot *g_cpu_slot, *g_cpu_slot2; static uint32_t g_cpu_unit; static int g_cpu_multi;
static uint32_t potge(uint32_t v) { uint32_t r = 1; while (r < v) r <<= 1; return r; }
static uint32_t ilog2u(uint32_t v) { uint32_t r = 0; while (v > 1) { v >>= 1; r++; } return r; }

/* Convert texel `i` of `src` (in GLEngine's base fmt/type) to native ARGB8888. */
/* ARB_depth_texture: GL_DEPTH_COMPONENT image in the app's type -> 8-bit depth (DEPTH_TEXTURE_MODE LUMINANCE: the texel is (d, d, d, 1)).  Integer maths. */
static uint32_t depth_texel8(const unsigned char *src, uint32_t i, uint16_t type)
{
    if (type == 0x1406u) {                                   /* GL_FLOAT, 0..1: v*255 from the bits */
        uint32_t b = ((uint32_t)src[i*4] << 24) | ((uint32_t)src[i*4+1] << 16) | ((uint32_t)src[i*4+2] << 8) | src[i*4+3], e = (b >> 23) & 255u, m = (b & 0x7fffffu) | 0x800000u, sh;
        if (b >> 31) return 0;
        if (e >= 127u) return 255;
        if (e < 119u) return 0;
        sh = 150u - e; return (m * 255u + (1u << (sh - 1u))) >> sh;
    }
    if (type == 0x1405u) return (uint32_t)src[i*4];         /* GL_UNSIGNED_INT: the top byte */
    if (type == 0x1403u) return (uint32_t)src[i*2];         /* GL_UNSIGNED_SHORT: the top byte */
    return (uint32_t)src[i];                                  /* GL_UNSIGNED_BYTE and friends */
}
static uint32_t tex_texel_argb(const unsigned char *src, uint32_t i, uint16_t fmt, uint16_t type)
{
    if (fmt == 0x1902u) { uint32_t d = depth_texel8(src, i, type); return 0xff000000u | (d << 16) | (d << 8) | d; }
    if (type == 0x8363u) {                       /* GL_UNSIGNED_SHORT_5_6_5 (BE u16) */
        unsigned v  = ((unsigned)src[i*2] << 8) | src[i*2 + 1];
        unsigned r5 = (v >> 11) & 0x1fu, g6 = (v >> 5) & 0x3fu, b5 = v & 0x1fu;
        unsigned R  = (r5 << 3) | (r5 >> 2), G = (g6 << 2) | (g6 >> 4), B = (b5 << 3) | (b5 >> 2);
        return 0xff000000u | (R << 16) | (G << 8) | B;
    }
    if (type == 0x8033u) {                       /* GL_UNSIGNED_SHORT_4_4_4_4: R15..12 G B A3..0 */
        unsigned v = ((unsigned)src[i*2] << 8) | src[i*2 + 1];
        return (((v & 0xfu) * 17u) << 24) | ((((v >> 12) & 0xfu) * 17u) << 16) | ((((v >> 8) & 0xfu) * 17u) << 8) | (((v >> 4) & 0xfu) * 17u);
    }
    if (type == 0x8366u) {                       /* GL_UNSIGNED_SHORT_1_5_5_5_REV: A15 R14..10 G9..5 B4..0 (BE u16) -- what the QE compositor uploads its 16 bpp desktop as */
        unsigned v = ((unsigned)src[i*2] << 8) | src[i*2 + 1];
        unsigned r5 = (v >> 10) & 0x1fu, g5 = (v >> 5) & 0x1fu, b5 = v & 0x1fu;
        return ((v & 0x8000u) ? 0xff000000u : 0u) | (((r5 << 3) | (r5 >> 2)) << 16) | (((g5 << 3) | (g5 >> 2)) << 8) | ((b5 << 3) | (b5 >> 2));
    }
    if (type == 0x8365u) {                       /* GL_UNSIGNED_SHORT_4_4_4_4_REV: A15..12 R G B3..0 */
        unsigned v = ((unsigned)src[i*2] << 8) | src[i*2 + 1];
        return ((((v >> 12) & 0xfu) * 17u) << 24) | ((((v >> 8) & 0xfu) * 17u) << 16) | ((((v >> 4) & 0xfu) * 17u) << 8) | ((v & 0xfu) * 17u);
    }
    if (type == 0x8364u) {                       /* GL_UNSIGNED_SHORT_5_6_5_REV: B15..11 G10..5 R4..0 */
        unsigned v  = ((unsigned)src[i*2] << 8) | src[i*2 + 1];
        unsigned b5 = (v >> 11) & 0x1fu, g6 = (v >> 5) & 0x3fu, r5 = v & 0x1fu;
        return 0xff000000u | ((((r5 << 3) | (r5 >> 2))) << 16) | (((g6 << 2) | (g6 >> 4)) << 8) | ((b5 << 3) | (b5 >> 2));
    }
    if (type == 0x8032u || type == 0x8362u) {    /* GL_UNSIGNED_BYTE_3_3_2: R7..5 G4..2 B1..0; _2_3_3_REV: B7..6 G5..3 R2..0 */
        unsigned v = src[i], r3, g3, b2;
        if (type == 0x8032u) { r3 = v >> 5; g3 = (v >> 2) & 7u; b2 = v & 3u; } else { b2 = v >> 6; g3 = (v >> 3) & 7u; r3 = v & 7u; }
        return 0xff000000u | ((((r3 << 5) | (r3 << 2) | (r3 >> 1))) << 16) | ((((g3 << 5) | (g3 << 2) | (g3 >> 1))) << 8) | ((b2 << 6) | (b2 << 4) | (b2 << 2) | b2);
    }
    if (type == 0x8034u) {                       /* GL_UNSIGNED_SHORT_5_5_5_1: R15..11 G B A0 */
        unsigned v = ((unsigned)src[i*2] << 8) | src[i*2 + 1];
        unsigned r5 = (v >> 11) & 0x1fu, g5 = (v >> 6) & 0x1fu, b5 = (v >> 1) & 0x1fu;
        return ((v & 1u) ? 0xff000000u : 0u) | (((r5 << 3) | (r5 >> 2)) << 16) | (((g5 << 3) | (g5 >> 2)) << 8) | ((b5 << 3) | (b5 >> 2));
    }
    switch (fmt) {
    case 0x80E1u: { const unsigned char *px = src + i*4;   /* GL_BGRA: UNSIGNED_INT_8_8_8_8_REV (DVD Player's subpicture) is, big-endian in memory, A R G B = native ARGB8888; UNSIGNED_BYTE is B G R A */
        if (type == 0x8367u) return ((uint32_t)px[0]<<24)|((uint32_t)px[1]<<16)|((uint32_t)px[2]<<8)|px[3];
        return ((uint32_t)px[3]<<24)|((uint32_t)px[2]<<16)|((uint32_t)px[1]<<8)|px[0]; }
    case 0x1908u: { const unsigned char *px = src + i*4;   /* GL_RGBA */
        return ((uint32_t)px[3]<<24)|((uint32_t)px[0]<<16)|((uint32_t)px[1]<<8)|px[2]; }
    case 0x1909u: { unsigned L = src[i];                   /* GL_LUMINANCE */
        return 0xff000000u|(L<<16)|(L<<8)|L; }
    case 0x8049u: { unsigned I = src[i];                   /* GL_INTENSITY */
        return (I<<24)|(I<<16)|(I<<8)|I; }
    case 0x1906u: { unsigned A = src[i];                   /* GL_ALPHA: the texture contributes only alpha, the colour passes through unchanged -- white RGB, so the chip's colour*texel product leaves it as it is
                                                            * (black RGB zeroed the colour: Quartz Extreme draws every window as an RGB texture on unit 0 and a GL_ALPHA mask on unit 1) */
        return (A<<24)|0x00ffffffu; }
    case 0x190Au: { const unsigned char *px = src + i*2;   /* GL_LUMINANCE_ALPHA */
        unsigned L = px[0], A = px[1]; return (A<<24)|(L<<16)|(L<<8)|L; }
    default:      { const unsigned char *px = src + i*3;   /* GL_RGB (and fallback) */
        return 0xff000000u|((uint32_t)px[0]<<16)|((uint32_t)px[1]<<8)|px[2]; }
    }
}

/* Texel `i` as a hardware 16-bit texel of datatype `hwfmt` (4 RGB565, 15 ARGB4444, 3 ARGB1555).  Packed 16-bit sources whose layout already matches (or only
 * needs a field shuffle) are converted exactly; anything else goes through ARGB8888 and is truncated. */
static uint32_t tex_texel_hw16(const unsigned char *src, uint32_t i, uint16_t fmt, uint16_t type, uint32_t hwfmt)
{
    unsigned v = 0;
    if (hwfmt == 11u || hwfmt == 12u) return (unsigned)src[i*2] | ((unsigned)src[i*2 + 1] << 8);   /* GL_APPLE_ycbcr_422: VRAM bytes = source bytes */
    if (type == 0x8363u && hwfmt == 4u)  { v = ((unsigned)src[i*2] << 8) | src[i*2 + 1]; return v; }                                   /* 5_6_5 -> RGB565: identical */
    if (type == 0x8366u && hwfmt == 3u)  return ((unsigned)src[i*2] << 8) | src[i*2 + 1];                                              /* 1_5_5_5_REV -> ARGB1555: identical */                                              /* 1_5_5_5_REV -> ARGB1555: identical */
    if (type == 0x8033u && hwfmt == 15u) { v = ((unsigned)src[i*2] << 8) | src[i*2 + 1];                                              /* RGBA4444 -> ARGB4444 */
        return ((v & 0xfu) << 12) | (((v >> 12) & 0xfu) << 8) | (((v >> 8) & 0xfu) << 4) | ((v >> 4) & 0xfu); }
    if (type == 0x8034u && hwfmt == 3u)  { v = ((unsigned)src[i*2] << 8) | src[i*2 + 1];                                              /* RGB5_A1 -> ARGB1555 */
        return ((v & 1u) << 15) | (((v >> 11) & 0x1fu) << 10) | (((v >> 6) & 0x1fu) << 5) | ((v >> 1) & 0x1fu); }
    {   uint32_t a = tex_texel_argb(src, i, fmt, type), A = a >> 24, R = (a >> 16) & 0xffu, G = (a >> 8) & 0xffu, B = a & 0xffu;
        if (hwfmt == 4u)  return ((R >> 3) << 11) | ((G >> 2) << 5) | (B >> 3);
        if (hwfmt == 15u) return ((A >> 4) << 12) | ((R >> 4) << 8) | ((G >> 4) << 4) | (B >> 4);
        return ((A >> 7) << 15) | ((R >> 3) << 10) | ((G >> 3) << 5) | (B >> 3);                                                     /* ARGB1555 */
    }
}

/* Convert one level into a staging image (the hardware's texel layout, as the bytes VRAM must hold) and copy it in through the kernel.
 * 32-bit texels: host ARGB word, SWAP32 puts the little-endian bytes in VRAM; 16-bit: host halfword values, SWAP16; 8-bit: bytes as they are. */
static int tex_upload_image(uint32_t dst_off, uint32_t w, uint32_t h, const unsigned char *src, uint16_t fmt, uint16_t type, uint32_t bpt, uint32_t hwfmt)
{
    uint32_t n = w * h, i, bytes = (n * bpt + 3u) & ~3u, done = 0;
    unsigned char *buf; int rc = 0, flags = 0;
    if (!tex_conn()) return 0;
    if ((hwfmt == 11u || hwfmt == 12u) && bpt == 2u && ((n * 2u) & 3u) == 0u) {     /* GL_APPLE_ycbcr_422: VRAM bytes = source bytes, so upload the (tight) source as it is: no staging buffer, no per-texel loop, no swap (video frames: 691 KB each, 30 per second) */
        while (done < bytes && !rc) { uint32_t c = bytes - done; if (c > 0x80000u) c = 0x80000u; rc = rgb_upload2(g_cur, dst_off + done, src + done, c, 0); done += c; }
        return !rc;
    }
    if (bpt == 1u && !(n & 3u)) {     /* 8-bit texels go to VRAM as they are: send the source, no staging copy */
        while (done < bytes && !rc) { uint32_t c = bytes - done; if (c > 0x80000u) c = 0x80000u; rc = rgb_upload2(g_cur, dst_off + done, src + done, c, 0); done += c; }
        return !rc;
    }
    buf = (unsigned char *)calloc(1, bytes);
    if (!buf) return 0;
    if (bpt == 4u) { uint32_t *d = (uint32_t *)buf; for (i = 0; i < n; i++) d[i] = tex_texel_argb(src, i, fmt, type); flags = 2; }
    else if (bpt == 2u) { uint16_t *d = (uint16_t *)buf; for (i = 0; i < n; i++) d[i] = (uint16_t)tex_texel_hw16(src, i, fmt, type, hwfmt); flags = 1; }
    else for (i = 0; i < n; i++) buf[i] = src[i];
    while (done < bytes && !rc) {
        uint32_t c = bytes - done; if (c > 0x80000u) c = 0x80000u;
        rc = rgb_upload2(g_cur, dst_off + done, buf + done, c, flags);
        done += c;
    }
    free(buf);
    return !rc;
}

/* Cheap 64-bit content hash of a source image (two independent 32-bit lanes): the game re-uploads ~10 unchanged 256x256 texture pages per frame, each ~10 ms
 * through the kext; hashing the source costs under a millisecond. */
static void tex_hash(const unsigned char *p, uint32_t n, uint32_t *h1, uint32_t *h2)
{
    uint32_t a = 0x811c9dc5u, b = 0x9e3779b9u, i = 0, nw = n / 4u;
    if (((uintptr_t)p & 3u) == 0) {
        const uint32_t *w = (const uint32_t *)p;
        for (i = 0; i < nw; i++) { uint32_t x = w[i]; a = (a ^ x) * 0x01000193u; b = ((b << 5) | (b >> 27)) + x; }
        i = nw * 4u;
    }
    for (; i < n; i++) { a = (a ^ p[i]) * 0x01000193u; b = ((b << 5) | (b >> 27)) + p[i]; }
    *h1 = a; *h2 = b;
}
static uint32_t tex_src_bytes(uint32_t w, uint32_t h, uint16_t fmt, uint16_t type)
{
    uint32_t bpp;
    if (fmt >= 0x83F0u && fmt <= 0x83F3u) return ((w + 3u) / 4u) * ((h + 3u) / 4u) * (fmt == 0x83F0u || fmt == 0x83F1u ? 8u : 16u);     /* S3TC blocks */
    if (fmt == 0x1902u) return w * h * (type == 0x1406u || type == 0x1405u ? 4u : type == 0x1403u ? 2u : 1u);
    /* packed types are one texel per word regardless of the format (GL spec 3.6.4): the QE compositor uploads its 16 bpp desktop as BGRA + UNSIGNED_SHORT_1_5_5_5_REV (0x8366);
     * sized as the format default (4) the client-storage repack walked rows at twice the real pitch and read past WindowServer's layer buffer (segfault, Dec 13) */
    if (type == 0x8032u || type == 0x8362u) bpp = 1;
    else if (type == 0x8363u || type == 0x8364u || type == 0x8033u || type == 0x8365u || type == 0x8034u || type == 0x8366u) bpp = 2;
    else switch (fmt) { case 0x1900u: bpp = 1; break; case 0x1908u: case 0x80E1u: bpp = 4; break; case 0x1909u: case 0x1906u: case 0x8049u: bpp = 1; break; case 0x190Au: case 0x85B9u: bpp = 2; break; default: bpp = 3; }
    return w * h * bpp;
}
/* S3TC (DXT1/3/5) block decode to RGBA bytes (R,G,B,A order = GL_RGBA / UNSIGNED_BYTE).  Integer maths. */
static void s3tc_565(uint32_t c, int *r, int *g, int *b) { int r5 = (int)((c >> 11) & 31u), g6 = (int)((c >> 5) & 63u), b5 = (int)(c & 31u); *r = (r5 << 3) | (r5 >> 2); *g = (g6 << 2) | (g6 >> 4); *b = (b5 << 3) | (b5 >> 2); }
static unsigned char *s3tc_decode(const unsigned char *src, uint32_t w, uint32_t h, uint32_t fmt)
{
    uint32_t bx, by, bw = (w + 3u) / 4u, bh = (h + 3u) / 4u, bsz = (fmt == 0x83F0u || fmt == 0x83F1u) ? 8u : 16u;
    unsigned char *out = (unsigned char *)malloc((size_t)w * h * 4u);
    if (!out) return 0;
    for (by = 0; by < bh; by++) for (bx = 0; bx < bw; bx++) {
        const unsigned char *b = src + (size_t)(by * bw + bx) * bsz, *cb = b + (bsz == 16u ? 8 : 0);
        uint32_t c0 = ((uint32_t)cb[0] << 8) | cb[1], c1 = ((uint32_t)cb[2] << 8) | cb[3], idx, x, y;
        int pal[4][4], i;
        /* the colour endpoints are little-endian 16-bit words in the stream: byte 0 is the low byte */
        c0 = (uint32_t)cb[0] | ((uint32_t)cb[1] << 8); c1 = (uint32_t)cb[2] | ((uint32_t)cb[3] << 8);
        idx = (uint32_t)cb[4] | ((uint32_t)cb[5] << 8) | ((uint32_t)cb[6] << 16) | ((uint32_t)cb[7] << 24);
        s3tc_565(c0, &pal[0][0], &pal[0][1], &pal[0][2]); s3tc_565(c1, &pal[1][0], &pal[1][1], &pal[1][2]); pal[0][3] = pal[1][3] = 255;
        if (c0 > c1 || bsz == 16u) { for (i = 0; i < 3; i++) { pal[2][i] = (2 * pal[0][i] + pal[1][i]) / 3; pal[3][i] = (pal[0][i] + 2 * pal[1][i]) / 3; } pal[2][3] = pal[3][3] = 255; }
        else { for (i = 0; i < 3; i++) { pal[2][i] = (pal[0][i] + pal[1][i]) / 2; pal[3][i] = 0; } pal[2][3] = 255; pal[3][3] = 0; }
        for (y = 0; y < 4; y++) for (x = 0; x < 4; x++) {
            uint32_t px = bx * 4u + x, py = by * 4u + y; int a = pal[(idx >> (2u * (y * 4u + x))) & 3u][3];
            unsigned char *o;
            if (px >= w || py >= h) continue;
            if (fmt == 0x83F2u) { uint32_t k = y * 4u + x; a = (int)((b[k >> 1] >> ((k & 1u) * 4u)) & 15u) * 17; }
            else if (fmt == 0x83F3u) {
                int a0 = b[0], a1 = b[1]; uint64_t bits = 0; uint32_t sel, k = y * 4u + x; int j;
                for (j = 0; j < 6; j++) bits |= (uint64_t)b[2 + j] << (8 * j);
                sel = (uint32_t)((bits >> (3u * k)) & 7u);
                if (sel == 0) a = a0; else if (sel == 1) a = a1;
                else if (a0 > a1) a = ((8 - (int)sel) * a0 + ((int)sel - 1) * a1) / 7;
                else if (sel == 6) a = 0; else if (sel == 7) a = 255; else a = ((6 - (int)sel) * a0 + ((int)sel - 1) * a1) / 5;
            }
            o = out + ((size_t)py * w + px) * 4u;
            o[0] = (unsigned char)pal[(idx >> (2u * (y * 4u + x))) & 3u][0]; o[1] = (unsigned char)pal[(idx >> (2u * (y * 4u + x))) & 3u][1]; o[2] = (unsigned char)pal[(idx >> (2u * (y * 4u + x))) & 3u][2]; o[3] = (unsigned char)a;
        }
    }
    return out;
}
/* one texel of the border colour in the source image's own format (UNSIGNED_BYTE RGB/RGBA/LUMINANCE/ALPHA/LUMINANCE_ALPHA/INTENSITY or a packed 16-bit type) */
static void tex_border_pixel(uint16_t fmt, uint16_t type, const float *c, unsigned char *o)
{
    uint32_t r, g, b, a, l; float cl[4]; int i;
    for (i = 0; i < 4; i++) cl[i] = c[i] < 0.0f ? 0.0f : c[i] > 1.0f ? 1.0f : c[i];
    r = (uint32_t)(cl[0] * 255.0f + 0.5f); g = (uint32_t)(cl[1] * 255.0f + 0.5f); b = (uint32_t)(cl[2] * 255.0f + 0.5f); a = (uint32_t)(cl[3] * 255.0f + 0.5f); l = r;
    if (type == 0x8363u) { uint32_t v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3); o[0] = (unsigned char)(v >> 8); o[1] = (unsigned char)v; return; }       /* big-endian host: the short as stored */
    if (type == 0x8033u) { uint32_t v = ((r >> 4) << 12) | ((g >> 4) << 8) | ((b >> 4) << 4) | (a >> 4); o[0] = (unsigned char)(v >> 8); o[1] = (unsigned char)v; return; }
    if (type == 0x8034u) { uint32_t v = ((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | (a >> 7); o[0] = (unsigned char)(v >> 8); o[1] = (unsigned char)v; return; }
    switch (fmt) {
    case 0x1908u: o[0] = (unsigned char)r; o[1] = (unsigned char)g; o[2] = (unsigned char)b; o[3] = (unsigned char)a; break;
    case 0x1909u: o[0] = (unsigned char)l; break;
    case 0x1906u: o[0] = (unsigned char)a; break;
    case 0x8049u: o[0] = (unsigned char)a; break;
    case 0x190Au: case 0x85B9u: o[0] = (unsigned char)l; o[1] = (unsigned char)a; break;
    default: o[0] = (unsigned char)r; o[1] = (unsigned char)g; o[2] = (unsigned char)b; break;
    }
}
/* EXT_paletted_texture: the palette of a colour-index texture is its own (glColorTableEXT on the texture) or, if it has none, the shared one (GL_SHARED_TEXTURE_PALETTE_EXT).  GLEngine keeps
 * the shared palette in a texture-shaped object: the GL state block's share-group pointer (+0x789c) holds that object's pointer at +0x25c, the object's +0x30 is its state.
 *
 * In a texture state the table is described by: +0x56 the internal format the app asked for, +0x90 the number of entries, +0x94 / +0x96 the format and type GLEngine STORES it in (it converts
 * the app's data to the internal format: RGB8 3 bytes, RGBA8 4, RGB4 / RGBA4 4444, RGB5 565, RGB5_A1 5551, R3_G3_B2 332, RGB10 / RGB10_A2 10_10_10_2, the 12 / 16-bit ones 16-bit components,
 * luminance / intensity / alpha one byte) and +0x98 the table, allocated for exactly that many entries (measured: tools/ragegl/ci_pal_fmt_test.c).
 *
 * pal_info converts it to 256 entries of RGB8 (returns 3) or RGBA8 (returns 4) in conv[1024]; entries the app did not give are black and OPAQUE (a short table must not count as translucent).  *raw / *raw_n (optional) = GLEngine's own bytes, for change
 * detection.  Returns 0 if there is no table this driver understands. */
#define UPTR_OK(v) ((v) >= 0x10000u && (v) <= M64_UADDR_MAX)
static uint32_t pal_of_state(const unsigned char *s, unsigned char *conv, const unsigned char **raw, uint32_t *raw_n)
{
    uint32_t pp = *(const uint32_t *)(s + 0x98), ifmt = *(const uint16_t *)(s + 0x56), n = *(const uint16_t *)(s + 0x90), fmt = *(const uint16_t *)(s + 0x94), type = *(const uint16_t *)(s + 0x96);
    uint32_t comps = fmt == 0x1907u ? 3u : fmt == 0x1908u ? 4u : fmt == 0x190Au ? 2u : 1u, size, be, i, k;
    const unsigned char *t = (const unsigned char *)(uintptr_t)pp;
    if (!UPTR_OK(pp) || !n) return 0;
    if (fmt != 0x1907u && fmt != 0x1908u && fmt != 0x1906u && fmt != 0x1909u && fmt != 0x190Au && fmt != 0x8049u) return 0;
    size = type == 0x1401u ? comps : type == 0x1403u ? comps * 2u : (type == 0x8033u || type == 0x8034u || type == 0x8363u) ? 2u : type == 0x8032u ? 1u : (type == 0x8036u || (type == 0x8035u && comps == 4u)) ? 4u : 0u;   /* 8_8_8_8 (RGBA8) on this big-endian machine = the bytes R G B A */
    if (!size) return 0;
    if (n > 256u) n = 256u;
    be = (ifmt == 3u || ifmt == 1u || ifmt == 0x1907u || ifmt == 0x1909u || ifmt == 0x2A10u || (ifmt >= 0x804Fu && ifmt <= 0x8054u) || (ifmt >= 0x803Fu && ifmt <= 0x8042u)) ? 3u : 4u;   /* no alpha in the table's base format: RGB and LUMINANCE */
    memset(conv, 0, 1024u);
    if (be == 4u) for (i = n; i < 256u; i++) conv[i * 4u + 3u] = 0xffu;
    if (size == be && fmt == (be == 3u ? 0x1907u : 0x1908u) && (type == 0x1401u || type == 0x8035u)) { memcpy(conv, t, n * be); i = n; }    /* RGB8 / RGBA8, the usual tables: already in the wanted layout */
    else i = 0;
    for (; i < n; i++) {
        unsigned char *o = conv + i * be; uint32_t argb;
        if (type == 0x1403u) { unsigned char hi[4] = { 0, 0, 0, 0 }; for (k = 0; k < comps; k++) hi[k] = t[i * size + k * 2u]; argb = tex_texel_argb(hi, 0, (uint16_t)fmt, 0x1401u); }
        else if (type == 0x8036u) { uint32_t v = ((uint32_t)t[i * 4u] << 24) | ((uint32_t)t[i * 4u + 1u] << 16) | ((uint32_t)t[i * 4u + 2u] << 8) | t[i * 4u + 3u];
            argb = (((v & 3u) * 85u) << 24) | ((v >> 24) << 16) | (((v >> 14) & 0xffu) << 8) | ((v >> 4) & 0xffu); }
        else argb = tex_texel_argb(t, i, (uint16_t)fmt, (uint16_t)type);
        o[0] = (unsigned char)(argb >> 16); o[1] = (unsigned char)(argb >> 8); o[2] = (unsigned char)argb;
        if (be == 4u) o[3] = (ifmt == 0x8049u || (ifmt >= 0x804Au && ifmt <= 0x804Du)) ? o[0] : (unsigned char)(argb >> 24);    /* INTENSITY is stored as luminance: alpha = the value too */
    }
    if (raw) { *raw = t; *raw_n = n * size; }
    return be;
}
static uint32_t pal_info(gld_context *ctx, const unsigned char *s, unsigned char *conv, const unsigned char **raw, uint32_t *raw_n)
{
    uint32_t be = pal_of_state(s, conv, raw, raw_n), sh, to, st;
    if (be) return be;
    sh = mach64_gli_u32(ctx, 0x789cu);
    if (!UPTR_OK(sh)) return 0;
    to = *(const uint32_t *)(uintptr_t)(sh + 0x25cu);
    if (!UPTR_OK(to)) return 0;
    st = *(const uint32_t *)(uintptr_t)(to + 0x30u);
    if (!UPTR_OK(st)) return 0;
    return pal_of_state((const unsigned char *)(uintptr_t)st, conv, raw, raw_n);
}
/* Selecting a texture rechecks its palette: convert to 256 entries, scan for transparency, hash.  The game selects textures about a thousand times a frame and
 * changes the palette about a hundred times, so the last result is kept with the bytes it came from and returned again while the format fields and every byte of the
 * table are the same.  RAGE_VERIFY_PAL=1 recomputes on every reuse and reports any difference. */
static struct {
    uint32_t valid, ifmt, n, fmt, type, raw_n, be, a1, a2; int32_t keyok, key;
    const unsigned char *raw; uint32_t copy[1024 / 4 * 4]; unsigned char conv[1024];      /* copy: room for 256 entries of the widest layout */
} g_palc;
static unsigned g_palc_hits, g_palc_miss, g_palc_bad;
static int palc_verify = -1;
static void palc_report(void) { fprintf(stderr, "RAGE palette cache: %u reused, %u computed, %u mismatches\n", g_palc_hits, g_palc_miss, g_palc_bad); }
static int ci_keyinfo(const unsigned char *pl, int32_t *key);
static int palc_same(const unsigned char *a, const uint32_t *w, uint32_t n)
{
    const unsigned char *b = (const unsigned char *)w; uint32_t i = 0;
    if (!((uintptr_t)a & 3u)) { const uint32_t *p = (const uint32_t *)(const void *)a; for (; i < n / 4u; i++) if (p[i] != w[i]) return 0; i *= 4u; }
    for (; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}
/* 0 = no table.  Otherwise g_palc describes the table that state s resolves to. */
static uint32_t pal_cached(gld_context *ctx, const unsigned char *s)
{
    uint32_t pp = *(const uint32_t *)(s + 0x98), n = *(const uint16_t *)(s + 0x90), ifmt, fmt, type, be, raw_n = 0; const unsigned char *raw = 0;
    if (palc_verify < 0) { const char *e = getenv("RAGE_VERIFY_PAL"); palc_verify = e && e[0] == '1'; if (palc_verify) atexit(palc_report); }
    if (!UPTR_OK(pp) || !n) {                       /* no table of its own: the shared one, as pal_info does */
        uint32_t sh = mach64_gli_u32(ctx, 0x789cu), to, st;
        if (!UPTR_OK(sh)) return 0;
        to = *(const uint32_t *)(uintptr_t)(sh + 0x25cu);
        if (!UPTR_OK(to)) return 0;
        st = *(const uint32_t *)(uintptr_t)(to + 0x30u);
        if (!UPTR_OK(st)) return 0;
        s = (const unsigned char *)(uintptr_t)st;
        pp = *(const uint32_t *)(s + 0x98); n = *(const uint16_t *)(s + 0x90);
        if (!UPTR_OK(pp) || !n) return 0;
    }
    ifmt = *(const uint16_t *)(s + 0x56); fmt = *(const uint16_t *)(s + 0x94); type = *(const uint16_t *)(s + 0x96);
    if (g_palc.valid && g_palc.raw == (const unsigned char *)(uintptr_t)pp && g_palc.ifmt == ifmt && g_palc.n == n && g_palc.fmt == fmt && g_palc.type == type
        && palc_same(g_palc.raw, g_palc.copy, g_palc.raw_n)) {
        g_palc_hits++;
        if (palc_verify) {
            unsigned char c[1024]; const unsigned char *r = 0; uint32_t rn = 0, b2 = pal_of_state(s, c, &r, &rn), h1 = 0, h2 = 0; int32_t k = -1; int ok = 0;
            if (b2) { tex_hash(c, 256u * b2, &h1, &h2); if (b2 != 3u) ok = ci_keyinfo(c, &k); }
            if (b2 != g_palc.be || rn != g_palc.raw_n || h1 != g_palc.a1 || h2 != g_palc.a2 || memcmp(c, g_palc.conv, 1024u) || (b2 != 3u && (ok != g_palc.keyok || (ok && k != g_palc.key))))
                if (g_palc_bad++ < 20) fprintf(stderr, "RAGE palette cache MISMATCH\n");
        }
        return g_palc.be;
    }
    g_palc_miss++;
    g_palc.valid = 0;
    be = pal_of_state(s, g_palc.conv, &raw, &raw_n);
    if (!be || raw_n > sizeof g_palc.copy) return 0;
    memcpy(g_palc.copy, raw, raw_n);
    g_palc.raw = raw; g_palc.raw_n = raw_n; g_palc.be = be; g_palc.ifmt = ifmt; g_palc.n = n; g_palc.fmt = fmt; g_palc.type = type;
    tex_hash(g_palc.conv, 256u * be, &g_palc.a1, &g_palc.a2);
    g_palc.key = -1; g_palc.keyok = be != 3u ? ci_keyinfo(g_palc.conv, &g_palc.key) : 0;
    g_palc.valid = 1;
    return be;
}
/* Rows of a client-storage image with a row length larger than the width, packed tightly into a new buffer (caller frees). */
static unsigned char *tex_tighten(uint32_t src, uint32_t w, uint32_t h, uint32_t pitch, uint32_t bpp)
{
    unsigned char *d = (unsigned char *)malloc((size_t)w * h * bpp); uint32_t y;
    if (d) for (y = 0; y < h; y++) memcpy(d + (size_t)y * w * bpp, (const unsigned char *)(uintptr_t)src + (size_t)y * pitch * bpp, (size_t)w * bpp);
    return d;
}
/* The video frames DVD Player's AltiVec driver hands us are written by the VSP engine (UniNorth2 bus-master DMA) straight into main memory, behind the CPU's caches.  A CPU read of
 * a frame buffer that was read before (the five buffers are reused every few frames) can therefore return stale cached lines of the buffer's previous picture: 32-byte lines (one
 * 64-byte pair) of one scanline showing the old frame.  The AltiVec driver itself does dcbf over a frame (its helper at 0x5830) after waiting for the VSP jobs and before any CPU
 * reader; an accelerated GL driver never reads these buffers with the CPU, so only a CPU-copy path like ours has to do the same.  dcbf flushes and invalidates the line. */
static void tex_invalidate_rows(uint32_t src, uint32_t rowbytes, uint32_t pitchbytes, uint32_t h)
{
    static uint32_t line;
    uint32_t y, a, e;
    if (!line) { int mib[2] = { CTL_HW, HW_CACHELINE }; int v = 0; size_t n = sizeof v; line = (sysctl(mib, 2, &v, &n, 0, 0) == 0 && v >= 16 && v <= 128 && !(v & (v - 1))) ? (uint32_t)v : 32u; }
    for (y = 0; y < h; y++) {
        a = (src + y * pitchbytes) & ~(line - 1u); e = src + y * pitchbytes + rowbytes;
        for (; a < e; a += line) __asm__ volatile("dcbf 0,%0" : : "r"(a) : "memory");
    }
    __asm__ volatile("sync" : : : "memory");
}

/* ---- Native colour-index textures (hardware datatype 2, docs/re-notes/texture-formats.md).  The indices are stored one byte per texel; the palette lives in the chip's texture cache,
 * which an ordinary textured draw fills.  The kext draws a 32x32 ARGB8888 "seed" texture (kept in the same VRAM block, 4 KB aligned: the cache is indexed by address bits [11:2]) with
 * DP_WRITE_MASK 0 immediately before every batch that samples a CI8 texture, under the same lock and in programmed I/O (a bus-master stream or another draw in between loses the palette).
 * Entry c is the low 16 bits (RGB565) of seed texel 4c + 2*((c>>3)&1).  The batch names the seed through the pseudo register MACH64_CI_SEED_PSEUDO (texture record 12). ---- */
#define CI_SEED_BYTES 4096u
typedef struct { uint32_t w, h, src, fmt, type, bytes; } ci_lvl;
static uint32_t g_noci[32]; static uint32_t g_nnoci;      /* textures that were once bound together with a second unit: the chip has one cache, so they are stored expanded from then on */
static int noci_has(uint32_t key) { uint32_t i; for (i = 0; i < g_nnoci && i < 32u; i++) if (g_noci[i] == key) return 1; return 0; }
static void noci_add(uint32_t key) { if (!noci_has(key)) g_noci[g_nnoci++ & 31u] = key; }
/* RGBA8 palette usable by a native colour-index texture: every entry opaque, or exactly one fully transparent entry (alpha 0, the rest 255) which the chip's colour compare removes by index.
 * Returns 1 and the transparent index (-1 if none), else 0 (partial alphas, several transparent entries: stored expanded). */
static int ci_keyinfo(const unsigned char *pl, int32_t *key)
{
    uint32_t i; int32_t k = -1;
    for (i = 0; i < 256u; i++) { unsigned a = pl[i * 4u + 3u]; if (a == 0xffu) continue; if (a == 0u && k < 0) { k = (int32_t)i; continue; } return 0; }
    *key = k; return 1;
}
static void ci_build_pal(const unsigned char *pl, uint32_t be, uint16_t *pal)
{
    uint32_t i;
    for (i = 0; i < 256u; i++) { const unsigned char *e = pl + i * be; pal[i] = (uint16_t)(((e[0] >> 3) << 11) | ((e[1] >> 2) << 5) | (e[2] >> 3)); }
}
static int ci_seed_put(uint32_t off, const uint16_t *pal)
{
    uint32_t seed[CI_SEED_BYTES / 4u], c;
    memset(seed, 0, sizeof seed);
    for (c = 0; c < 256u; c++) seed[4u * c + 2u * ((c >> 3) & 1u)] = pal[c];
    { int rc = rgb_upload2(g_cur, off, seed, CI_SEED_BYTES, 2); uint32_t fence = 0; if (!rc) (void)rgb_readback2(g_cur, off, &fence, 4, 2u); return !rc; }   /* the readback waits for the upload: the kext's seed draw must find the texels in VRAM */
}
static int ci_seed_write(const mach64_tex_slot *sl) { return ci_seed_put(sl->seed_off, sl->pal); }

/* ---- Shared seed pool: a palette changed after the upload (glColorTableEXT on the shared palette, or a texture's own) selects a 4 KB seed by the palette's content hash instead of
 * rewriting the texture's own seed (an upload and a read-back fence per change: ~270 us).  One pinned slot holds CI_POOL_N seeds (LRU); every entry is written once per distinct palette.
 * The batch is flushed before the switch, so no pending batch names an entry that is overwritten. ---- */
#define CI_POOL_N   32u
#define CI_POOL_KEY 0x100u                       /* below any user pointer: cannot collide with a texture key */
static struct { uint32_t h1, h2, tick; } g_cip[CI_POOL_N];
static uint32_t g_pool_gen = 1; static mach64_tex_slot *g_pool_slot;
static int ci_pool_live(uint32_t gen) { return g_pool_slot && g_pool_slot->key == CI_POOL_KEY && g_pool_slot->rsize && g_pool_slot->owner == g_cur && gen == g_pool_gen; }
static uint32_t ci_pool_put(const unsigned char *pl, uint32_t be, const uint16_t *pal565, uint32_t a1, uint32_t a2);
static uint32_t ci_pool_seed(const unsigned char *pl, uint32_t be, uint32_t a1, uint32_t a2) { return ci_pool_put(pl, be, 0, a1, a2); }
static uint32_t ci_pool_put(const unsigned char *pl, uint32_t be, const uint16_t *pal565, uint32_t a1, uint32_t a2)     /* the palette comes as GL bytes (pl, be) or already converted (pal565) */
{
    mach64_tex_slot *pool; uint32_t base, i, v = 0; uint16_t pal[256];
    TEX_LOCK();
    pool = slot_find(CI_POOL_KEY);
    if (!pool || !pool->rsize || pool->owner != g_cur) {
        pool = slot_alloc_locked(CI_POOL_KEY, 32, 32, (CI_POOL_N + 1u) * CI_SEED_BYTES);
        if (pool) { pool->pinned = 1; pool->hwfmt = 0; pool->texobj = 0; memset(g_cip, 0, sizeof g_cip); g_pool_gen++; g_pool_slot = pool; }
    }
    TEX_UNLOCK();
    if (!pool) return 0;
    pool->tick = ++g_tick; slot_stamp(pool);
    base = (pool->off + CI_SEED_BYTES - 1u) & ~(CI_SEED_BYTES - 1u);
    for (i = 0; i < CI_POOL_N; i++) if (g_cip[i].tick && g_cip[i].h1 == a1 && g_cip[i].h2 == a2) { g_cip[i].tick = ++g_tick; return base + i * CI_SEED_BYTES; }
    for (i = 1; i < CI_POOL_N; i++) if (g_cip[i].tick < g_cip[v].tick) v = i;
    if (g_cip[v].tick) {                                        /* reused entry: textures naming it for a changed palette look theirs up again at their next bind */
        int k; for (k = 0; k < MACH64_TEX_SLOTS; k++) if (g_slots[k].key && g_slots[k].seed_pgen == g_pool_gen && g_slots[k].seed_cur == base + v * CI_SEED_BYTES) { g_slots[k].ph1 = g_slots[k].ph2 = 0; g_slots[k].hlen = 0; }
    }
    if (g_cip[v].tick && g_flush_ctx) mach64_flush_batch(g_flush_ctx);            /* a pending batch or sprite list may name the entry being replaced */
    if (pal565) memcpy(pal, pal565, sizeof pal); else ci_build_pal(pl, be, pal);
    if (!ci_seed_put(base + v * CI_SEED_BYTES, pal)) { g_cip[v].tick = 0; return 0; }
    g_cip[v].h1 = a1; g_cip[v].h2 = a2; g_cip[v].tick = ++g_tick;
    return base + v * CI_SEED_BYTES;
}
/* Expand colour-index levels through the palette to RGB (be 3) / RGBA (be 4) bytes. */
static int ci_expand_levels(ci_lvl *lvl, int nlevels, unsigned char **dec_bufs, const unsigned char *pl, uint32_t be)
{
    int L;
    for (L = 0; L < nlevels; L++) {
        uint32_t n = lvl[L].w * lvl[L].h, i, k; const unsigned char *ix = (const unsigned char *)(uintptr_t)lvl[L].src; unsigned char *d = (unsigned char *)malloc((size_t)n * be);
        if (!d) return 0;
        for (i = 0; i < n; i++) for (k = 0; k < be; k++) d[i * be + k] = pl[(uint32_t)ix[i] * be + k];
        lvl[L].src = (uint32_t)(uintptr_t)d; lvl[L].fmt = be == 3u ? 0x1907u : 0x1908u; free(dec_bufs[L]); dec_bufs[L] = d;
    }
    return 1;
}
static int mach64_upload_core(gld_context *ctx, void *texobj);
static int g_in_settle;
/* Every upload can notice a reclaim (ALLOC returns the epoch).  If it dropped a texture the PENDING batch already refers to, settle it now, before the current draw records
 * anything: the flush re-uploads the lost texture and remaps its old offset.  Settling later would mix old draws (stale offset X) with new draws that legitimately use X. */
static int mach64_upload(gld_context *ctx, void *texobj)
{
    int rc = mach64_upload_core(ctx, texobj);
    if (g_replay_n && !g_in_settle) { g_in_settle = 1; mach64_flush_batch(ctx); g_in_settle = 0; }
    return rc;
}
static int mach64_upload_core(gld_context *ctx, void *texobj)
{
    g_tex_epoch++;
    mach64_priv *p = MACH64_PRIV(ctx);
    g_cur = &p->rb; g_flush_ctx = ctx;
    const unsigned char *t = (const unsigned char *)texobj;
    ci_lvl lvl[12]; uint32_t ypitch[12] = { 0 }, uprows[12] = { 0 }, st_src[12] = { 0 }, st_w[12] = { 0 }, st_h[12] = { 0 }, st_pitch[12] = { 0 };   /* st_*: a video level uploaded straight from the application's rows (RAGE_GL_VRAM_WRITE_ROWS), no padded copy */   /* ypitch[L] != 0: YCbCr level still in the application's padded rows (row length in texels); tightened only when a path needs it */
    uint32_t state, base_lod, total, cur, hwfmt, bpt;
    const unsigned char *s;
    mach64_tex_slot *slot;
    int nlevels = 0, L, pre_used = 0, cpu_only = 0, maxlim = 12, bclamp_s = 0, bclamp_t = 0; uint32_t bord = 0, bw0 = 0, bh0 = 0;
    uint32_t tex_new_h1 = 0, tex_new_h2 = 0, tex_new_hl = 0;
    unsigned char ci_conv[1024];
    uint32_t ci_exp = 0, ci_exp_h1 = 0, ci_exp_h2 = 0;
    int ci_try = 0, ci_native = 0; int32_t ci_ck = -1; const unsigned char *ci_pl = ci_conv; uint32_t ci_be = 0, ci_ph1 = 0, ci_ph2 = 0;   /* colour-index texture stored natively (hardware datatype 2) */   /* hash of the image being uploaded (stored in the slot on success) */
    int rect = 0, wmode_s = 0, wmode_t = 0; float wscale_s = 1.0f, wscale_t = 1.0f, wbias_s = 0.0f, wbias_t = 0.0f; unsigned char *mir_bufs[12] = { 0 }, *dec_bufs[12] = { 0 };

    if (!t) return 0;
    state = *(const uint32_t *)(t + 0x30);
    if (state < 0x10000 || state > M64_UADDR_MAX) return 0;
    s = (const unsigned char *)(uintptr_t)state;
    if ((((*(const uint32_t *)s) >> 16) & 0xfu) == 0u) { cube_cache_drop(state); return 0; }
    if (*(const uint16_t *)(s + 0x9c + 4) > 1u) { vol_cache_drop(state); return 0; }                 /* 3D texture (level 0 depth > 1): CPU-sampled volume, no VRAM copy */      /* cube map (state word 0 target nibble 0): shaded by the CPU, no VRAM copy */
    base_lod = s[0x5e];

    /* Enumerate the mip chain from the base level down to 1x1 (stops at the first
     * empty/invalid record -- a non-mipmapped texture yields a single level). */
    {   /* GLEngine's texture validate (0xd284c) derives the effective base level (state +0x5e) and max level (+0x5f), the latter clamped to the complete chain and >= base;
         * the raw GL_TEXTURE_MAX_LEVEL (default 1000) is the halfword at +0x3e. */
        uint32_t effmax = *(const uint16_t *)(s + 0x3e);      /* raw GL_TEXTURE_MAX_LEVEL (default 1000): the effective byte s[0x5f] is only derived when GLEngine validates the texture for a draw, which is after this upload, so it still reads 0 here; the chain enumeration below ends the levels at 1x1 */
        maxlim = effmax >= base_lod ? (int)(effmax - base_lod) + 1 : 1; if (maxlim > 12) maxlim = 12; }
    for (L = 0; L < maxlim; L++) {
        const unsigned char *r = s + 0x9c + (base_lod + (uint32_t)L) * 0x14;
        uint32_t lw = *(const uint16_t *)(r + 0x00), lh = *(const uint16_t *)(r + 0x02);
        uint32_t lsrc = *(const uint32_t *)(r + 0x10);
        if (!lw || !lh || lsrc < 0x10000 || lsrc > M64_UADDR_MAX) break;
        if (lw > 1024u) { if (L == 0) return 0; break; }
        lvl[nlevels].w = lw; lvl[nlevels].h = lh; lvl[nlevels].src = lsrc;
        lvl[nlevels].fmt  = *(const uint16_t *)(r + 0x0c);
        lvl[nlevels].type = *(const uint16_t *)(r + 0x0e);   /* pixel type (0x1401 UBYTE / 0x8363 5_6_5) */
        lvl[nlevels].bytes = 0;
        {   /* GL_UNPACK_CLIENT_STORAGE_APPLE: GLEngine keeps the application's own buffer (level record flag: byte +0x07 bit 0) and its row length in texels
             * (halfword +0x08, measured with a debug dump: 64 for a tight 64-wide level, 80 with GL_UNPACK_ROW_LENGTH 80 + client storage).  Without client storage GLEngine has
             * already repacked tightly.  DVD Player's AltiVec driver uploads its video frames this way (row pitch != width), so reading them as tight rows sheared the picture
             * (green with slanting lines).  Repack to tight rows here so everything below sees width * bytes-per-texel pitch. */
            uint32_t rowlen = *(const uint16_t *)(r + 0x08), bpp = tex_src_bytes(1, 1, (uint16_t)lvl[nlevels].fmt, (uint16_t)lvl[nlevels].type);
            if ((r[0x07] & 1u) && rowlen > lw && bpp && bpp <= 16u) {
                if (lvl[nlevels].fmt == 0x85B9u && bpp == 2u) ypitch[nlevels] = rowlen;         /* video frames: no separate repack pass, the hash and the pad/upload copy read the rows with their pitch */
                else {
                    unsigned char *d = tex_tighten(lsrc, lw, lh, rowlen, bpp);
                    if (d) { lvl[nlevels].src = (uint32_t)(uintptr_t)d; dec_bufs[nlevels] = d; }
                }
            }
        }
        nlevels++;
    }
    if (!nlevels) { int k; for (k = 0; k < 12; k++) free(dec_bufs[k]); return 0; }
    {   static const char *tl = (const char *)1; static unsigned ntl;          /* debug: RAGE_TEXLOG=<file> logs every texture upload (capped) */
        if (tl == (const char *)1) tl = getenv("RAGE_TEXLOG");
        if (tl && ntl < 1500u) { FILE *f = fopen(tl, "a");
            if (f) { int k; for (k = 0; k < nlevels && k < 2; k++) { const unsigned char *r = s + 0x9c + (base_lod + (uint32_t)k) * 0x14; const unsigned char *src = (const unsigned char *)(uintptr_t)lvl[k].src; uint32_t sum0 = 0, sum1 = 0, i, mid = lvl[k].h / 2, rb = tex_src_bytes(lvl[k].w, 1, (uint16_t)lvl[k].fmt, (uint16_t)lvl[k].type);
                    if (rb > 64u) rb = 64u; for (i = 0; i < rb; i++) { sum0 += src[i]; sum1 += src[(size_t)mid * tex_src_bytes(lvl[k].w, 1, (uint16_t)lvl[k].fmt, (uint16_t)lvl[k].type) + i]; }
                    fprintf(f, "TEX %u tex %p lvl %d %ux%u fmt 0x%x type 0x%x clientstorage %u rowlen %u ypitch %u rect %u state0 0x%08x sum_row0 %u sum_row_mid %u\n", ntl, texobj, k, lvl[k].w, lvl[k].h, lvl[k].fmt, lvl[k].type, (unsigned)(r[0x07] & 1u), (unsigned)*(const uint16_t *)(r + 0x08), ypitch[k], (unsigned)((*(const uint32_t *)s >> 16) & 0xfu), (unsigned)*(const uint32_t *)s, sum0, sum1); }
                static unsigned nsp; if (lvl[0].fmt == 0x80E1u && (nsp++ % 20u) == 0u) { uint32_t nzb[4] = { 0 }, ffb[4] = { 0 }, nbyt = tex_src_bytes(lvl[0].w, lvl[0].h, (uint16_t)lvl[0].fmt, (uint16_t)lvl[0].type), n = nbyt / 4u, i; const unsigned char *src = (const unsigned char *)(uintptr_t)lvl[0].src;      /* overlay image: per byte position, how many are non-zero / 0xff */
                    for (i = 0; i < n; i++) { int b; for (b = 0; b < 4; b++) { unsigned char c = src[i * 4 + b]; if (c) nzb[b]++; if (c == 0xff) ffb[b]++; } }
                    fprintf(f, "SPHIST src %p bytes %u (w*h*4 = %u) dec %p upload %u px %u nonzero b0..b3 %u %u %u %u  ff b0..b3 %u %u %u %u\n", src, nbyt, lvl[0].w * lvl[0].h * 4u, (void *)dec_bufs[0], ntl, n, nzb[0], nzb[1], nzb[2], nzb[3], ffb[0], ffb[1], ffb[2], ffb[3]); }
                fclose(f); ntl++; } } }
    for (L = 0; L < nlevels; L++) if (ypitch[L]) tex_invalidate_rows(lvl[L].src, lvl[L].w * 2u, ypitch[L] * 2u, lvl[L].h);   /* video frames: drop cached lines of the previous picture before the CPU reads them */
    if (lvl[0].fmt == 0x1900u && lvl[0].type == 0x1401u && lvl[0].w >= 4u) {      /* colour index: stored as indices if the palette has no alpha, the wrap is not CLAMP_TO_BORDER (needs a colour) and the texture never shared the chip with a second unit */
        uint32_t be = pal_info(ctx, s, ci_conv, 0, 0), wp = *(const uint32_t *)(s + 0x10);
        static int native_ok = -1; if (native_ok < 0) native_ok = !(getenv("RAGE_NATIVE_CI8") && getenv("RAGE_NATIVE_CI8")[0] == '0');       /* native colour index is on unless RAGE_NATIVE_CI8=0; needs a kext that reports RAGE_FBIT_CI8 and no overlay (docs/re-notes/texture-formats.md, "CI8 in the driver") */
        if (native_ok && (MACH64_PRIV(ctx)->rb.features & RAGE_FBIT_CI8) && !MACH64_PRIV(ctx)->rb.ovl_on && be && (wp >> 16) != 0x812du && (wp & 0xffffu) != 0x812du && !noci_has(tex_key(texobj)) && (be == 3u || (ci_keyinfo(ci_pl, &ci_ck) && (ci_ck < 0 || (MACH64_PRIV(ctx)->rb.features & RAGE_FBIT_CIKEY))))) {
            ci_try = ci_native = 1; ci_be = be; tex_hash(ci_pl, 256u * be, &ci_ph1, &ci_ph2);
        }
    }
    /* Unchanged re-upload of a resident texture: nothing to do. */
    {   uint32_t h1 = 0, h2 = 0, hl = 0, k; mach64_tex_slot *ex;
        {
            for (k = 0; k < (uint32_t)nlevels; k++) {
                uint32_t nb = tex_src_bytes(lvl[k].w, lvl[k].h, (uint16_t)lvl[k].fmt, (uint16_t)lvl[k].type), a1, a2;
                if (ypitch[k]) { static uint32_t nonce; a1 = ++nonce * 0x9e3779b1u; a2 = nonce; }          /* video frames (client-storage rows): a new picture every time, so no content hash -- a changing value keeps the slot from ever matching */
                else tex_hash((const unsigned char *)(uintptr_t)lvl[k].src, nb, &a1, &a2);
                h1 = (h1 * 31u) ^ a1; h2 = (h2 * 31u) ^ a2; hl += nb;
            }
            if (ci_try) h2 ^= 0x0c18c18u;                    /* native colour index: the palette is NOT part of the image hash (a palette change only rewrites the 4 KB seed) */
            else if (lvl[0].fmt == 0x1900u) { unsigned char pl[1024]; uint32_t be = pal_info(ctx, s, pl, 0, 0), a1, a2; if (be) { tex_hash(pl, 256u * be, &a1, &a2); h1 ^= a1 * 31u; h2 ^= a2; } }
            h1 ^= *(const uint32_t *)(s + 0x10) * 0x9e3779b1u; h1 ^= (*(const uint32_t *)(s + 0x1c) ^ (*(const uint32_t *)(s + 0x20) << 3) ^ (*(const uint32_t *)(s + 0x24) << 6) ^ (*(const uint32_t *)(s + 0x28) << 9)) * 0x85ebca6bu;   /* the wrap modes and border colour shape the stored image */
            h2 ^= (((uint32_t)lvl[0].type << 16) | (uint16_t)lvl[0].fmt) * 0xc2b2ae35u;   /* the source layout picks the stored format: identical bytes uploaded as another type must not be skipped as 'unchanged' (a 16-bit slot would be read as 32-bit) */
            TEX_LOCK(); ex = slot_find(tex_key(texobj));
            if (ex && ((ex->rsize && ex->owner == g_cur) || ex->cpu_only) && ex->hlen == hl && ex->h1 == h1 && ex->h2 == h2 && ex->w == lvl[0].w && ex->h == lvl[0].h && ex->nlevels == nlevels) {
                int pal_same = !ci_try || (ex->ph1 == ci_ph1 && ex->ph2 == ci_ph2);
                ex->texobj = texobj; ex->tick = ++g_tick;
                if (pal_same) { TEX_UNLOCK(); return 1; }
                if (ex->hwfmt == 2u && ex->seed_off && ex->rsize && ex->owner == g_cur) {      /* the image is unchanged, only the palette: rewrite the seed texture, not the indices */
                    TEX_UNLOCK();
                    release_vram_pairs(ex);                                                    /* a pending batch samples the old palette */
                    ci_build_pal(ci_pl, ci_be, ex->pal);
                    if (ci_seed_write(ex)) { ex->seed_cur = ex->seed_off; ex->seed_pgen = 0; ex->ph1 = ci_ph1; ex->ph2 = ci_ph2; ex->ckey = ci_ck; p->dirty |= MACH64_DIRTY_STATE; return 1; }
                    TEX_LOCK();                                                               /* the write failed: fall through to a full re-upload */
                }
                TEX_UNLOCK();
            } else
            TEX_UNLOCK();
            tex_new_h1 = h1; tex_new_h2 = h2; tex_new_hl = hl;
        }
    }

    if (lvl[0].fmt == 0x1900u && lvl[0].type == 0x1401u && !ci_native) {            /* colour-index levels not stored natively: expand through the palette to RGB / RGBA bytes */
        unsigned char pl[1024]; uint32_t be = pal_info(ctx, s, pl, 0, 0);
        ci_exp = 1; if (be) tex_hash(pl, 256u * be, &ci_exp_h1, &ci_exp_h2);
        if (!be) { memset(pl, 0xff, sizeof pl); be = 4u; }          /* no table (or one we do not understand): white, never the 1-byte indices read as colour texels */
        if (!ci_expand_levels(lvl, nlevels, dec_bufs, pl, be)) { int q; for (q = 0; q < 12; q++) free(dec_bufs[q]); return 0; }
    }
    for (L = 0; L < nlevels; L++) {          /* compressed (S3TC) levels: decode to RGBA bytes; the rest of the upload sees an ordinary GL_RGBA image */
        if (lvl[L].fmt >= 0x83F0u && lvl[L].fmt <= 0x83F3u) {
            unsigned char *d = s3tc_decode((const unsigned char *)(uintptr_t)lvl[L].src, lvl[L].w, lvl[L].h, lvl[L].fmt);
            if (!d) { int k; for (k = 0; k < 12; k++) { free(dec_bufs[k]); } return 0; }
            lvl[L].src = (uint32_t)(uintptr_t)d; lvl[L].fmt = (lvl[L].fmt == 0x83F0u) ? 0x1907u : 0x1908u; lvl[L].type = 0x1401u; free(dec_bufs[L]); dec_bufs[L] = d;
            if (lvl[L].fmt == 0x1907u) {                         /* RGB: drop the (opaque) alpha bytes into a packed RGB array */
                uint32_t n = lvl[L].w * lvl[L].h, i; for (i = 0; i < n; i++) { d[i * 3] = d[i * 4]; d[i * 3 + 1] = d[i * 4 + 1]; d[i * 3 + 2] = d[i * 4 + 2]; }
            }
        }
    }
    /* Texture borders (glTexImage border = 1..): GLEngine stores the full size including the border in the level record (+0,+2) and the border width in the byte at +6
     * (glGetTexLevelParameter reads it from there, GLEngine 0x487fc..0x48808); the image data includes the border texels.  Per axis: GL_CLAMP keeps the border texels (they are
     * what an out-of-range or edge-filtered fetch sees) and is padded/clamped like a non-power-of-two image with the coordinates remapped onto the interior; every other
     * wrap mode samples the interior only, so the image is cropped to it. */
    bord = s[0x9c + 6]; bclamp_s = bclamp_t = 0; bw0 = lvl[0].w; bh0 = lvl[0].h;
    if (bord) { int k; for (k = 0; k < nlevels; k++) if (ypitch[k]) { unsigned char *d = tex_tighten(lvl[k].src, lvl[k].w, lvl[k].h, ypitch[k], 2u); if (d) { lvl[k].src = (uint32_t)(uintptr_t)d; free(dec_bufs[k]); dec_bufs[k] = d; ypitch[k] = 0; } } }   /* borders use the tight-row paths */
    if (bord && bord < 8u) {
        uint32_t wrapb = *(const uint32_t *)(s + 0x10);
        bclamp_s = (wrapb >> 16) == 0x2900u; bclamp_t = (wrapb & 0xffffu) == 0x2900u;
        for (L = 0; L < nlevels; L++) {
            uint32_t bpp = tex_src_bytes(1, 1, (uint16_t)lvl[L].fmt, (uint16_t)lvl[L].type), w = lvl[L].w, h = lvl[L].h, x0 = bclamp_s ? 0u : bord, y0 = bclamp_t ? 0u : bord, y;
            uint32_t nw = bclamp_s ? w : (w > 2u * bord ? w - 2u * bord : 1u), nh = bclamp_t ? h : (h > 2u * bord ? h - 2u * bord : 1u);
            const unsigned char *src = (const unsigned char *)(uintptr_t)lvl[L].src; unsigned char *d;
            if (nw == w && nh == h) continue;
            d = (unsigned char *)malloc((size_t)nw * nh * bpp);
            if (!d) break;
            for (y = 0; y < nh; y++) memcpy(d + (size_t)y * nw * bpp, src + ((size_t)(y + y0) * w + x0) * bpp, (size_t)nw * bpp);
            free(dec_bufs[L]); dec_bufs[L] = d; lvl[L].src = (uint32_t)(uintptr_t)d; lvl[L].w = nw; lvl[L].h = nh;
        }
    }
    /* Wrap modes the chip lacks (it repeats or clamps only): the stored image is rebuilt so plain REPEAT/CLAMP gives the GL result, and the coordinates are mapped by
     * a per-axis scale and bias at draw time (mach64_tex_mscale/mbias).
     *   GL_MIRRORED_REPEAT: [image | mirror], REPEAT, s' = s / 2
     *   GL_MIRROR_CLAMP_EXT: [mirror | image], CLAMP, s' = s / 2 + 1/2
     *   GL_CLAMP_TO_BORDER_ARB: the image inside a ring of border colour (padded to a power of two), CLAMP, s' = (s * w + 1) / W   (single level only)
     *   non-power-of-two sizes (ARB_texture_non_power_of_two): the chip needs power-of-two images.  CLAMP axes: the image padded to the next power of two with its edge texels, CLAMP,
     *   s' = s * w / W; REPEAT (and any mirror/border mode) axes: the image stretched to the next power of two (nearest), plain REPEAT.
     * Skipped (plain repeat / edge clamp) when the stored size would exceed 1024. */
    wmode_s = wmode_t = 0;
    {   uint32_t wrap = *(const uint32_t *)(s + 0x10), ws = wrap >> 16, wt = wrap & 0xffffu;
        wmode_s = ws == 0x8370u ? 1 : ws == 0x8742u ? 3 : ws == 0x812du ? 2 : 0; wmode_t = wt == 0x8370u ? 1 : wt == 0x8742u ? 3 : wt == 0x812du ? 2 : 0;
        rect = (((*(const uint32_t *)s) >> 16) & 0xfu) == 2u;                 /* GL_TEXTURE_RECTANGLE_EXT (state word 0 bits 16..19: 3 = 2D, 2 = rectangle): texel-unit coordinates, never repeats */
        if (rect) wmode_s = wmode_t = 0;
        if (lvl[0].w & (lvl[0].w - 1u)) wmode_s = (!rect && (wmode_s || ws == 0x2901u)) ? 5 : 4;
        if (lvl[0].h & (lvl[0].h - 1u)) wmode_t = (!rect && (wmode_t || wt == 0x2901u)) ? 5 : 4;
        if (bclamp_s) wmode_s = 4; if (bclamp_t) wmode_t = 4;          /* bordered CLAMP axes: pad with the edge (= border) texels */
        if (nlevels > 1 && (wmode_s == 2 || wmode_t == 2)) { if (wmode_s == 2) wmode_s = 0; if (wmode_t == 2) wmode_t = 0; }
        if ((wmode_s || wmode_t)) {
            uint32_t W0 = lvl[0].w, H0 = lvl[0].h, nw0 = W0, nh0 = H0;
            if (wmode_s == 1 || wmode_s == 3) nw0 = W0 * 2u; else if (wmode_s == 2) { nw0 = 4u; while (nw0 < W0 + 2u) nw0 <<= 1; } else if (wmode_s >= 4) nw0 = potge(W0);
            if (wmode_t == 1 || wmode_t == 3) nh0 = H0 * 2u; else if (wmode_t == 2) { nh0 = 4u; while (nh0 < H0 + 2u) nh0 <<= 1; } else if (wmode_t >= 4) nh0 = potge(H0);
            if (nw0 > 1024u || nh0 > 1024u) wmode_s = wmode_t = 0;
        }
        if (wmode_s || wmode_t) {
            float bcf[4]; unsigned char bpix[8]; uint32_t k;
            for (k = 0; k < 4; k++) { uint32_t b = *(const uint32_t *)(s + 0x1c + k * 4); memcpy(&bcf[k], &b, 4); }
            for (L = 0; L < nlevels; L++) {
                uint32_t bpp = tex_src_bytes(1, 1, (uint16_t)lvl[L].fmt, (uint16_t)lvl[L].type), w = lvl[L].w, h = lvl[L].h, nw = w, nh = h, x, y;
                const unsigned char *src = (const unsigned char *)(uintptr_t)lvl[L].src; unsigned char *dst; uint32_t sp = ypitch[L] ? ypitch[L] : w, video = ypitch[L] != 0; int strided;    /* sp: source row pitch in texels */
                if (ypitch[L] && !((wmode_s == 0 || wmode_s == 4) && (wmode_t == 0 || wmode_t == 4))) {                     /* a mirror / border / resample mode: those loops index tight rows */
                    unsigned char *d = tex_tighten(lvl[L].src, w, h, ypitch[L], 2u);
                    if (d) { lvl[L].src = (uint32_t)(uintptr_t)d; free(dec_bufs[L]); dec_bufs[L] = d; ypitch[L] = 0; src = d; sp = w; }
                }
                if (wmode_s == 1 || wmode_s == 3) nw = w * 2u; else if (wmode_s == 2) { nw = 4u; while (nw < w + 2u) nw <<= 1; } else if (wmode_s >= 4) nw = potge(w);
                if (wmode_t == 1 || wmode_t == 3) nh = h * 2u; else if (wmode_t == 2) { nh = 4u; while (nh < h + 2u) nh <<= 1; } else if (wmode_t >= 4) nh = potge(h);
                tex_border_pixel((uint16_t)lvl[L].fmt, (uint16_t)lvl[L].type, bcf, bpix);
                strided = video && bpp == 2u && (wmode_s == 0 || wmode_s == 4) && (wmode_t == 0 || wmode_t == 4) && (w & 1u) == 0u && w * 2u <= 4096u && h <= 1024u && nw * 2u >= w * 2u + 4u && nh > h && L == 0 && nlevels == 1;
                if (strided) { st_src[L] = lvl[L].src; st_w[L] = w; st_h[L] = h; st_pitch[L] = sp; dst = 0; }
                else {
                    dst = (unsigned char *)malloc((size_t)nw * nh * bpp);
                    if (!dst) { wmode_s = wmode_t = 0; break; }
                }
                for (y = 0; y < (strided ? 0u : nh); y++) {
                    int64_t sy = y; int by = 0;
                    if ((wmode_s == 0 || wmode_s == 4) && (wmode_t == 0 || wmode_t == 4) && nw >= w && nh >= h) {      /* edge-clamp pad (every non-power-of-two image / rectangle texture): whole rows, not texel by texel -- 1024x512 per video frame took 30 ms the old way */
                        unsigned char *drow = dst + (size_t)y * nw * bpp;
                        if (video) {            /* client-storage YCbCr video frame: only what a bilinear fetch inside the picture can reach is padded and uploaded (rows 0..h, two edge texels) */
                            if (y > h) continue;
                            if (y == h) memcpy(drow, dst + (size_t)(h - 1u) * nw * bpp, (size_t)(nw < w + 2u ? nw : w + 2u) * bpp);
                            else {
                                const unsigned char *srow = src + (size_t)y * sp * bpp; uint32_t t;
                                memcpy(drow, srow, (size_t)w * bpp);
                                for (t = 0; t < 2u && w + t < nw; t++) memcpy(drow + (size_t)(w + t) * bpp, srow + (size_t)(w - 1u) * bpp, bpp);
                            }
                            continue;
                        }
                        if (y >= h) memcpy(drow, dst + (size_t)(h - 1u) * nw * bpp, (size_t)nw * bpp);
                        else {
                            const unsigned char *srow = src + (size_t)y * sp * bpp;
                            memcpy(drow, srow, (size_t)w * bpp);
                            if (bpp == 2u) { uint16_t e; uint16_t *dp = (uint16_t *)(void *)(drow + (size_t)w * 2u); memcpy(&e, srow + (size_t)(w - 1u) * 2u, 2); for (x = w; x < nw; x++) *dp++ = e; }
                            else if (bpp == 4u) { uint32_t e; uint32_t *dp = (uint32_t *)(void *)(drow + (size_t)w * 4u); memcpy(&e, srow + (size_t)(w - 1u) * 4u, 4); for (x = w; x < nw; x++) *dp++ = e; }
                            else for (x = w; x < nw; x++) memcpy(drow + (size_t)x * bpp, srow + (size_t)(w - 1u) * bpp, bpp);
                        }
                        continue;
                    }
                    if (wmode_t == 1) sy = y >= h ? (int64_t)(2u * h - 1u - y) : (int64_t)y;
                    else if (wmode_t == 3) sy = y < h ? (int64_t)(h - 1u - y) : (int64_t)(y - h);
                    else if (wmode_t == 2) { sy = (int64_t)y - 1; by = (sy < 0 || sy >= (int64_t)h); }
                    else if (wmode_t == 4) sy = y < h ? (int64_t)y : (int64_t)(h - 1u);
                    else if (wmode_t == 5) sy = (int64_t)(((uint64_t)y * h) / nh);
                    for (x = 0; x < nw; x++) {
                        int64_t sx = x; int bx = 0;
                        if (wmode_s == 1) sx = x >= w ? (int64_t)(2u * w - 1u - x) : (int64_t)x;
                        else if (wmode_s == 3) sx = x < w ? (int64_t)(w - 1u - x) : (int64_t)(x - w);
                        else if (wmode_s == 2) { sx = (int64_t)x - 1; bx = (sx < 0 || sx >= (int64_t)w); }
                        else if (wmode_s == 4) sx = x < w ? (int64_t)x : (int64_t)(w - 1u);
                        else if (wmode_s == 5) sx = (int64_t)(((uint64_t)x * w) / nw);
                        if (bx || by) memcpy(dst + ((size_t)y * nw + x) * bpp, bpix, bpp);
                        else memcpy(dst + ((size_t)y * nw + x) * bpp, src + ((size_t)sy * w + (size_t)sx) * bpp, bpp);
                    }
                }
                if (L == 0) {
                wscale_s = wmode_s == 1 || wmode_s == 3 ? 0.5f : (wmode_s == 2 || wmode_s == 4) ? (float)w / (float)nw : 1.0f; wbias_s = wmode_s == 3 ? 0.5f : wmode_s == 2 ? 1.0f / (float)nw : 0.0f;
                wscale_t = wmode_t == 1 || wmode_t == 3 ? 0.5f : (wmode_t == 2 || wmode_t == 4) ? (float)h / (float)nh : 1.0f; wbias_t = wmode_t == 3 ? 0.5f : wmode_t == 2 ? 1.0f / (float)nh : 0.0f;
                }
                lvl[L].w = nw; lvl[L].h = nh; ypitch[L] = 0;
                if (!strided) { lvl[L].src = (uint32_t)(uintptr_t)dst; mir_bufs[L] = dst; }      /* dst is tight; a strided level keeps pointing at the application's rows (st_src) */
                if ((wmode_s == 0 || wmode_s == 4) && (wmode_t == 0 || wmode_t == 4) && nh > h && video) uprows[L] = h + 1u;        /* the fast pad filled rows 0..h only */
                if (L == 0 && wmode_s == 0 && wmode_t == 0) break;
            }
        }
    }
    if (bord && bord < 8u) {          /* bordered CLAMP: s' = (b + s * interior) / padded width */
        if (bclamp_s && wmode_s == 4) { wscale_s = (float)(bw0 - 2u * bord) / (float)lvl[0].w; wbias_s = (float)bord / (float)lvl[0].w; }
        if (bclamp_t && wmode_t == 4) { wscale_t = (float)(bh0 - 2u * bord) / (float)lvl[0].h; wbias_t = (float)bord / (float)lvl[0].h; }
    }
    if (rect) { wscale_s = 1.0f / (float)lvl[0].w; wscale_t = 1.0f / (float)lvl[0].h; wbias_s = wbias_t = 0.0f; }    /* texel units -> normalised over the stored (padded) size */
    /* Texel format.  Packed 16-bit sources (5_6_5, 4_4_4_4, 5_5_5_1) are stored natively as RGB565 / ARGB4444 / ARGB1555 (half the VRAM, exact); everything
     * else is ARGB8888 -- and if an ARGB8888 texture does not fit the heap it is retried as 16-bit (RGB565 without alpha, ARGB4444 with), the way a compact texture format
     * would be chosen.  Only the Path B (kext memcpy) upload can pack 16-bit texels. */
    {   uint32_t t0 = lvl[0].type, f0 = lvl[0].fmt;
        int alpha0 = (f0 == 0x1908u || f0 == 0x1906u || f0 == 0x190Au || f0 == 0x8049u || f0 == 0x80E1u);      /* 0x80E1 = GL_BGRA: DVD Player's subpicture (menu/subtitle overlay) -- stored as RGB565 its transparent pixels were opaque black and covered the video (menu showed 2 rows of picture, rest black) */
        if (f0 == 0x1908u && t0 == 0x1401u) {        /* an RGBA image whose alpha is 255 everywhere (Chess board) carries no alpha: store it as RGB565 so the blend source alpha is the vertex alpha */
            const unsigned char *px = (const unsigned char *)(uintptr_t)lvl[0].src; uint32_t n = lvl[0].w * lvl[0].h, i;
            for (i = 0; i < n && px[i * 4 + 3] == 0xffu; i++) {}
            if (i == n) alpha0 = 0;
        }
        /* The client's pixel format says nothing about whether the TEXTURE has alpha: GLEngine keeps the base format (GL_RGB 0x1907 / GL_RGBA 0x1908 ...) in the low half of
         * state word 0 (found by diffing uploads that differ only in internalformat, tools/ragegl/tex_ifmt.c; the exact internal format is the high half of state+0x54).
         * The QE compositor uploads its RGB desktop layer as BGRA/1_5_5_5_REV with the unused top bit CLEAR: read as alpha the whole layer was transparent (black desktop). */
        if ((f0 == 0x80E1u || f0 == 0x1908u) && *(const uint16_t *)(s + 2) == 0x1907u) alpha0 = 0;
        int attempt;
        hwfmt = 6u; bpt = 4u; slot = 0;
        { mach64_tex_slot *pre; TEX_LOCK(); pre = slot_find(tex_key(texobj)); pre_used = (pre && pre->rsize && pre->owner == g_cur && slot_pending(pre)); TEX_UNLOCK(); }
        if (lvl[0].w >= 1) {
            if (ci_native) { hwfmt = 2u; bpt = 1u; }                  /* colour index: 1 byte per texel, palette through the seed texture */
            else if (t0 == 0x8363u) { hwfmt = 4u; bpt = 2u; }
            else if (t0 == 0x8033u) { hwfmt = 15u; bpt = 2u; }
            else if (t0 == 0x8034u) { hwfmt = 3u; bpt = 2u; }
            else if (f0 == 0x85B9u && (t0 == 0x85BAu || t0 == 0x85BBu)) { hwfmt = (t0 == 0x85BAu) ? 11u : 12u; bpt = 2u; }   /* GL_APPLE_ycbcr_422: 8_8_APPLE = memory [Y0 Cb Y1 Cr] = hardware datatype 11; _REV [Cb Y0 Cr Y1] = datatype 12 (which takes Y from the 2nd byte).  Established from DVD Player's AltiVec driver: its decoder writes Y Cb Y Cr and uploads it as 8_8_APPLE (this was swapped before: the colours came out wrong, red->green); tools/ragegl/ycbcr_test. */
            else if (f0 == 0x1909u && t0 == 0x1401u && lvl[0].w >= 4) { hwfmt = 9u; bpt = 1u; }   /* GL_LUMINANCE -> datatype 9, full-range 8-bit grey (exact: 255/128/64/0 read back unchanged; datatype 8 is video-range Y and gave 0xf6/0x7e/0x36/0x00), 1 byte/texel */
            else if (f0 == 0x1907u && t0 == 0x8032u && lvl[0].w >= 4) { hwfmt = 7u; bpt = 1u; }   /* GL_RGB, GL_UNSIGNED_BYTE_3_3_2 -> datatype 7 RGB332 (1 byte/texel), the same bit layout */
            else if (alpha0 && f0 == 0x1908u && t0 == 0x8035u && lvl[0].w * lvl[0].h <= 4096u) { /* small 8-bit RGBA texture (<= 64x64, e.g. a soft shadow / glow / HUD gradient): keep ARGB8888 (the retry below drops to 16-bit if the heap is full): as ARGB4444 an alpha ramp had only 16 levels and showed as visible bands (Boss Rally car shadow) */ }
            else { hwfmt = alpha0 ? 15u : 4u; bpt = 2u; }   /* default: 16-bit (565 / 4444) -- the 1.5 MB heap otherwise thrashes (Sonic R: 6800 evictions/20 s as ARGB8888) */
        }
        for (attempt = 0; attempt < 2; attempt++) {
            total = 0;
            for (L = 0; L < nlevels; L++) { lvl[L].bytes = tex_align(lvl[L].w * lvl[L].h * bpt); total += lvl[L].bytes; }
            if (ci_native) total = ((total + 4095u) & ~4095u) + CI_SEED_BYTES;   /* the seed texture, 4 KB aligned inside the block (the palette layout in the texture cache depends on its address): the kernel hands out 4 KB-aligned blocks, so the levels rounded up to 4 KB plus one seed is enough (it was levels + 8 KB: 12% of a 64 KB atlas page) */
            g_evict_used = 0;
            { if (mach64_force_cpu_tex < 0) mach64_force_cpu_tex = getenv("RAGE_FORCE_CPU_TEX") != 0; slot = mach64_force_cpu_tex ? 0 : slot_alloc(tex_key(texobj), lvl[0].w, lvl[0].h, total); }   /* RAGE_FORCE_CPU_TEX=1: test knob, every texture takes the no-VRAM path */
            if (slot || bpt == 2u || lvl[0].w < 2 || ci_native) break;
            hwfmt = alpha0 ? 15u : 4u; bpt = 2u;                 /* heap full as ARGB8888: retry compact */
        }
    }
    /* Order: pending triangles must run before a texture region they read is rewritten.  Draining the batch on EVERY upload made one drain (= one type-1
     * present/copy opportunity) per texture change -- Sonic R's 6 background tiles landed as 6 partial frames.  Flush only if this upload re-uses a region the
     * pending batch bound (re-upload of a bound slot, or an eviction victim bound in this batch); a fresh region cannot be read by queued triangles. */
    if (pre_used || g_evict_used) mach64_flush_batch(ctx);
    p->dirty |= MACH64_DIRTY_STATE;   /* the upload's 2D blit clobbers engine state; the next triangle re-emits it */
    if (!slot && ci_native) {                                       /* no VRAM for the indices: keep the texture host-side, expanded through the palette */
        if (!ci_expand_levels(lvl, nlevels, dec_bufs, ci_pl, ci_be)) { int k; for (k = 0; k < 12; k++) { free(mir_bufs[k]); free(dec_bufs[k]); } return 0; }
        ci_native = 0; hwfmt = 6u; bpt = 4u;
    }
    if (!slot && hwfmt != 11u && hwfmt != 12u) {                    /* no VRAM even after reclaim and eviction: keep the texture host-side, CPU-sampled (design 3.4); never silently untextured */
        int k, video = 0; for (k = 0; k < nlevels; k++) if (ypitch[k] || st_src[k]) video = 1;
        if (!video) { slot = slot_cpu_only(tex_key(texobj)); if (slot) { cpu_only = 1; g_ncpu_slots++; } }
    }
    if (!slot) { int k; for (k = 0; k < 12; k++) { free(mir_bufs[k]); free(dec_bufs[k]); } return 0; }
    cpu_free(slot);
    slot->cpu_only = (uint32_t)cpu_only;
    /* A refusal is usually momentary (the blocks belong to other clients and age out), and the CPU path is far too slow to wait many binds for: retry at the next bind, then back off. */
    slot->cpu_wait = !cpu_only ? 0u : !slot->cpu_wait ? 1u : slot->cpu_wait >= CPU_RETRY_BINDS / 2u ? CPU_RETRY_BINDS : slot->cpu_wait * 2u;
    slot->cpu_retry = slot->cpu_wait;
    if (cpu_only) { slot->off = 0; slot->rsize = 0; slot->owner = 0; slot->w = lvl[0].w; slot->h = lvl[0].h; }
    slot->hwfmt = hwfmt; slot->bpt = bpt; slot->texobj = texobj; slot->tick = ++g_tick;
    slot->seed_off = 0; slot->seed_cur = 0; slot->seed_pgen = 0; slot->ph1 = ci_try ? ci_ph1 : ci_exp_h1; slot->ph2 = ci_try ? ci_ph2 : ci_exp_h2; slot->ckey = ci_try ? ci_ck : -1; slot->ci_exp = ci_exp && !ci_native;
    {   uint16_t f0 = (uint16_t)lvl[0].fmt;      /* alpha-bearing: RGBA / ALPHA / LUM_ALPHA / INTENSITY (RGB565 has none, whatever the source) */
        slot->alpha_only = (f0 == 0x1906u);        /* GL_ALPHA: no colour of its own (see the two-unit swap in bind_texture_full) */
        slot->has_alpha = (f0 == 0x1908u || f0 == 0x1906u || f0 == 0x190Au || f0 == 0x8049u || f0 == 0x80E1u) && hwfmt != 4u;
    }
    slot->nlevels   = nlevels;
    slot->soft_alpha = 0; slot->var_fail = 0;
    if (hwfmt == 6u && bpt == 4u && nlevels == 1 && lvl[0].fmt == 0x1908u && lvl[0].type == 0x8035u && slot->has_alpha && lvl[0].w * lvl[0].h <= 4096u) {     /* the chip does not bilinear-filter texel alpha (docs/re-notes/win98-mipmap.md): note textures whose alpha is a gradient */
        const unsigned char *sp = (const unsigned char *)(uintptr_t)lvl[0].src; uint32_t n = lvl[0].w * lvl[0].h, i, mid = 0;
        for (i = 0; i < n; i++) { uint32_t a = tex_texel_argb(sp, i, (uint16_t)lvl[0].fmt, (uint16_t)lvl[0].type) >> 24; if (a > 0u && a < 255u) mid++; }
        slot->soft_alpha = mid >= 8u;
    }
    /* GL_TEXTURE_WRAP_S/T live in the state-obj at +0x10 as (WRAP_S<<16)|WRAP_T,
     * raw GL enums (recovered via tools/mach64_wrapstate).  Any non-REPEAT (0x2901)
     * mode -- GL_CLAMP/CLAMP_TO_EDGE/CLAMP_TO_BORDER -- maps to hardware clamp. */
    {   uint32_t wrap = *(const uint32_t *)(s + 0x10);
        uint16_t minf = *(const uint16_t *)(s + 0x16);   /* GL_TEXTURE_MIN_FILTER (u16) */
        uint16_t magf = *(const uint16_t *)(s + 0x18);   /* GL_TEXTURE_MAG_FILTER (u16) */
        slot->clamp_s = ((wrap >> 16) != 0x2901u);
        slot->clamp_t = ((wrap & 0xffffu) != 0x2901u);
        slot->noinset = (bord && bord < 8u && ((bclamp_s && wmode_s == 4) || (bclamp_t && wmode_t == 4)));
        slot->wscale[0] = wscale_s; slot->wscale[1] = wscale_t; slot->wbias[0] = wbias_s; slot->wbias[1] = wbias_t;
        if (rect) { slot->clamp_s = slot->clamp_t = 1; }
        if (wmode_s == 1 || wmode_s == 5) slot->clamp_s = 0; else if (wmode_s == 2 || wmode_s == 3 || wmode_s == 4) slot->clamp_s = 1;
        if (wmode_t == 1 || wmode_t == 5) slot->clamp_t = 0; else if (wmode_t == 2 || wmode_t == 3 || wmode_t == 4) slot->clamp_t = 1;
        /* GL filter enums (state-object offsets: 0x2600 NEAREST,
         * 0x2601 LINEAR, 0x2700..0x2703 the mipmap variants (odd low bit = LINEAR within a level).
         * mag GL_LINEAR -> hardware bilinear (SCALE_3D_CNTL BILINEAR_TEX_EN bit25, HW-verified).
         * NOTE: the Rage LT Pro cannot bilinear-filter ALPHA-BLENDED textures (a HW limitation --
         * grates/fences/smoke stay pixelated); setting the bit is harmless there (HW falls back). */
        slot->bilinear_mag = (magf == 0x2601u);
        slot->bilinear_min = ((minf & 1u) != 0u);   /* 0x2601/0x2701/0x2703 -> linear min */
        slot->min_filter   = minf;
        slot->mipmapped    = (nlevels > 1 && minf >= 0x2700u && minf <= 0x2703u);
    }

    {   int k; for (k = 0; k < nlevels; k++) if (ypitch[k]) { unsigned char *d = tex_tighten(lvl[k].src, lvl[k].w, lvl[k].h, ypitch[k], 2u); if (d) { lvl[k].src = (uint32_t)(uintptr_t)d; free(dec_bufs[k]); dec_bufs[k] = d; ypitch[k] = 0; } } }   /* an unpadded padded-row level: upload from tight rows */
    /* Upload each level; index its offset by its maxLog2 (= its TEX_n_OFF reg). */
    cur = slot->off;
    for (L = 0; L < nlevels; L++) {
        uint32_t mx = lvl[L].w > lvl[L].h ? lvl[L].w : lvl[L].h;
        uint32_t r  = ilog2u(mx);
        if (cpu_only) {             /* no VRAM: keep the level as ARGB8888 straight from GLEngine's image (full precision, not the stored 4444) */
            uint32_t n = lvl[L].w * lvl[L].h, i, *d = (uint32_t *)malloc((size_t)n * 4u);
            if (d) for (i = 0; i < n; i++) d[i] = tex_texel_argb((const unsigned char *)(uintptr_t)lvl[L].src, i, (uint16_t)lvl[L].fmt, (uint16_t)lvl[L].type);
            else g_ncpu_fail++;
            if (L == 0) slot->cpu = d; else if (L < 12) slot->cpul[L] = d; else free(d);
            slot->lvl_off[L] = 0; slot->lvl_w[L] = lvl[L].w; slot->lvl_h[L] = lvl[L].h;
            continue;
        }
        if (st_src[L]) {            /* video frame: rows straight from the application's buffer; the kernel pads the last macropixel of each row and one more row (all a bilinear fetch inside the picture can reach) */
            int bad = tex_conn() ? rgb_upload_rows(g_cur, cur, (const void *)(uintptr_t)st_src[L], st_w[L] * 2u, st_h[L], st_pitch[L] * 2u, lvl[L].w * 2u, (4u << 8) | (1u << 16)) : 1;
            if (bad) {                /* the kernel refused (older kext?): build the padded image here and upload it the ordinary way */
                uint32_t pw = lvl[L].w, y; unsigned char *pb = (unsigned char *)calloc((size_t)pw * (st_h[L] + 1u), 2);
                if (pb) {
                    for (y = 0; y <= st_h[L]; y++) { const unsigned char *sr = (const unsigned char *)(uintptr_t)st_src[L] + (size_t)(y < st_h[L] ? y : st_h[L] - 1u) * st_pitch[L] * 2u; unsigned char *dr = pb + (size_t)y * pw * 2u; memcpy(dr, sr, (size_t)st_w[L] * 2u); memcpy(dr + st_w[L] * 2u, sr + st_w[L] * 2u - 4u, 4); }
                    tex_upload_image(cur, pw, st_h[L] + 1u, pb, (uint16_t)lvl[L].fmt, (uint16_t)lvl[L].type, bpt, hwfmt); free(pb);
                }
            }
        } else
        tex_upload_image(cur, lvl[L].w, uprows[L] ? uprows[L] : lvl[L].h,
                         (const unsigned char *)(uintptr_t)lvl[L].src,
                         (uint16_t)lvl[L].fmt, (uint16_t)lvl[L].type, bpt, hwfmt);
        if (r < 12) slot->mip_off[r] = cur;
        slot->lvl_off[L] = cur; slot->lvl_w[L] = lvl[L].w; slot->lvl_h[L] = lvl[L].h;
        cur += lvl[L].bytes;
    }

    if (ci_native && !cpu_only) {                    /* the palette seed texture follows the last level in the same block */
        slot->seed_off = (cur + CI_SEED_BYTES - 1u) & ~(CI_SEED_BYTES - 1u); ci_build_pal(ci_pl, ci_be, slot->pal);
        if (!ci_seed_write(slot)) slot->seed_off = 0;
        slot->seed_cur = slot->seed_off; slot->seed_pgen = 0;
    }
    p->dirty |= MACH64_DIRTY_STATE;      /* new texels -> re-emit tex state       */
    slot->h1 = tex_new_h1; slot->h2 = tex_new_h2; slot->hlen = tex_new_hl;
    { int k; for (k = 0; k < 12; k++) { if (mir_bufs[k]) rage_freelog("mir", mir_bufs[k]); if (dec_bufs[k]) rage_freelog("dec", dec_bufs[k]); free(mir_bufs[k]); free(dec_bufs[k]); } }
    return 1;
}

/* GL_TEXTURE_2D enable lives in the gli as bit 3 of the word at +0x6748 (0x08
 * when enabled, 0 when disabled; recovered via tools/mach64_texstate gli-diff). */
#define GLI_TEX2D_ENABLE   0x6748
#define GLI_TEX2D_BIT      0x00000008u
#define GLI_TEXRECT_BIT    0x00000004u    /* GL_TEXTURE_RECTANGLE_EXT enabled (its bound texobj is the word BEFORE the 2D one: targets are 1D, rect, 2D, 3D, cube at 4-byte steps from 0x15744) */
#define GLI_TEXCUBE_BIT    0x00000001u     /* GL_TEXTURE_CUBE_MAP enabled; its bound texobj is the word at 0x1573c, 12 bytes before the 2D one */
#define GLI_TEX3D_BIT      0x00000002u     /* GL_TEXTURE_3D enabled; its bound texobj is the word at 0x15740 (cube 0x1573c, 3D, rect, 2D, 1D at 4-byte steps); CPU-sampled, never on the chip */
#define GLI_TEX1D_BIT      0x00000010u     /* GL_TEXTURE_1D enabled; its bound texobj is the word AFTER the 2D one (found with RAGE_ENDUMP) */
#define GLI_TEXANY_BITS    (GLI_TEX2D_BIT | GLI_TEXRECT_BIT | GLI_TEXCUBE_BIT | GLI_TEX1D_BIT)
#define GLI_UNIT_STRIDE    0x7cu       /* per texture unit: enable word, env-mode word */
#define GLI_BOUND_STRIDE   0x14u       /* per texture unit: bound texobj pointer       */
static uint32_t unit_bound(gld_context *ctx, uint32_t u, uint32_t en)      /* the bound texobj of the highest-priority enabled target (cube > 2D > rectangle) */
{
    uint32_t base = GLI_BOUND_TEXOBJ + u * GLI_BOUND_STRIDE;
    if (en & GLI_TEXCUBE_BIT) return mach64_gli_u32(ctx, base - 12u);
    if (en & GLI_TEX3D_BIT) return mach64_gli_u32(ctx, base - 8u);
    if (en & GLI_TEX2D_BIT) return mach64_gli_u32(ctx, base);
    if (en & GLI_TEXRECT_BIT) return mach64_gli_u32(ctx, base - 4u);
    if (en & GLI_TEX1D_BIT) return mach64_gli_u32(ctx, base + 4u);
    return 0;
}

/* GL_TEXTURE_ENV_MODE lives in the very next gli word, at +0x674c, stored as the
 * raw GL enum in the HIGH 16 bits (recovered via a 3-way gli diff
 * MODULATE/REPLACE/DECAL, tools/mach64_texenv): MODULATE=0x2100, REPLACE=0x1e01,
 * DECAL=0x2101, so the field = enum << 16. */
#define GLI_TEX_ENV_MODE   0x674c
#define GL_ENV_MODULATE    0x2100u
#define GL_ENV_REPLACE     0x1e01u
#define GL_ENV_DECAL       0x2101u

/* GL_BLEND enable + glBlendFunc, recovered via a 3-way gli diff (off / srcalpha /
 * additive, tools/mach64_blendstate).  Enable is bit 0x01000000 of gli+0x6304;
 * the blend func is packed (srcRGB<<16)|dstRGB as raw GL factor enums at
 * gli+0x62e8 (mirrored at +0x62ec = the alpha func). */
#define GLI_BLEND_ENABLE   0x6304
#define GLI_BLEND_EN_BIT   0x01000000u
#define GLI_BLEND_FUNC     0x62e8
/* one halfword of the (big-endian) gli at byte offset off */
static uint32_t gli_half(gld_context *ctx, uint32_t off) { uint32_t w = mach64_gli_u32(ctx, off & ~3u); return (off & 2u) ? (w & 0xffffu) : (w >> 16); }

/* Map a GL blend factor to the mach64 ALPHA_BLEND_SRC field (SCALE_3D_CNTL
 * [18:16]) / ALPHA_BLEND_DST field ([21:19]) (values from mesa_mach64_reg.h).
 * Unsupported factors fall back to opaque (SRC ONE / DST ZERO). */
static uint32_t mach64_blend_src(uint32_t glf)
{
    switch (glf) {
    case 0x0000: return 0u << 16;   /* GL_ZERO                 */
    case 0x0001: return 1u << 16;   /* GL_ONE                  */
    case 0x0306: return 2u << 16;   /* GL_DST_COLOR            */
    case 0x0307: return 3u << 16;   /* GL_ONE_MINUS_DST_COLOR  */
    case 0x0302: return 4u << 16;   /* GL_SRC_ALPHA            */
    case 0x0303: return 5u << 16;   /* GL_ONE_MINUS_SRC_ALPHA  */
    case 0x0304: return 6u << 16;   /* GL_DST_ALPHA            */
    case 0x0305: return 7u << 16;   /* GL_ONE_MINUS_DST_ALPHA  */
    case 0x0308: return (4u << 16) | 0x00002000u;  /* GL_SRC_ALPHA_SATURATE: SRC_ALPHA + ALPHA_BLEND_SAT
                                     * (bit13, from xf86-video-mach64 atiregs.h -- cross-verified vs the
                                     * other SCALE_3D_CNTL bits this driver already uses).  min(As,1-Ad)
                                     * for RGB, 1 for alpha -- the HW SAT bit does exactly this.  SRC-only
                                     * factor per the GL spec, so it is NOT added to mach64_blend_dst. */
    default:     return 1u << 16;
    }
}
static uint32_t mach64_blend_dst(uint32_t glf)
{
    switch (glf) {
    case 0x0000: return 0u << 19;   /* GL_ZERO                 */
    case 0x0001: return 1u << 19;   /* GL_ONE                  */
    case 0x0300: return 2u << 19;   /* GL_SRC_COLOR            */
    case 0x0301: return 3u << 19;   /* GL_ONE_MINUS_SRC_COLOR  */
    case 0x0302: return 4u << 19;   /* GL_SRC_ALPHA            */
    case 0x0303: return 5u << 19;   /* GL_ONE_MINUS_SRC_ALPHA  */
    case 0x0304: return 6u << 19;   /* GL_DST_ALPHA            */
    case 0x0305: return 7u << 19;   /* GL_ONE_MINUS_DST_ALPHA  */
    default:     return 0u << 19;
    }
}

/* GL_FOG (HW-verified 2026-08-25, Picture 40/41).  The mach64 has no fog table/plane
 * the driver solves; the setup engine interpolates a per-vertex FOG FACTOR and blends
 * the fragment against DP_FOG_CLR by it:  pixel = factor*fragment + (1-factor)*fogcolor.
 * TWO findings diverge from the reference DRI mach64UpdateFogAttrib (which is INERT on
 * the LT Pro -- proven: its recipe emitted perfect state but drew no fog):
 *   1. The factor source is the SPECULAR alpha (VERTEX_SPEC_ARGB[31:24]), NOT the
 *      primary vertex alpha the reference assumes.  mach64_read_vertex packs +0x4c
 *      into spec alpha when mach64_fog_on.
 *   2. FOG mode is ALPHA_FOG_EN = bit12 ONLY (0x1000).  The reference's bit11|bit12
 *      (0x1800) was HW-proven to give NO fog; bit12-only is the mode that blends.
 * Kept from the reference: SRC=SRC_ALPHA, DST=INV_SRC_ALPHA, clear TEX_MAP_AEN, and
 * DP_FOG_CLR = GL_FOG_COLOR.  Mutually exclusive with GL_BLEND (both own the alpha
 * channel), so blend wins.
 * GL_FOG enable = gli+0x6380 bit 8 (the ONLY word that changed on
 * glEnable(GL_FOG) was 0x6380: 0x855c0000 -> 0x855c0100).  NOT 0x6354 (dither), NOT
 * bit24.  The per-vertex fog factor (+0x4c) reads 0.0 when fog is OFF, so the pipe MUST
 * be gated on this enable -- an always-on pipe would fog everything (factor 0 = full fog). */
#define GLI_FOG_ENABLE   0x6380u          /* GL_FOG enable word                   */
#define GLI_FOG_EN_BIT   0x00000100u      /* bit 8 (recovered)    */
#define GLI_FOG_COLOR    0x6358u          /* GL_FOG_COLOR RGBA floats (verified)  */

/* These two are "current draw" globals: set in mach64_bind_texture at the START of each primitive
 * batch (from the drawing context's gli state) and consumed in that SAME batch's emit_tri/read_vertex.
 * On the serialized GL thread a draw is atomic, so each draw refreshes them before use -- safe under
 * multiple contexts without per-context storage (unlike the pixel-store gc, which a later pixel op
 * reads and so had to be made per-context). */
uint32_t mach64_tex_vofs[2] = { 0x80u, 0u };   /* see gld.h */
int mach64_tex_cube = 0;       /* a cube map is bound on unit 0: CPU-shaded (gld_stencil.c), the vertex carries the third coordinate */
static uint32_t g_cube_state;
static uint32_t g_vol_state;   /* GL_TEXTURE_3D bound on unit 0 (also sets mach64_tex_cube: the third coordinate rides in the vertex, the CPU shades it) */
static void vol_cache_drop(uint32_t state);  /* its state object (level records at +0x9c + face * 0x12c) */
int mach64_tex_noinset;
int mach64_black_rgb;
float mach64_tex_mscale2[2] = { 1.0f, 1.0f }, mach64_tex_mbias2[2] = { 0.0f, 0.0f };
float mach64_tex_mscale[2] = { 1.0f, 1.0f }, mach64_tex_mbias[2] = { 0.0f, 0.0f };      /* per-draw S/T coordinate map of the bound texture (see mach64_upload) */
int mach64_spec_mode = 0;
int mach64_env_add = 0;       /* GL_TEXTURE_ENV_MODE GL_ADD on this draw: primary colour rides the specular add, the diffuse colour becomes white */
int mach64_fog_cpu = 0;                   /* GL_FOG enabled (even with blend on): the CPU compositor applies the fog itself */
int mach64_fog_on = 0;                    /* consumed by mach64_read_vertex       */
int mach64_fog_pre = 0;                   /* fog with blend: folded into the vertex colours by mach64_hw_tri (see gld.h) */
uint32_t mach64_fog_pre_rgb = 0;
int mach64_flat_on = 0;                   /* glShadeModel(GL_FLAT): emit_tri flattens colour */

/* Clamp a 0..1 float colour channel to a 0..255 byte. */
static uint32_t chan_u8(float f){ return rage_f2byte(gld_bits(f)); }

/* Is GL_FOG active for the current draw?  Requires a known enable offset, the
 * enable bit set, and GL_BLEND OFF (blend takes precedence over fog). */
static int mach64_alpha_test_on(gld_context *ctx);
static int mach64_fog_active(gld_context *ctx)
{
    if (!GLI_FOG_ENABLE) return 0;                                   /* dormant   */
    if (mach64_gli_u32(ctx, GLI_BLEND_ENABLE) & GLI_BLEND_EN_BIT) return 0;
    if (mach64_alpha_test_on(ctx)) return 0;                         /* the chip's fog owns the alpha channel the alpha test reads (untextured: the fog factor; textured: TEX_MAP_AEN is cleared) -> pre-fog the vertices */
    return (mach64_gli_u32(ctx, GLI_FOG_ENABLE) & GLI_FOG_EN_BIT) != 0;
}

/* GL_TEXTURE_LOD_BIAS (glTexEnvf(GL_TEXTURE_FILTER_CONTROL_EXT, GL_TEXTURE_LOD_BIAS_EXT, x), texture unit 0): a float at gli+0x6774.
 * Recovered with tools/mach64_lodscan.c (offscreen software context, gli located in-process and diffed).  Hardware: TEX_CNTL[3:0] = n, 0..15,
 * threshold stride 1 + n/16 (Win98 ATI3DCIF 0x138b0 / SDK "LOD biasing"): the chip switches to the next smaller map LATER, i.e. sharper, which is
 * a NEGATIVE GL bias of -log2(stride) in [-0.954, 0].  A positive GL bias (blurrier) has no hardware field: bind falls back to the software
 * selector for it (whole levels, both signs).  The caller clamps/rounds. */
#define GLI_LOD_BIAS 0x6774u
static float mach64_lod_bias(gld_context *ctx)
{
    uint32_t bits = mach64_gli_u32(ctx, GLI_LOD_BIAS); float f;
    __builtin_memcpy(&f, &bits, 4);
    if (!(f == f) || f > 16.0f || f < -16.0f) return 0.0f;           /* NaN / absurd: ignore */
    return f;
}
static uint32_t mach64_lod_bias_nibble(float b)
{
    static const float lg[16] = { 0.0000f, 0.0875f, 0.1699f, 0.2479f, 0.3219f, 0.3923f, 0.4594f, 0.5236f,
                                  0.5850f, 0.6439f, 0.7004f, 0.7549f, 0.8074f, 0.8580f, 0.9069f, 0.9542f };   /* log2(1 + n/16) */
    float x = -b, best = 1e9f, d; uint32_t n, bn = 0;
    if (x <= 0.0f) return 0;
    for (n = 0; n < 16; n++) { d = x - lg[n]; if (d < 0) d = -d; if (d < best) { best = d; bn = n; } }
    return bn;
}

/* Overlay the fog fields onto a SCALE_3D_CNTL value and latch DP_FOG_CLR from the
 * gli fog colour.  Clears ALPHA_BLEND_SRC[18:16], DST[21:19], ALPHA_FOG_EN[12:11]
 * and TEX_MAP_AEN[30], then sets FOG mode (bit12) + SRC_ALPHA/INV_SRC_ALPHA. */
static uint32_t mach64_apply_fog(gld_context *ctx, m64_state *st, uint32_t sc)
{
    uint32_t r = mach64_gli_u32(ctx, GLI_FOG_COLOR + 0);
    uint32_t g = mach64_gli_u32(ctx, GLI_FOG_COLOR + 4);
    uint32_t b = mach64_gli_u32(ctx, GLI_FOG_COLOR + 8);
    float rf, gf, bf;
    __builtin_memcpy(&rf, &r, 4); __builtin_memcpy(&gf, &g, 4); __builtin_memcpy(&bf, &b, 4);
    st->dp_fog_clr = 0xff000000u                                     /* opaque    */
                   | (chan_u8(rf) << 16) | (chan_u8(gf) << 8) | chan_u8(bf);
    return (sc & ~0x403f1800u)                 /* clear SRC,DST,FOG_EN,TEX_MAP_AEN */
         | (4u << 16) | (5u << 19)             /* SRC_ALPHA | DST_INV_SRC_ALPHA    */
         | (1u << 12);                         /* ALPHA_FOG_EN = FOG (bit12 only)  */
}

/* GL_COLOR_LOGIC_OP (glLogicOp).  gli+0x63a4 packs [31:16] = glLogicOp GL enum
 * (0x1500..0x150f) and bit0 = GL_COLOR_LOGIC_OP enable (recovered
 * state-delta: 0x15030000 -> 0x15060001 on enable+XOR, -> 0x15070001 on GL_OR).
 * The op is a datapath ROP applied via DP_MIX (0x6d4): FRGD_MIX [20:16] + BKGD_MIX
 * [4:0], each a 5-bit code, set to the SAME value = the ROP of source (fragment)
 * vs dest (framebuffer).  The 16 GL ops map onto the 16 basic MIX codes exactly.
 * NOTE the reference DRI driver FALLS BACK TO SOFTWARE for all ops != GL_COPY; we
 * attempt it in hardware (verified below). */
#define GLI_LOGICOP  0x63a4u

/* GL logic op (enum low nibble) -> mach64 MIX code, S=source frag, D=dest fb. */
static const unsigned char mach64_logicop_mix[16] = {
    1,  /* 0x0 CLEAR         -> ZERO             (0)      */
    12, /* 0x1 AND           -> D_AND_S          (s & d)  */
    13, /* 0x2 AND_REVERSE   -> NOT_D_AND_S      (s & ~d) */
    7,  /* 0x3 COPY          -> S                (s)      */
    14, /* 0x4 AND_INVERTED  -> D_AND_NOT_S      (~s & d) */
    3,  /* 0x5 NOOP          -> D                (d)      */
    5,  /* 0x6 XOR           -> D_XOR_S          (s ^ d)  */
    11, /* 0x7 OR            -> D_OR_S           (s | d)  */
    15, /* 0x8 NOR           -> NOT_D_AND_NOT_S  (~(s|d)) */
    6,  /* 0x9 EQUIV         -> NOT_D_XOR_S      (~(s^d)) */
    0,  /* 0xa INVERT        -> NOT_D            (~d)     */
    10, /* 0xb OR_REVERSE    -> NOT_D_OR_S       (s | ~d) */
    4,  /* 0xc COPY_INVERTED -> NOT_S            (~s)     */
    9,  /* 0xd OR_INVERTED   -> D_OR_NOT_S       (~s | d) */
    8,  /* 0xe NAND          -> NOT_D_OR_NOT_S   (~(s&d)) */
    2,  /* 0xf SET           -> ONE              (1)      */
};

/* If a non-trivial colour logic op is active (GL_COLOR_LOGIC_OP on AND op != COPY),
 * write its DP_MIX value and return 1; else return 0 (caller uses the source mix). */
static int mach64_logicop(gld_context *ctx, uint32_t *dp_mix_out)
{
    uint32_t w = mach64_gli_u32(ctx, GLI_LOGICOP);
    uint32_t op, code;
    if (!(w & 1u)) return 0;                 /* GL_COLOR_LOGIC_OP disabled          */
    op = (w >> 16) & 0xfu;                    /* glLogicOp enum low nibble           */
    if (op == 3u) return 0;                   /* GL_COPY (0x1503) = the pass-through  */
    code = mach64_logicop_mix[op];
    *dp_mix_out = (code << 16) | code;        /* FRGD_MIX | BKGD_MIX = the ROP        */
    return 1;
}

/* GL_ALPHA_TEST state (recovered via tools/mach64_alphatest):
 *   gli+0x62e0 = glAlphaFunc REF (float 0..1)
 *   gli+0x62e4 = (GL compare enum << 16) | (bit8 = GL_ALPHA_TEST enabled) */
#define GLI_ALPHA_FUNC   0x62e4
#define GLI_ALPHA_REF    0x62e0
#define GLI_ALPHA_EN_BIT 0x00000100u
static int mach64_alpha_test_on(gld_context *ctx) { return (mach64_gli_u32(ctx, GLI_ALPHA_FUNC) & GLI_ALPHA_EN_BIT) != 0; }

/* Build ALPHA_TST_CNTL (0x550).  Disabled default = ALPHA_TEST_ALWAYS |
 * ALPHA_DST_SEL=As (0x470, matches the reference init and our old fixed value).
 * When GL_ALPHA_TEST is on: ALPHA_TST_EN(bit0) | mach64 test func([6:4]) |
 * ALPHA_DST_SEL=As([10:8]=4) | ALPHA_TST_SRC_SEL([12]: 0=texel / 1=source) |
 * REF_ALPHA([23:16]).  GL compare enums (low 3 bits) map to the mach64 test codes
 * (never/less/lequal/equal/gequal/greater/notequal/always) NOT one-to-one. */
static uint32_t mach64_alpha_tst(gld_context *ctx, int use_texel_alpha)
{
    uint32_t af = mach64_gli_u32(ctx, GLI_ALPHA_FUNC);
    if (af & GLI_ALPHA_EN_BIT) {
        static const unsigned char map[8] = { 0,1,3,2,5,6,4,7 };  /* GL func -> mach64 */
        uint32_t func = map[(af >> 16) & 7u];
        float rf; uint32_t rb = mach64_gli_u32(ctx, GLI_ALPHA_REF);
        int c;
        __builtin_memcpy(&rf, &rb, 4);
        c = (int)(rf * 255.0f + 0.5f); if (c < 0) c = 0; else if (c > 255) c = 255;
        return 1u | (func << 4) | (4u << 8)
             | (use_texel_alpha ? 0u : (1u << 12))
             | ((uint32_t)c << 16);
    }
    return (7u << 4) | (4u << 8);   /* ALPHA_TEST_ALWAYS, disabled */
}

/* A colour-index texture with one transparent palette entry: the chip's compare removes that entry's texels, which is what GL does when alpha 0 is invisible -- blending with SRC_ALPHA as the source
 * factor (destination ONE_MINUS_SRC_ALPHA or ONE), or an alpha test that rejects 0.  With no blend and no alpha test GL draws the entry's colour, so the key stays off. */
static int ci_alpha_hides_zero(gld_context *ctx)
{
    uint32_t af = mach64_gli_u32(ctx, GLI_ALPHA_FUNC), bl = mach64_gli_u32(ctx, GLI_BLEND_ENABLE);
    if (bl & GLI_BLEND_EN_BIT) {
        uint32_t bf = mach64_gli_u32(ctx, GLI_BLEND_FUNC), src = bf >> 16, dst = bf & 0xffffu;
        if (src == 0x0302u && (dst == 0x0303u || dst == 0x0001u)) return 1;
    }
    if (af & GLI_ALPHA_EN_BIT) {
        uint32_t fn = (af >> 16) & 7u, rb = mach64_gli_u32(ctx, GLI_ALPHA_REF); float rf; __builtin_memcpy(&rf, &rb, 4);
        if (fn == 4u) return 1;                         /* GL_GREATER: 0 > ref is false for every ref >= 0 */
        if (fn == 5u && rf <= 0.0f) return 1;           /* GL_NOTEQUAL 0 */
        if (fn == 6u && rf > 0.0f) return 1;            /* GL_GEQUAL ref > 0 */
    }
    return 0;
}

/* TEX_CNTL composite bits for the secondary map (DRI reference mach64UpdateTextureUnit, unit 1): COMPOSITE (8), SECONDARY_STW (31), COMP_ALPHA (13) when the map has alpha,
 * filter bits 11 (min) / 12 (mag), per-map clamp 24 (S) / 25 (T); bit 9 (combine = modulate) is already part of the base value. */
static uint32_t mt_cntl(const mach64_tex_slot *b2)
{
    return (1u << 8) | (1u << 31) | (b2->has_alpha ? (1u << 13) : 0u)
         | (b2->bilinear_min ? (1u << 11) : 0u) | (b2->bilinear_mag ? (1u << 12) : 0u)
         | (b2->clamp_s ? (1u << 24) : 0u) | (b2->clamp_t ? (1u << 25) : 0u);
}

/* Called from the draw path.  Uploads any pending image (so the texture is ready
 * in VRAM regardless of enable state), then -- only if the app has GL_TEXTURE_2D
 * enabled -- programs the texture registers into p->hw and enables textured state
 * emission.  Returns 1 if a texture is bound (the primitive should feed S/T). */
#ifdef RAGE_DEBUG_SCAN
void mach64_dbg_scan_pal(gld_context *ctx, const char *tag);
#endif
/* The palette of the native colour-index texture the last full bind used (its address, size and a copy): the bind memo must not skip a bind whose palette changed (glColorTableEXT
 * rewrites the palette in place and is invisible to the gli words the memo compares). */
static const unsigned char *g_ciw_ptr; static uint32_t g_ciw_n; static unsigned char g_ciw_copy[2048];          /* 256 entries of four 16-bit components */
static int g_ciw_many;          /* two different tables were looked at in one bind: only one is remembered, so that bind cannot be memoised */
static int bind_texture_full(gld_context *ctx)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    g_ciw_ptr = 0; g_ciw_many = 0; g_flush_ctx = ctx;
#ifdef RAGE_DEBUG_SCAN
    { static int sc = -1; if (sc < 0) sc = getenv("RAGE_SCANPAL") != 0; if (sc) mach64_dbg_scan_pal(ctx, "bind"); }
#endif
    g_cur = &p->rb;
    m64_state *st = &p->hw;
    mach64_tex_slot *bound, *bound2;
    /* The textures this draw will use must survive any eviction triggered by an upload below. */
    {   int u; for (u = 0; u < 2; u++) {
            uint32_t en = mach64_gli_u32(ctx, GLI_TEX2D_ENABLE + (uint32_t)u * GLI_UNIT_STRIDE), bt = unit_bound(ctx, (uint32_t)u, en);
            g_protect[u] = ((en & GLI_TEXANY_BITS) && bt > 0x10000 && bt <= M64_UADDR_MAX) ? *(const uint32_t *)(uintptr_t)(bt + 0x30) : 0;
        } }
    int punit;
    uint32_t wl, hl, tex_on, env, light_fcn, new_scale_3d, blend, lop_mix = 0; int tex_alpha;
    int changed, lop_on, hw_mip, mt;
    uint32_t lod_n;
    /* Upload any image-dirtied textures (their state objects are populated by
     * draw time); each lands in its own VRAM slot.  Pop the queue under the lock,
     * then upload OUTSIDE it -- mach64_upload -> slot_alloc takes the lock itself,
     * so holding it across the DMA upload would both deadlock and needlessly
     * serialise uploads.  Under Path B the upload routes through the kext selector
     * (mach64_blit_texels), NOT the host-data blit -- so texturing is fully enabled. */
    for (;;) {
        void *pend = 0; int pi;
        if (!*(volatile int *)&g_npending) break;     /* nothing queued (the common case): skip the lock round trip, 2 mutex ops per primitive otherwise */
        TEX_LOCK();
        for (pi = g_npending - 1; pi >= 0; pi--) if (g_pending_ctx[pi] == (void *)ctx) {      /* this context's newest queued texture */
            int q; pend = g_pending[pi]; for (q = pi; q + 1 < g_npending; q++) { g_pending[q] = g_pending[q + 1]; g_pending_ctx[q] = g_pending_ctx[q + 1]; } g_npending--; break;
        }
        TEX_UNLOCK();
        if (!pend) break;
        mach64_upload(ctx, pend);
    }

    /* GL_COLOR_MASK (glColorMask): gli+0x63b4 holds 4 bytes R,G,B,A (each 0/1,
     * recovered by gli diffing).  Map to DP_WRITE_MASK for the 32bpp ARGB8888 target
     * (A[31:24] R[23:16] G[15:8] B[7:0]) -- a cleared channel drops those bits so the
     * pipe leaves them untouched in the framebuffer. */
    {   uint32_t cm = mach64_gli_u32(ctx, 0x63b4);
        /* 16 bpp target: RGB565 R[15:11] G[10:5] B[4:0], or 1555 R[14:10] G[9:5] B[4:0] (rb.fmt555); no usable alpha channel in the buffer */
        uint32_t wm = p->rb.bpp == 4u ? ((((cm >> 24) & 0xffu) ? 0x00ff0000u : 0u) | (((cm >> 16) & 0xffu) ? 0x0000ff00u : 0u) | (((cm >> 8) & 0xffu) ? 0x000000ffu : 0u) | ((cm & 0xffu) ? 0xff000000u : 0u)) :   /* bytes of the word: R,G,B,A from the top (as the 16 bpp branches use them) */
                      p->rb.fmt555 ? (0x8000u | ((cm >> 24) & 0xffu ? 0x7c00u : 0u) | ((cm >> 16) & 0xffu ? 0x03e0u : 0u) | ((cm >> 8) & 0xffu ? 0x001fu : 0u))
                                   : (((cm >> 24) & 0xffu ? 0xf800u : 0u) | ((cm >> 16) & 0xffu ? 0x07e0u : 0u) | ((cm >> 8) & 0xffu ? 0x001fu : 0u));
        if (p->rb.bpp != 4u) wm |= 0xffff0000u;
        if (st->dp_write_mask != wm) { st->dp_write_mask = wm; p->dirty |= MACH64_DIRTY_STATE; }
    }

    /* glShadeModel (gli+0x6708 bit0: 1 = GL_SMOOTH, 0 = GL_FLAT -- recovered
     * 2026-08-26).  Rather than the mach64 SETUP_CNTL FLAT_SHADE field (bit value uncertain in
     * the spec and didn't take), do flat shading in the driver: emit_tri replicates the
     * provoking (GL default = LAST) vertex's colour onto all three vertices when mach64_flat_on,
     * so the 3D scaler interpolates a constant -> flat.  HW-independent, exact for GL_TRIANGLES. */
    mach64_flat_on = !(mach64_gli_u32(ctx, 0x6708) & 1u);

    /* NOTE on GL_SCISSOR_TEST: Apple's GLEngine does T&L *and clipping* in software, so it
     * clips scissored (and frustum-crossing) primitives itself and re-dispatches the clipped
     * convex polygons through the elements-tris vector (slot 0x48 -> mach64_render_elt_tris)
     * as an array of vertex pointers.  It never relies on the mach64 hardware scissor
     * (SC_LEFT_RIGHT/SC_TOP_BOTTOM stay wide-open), so there is nothing to program here --
     * scissor "works" by our rendering that clipped geometry correctly. */

    /* GL_COLOR_LOGIC_OP (glLogicOp): a datapath ROP via DP_MIX.  Takes precedence
     * over blending AND fog (GL spec: logic op disables blending), so when active we
     * force the opaque SOLID pipe in the branches below and skip fog. */
    lop_on = mach64_logicop(ctx, &lop_mix);
    {   uint32_t dm = lop_on ? lop_mix : MACH64_DP_MIX_SS;
        if (st->dp_mix != dm) { st->dp_mix = dm; p->dirty |= MACH64_DIRTY_STATE; }
    }

    /* GL_POLYGON_STIPPLE (offsets recovered 2026-08-26): enable =
     * gli+0x66ec bit24; the 32x32 pattern is at gli+0x665c, one 32-bit row per word.
     * The mach64 pattern is only 8x8 (PAT_REG0/1), so extract the top-left 8x8 tile --
     * exact for 8x8-periodic stipples (halftone/screen-door), approximate for arbitrary
     * 32x32.  Datapath: DP_SRC = MONO_SRC_PATTERN|FRGD_SRC_3D, DP_MIX = FRGD_MIX_S|
     * BKGD_MIX_D -> the triangle draws where the pattern bit is set and leaves the
     * framebuffer where it is clear.  Mutually exclusive with a logic op (shared DP_SRC/
     * DP_MIX); logic op wins. */
    #define GLI_POLY_STIPPLE_EN  0x66ecu
    #define GLI_POLY_STIPPLE_PAT 0x665cu
    if (!lop_on && (mach64_gli_u32(ctx, GLI_POLY_STIPPLE_EN) & 0x01000000u)) {
        uint32_t r[8], k, p0, p1;
        /* leftmost 8 px (top byte, MSB-first == GL bit order, verified Picture 85) of the
         * pattern rows, but with the ROW ORDER REVERSED: GL's origin is lower-left (row 0
         * = bottom) while the mach64 pattern is top-left, so GL row 0 -> mach64 tile bottom
         * (verified: without the flip a "/" pattern rendered as "\"). */
        for (k = 0; k < 8; k++)
            r[k] = (mach64_gli_u32(ctx, GLI_POLY_STIPPLE_PAT + (7u - k) * 4u) >> 24) & 0xffu;
        p0 = r[0] | (r[1] << 8) | (r[2] << 16) | (r[3] << 24);
        p1 = r[4] | (r[5] << 8) | (r[6] << 16) | (r[7] << 24);
        if (!st->stipple || st->pat_reg0 != p0 || st->pat_reg1 != p1) {
            st->stipple  = 1;
            st->pat_reg0 = p0; st->pat_reg1 = p1;
            st->dp_src   = MACH64_DP_SRC_STIPPLE;
            st->dp_mix   = MACH64_DP_MIX_STIPPLE;
            p->dirty |= MACH64_DIRTY_STATE;
        }
    } else if (st->stipple) {
        st->stipple = 0;
        st->dp_src  = MACH64_DP_SRC_3D;   /* dp_mix already restored by the block above */
        p->dirty |= MACH64_DIRTY_STATE;
    }
    #undef GLI_POLY_STIPPLE_EN
    #undef GLI_POLY_STIPPLE_PAT

    /* GL_FOG: decide once per draw.  Sets mach64_fog_on so mach64_read_vertex packs
     * the fog factor into the vertex alpha, and forces a state re-emit while fogging
     * so DP_FOG_CLR (which aliases the 2D DP_FRGD_CLR a clear/fill may have trampled)
     * is re-latched every fog draw.  A logic op owns the pipe -> no fog. */
    /* GL_SEPARATE_SPECULAR_COLOR (glLightModeli COLOR_CONTROL): gli+0x6380 bit 0 (recovered with tools/mach64_mtexscan; the same word's bit 8 is fog).  GLEngine then
     * delivers the secondary colour as floats R,G,B at gli-vertex +0x50/+0x54/+0x58 (real GLEngine output, Chess; the Radeon reference layout +0x40 is the normal).  Decided below once we know if texturing is on. */
    mach64_spec_mode = (!lop_on && (mach64_gli_u32(ctx, GLI_FOG_ENABLE) & 1u)) ? 2 : 0;
    mach64_env_add = 0;
    mach64_fog_on = lop_on ? 0 : mach64_fog_active(ctx);
    mach64_fog_cpu = !lop_on && (mach64_gli_u32(ctx, GLI_FOG_ENABLE) & GLI_FOG_EN_BIT) != 0;
    mach64_fog_pre = 0;
    if (mach64_fog_cpu && !mach64_fog_on) {      /* fog AND (blend or alpha test): hardware fog is off (it would take the alpha channel); pre-fog the vertices instead */
        uint32_t r = mach64_gli_u32(ctx, GLI_FOG_COLOR + 0), g = mach64_gli_u32(ctx, GLI_FOG_COLOR + 4), b = mach64_gli_u32(ctx, GLI_FOG_COLOR + 8); float rf, gf, bf;
        __builtin_memcpy(&rf, &r, 4); __builtin_memcpy(&gf, &g, 4); __builtin_memcpy(&bf, &b, 4);
        mach64_fog_pre = 1; mach64_fog_pre_rgb = (chan_u8(rf) << 16) | (chan_u8(gf) << 8) | chan_u8(bf);          /* textured draws refine this below */
    }
    if (mach64_fog_on) p->dirty |= MACH64_DIRTY_STATE;
    else               st->dp_fog_clr = 0;   /* leave DP_FRGD_CLR to the 2D engine */

    /* Texture units.  GLEngine keeps unit u's enable word at gli+0x6748+u*0x7c (bit 3), its env mode at +0x674c+u*0x7c and its bound texobj at
     * gli+0x15748+u*0x14 (all recovered with tools/mach64_mtexscan: the software context's gli, diffed while unit 1 was enabled / bound).
     * Both units enabled with textures bound -> ONE-pass compositing (primary = unit 0, secondary = unit 1); only unit 1 enabled -> it simply
     * becomes the primary map (its coordinates are read from the unit-1 vertex fields). */
    mach64_tex_cpu2d = 0; mach64_tex_vofs[0] = 0x80u; mach64_tex_vofs[1] = 0u; mach64_tex_mscale[0] = mach64_tex_mscale[1] = 1.0f; mach64_tex_mbias[0] = mach64_tex_mbias[1] = 0.0f; mach64_tex_mscale2[0] = mach64_tex_mscale2[1] = 1.0f; mach64_tex_mbias2[0] = mach64_tex_mbias2[1] = 0.0f; mach64_black_rgb = 0; mach64_tex_noinset = 0; mach64_tex_cube = 0; g_cube_state = 0; g_vol_state = 0;
    {   mach64_tex_slot *ub[2]; int u;
        for (u = 0; u < 2; u++) {
            uint32_t en = mach64_gli_u32(ctx, GLI_TEX2D_ENABLE + (uint32_t)u * GLI_UNIT_STRIDE);
            uint32_t bt = unit_bound(ctx, (uint32_t)u, en);
            ub[u] = 0;
            if (u == 0 && (en & GLI_TEXCUBE_BIT) && bt > 0x10000 && bt <= M64_UADDR_MAX) {          /* cube map: never on the chip; the CPU shades it from GLEngine's six face images */
                uint32_t cs = *(const uint32_t *)(uintptr_t)(bt + 0x30);
                if (cs > 0x10000 && cs <= M64_UADDR_MAX) { mach64_tex_cube = 1; g_cube_state = cs; }
                continue;
            }
            if (u == 0 && (en & GLI_TEX3D_BIT) && !(en & GLI_TEXCUBE_BIT) && bt > 0x10000 && bt <= M64_UADDR_MAX) {            /* 3D texture: never on the chip; the CPU shades it from GLEngine's volume image */
                uint32_t vs = *(const uint32_t *)(uintptr_t)(bt + 0x30);
                if (vs > 0x10000 && vs <= M64_UADDR_MAX) { mach64_tex_cube = 1; g_vol_state = vs; }
                continue;
            }
            if ((en & GLI_TEXANY_BITS) && bt > 0x10000 && bt <= M64_UADDR_MAX) {
                uint32_t key = *(const uint32_t *)(uintptr_t)(bt + 0x30);
                {   static mach64_tex_slot *last_sl[2];                       /* per-unit cache: the slot table is a static array, a slot's identity is its key, so a hit needs no lock and no search */
                    if (last_sl[u] && last_sl[u]->key == key) ub[u] = last_sl[u];
                    else { TEX_LOCK(); ub[u] = slot_find(key); TEX_UNLOCK(); last_sl[u] = ub[u]; }   /* `bound` is this thread's own bound texture */
                }
                if (!ub[u]) {                                                                       /* never uploaded: GLEngine stored the image without a dirty call (Chess board) -> upload from its level record */
                    const unsigned char *s0 = (key > 0x10000 && key <= M64_UADDR_MAX) ? (const unsigned char *)(uintptr_t)key : 0;
                    if (s0) {
                        const unsigned char *r0 = s0 + 0x9c + (uint32_t)s0[0x5e] * 0x14;
                        uint32_t sig = (uint32_t)*(const uint16_t *)r0 | ((uint32_t)*(const uint16_t *)(r0 + 2) << 16), src = *(const uint32_t *)(r0 + 0x10);
                        if (sig && src > 0x10000) {
                            static struct { uint32_t key, sig, src; } neg[16]; static int nneg; int k, known = 0;
                            for (k = 0; k < 16; k++) if (neg[k].key == key && neg[k].sig == sig && neg[k].src == src) { known = 1; break; }
                            if (!known) {
                                g_slot_fail = 0;
                                mach64_upload(ctx, (void *)(uintptr_t)bt);
                                TEX_LOCK(); ub[u] = slot_find(key); TEX_UNLOCK();
                                if (!ub[u] && !g_slot_fail) { neg[nneg & 15].key = key; neg[nneg & 15].sig = sig; neg[nneg & 15].src = src; nneg++; }   /* unusable as it stands: do not retry until the record changes */
                            }
                        }
                    }
                }
                if (ub[u] && ub[u]->cpu_only && ub[u]->texobj && ub[u]->cpu_retry && --ub[u]->cpu_retry == 0) {      /* host-side only: look for VRAM again now and then */
                    ub[u]->hlen = 0;                                                                    /* defeat the unchanged-upload shortcut */
                    mach64_upload(ctx, ub[u]->texobj);
                    TEX_LOCK(); ub[u] = slot_find(key); TEX_UNLOCK();
                    if (ub[u] && !ub[u]->cpu_only) g_ncpu_retry_ok++;
                }
                if (ub[u] && !ub[u]->cpu_only && (!ub[u]->rsize || ub[u]->owner != g_cur) && ub[u]->texobj) {           /* evicted: bring it back from GLEngine's copy */
                    mach64_upload(ctx, ub[u]->texobj);
                    TEX_LOCK(); ub[u] = slot_find(key); TEX_UNLOCK();
                }
                if (ub[u] && !ub[u]->cpu_only && (!ub[u]->rsize || ub[u]->owner != g_cur)) ub[u] = 0;                   /* could not be made resident even host-side (video frame, no memory): draw untextured */
                if (ub[u]) { ub[u]->tick = ++g_tick; slot_stamp(ub[u]); } g_bound_slot[u] = ub[u];
                if (ub[u] && ub[u]->ci_exp && ub[u]->texobj && UPTR_OK(key)) {          /* colour index stored expanded: a changed table (partial alpha, intensity, two units) needs a new image */
                    uint32_t be = pal_cached(ctx, (const unsigned char *)(uintptr_t)key);
                    if (be) {
                        const unsigned char *raw = g_palc.raw; uint32_t raw_n = g_palc.raw_n, a1 = g_palc.a1, a2 = g_palc.a2;
                        if (g_ciw_ptr && g_ciw_ptr != raw) g_ciw_many = 1;
                        g_ciw_ptr = raw; g_ciw_n = raw_n; memcpy(g_ciw_copy, raw, raw_n);
                        if (a1 != ub[u]->ph1 || a2 != ub[u]->ph2) {
                            void *to = ub[u]->texobj;
                            mach64_flush_batch(ctx);                          /* the pending batch samples the old image */
                            mach64_upload(ctx, to);
                            TEX_LOCK(); ub[u] = slot_find(key); TEX_UNLOCK();
                            if (ub[u]) { ub[u]->tick = ++g_tick; slot_stamp(ub[u]); } g_bound_slot[u] = ub[u];
                        }
                    }
                }
                if (ub[u] && ub[u]->hwfmt == 2u && ub[u]->seed_off && ub[u]->rsize && ub[u]->owner == g_cur && UPTR_OK(key)) {          /* native colour index: a palette changed after the upload (glColorTableEXT, shared or own) only rewrites the 4 KB seed */
                    uint32_t be = pal_cached(ctx, (const unsigned char *)(uintptr_t)key);
                    if (be) { const unsigned char *raw = g_palc.raw; uint32_t raw_n = g_palc.raw_n; if (g_ciw_ptr && g_ciw_ptr != raw) g_ciw_many = 1; g_ciw_ptr = raw; g_ciw_n = raw_n; memcpy(g_ciw_copy, raw, raw_n); }
                    if (be && (be == 3u || (g_palc.keyok && g_palc.key == ub[u]->ckey))) {          /* a palette that changes which entry is transparent cannot be applied to the stored indices */
                        const unsigned char *pl = g_palc.conv; uint32_t a1 = g_palc.a1, a2 = g_palc.a2;
                        if (a1 != ub[u]->ph1 || a2 != ub[u]->ph2 || (ub[u]->seed_pgen && !ci_pool_live(ub[u]->seed_pgen))) {
                            uint32_t so;
                            mach64_flush_pairs(ctx);                          /* the pending batch samples the old palette */
                            so = ci_pool_seed(pl, be, a1, a2);
                            if (so) { ub[u]->seed_cur = so; ub[u]->seed_pgen = g_pool_gen; ub[u]->ph1 = a1; ub[u]->ph2 = a2; }
                            else { ci_build_pal(pl, be, ub[u]->pal); if (ci_seed_write(ub[u])) { ub[u]->seed_cur = ub[u]->seed_off; ub[u]->seed_pgen = 0; ub[u]->ph1 = a1; ub[u]->ph2 = a2; } }
                        }
                    }
                }
            }
        }
        if ((ub[0] && ub[1]) || MACH64_PRIV(ctx)->rb.ovl_on) {   /* two units share the chip's one texture cache, and so does the overlay scaler (its line buffer takes the lower half of the cache RAM: measured, docs/re-notes/texture-formats.md): a colour-index map cannot keep its palette there, so it is re-stored expanded (once; remembered by key) */
            int u2;
            for (u2 = 0; u2 < 2; u2++) if (ub[u2] && ub[u2]->hwfmt == 2u && ub[u2]->texobj && !ub[u2]->cpu_only) {
                uint32_t key2 = ub[u2]->key; void *to = ub[u2]->texobj;
                noci_add(key2); ub[u2]->hlen = 0;
                mach64_upload(ctx, to);
                TEX_LOCK(); ub[u2] = slot_find(key2); TEX_UNLOCK();
                if (ub[u2]) { ub[u2]->tick = ++g_tick; slot_stamp(ub[u2]); } g_bound_slot[u2] = ub[u2];
            }
        }
        bound = 0; bound2 = 0; punit = 0;
        if (ub[0]) { bound = ub[0]; bound2 = ub[1]; }
        else if (ub[1]) { bound = ub[1]; punit = 1; }
        if (bound2) mach64_tex_vofs[1] = 0x90u;
        mach64_tex_vofs[0] = 0x80u + (uint32_t)punit * 0x10u;
        /* A GL_ALPHA map on the secondary unit over a colour map without alpha (the Quartz Extreme window: RGB on unit 0, mask on unit 1).  Measured on the chip (tests/suite multitex_mask): the alpha that reaches the
         * blender comes from the PRIMARY map only (TEX_MAP_AEN); COMP_ALPHA of the secondary map has no effect.  The mask has white RGB, so the unit roles can be exchanged without changing the colour:
         * primary = mask (its alpha blends), secondary = colour map, composite modulate gives colour map x white.  The two vertex coordinate sets swap with them. */
        if (bound && bound2 && bound2->alpha_only && !bound->has_alpha && !bound->alpha_only) {
            mach64_tex_slot *tmp = bound; bound = bound2; bound2 = tmp;
            mach64_tex_vofs[0] = 0x90u; mach64_tex_vofs[1] = 0x80u;
        }
        if (bound2) { mach64_tex_mscale2[0] = bound2->wscale[0]; mach64_tex_mscale2[1] = bound2->wscale[1]; mach64_tex_mbias2[0] = bound2->wbias[0]; mach64_tex_mbias2[1] = bound2->wbias[1]; }
        if (bound) { mach64_tex_noinset = bound->noinset; mach64_tex_mscale[0] = bound->wscale[0]; mach64_tex_mscale[1] = bound->wscale[1]; mach64_tex_mbias[0] = bound->wbias[0]; mach64_tex_mbias[1] = bound->wbias[1]; }
    }
    tex_on = bound != 0;
    g_cpu_slot = bound; g_cpu_slot2 = bound2; g_cpu_unit = (uint32_t)punit; g_cpu_multi = bound2 != 0;
    if (bound && (bound->cpu_only || (bound2 && bound2->cpu_only))) {       /* a texture with no VRAM: shade this draw on the CPU (design 3.4); a counted, traced event, never a silent untextured draw */
        if (bound2) { g_ncpu_multi_skip++; GLD_TRACE("tex: cpu-only texture in a two-unit draw: drawn untextured\n"); bound = bound2 = 0; tex_on = 0; g_cpu_slot = g_cpu_slot2 = 0; g_cpu_multi = 0; }
        else { mach64_tex_cpu2d = 1; g_ncpu_draws++; if (st->textured) { st->textured = 0; p->dirty |= MACH64_DIRTY_STATE; }      /* the chip state no longer describes this draw: no hardware inset, and the next hardware draw re-emits */
             GLD_TRACE("tex: key 0x%x sampled on the CPU (no VRAM)\n", bound->key); return 0; }
    }

    if (!bound || !tex_on) {               /* no bound texture, or texturing off */
        /* Untextured gouraud: honour glEnable(GL_BLEND) on the shade pipe.  The
         * source alpha As is the interpolated VERTEX alpha (now carried in the
         * packed argb, bit 24-31); ALPHA_FOG_EN_ALPHA (bit 11) turns on the alpha
         * channel so As is actually computed.  Replace SOLID's SRC field ([18:16])
         * + DST field ([21:19]) with the app's glBlendFunc factors.  Blend off ->
         * the proven opaque SOLID pipe (SRC_ONE/DST_ZERO). */
        uint32_t sc = MACH64_SCALE_3D_CNTL_SOLID;
        /* A logic op owns the datapath (DP_MIX) and forces the opaque SOLID pipe;
         * blend/fog are skipped (GL: logic op disables blending). */
        if (!lop_on && (mach64_gli_u32(ctx, GLI_BLEND_ENABLE) & GLI_BLEND_EN_BIT)) {
            uint32_t bf = mach64_gli_u32(ctx, GLI_BLEND_FUNC);
            sc = (sc & ~0x003f0800u)
               | mach64_blend_src(bf >> 16) | mach64_blend_dst(bf & 0xffffu)
               | (1u << 11);
        }
        /* GL_FOG (blend off, checked in mach64_fog_active): blend the fragment
         * against DP_FOG_CLR by the interpolated per-vertex fog factor. */
        if (mach64_fog_on) sc = mach64_apply_fog(ctx, st, sc);
        {   /* GL_ALPHA_TEST on untextured geometry: source (vertex) alpha. */
            uint32_t atc = mach64_alpha_tst(ctx, 0);
            if (st->textured || st->scale_3d_cntl != sc || st->alpha_tst_cntl != atc) {
                st->textured       = 0;
                st->scale_3d_cntl  = sc;
                st->alpha_tst_cntl = atc;
                p->dirty |= MACH64_DIRTY_STATE;
            }
        }
        return 0;
    }
    /* Map the app's GL_TEXTURE_ENV_MODE -> mach64 TEX_LIGHT_FCN (SCALE_3D_CNTL
     * [23:22]; mesa_mach64_reg.h): REPLACE=0<<22, MODULATE=1<<22, DECAL->
     * ALPHA_DECAL=2<<22.  For an RGB texture the texel alpha is assumed 0xff
     * (TEX_MAP_AEN off), so ALPHA_DECAL evaluates to Ctex -- identical to REPLACE,
     * exactly GL_DECAL's result for an RGB internal format.  For an RGBA texture
     * TEX_MAP_AEN (bit 30) is set so the real texel alpha feeds the pipeline, and
     * ALPHA_DECAL then blends Ctex over the fragment colour by At. */
    env = mach64_gli_u32(ctx, GLI_TEX_ENV_MODE + (uint32_t)punit * GLI_UNIT_STRIDE) >> 16;
    switch (env) {
        case GL_ENV_REPLACE:  light_fcn = 0u << 22; break;   /* REPLACE     */
        case GL_ENV_MODULATE: light_fcn = 1u << 22; break;   /* MODULATE    */
        case GL_ENV_DECAL:    light_fcn = 2u << 22; break;   /* ALPHA_DECAL (== REPLACE for RGB) */
        /* The mach64 TEX_LIGHT_FCN field is only 2 bits -- 3 real modes.  GL_BLEND (0x0be2),
         * GL_ADD (0x0104), GL_COMBINE (0x8570) are NOT hardware-doable (the DRI reference
         * software-rasterises them via Mesa, which we can't through Apple's GLEngine).  Best
         * hardware approximation is MODULATE.  (See docs/re-notes/texture-blend-audit.md.) */
        case 0x0104:          light_fcn = 1u << 22; mach64_env_add = 1; break;   /* GL_ADD: Cp + Ct = Ct * white + specular(Cp) */
        case 0x8570:          light_fcn = 0u << 22;
            /* GL_COMBINE with a MODULATE RGB function (Quartz Extreme's layers: PREVIOUS x TEXTURE, the vertex colour is the opacity or the black of a shadow) is the hardware's MODULATE.
             * Only the other functions (Sonic R's ADD_SIGNED overbright) keep the REPLACE approximation above. */
            if ((mach64_gli_u32(ctx, GLI_TEX_ENV_MODE + (uint32_t)punit * GLI_UNIT_STRIDE + 4u) >> 16) == 0x2100u) light_fcn = 1u << 22;
            /* A GL_ALPHA texture's colour is (0,0,0): a COMBINE that modulates it (Quartz Extreme's window shadows and glyph masks) yields colour 0 with the texture's alpha.  Its texels are stored white
             * (right for GL_MODULATE, where an alpha texture leaves the colour alone), so draw MODULATE with the vertex RGB forced to 0 and the vertex alpha kept. */
            if (bound->alpha_only && !bound2) {
                uint32_t fnw = mach64_gli_u32(ctx, GLI_TEX_ENV_MODE + (uint32_t)punit * GLI_UNIT_STRIDE + 4u), srw = mach64_gli_u32(ctx, GLI_TEX_ENV_MODE + (uint32_t)punit * GLI_UNIT_STRIDE + 8u);
                if ((fnw >> 16) == 0x2100u && ((srw >> 16) == 0x1702u || (srw & 0xffffu) == 0x1702u)) { light_fcn = 1u << 22; mach64_black_rgb = 1; }
            }
            break;   /* GL_COMBINE (Sonic R GL_ADD_SIGNED overbright): vertex colour ~0.5 grey => Cp+Ct-0.5 ~= Ct => REPLACE (MODULATE halves the brightness) */
        default:              light_fcn = 1u << 22; break;
    }

    /* Fog with blend on a textured draw: result = tex * (diffuse * f) + (1 - f) * fogcolour, i.e. the diffuse colour scales by the fog factor and the fog colour
     * rides the specular add (mach64_hw_tri does the per-vertex arithmetic).  Exact for MODULATE; REPLACE / DECAL on an RGB texture / COMBINE-as-REPLACE become
     * MODULATE with a diffuse of f.  GL_ADD (primary colour already on the specular add), DECAL with texel alpha and two-unit compositing stay unfogged. */
    if (mach64_fog_pre) {
        if (mach64_env_add || bound2 || (env == GL_ENV_DECAL && bound->has_alpha)) mach64_fog_pre = 0;
        else if (light_fcn == (1u << 22)) mach64_fog_pre = 2;
        else { light_fcn = 1u << 22; mach64_fog_pre = bound->has_alpha ? 4 : 3; }
    }

    /* Framebuffer alpha blend (SCALE_3D_CNTL ALPHA_BLEND_SRC/DST): follow the
     * app's glEnable(GL_BLEND) + glBlendFunc from the gli.  Off -> SRC_ONE/DST_ZERO
     * (opaque).  With TEX_MAP_AEN set for RGBA, the "source alpha" the SRC/DST
     * factors reference IS the texel alpha. */
    p->var_ok = 0;
    if (!lop_on && (mach64_gli_u32(ctx, GLI_BLEND_ENABLE) & GLI_BLEND_EN_BIT)) {
        uint32_t bf = mach64_gli_u32(ctx, GLI_BLEND_FUNC);
        {   uint32_t af = mach64_gli_u32(ctx, GLI_ALPHA_FUNC), rb = mach64_gli_u32(ctx, GLI_ALPHA_REF), fn = (af >> 16) & 7u; float rf; __builtin_memcpy(&rf, &rb, 4);
            /* no alpha test, or one that only drops (nearly) transparent texels (GREATER / NOTEQUAL / GEQUAL with a tiny reference): it does not fight a smooth alpha ramp */
            p->var_ok = ((bf >> 16) == 0x0302u) && (!(af & GLI_ALPHA_EN_BIT) || ((fn == 4u || fn == 5u || fn == 6u) && rf <= 0.06f)); }
        /* ALPHA_FOG_EN_ALPHA (1<<11) turns ON the alpha channel in the 3D pipe --
         * without it the alpha isn't computed and the blend sees opaque As, so a
         * translucent texture never blends (ref sets it whenever BlendEnabled).  A
         * logic op forces the opaque pipe (blend disabled). */
        blend = mach64_blend_src(bf >> 16) | mach64_blend_dst(bf & 0xffffu)
              | (1u << 11);
    } else {
        blend = 1u << 16;                     /* SRC_ONE | DST_ZERO = opaque */
    }

    /* Does the texel alpha take part in the fragment alpha?  Only the texture environment says: GL_COMBINE carries an explicit alpha function and alpha sources (gli per unit, halfwords:
     * 0x6752 alpha function, 0x675a / 0x675c / 0x675e alpha source 0 / 1 / 2).  Quartz Extreme switches it between the passes of ONE layer: pass 0 modulates PREVIOUS (the vertex colour,
     * i.e. the opacity) with the TEXTURE alpha, but pass 1 -- the part WindowServer declared opaque -- modulates it with CONSTANT (white), so the texel alpha there must be ignored: the texture
     * of an opaque region need not have alpha 255 there.  The chip multiplies the texel alpha by the vertex alpha when TEX_MAP_AEN is set and uses the vertex alpha alone when it is clear
     * (measured with tools/ragegl/qe_layer: a GL_ALPHA map at opacity 128 blends at 0x7f where the map is opaque).  Single-texture draws only: with two units the primary map is the
     * mask picked by the swap above. */
    tex_alpha = bound->has_alpha;
    if (!bound2 && env == 0x8570u) {
        uint32_t ub = (uint32_t)punit * GLI_UNIT_STRIDE, af = gli_half(ctx, 0x6752u + ub), a0 = gli_half(ctx, 0x675au + ub), a1 = gli_half(ctx, 0x675cu + ub), tx = 0x1702u, t0 = 0x84c0u + (uint32_t)punit;
        int uses0 = (a0 == tx || a0 == t0), uses1 = (a1 == tx || a1 == t0);
        if (af == 0x2100u) tex_alpha = bound->has_alpha && (uses0 || uses1);       /* MODULATE: the product has the texture alpha only if one factor is the texture */
        else if (af == 0x1e01u) tex_alpha = bound->has_alpha && uses0;             /* REPLACE: argument 0 alone */
    }
    new_scale_3d = 0x1u | (1u << 1) | (1u << 3) | (1u << 4)
                 | (2u << 6) | blend | light_fcn
                 | (1u << 24)                               /* MIP_MAP_DISABLE unless hw_mip clears it */
                 | (tex_alpha ? (1u << 30) : 0u)            /* TEX_MAP_AEN: the blend alpha comes from the PRIMARY map only (see the mask swap above) */
                 | (bound->bilinear_mag ? 0x02000000u : 0u); /* BILINEAR_TEX_EN: GL_LINEAR mag filter */
    /* MIP_MAP_DISABLE starts set; the hw_mip path below clears it for a complete mip chain, and
     * TEX_BLEND_FCN [27:26] (the min/mip filter; BILINEAR_TEX_EN above is the mag filter) is chosen there too. */
    if (bound->bilinear_min && !(bound->mipmapped)) {
        /* GL_LINEAR min filter on a single-level texture: TEX_BLEND_FCN field 2 (2x2 within the map), which the Win98 driver uses for
         * every non-mip texture; field 2 needs BILINEAR_TEX_EN too.  Hardware-verified at 32x32 and 128x128. */
        new_scale_3d |= 0x08000000u | 0x02000000u;
    }

    /* Hardware mipmapping.  Recipe recovered from the Windows 98 ATI3DCIF.DLL
     * (docs/re-notes/win98-mipmap.md): MIP_MAP_DISABLE (SCALE_3D_CNTL bit 24) CLEAR; every TEX_r_OFF, r = 0..maxLog2, holds the offset of
     * the level whose larger dimension is 2^r (the chain must be complete down to 1x1); TEX_SIZE_PITCH describes the BASE map;
     * TEX_BLEND_FCN (bits 27:26) = 0 point, 1 mip-linear (blend between maps), 2 2x2 within a map, 3 tri-linear, where 2 and 3 also
     * need BILINEAR_TEX_EN; and SETUP_CNTL.LOG_MAX_INC_ADJ (bit 6) set, as the Win98 driver's context defaults do.  Hardware-verified on the
     * MDD rig: levels picked per pixel, all four filter fields, no hang.  Requires a COMPLETE chain (1x1 included); anything
     * else falls back to the software selector below. */
    hw_mip = 0;
    if (bound->mipmapped) {
        uint32_t maxl = ilog2u(bound->lvl_w[0] > bound->lvl_h[0] ? bound->lvl_w[0] : bound->lvl_h[0]);
        if ((uint32_t)bound->nlevels == maxl + 1u && maxl <= 10u && mach64_lod_bias(ctx) < 0.5f) {   /* blurrier bias (>= 0.5): software selector, hardware has no such field */
            uint32_t minf = bound->min_filter, field = (minf == 0x2701u) ? 2u : (minf == 0x2702u) ? 1u : (minf == 0x2703u) ? 3u : 0u;
            hw_mip = 1;
            new_scale_3d &= ~((1u << 24) | 0x0c000000u);
            new_scale_3d |= field << 26;
            if (field >= 2u) new_scale_3d |= 0x02000000u;
        }
    }

    /* Two-texture compositing.  Unit 0 runs through TEX_LIGHT_FCN as usual; the secondary map is then combined by the composite stage
     * (TEX_CNTL[8] COMPOSITE, [9] 1 = MODULATE the primary result by the secondary texel).  The hardware cannot REPLACE/DECAL/ADD in the
     * composite stage (the DRI reference falls back to software for those), so every unit-1 env mode other than MODULATE is approximated by
     * MODULATE, the same policy as the single-unit path.  The Mesa reference also sets TEX_BLEND_FCN = trilinear and TEX_CACHE_SPLIT (SCALE_3D_CNTL
     * bit 9, split the texture cache between the two maps) on the primary whenever two maps are active; mipmaps are not combined with
     * compositing here (base level only, software level selection still applies to the primary).  Measured composite MODULATE precision: the
     * secondary texel acts as ((B>>4)+1)/16 (4-bit factor; B=0 stays 0, B=255 exact), so mid greys come out ~+15/255 brighter than the exact product. */
    mt = bound2 != 0;
    if (mt) {
        hw_mip = 0;
        new_scale_3d &= ~((1u << 24) | 0x0c000000u);
        new_scale_3d |= (1u << 24) | (1u << 9);                           /* MIP_MAP_DISABLE, TEX_CACHE_SPLIT */
        new_scale_3d |= 0x0c000000u;                                      /* TEX_BLEND_FCN = trilinear: REQUIRED for compositing -- with point/linear the engine wedges on the first draw (hardware-verified, Nov 20) */
    }
    lod_n = hw_mip ? mach64_lod_bias_nibble(mach64_lod_bias(ctx)) : 0u;

    /* GL_FOG on textured geometry: fog wins the alpha channel (clears TEX_MAP_AEN,
     * "can't use texture alpha when fogging") and blends the textured fragment
     * against DP_FOG_CLR by the per-vertex fog factor. */
    if (mach64_fog_on) new_scale_3d = mach64_apply_fog(ctx, st, new_scale_3d);

    /* Re-emit the texture state when the bound texture OR the env mode changes
     * (not just on the untextured->textured transition) -- otherwise switching
     * texA->texB, or MODULATE->REPLACE, leaves the hardware in the old state. */
    {   /* GL_ALPHA_TEST on textured geometry: the texel alpha (needs TEX_MAP_AEN,
         * set for an RGBA texture) is compared to the reference. */
        uint32_t atc = mach64_alpha_tst(ctx, 1);
        if (mach64_spec_mode || mach64_env_add || mach64_fog_pre) { atc |= 1u << 31; if (mach64_spec_mode) mach64_spec_mode = 1; }     /* SPECULAR_LIGHT_EN: add the interpolated specular rgb to textured pixels */
        changed = (!st->textured || st->tex_mip != hw_mip || st->tex_0_off != bound->off || (st->tex_cntl & 0xfu) != lod_n
                                  || st->tex_fmt != bound->hwfmt || (mt && st->tex2_fmt != bound2->hwfmt)
                                  || st->multitex != mt || (mt && (st->tex2_off != bound2->off || bound2->w != p->tex2_w || bound2->h != p->tex2_h || st->tex2_cntl_bits != mt_cntl(bound2)))
                                  || st->tex_scale_3d != new_scale_3d
                                  || st->ci_key != ((bound->hwfmt == 2u && bound->ckey >= 0 && ci_alpha_hides_zero(ctx)) ? bound->ckey : -1)
                                  || st->alpha_tst_cntl != atc);
        st->alpha_tst_cntl = atc;
    }
    if (changed) p->dirty |= MACH64_DIRTY_STATE;

    p->tex_off = bound->off;
    st->multitex = mt; p->tex2_w = mt ? bound2->w : 0; p->tex2_h = mt ? bound2->h : 0;
    st->tex_fmt = bound->hwfmt; st->tex2_fmt = mt ? bound2->hwfmt : 0u;
    st->ci_seed = (bound->hwfmt == 2u) ? (bound->seed_cur ? bound->seed_cur : bound->seed_off) : 0u;
    if (bound->hwfmt == 2u && st->ci_seed && !bound->seed_pgen && (p->rb.features & RAGE_FBIT_TEXSTREAM)) {   /* the texture's own seed: name the shared one of the same palette instead */
        uint32_t so = ci_pool_put(0, 0, bound->pal, bound->ph1, bound->ph2);
        if (so) st->ci_seed = so;
    }
    st->ci_key = (bound->hwfmt == 2u && bound->ckey >= 0 && ci_alpha_hides_zero(ctx)) ? bound->ckey : -1;
    p->tex_w   = bound->w;
    p->tex_h   = bound->h;
    p->tex_slot = bound;                 /* mach64_tex_select_lod may rebind a smaller level per triangle */
    p->tex_lvl  = 0;
    wl = ilog2u(p->tex_w);
    hl = ilog2u(p->tex_h);

    /* Register values taken EXACTLY from the reference DRI driver
     * (mach64_texstate.c mach64UpdateTextureUnit + mach64_tex.c). */

    /* Base texel offset (raw VRAM byte offset).  Emitted to TEX_[maxLog2]_OFF by
     * m64_emit_state (the register is chosen from TEX_SIZE_PITCH), not TEX_0_OFF. */
    st->tex_0_off      = p->tex_off;
    p->moved_seen = g_moved;
    mach64_tex_restamp();                /* an upload for a later unit may have flushed (settle) after this unit was stamped */

    /* TEX_SIZE_PITCH (unit 0): widthLog2 | maxLog2 | heightLog2, where
     * maxLog2 = max(widthLog2, heightLog2) (ref exact). */
    st->tex_size_pitch = ((wl << 0)
                       | ((wl > hl ? wl : hl) << 4)
                       |  (hl << 8));

    /* TEX_CNTL: COMP_COMBINE_MODULATE | TEX_CACHE_FLUSH, plus (CACHE_SIZE_4K, bit 30, is deliberately NOT set: with it, bilinear reads from textures >= 1024 texels wide
     * were 6.5x slower (38.7 vs 5.9 ms per 256x192 quad) and 4.8x slower minified; with it clear nothing was slower and all gates pass -- measured Nov 25, design notes) plus
     * TEXTURE_CLAMP_S (1<<17) / TEXTURE_CLAMP_T (1<<18) per the app's actual
     * GL_TEXTURE_WRAP_S/T (ref mach64_texstate.c sets these for GL_CLAMP, nothing
     * for GL_REPEAT).  A REPEAT texture drawn once in [0,1] shows the mach64's
     * edge wrap (a 1px opposite-edge line) -- that IS GL_REPEAT's edge behaviour;
     * apps wanting clean edges use GL_CLAMP. */
    st->tex_cntl       = (1u << 9) | (1u << 23)
                       | (mt ? mt_cntl(bound2) : 0u)
                       | (bound->clamp_s ? (1u << 17) : 0u)
                       | (bound->clamp_t ? (1u << 18) : 0u);

    /* SCALE_3D_CNTL textured: the shade default with TEXTURE_DISABLE(bit6)
     * cleared turns FCN_SHADE(3<<6) into FCN_TEXTURE(2<<6).  Fixed set (ref,
     * cpp==4, nearest, no alpha): EXPAND_DYNAMIC | DITHER_2D_TABLE |
     * DITHER_INIT_RESET | ROUND_EN | FCN_TEXTURE | ALPHA_BLEND_SRC_ONE |
     * MIP_MAP_DISABLE, plus the env-mode-dependent TEX_LIGHT_FCN computed above.
     * (BILINEAR/TEX_BLEND=nearest -> clear; TEX_MAP_AEN clear = RGB no alpha.)
     * MODULATE gives the old 0x0141009b. */
    st->tex_scale_3d   = new_scale_3d;

    st->tex_mip     = hw_mip;
    st->tex_cntl    = (st->tex_cntl & ~0xfu) | lod_n;
    if (mt) {   /* unit-1 map: offset, log2 sizes in TEX_SIZE_PITCH[31:16] (width [19:16], max [23:20], height [27:24]) */
        uint32_t w2l = ilog2u(bound2->w), h2l = ilog2u(bound2->h);
        st->tex2_off = bound2->off; st->tex2_cntl_bits = mt_cntl(bound2);
        st->tex2_size_pitch = (w2l << 16) | ((w2l > h2l ? w2l : h2l) << 20) | (h2l << 24);
    } else { st->tex2_off = 0; st->tex2_size_pitch = 0; st->tex2_cntl_bits = 0; }
    st->tex_maxlog2 = (int)(wl > hl ? wl : hl);
    if (hw_mip) {
        int r;
        for (r = 0; r < 12; r++) st->tex_mip_off[r] = bound->mip_off[r <= st->tex_maxlog2 ? r : st->tex_maxlog2];   /* never leave a register pointing at stale memory */
        p->tex_slot = 0;                                 /* the hardware picks the level: no software LOD */
        if (!(st->setup_cntl & 0x40u)) { st->setup_cntl |= 0x40u; p->dirty |= MACH64_DIRTY_STATE; }
    } else if (st->setup_cntl & 0x40u) { st->setup_cntl &= ~0x40u; p->dirty |= MACH64_DIRTY_STATE; }

    if (mt && !(st->setup_cntl & 0x40u)) { st->setup_cntl |= 0x40u; p->dirty |= MACH64_DIRTY_STATE; }   /* LOG_MAX_INC_ADJ, as for the hardware mip path and Win98's context default */
    st->textured = 1;
    return 1;
}

/* ---- per-primitive memo of the whole bind --------------------------------------------------------------------------------------------------------------------
 * bind_texture_full decodes ~100 gli words and the bound slots into p->hw on EVERY primitive, and its reset of the per-level registers makes mach64_tex_select_lod re-dirty the
 * state each time (an extra 96-dword state block per primitive).  The decode is a pure function of: the gli region it reads (0x62e0..0x6800: blend/alpha/fog/logic-op/stipple/shade/
 * texture units/LOD bias; 0x1573c..0x15780: the bound texobj words), the texture epoch (slots, uploads, pending queue), the batch generation (slots are stamped per batch), the
 * target and the context.  When all of those are unchanged the previous result stands: what is skipped is exactly what would be rewritten with the same values.
 * RAGE_NO_MEMO=1 disables it; RAGE_VERIFY_MEMO=1 runs the full decode on every hit too and reports any difference (other than the per-triangle LOD registers, which select_lod owns). */
/* only the gli words the bind actually reads (alpha/blend, fog, logic op, stipple, shade, per-unit texture state): ranges [lo,hi) in bytes, each a multiple of 16 (the compare is unrolled by 4 words) */
static const uint16_t memo_rng[][2] = { {0x62e0, 0x6310}, {0x6358, 0x63c8}, {0x665c, 0x668c}, {0x66e8, 0x6718}, {0x6738, 0x6808} };
#define MEMO_NR ((int)(sizeof memo_rng / sizeof memo_rng[0]))
#define MEMO_B_LO 0x1573cu
#define MEMO_B_HI 0x15780u
static struct {
    gld_context *ctx; void *rb; uint32_t epoch, bgen; int ret, valid;
    uint32_t a[(0x30 + 0x70 + 0x30 + 0x30 + 0xd0) / 4], b[(MEMO_B_HI - MEMO_B_LO) / 4];
} g_memo;
static inline int memo_a_same(uint32_t g)
{
    /* every range is a multiple of 4 words: OR together the XORs (no branch per word) and test once per range */
    const uint32_t *c = g_memo.a; int r;
    for (r = 0; r < MEMO_NR; r++) {
        const uint32_t *q = (const uint32_t *)(uintptr_t)(g + memo_rng[r][0]); unsigned n = (memo_rng[r][1] - memo_rng[r][0]) / 4u, k; uint32_t d0 = 0, d1 = 0;
        for (k = 0; k < n; k += 4) { d0 |= (q[k] ^ c[k]) | (q[k + 1] ^ c[k + 1]); d1 |= (q[k + 2] ^ c[k + 2]) | (q[k + 3] ^ c[k + 3]); }
        if (d0 | d1) return 0;
        c += n;
    }
    return 1;
}
static inline void memo_a_save(uint32_t g)
{
    uint32_t *c = g_memo.a; int r;
    for (r = 0; r < MEMO_NR; r++) {
        const uint32_t *q = (const uint32_t *)(uintptr_t)(g + memo_rng[r][0]); unsigned n = (memo_rng[r][1] - memo_rng[r][0]) / 4u, k;
        for (k = 0; k < n; k++) c[k] = q[k];
        c += n;
    }
}
static int memo_mode = -1;          /* 0 off, 1 on, 2 on + verify */
static unsigned g_memo_hits, g_memo_miss, g_memo_bad;

static void memo_report(void) { fprintf(stderr, "RAGE memo: %u hits, %u misses, %u mismatches\n", g_memo_hits, g_memo_miss, g_memo_bad); }
int mach64_bind_texture(gld_context *ctx)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    uint32_t g; int ret;
    if (memo_mode < 0) { const char *e = getenv("RAGE_NO_MEMO"), *v = getenv("RAGE_VERIFY_MEMO"); memo_mode = (e && e[0] == '1') ? 0 : (v && v[0] == '1') ? 2 : 1; if (memo_mode == 2) atexit(memo_report); }
    if (!memo_mode) return bind_texture_full(ctx);
    (void)mach64_gli_u32(ctx, 0);
    g = g_gli_g;
    if (g && g_gli_ctx == ctx && g_memo.valid && g_memo.ctx == ctx && g_memo.rb == (void *)&p->rb && g_memo.epoch == g_tex_epoch && g_memo.bgen == p->rb.bgen && !*(volatile int *)&g_npending
        && memo_a_same(g) && !__builtin_memcmp(g_memo.b, (const void *)(uintptr_t)(g + MEMO_B_LO), sizeof g_memo.b)
        && (!g_ciw_ptr || !__builtin_memcmp(g_ciw_ptr, g_ciw_copy, g_ciw_n))) {
        g_memo_hits++;
        if (memo_mode == 2) {
            m64_state before = p->hw, after; int gl[8], bad = 0; uint32_t d0 = p->dirty;
            gl[0] = mach64_fog_on; gl[1] = mach64_spec_mode; gl[2] = mach64_env_add; gl[3] = mach64_flat_on; gl[4] = mach64_fog_cpu; gl[5] = mach64_tex_noinset; gl[6] = mach64_tex_cube; gl[7] = (int)p->tex_slot;
            ret = bind_texture_full(ctx);
            after = p->hw;
            before.tex_0_off = after.tex_0_off = 0; before.tex_size_pitch = after.tex_size_pitch = 0; before.tex_maxlog2 = after.tex_maxlog2 = 0;
            before.tex_scale_3d &= ~0x02000000u; after.tex_scale_3d &= ~0x02000000u;
            if (ret != g_memo.ret) bad |= 1;
            if (__builtin_memcmp(&before, &after, sizeof before)) bad |= 2;
            if (gl[0] != mach64_fog_on || gl[1] != mach64_spec_mode || gl[2] != mach64_env_add || gl[3] != mach64_flat_on || gl[4] != mach64_fog_cpu || gl[5] != mach64_tex_noinset || gl[6] != mach64_tex_cube) bad |= 4;
            if (bad) { if (g_memo_bad++ < 20) fprintf(stderr, "RAGE memo MISMATCH bad=%x ret=%d/%d dirty=%x\n", bad, ret, g_memo.ret, d0); }
            return ret;
        }
        if (mach64_fog_on) p->dirty |= MACH64_DIRTY_STATE;       /* fog re-latches DP_FOG_CLR on every fog draw (see bind_texture_full) */
        return g_memo.ret;
    }
    g_memo_miss++;
    ret = bind_texture_full(ctx);
    g = g_gli_g;
    if (g && g_gli_ctx == ctx && !*(volatile int *)&g_npending && !g_ciw_many) {
        g_memo.ctx = ctx; g_memo.rb = (void *)&p->rb; g_memo.epoch = g_tex_epoch; g_memo.bgen = p->rb.bgen; g_memo.ret = ret; g_memo.valid = 1;
        memo_a_save(g); __builtin_memcpy(g_memo.b, (const void *)(uintptr_t)(g + MEMO_B_LO), sizeof g_memo.b);
    } else g_memo.valid = 0;
    if (memo_mode == 2 && ((g_memo_hits + g_memo_miss) & 0xfffu) == 0) fprintf(stderr, "RAGE memo: %u hits, %u misses, %u mismatches\n", g_memo_hits, g_memo_miss, g_memo_bad);
    return ret;
}

/* Per-triangle mip level and min/mag filter (software LOD, used when the hardware mip chain is not used, see hw_mip in
 * mach64_bind_texture).  The hardware always samples ONE image: the "base" registers.  For a minified triangle we point those
 * registers at a smaller, already-uploaded level (offset + size), which is the same proven single-level path.  Normalised texcoords
 * are unchanged (the hardware scales them by the base size).
 *
 *   lod = 0.5*log2(texel_area / pixel_area), texel_area = uv_area * W0 * H0 at level 0 (affine estimate from the vertices).
 *   lod <= 0 : magnified -> level 0, bilinear iff GL_LINEAR mag.
 *   lod  > 0 : minified  -> for a mipmapped MIN filter the nearest level round(lod) clamped to the chain (no trilinear: blending two
 *              levels needs TEX_BLEND_FCN, which wedges the engine), bilinear iff the MIN filter is a LINEAR-within-level variant;
 *              for a non-mipmapped MIN filter level 0, bilinear iff GL_LINEAR.
 * Only the registers that changed are re-emitted (state goes into the same command stream, in order, before the next triangle). */

static uint32_t *cpu_level(mach64_priv *p, const mach64_tex_slot *sl, uint32_t lv);
/* ---- software-upsampled variant of a soft-alpha texture  -------------------------------------------------------------------------------------------
 * The chip filters texel colour but not texel alpha (docs/re-notes/win98-mipmap.md), so a magnified soft-alpha texture (a shadow, a glow) shows its alpha texels as steps.
 * When such a texture is drawn magnified with GL_LINEAR, blended by its alpha, a copy upsampled F times with a software bilinear pass is bound instead, as a separate cache
 * slot (key + 0x40000000) so the heap, eviction and LRU rules apply unchanged.  RAGE_NO_UPSAMPLE=1 turns it off. */
static mach64_tex_slot *tex_variant(gld_context *ctx, mach64_tex_slot *base, uint32_t F)
{
    mach64_priv *p = MACH64_PRIV(ctx); mach64_tex_slot *v; uint32_t vkey = base->key + 0x40000000u, w = base->lvl_w[0], h = base->lvl_h[0], vw = w * F, vh = h * F, X, Y;
    uint32_t *src; unsigned char *dst;
    TEX_LOCK(); v = slot_find(vkey);
    if (v && v->rsize && v->owner == g_cur && v->h1 == base->h1 && v->h2 == base->h2 && v->hlen == F) { TEX_UNLOCK(); return v; }
    TEX_UNLOCK();
    src = cpu_level(p, base, 0);
    dst = (unsigned char *)malloc((size_t)vw * vh * 4u);
    if (!src || !dst) { free(src); free(dst); base->var_fail = 1; return 0; }
    for (Y = 0; Y < vh; Y++) {
        float fy = ((float)Y + 0.5f) / (float)F - 0.5f; int y0 = (int)(fy < 0.0f ? fy - 1.0f : fy); float ty = fy - (float)y0; int y1 = y0 + 1;
        if (base->clamp_t) { if (y0 < 0) y0 = 0; if (y1 < 0) y1 = 0; if (y0 >= (int)h) y0 = (int)h - 1; if (y1 >= (int)h) y1 = (int)h - 1; } else { y0 = (y0 % (int)h + (int)h) % (int)h; y1 = (y1 % (int)h + (int)h) % (int)h; }
        for (X = 0; X < vw; X++) {
            float fx = ((float)X + 0.5f) / (float)F - 0.5f; int x0 = (int)(fx < 0.0f ? fx - 1.0f : fx); float tx = fx - (float)x0; int x1 = x0 + 1, c;
            uint32_t t00, t10, t01, t11; unsigned char *o = dst + ((size_t)Y * vw + X) * 4u;
            if (base->clamp_s) { if (x0 < 0) x0 = 0; if (x1 < 0) x1 = 0; if (x0 >= (int)w) x0 = (int)w - 1; if (x1 >= (int)w) x1 = (int)w - 1; } else { x0 = (x0 % (int)w + (int)w) % (int)w; x1 = (x1 % (int)w + (int)w) % (int)w; }
            t00 = src[(size_t)y0 * w + (uint32_t)x0]; t10 = src[(size_t)y0 * w + (uint32_t)x1]; t01 = src[(size_t)y1 * w + (uint32_t)x0]; t11 = src[(size_t)y1 * w + (uint32_t)x1];
            for (c = 0; c < 4; c++) {      /* ARGB word -> bytes R G B A in memory order, channel by channel (colour is not premultiplied, as the chip filters it) */
                int sh = c == 0 ? 16 : c == 1 ? 8 : c == 2 ? 0 : 24;
                float a = (float)((t00 >> sh) & 255u) * (1.0f - tx) + (float)((t10 >> sh) & 255u) * tx, b = (float)((t01 >> sh) & 255u) * (1.0f - tx) + (float)((t11 >> sh) & 255u) * tx;
                float r = a * (1.0f - ty) + b * ty + 0.5f; o[c] = (unsigned char)(r > 255.0f ? 255.0f : r);
            }
        }
    }
    free(src);
    g_evict_used = 0;
    v = slot_alloc(vkey, vw, vh, tex_align(vw * vh * 4u));
    if (!v) { free(dst); base->var_fail = 1; return 0; }
    if (g_evict_used) mach64_flush_batch(ctx);
    cpu_free(v);
    v->hwfmt = 6u; v->bpt = 4u; v->texobj = 0; v->tick = ++g_tick; slot_stamp(v); v->has_alpha = 1u; v->nlevels = 1; v->clamp_s = base->clamp_s; v->clamp_t = base->clamp_t;
    v->noinset = base->noinset; v->bilinear_mag = base->bilinear_mag; v->bilinear_min = base->bilinear_min; v->min_filter = base->min_filter; v->mipmapped = 0u; v->soft_alpha = 0u; v->var_fail = 1u;
    v->wscale[0] = base->wscale[0]; v->wscale[1] = base->wscale[1]; v->wbias[0] = base->wbias[0]; v->wbias[1] = base->wbias[1];
    v->lvl_off[0] = v->off; v->lvl_w[0] = vw; v->lvl_h[0] = vh;
    if (!tex_upload_image(v->off, vw, vh, dst, 0x1908u, 0x1401u, 4u, 6u)) { free(dst); v->rsize = 0; base->var_fail = 1; return 0; }
    free(dst);
    v->h1 = base->h1; v->h2 = base->h2; v->hlen = F;
    ((mach64_priv *)p)->dirty |= MACH64_DIRTY_STATE;      /* the upload's 2D blit clobbers engine state */
    return v;
}

/* Does mach64_tex_select_lod give the same answer for every triangle with the bound texture (no mip levels, one filter, no upsampled variant)? */
int mach64_tex_lod_fixed(gld_context *ctx)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    const mach64_tex_slot *sl = (const mach64_tex_slot *)p->tex_slot;
    if (!sl || !p->hw.textured || sl->nlevels < 1) return 1;
    if (sl->mipmapped || (sl->bilinear_min != 0) != (sl->bilinear_mag != 0)) return 0;
    return !(p->var_ok && sl->soft_alpha && !sl->var_fail && sl->bilinear_mag && sl->nlevels == 1 && sl->texobj);
}
void mach64_tex_select_lod(gld_context *ctx, float pix_area, float uv_area)
{
    mach64_priv *p = MACH64_PRIV(ctx);
    const mach64_tex_slot *sl = (const mach64_tex_slot *)p->tex_slot;
    m64_state *st = &p->hw;
    int lvl = 0, bil;
    uint32_t nsc, wl, hl;
    if (!sl || !st->textured || sl->nlevels < 1) return;
    if (pix_area < 0.0f) pix_area = -pix_area;
    if (uv_area  < 0.0f) uv_area  = -uv_area;
    bil = sl->bilinear_mag != 0;
    if (pix_area > 1e-3f && uv_area > 1e-12f) {
        float texels = uv_area * (float)sl->lvl_w[0] * (float)sl->lvl_h[0];
        if (p->var_ok && sl->soft_alpha && !sl->var_fail && sl->bilinear_mag && sl->nlevels == 1 && sl->texobj && pix_area >= 3.0f * texels) {      /* magnified at least ~1.7x linear, bilinear requested, soft alpha blended by its alpha */
            static int off = -1; if (off < 0) off = getenv("RAGE_NO_UPSAMPLE") ? 1 : 0;
            if (!off) {
                uint32_t F = pix_area >= 6.0f * texels ? 4u : 2u;
                while (F > 1u && (sl->lvl_w[0] * F > 256u || sl->lvl_h[0] * F > 256u || sl->lvl_w[0] * F * sl->lvl_h[0] * F > 32768u)) F >>= 1;
                if (F > 1u) {
                    mach64_tex_slot *vs = tex_variant(ctx, (mach64_tex_slot *)sl, F);
                    if (vs && vs->lvl_off[0]) {
                        uint32_t vw = vs->lvl_w[0], vh = vs->lvl_h[0], vl = ilog2u(vw), vhl = ilog2u(vh);
                        vs->tick = ++g_tick; slot_stamp(vs);
                        if (p->tex_lvl != 100 || st->tex_0_off != vs->lvl_off[0]) {
                            p->tex_lvl = 100; p->tex_off = vs->lvl_off[0]; p->tex_w = vw; p->tex_h = vh;
                            st->tex_0_off = vs->lvl_off[0]; st->tex_size_pitch = (vl << 0) | ((vl > vhl ? vl : vhl) << 4) | (vhl << 8); st->tex_maxlog2 = (int)(vl > vhl ? vl : vhl);
                            p->dirty |= MACH64_DIRTY_STATE;
                        }
                        return;
                    }
                }
            }
        }             /* ratio = texels / pix_area (texels per pixel, area): compared by multiplying, no fdivs */
        if (texels > pix_area) {                                                         /* minified: lod = 0.5*log2(ratio) */
            float lod = 0.0f, lim = pix_area;
            while (texels >= 4.0f * lim && lod < 12.0f) { lim *= 4.0f; lod += 1.0f; }   /* whole levels */
            if (texels >= 2.0f * lim) { lod += 1.0f; }                                   /* round: 0.5*log2(2..4) is >= 0.5 */
            if (sl->mipmapped) { lvl = (int)lod; if (lvl >= sl->nlevels) lvl = sl->nlevels - 1; }
            bil = sl->bilinear_min != 0;
        }
    }
    if (sl->mipmapped) {   /* GL_TEXTURE_LOD_BIAS, in whole levels (both signs; the hardware path only has sharper-than-neutral) */
        float lb = mach64_lod_bias(ctx);
        int ib = (int)(lb + (lb >= 0.0f ? 0.5f : -0.5f));
        lvl += ib; if (lvl < 0) lvl = 0; if (lvl >= sl->nlevels) lvl = sl->nlevels - 1;
    }
    nsc = (st->tex_scale_3d & ~0x02000000u) | (bil ? 0x02000000u : 0u);
    if (lvl == p->tex_lvl && nsc == st->tex_scale_3d) return;
    {   uint32_t w = sl->lvl_w[lvl], h = sl->lvl_h[lvl], off = sl->lvl_off[lvl];
        if (!w || !h || !off) return;                       /* level never uploaded: stay on the current one */
        p->tex_lvl = lvl; p->tex_off = off; p->tex_w = (int)w; p->tex_h = (int)h;
        wl = ilog2u(w); hl = ilog2u(h);
        st->tex_0_off      = off;
        st->tex_size_pitch = (wl << 0) | ((wl > hl ? wl : hl) << 4) | (hl << 8);
        st->tex_maxlog2    = (int)(wl > hl ? wl : hl);
        st->tex_scale_3d   = nsc;
        p->dirty |= MACH64_DIRTY_STATE;
    }
}


/* ---- CPU texturing support (gld_stencil.c's compositing rasteriser) ------------------------------------------------------------------------------------------ */
#define ENV_REPLACE 0x1e01u
#define ENV_MODULATE 0x2100u
#define ENV_DECAL 0x2101u
#define ENV_BLEND 0x0be2u
#define ENV_ADD 0x0104u
#define ENV_COMBINE 0x8570u
/* Does the bound texture environment need the CPU?  gli words of unit 0 (see docs): mode 0x674c >> 16; combine: rgb func 0x6750 hi, alpha func lo, sources 0x6754/58/5c, operands 0x6760/64/68, scales 0x676c/0x6770. */
int mach64_env_needs_cpu(uint32_t gli)
{
    const uint32_t *w = (const uint32_t *)(uintptr_t)gli;
    uint32_t en = w[0x6748 / 4], mode = w[0x674c / 4] >> 16;
    if (!(en & (GLI_TEXANY_BITS | GLI_TEX3D_BIT))) return 0;
    if (w[(0x6748 + GLI_UNIT_STRIDE) / 4] & GLI_TEXANY_BITS) {              /* two units: one-pass hardware compositing, unless unit 1's COMBINE names a texture unit (crossbar) */
        const uint32_t *u1 = w + (GLI_UNIT_STRIDE / 4); uint32_t k, sr[6];
        if ((w[0x674c / 4 + GLI_UNIT_STRIDE / 4] >> 16) != ENV_COMBINE) return 0;
        sr[0] = u1[0x6754 / 4] >> 16; sr[1] = u1[0x6754 / 4] & 0xffffu; sr[2] = u1[0x6758 / 4] >> 16; sr[3] = u1[0x6758 / 4] & 0xffffu; sr[4] = u1[0x675c / 4] >> 16; sr[5] = u1[0x675c / 4] & 0xffffu;
        for (k = 0; k < 6; k++) if (sr[k] == 0x84c0u || sr[k] == 0x84c1u) return 1;
        return 0;
    }
    if (en & (GLI_TEXCUBE_BIT | GLI_TEX3D_BIT)) return 1;       /* off, or two units (one-pass hardware compositing) */
    if (mode == ENV_BLEND) return 1;
    if (mode != ENV_COMBINE) return 0;
    {   uint32_t rf = w[0x6750 / 4] >> 16, af = w[0x6750 / 4] & 0xffffu;
        /* Quartz Extreme's single-unit layers are COMBINE MODULATE/MODULATE; the hardware path (light_fcn above) already draws them, so they need no CPU pass. */
        {   static int qhw = -1; if (qhw < 0) qhw = (access("/Library/RageProLT/qe-no-hw-combine", F_OK) != 0);   /* EXPERIMENT, off by default: the file sends QE's COMBINE MODULATE layers through the hardware path */
            if (qhw && rf == ENV_MODULATE && (af == ENV_MODULATE || af == ENV_REPLACE)) return 0; }
        /* ADD_SIGNED (+ MODULATE/REPLACE alpha) has no exact hardware form: the chip approximates it (Sonic R's overbright path).  Exact needs the CPU compositor, which costs a
         * kernel round trip per triangle: Sonic R's title screen crawled with it (measured Nov 25), so the hardware approximation is the DEFAULT.
         * RAGE_ADD_SIGNED=exact in the environment (read once per process) selects exact CPU compositing; -DGLD_EXACT_ADD_SIGNED makes that the build default. */
        static int fast = -1;
        if (fast < 0) { const char *e = getenv("RAGE_ADD_SIGNED");
#ifdef GLD_EXACT_ADD_SIGNED
            fast = e && (e[0] == 'f' || e[0] == 'F' || e[0] == 'h' || e[0] == 'H' || e[0] == 'a' || e[0] == 'A');
#else
            fast = !(e && (e[0] == 'e' || e[0] == 'E'));
#endif
        }
        if (fast && rf == 0x8574u && (af == ENV_MODULATE || af == ENV_REPLACE)) return 0;
        (void)af; (void)rf;
        return 1;
    }
}
static uint32_t fl_to_q8(uint32_t bits) { float f; __builtin_memcpy(&f, &bits, 4); return f <= 0.0f ? 0u : f >= 16.0f ? 16u * 256u : (uint32_t)(f * 256.0f + 0.5f); }
static void cpu_decode(const mach64_tex_slot *sl, const unsigned char *raw, uint32_t n, uint32_t *out)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        uint32_t v, a = 255, r, g, b;
        switch (sl->hwfmt) {
        case 4u:  v = ((uint32_t)raw[i*2] << 8) | raw[i*2+1]; r = (v >> 11) & 31u; g = (v >> 5) & 63u; b = v & 31u; r = (r << 3) | (r >> 2); g = (g << 2) | (g >> 4); b = (b << 3) | (b >> 2); break;
        case 15u: v = ((uint32_t)raw[i*2] << 8) | raw[i*2+1]; a = ((v >> 12) & 15u) * 17u; r = ((v >> 8) & 15u) * 17u; g = ((v >> 4) & 15u) * 17u; b = (v & 15u) * 17u; break;
        case 3u:  v = ((uint32_t)raw[i*2] << 8) | raw[i*2+1]; a = (v & 0x8000u) ? 255u : 0u; r = (v >> 10) & 31u; g = (v >> 5) & 31u; b = v & 31u; r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2); break;
        case 7u:  v = raw[i]; r = (v >> 5) & 7u; g = (v >> 2) & 7u; b = v & 3u; r = (r << 5) | (r << 2) | (r >> 1); g = (g << 5) | (g << 2) | (g >> 1); b = b * 85u; break;   /* RGB332, exact replication */
        case 2u:  v = sl->pal[raw[i]]; r = (v >> 11) & 31u; g = (v >> 5) & 63u; b = v & 31u; r = (r << 3) | (r >> 2); g = (g << 2) | (g >> 4); b = (b << 3) | (b >> 2); break;   /* colour index: through the slot's RGB565 palette */
        case 8u:  case 9u:  r = g = b = raw[i]; break;
        default:  v = ((uint32_t)raw[i*4] << 24) | ((uint32_t)raw[i*4+1] << 16) | ((uint32_t)raw[i*4+2] << 8) | raw[i*4+3]; out[i] = v; continue;
        }
        out[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
}
/* A colour-index level of one of the CPU-shaded kinds (cube map, 3D) goes through its table: tab[] = the table as ARGB8888 (white if there is none), *hash = its contents, for the
 * caches below.  Returns whether the table carries alpha. */
static int ci_argb_table(gld_context *ctx, const unsigned char *s, uint32_t tab[256], uint32_t *hash)
{
    unsigned char pl[1024]; uint32_t be = pal_info(ctx, s, pl, 0, 0), i, h2;
    if (!be) { memset(pl, 0xff, sizeof pl); be = 4u; }
    for (i = 0; i < 256u; i++) tab[i] = ((uint32_t)(be == 4u ? pl[i * 4u + 3u] : 0xffu) << 24) | ((uint32_t)pl[i * be] << 16) | ((uint32_t)pl[i * be + 1u] << 8) | pl[i * be + 2u];
    tex_hash((const unsigned char *)tab, 1024u, hash, &h2);
    g_ciw_many = 1;                                 /* nothing else would notice a table change: this bind is not memoised */
    return be == 4u;
}
static void tex_decode(uint32_t *out, uint32_t src, uint32_t n, uint32_t fmt, uint32_t type, const uint32_t *tab)
{
    const unsigned char *p = (const unsigned char *)(uintptr_t)src; uint32_t i;
    if (fmt == 0x1900u) for (i = 0; i < n; i++) out[i] = tab[p[i]];
    else for (i = 0; i < n; i++) out[i] = tex_texel_argb(p, i, (uint16_t)fmt, (uint16_t)type);
}
/* Cube map faces for the CPU shader: six ARGB images decoded from GLEngine's level records (state + 0x9c + face * 0x12c, level 0), cached until the texture is re-uploaded or deleted. */
static struct { uint32_t state; uint32_t *img[6]; int w, h, has_a; uint32_t pal_h; } g_cube;
static void cube_cache_drop(uint32_t state)
{
    int i;
    if (g_cube.state != state) return;
    for (i = 0; i < 6; i++) { free(g_cube.img[i]); g_cube.img[i] = 0; }
    g_cube.state = 0;
}
static int cube_env(gld_context *ctx, m64_cpuenv *o)
{
    int f; const unsigned char *s = (const unsigned char *)(uintptr_t)g_cube_state; uint32_t u = g_cpu_unit * GLI_UNIT_STRIDE, k; (void)ctx;
    uint32_t tab[256], pal_h = 0; int tab_a = 0;
    if (*(const uint16_t *)(s + 0x9c + 0x0c) == 0x1900u) tab_a = ci_argb_table(ctx, s, tab, &pal_h);
    if (g_cube.state != g_cube_state || g_cube.pal_h != pal_h) {
        uint32_t w, h, fmt, type;
        cube_cache_drop(g_cube.state);
        w = *(const uint16_t *)(s + 0x9c); h = *(const uint16_t *)(s + 0x9e); fmt = *(const uint16_t *)(s + 0x9c + 0x0c); type = *(const uint16_t *)(s + 0x9c + 0x0e);
        if (!w || !h) return 0;
        for (f = 0; f < 6; f++) {
            const unsigned char *r = s + 0x9c + (uint32_t)f * 0x12cu; uint32_t src = *(const uint32_t *)(r + 0x10), i, n = w * h;
            if (src < 0x10000u || src > M64_UADDR_MAX) { cube_cache_drop(g_cube_state); g_cube.state = g_cube_state; for (i = 0; i < 6; i++) { free(g_cube.img[i]); g_cube.img[i] = 0; } g_cube.state = 0; return 0; }
            g_cube.img[f] = (uint32_t *)malloc((size_t)n * 4u);
            if (!g_cube.img[f]) { for (i = 0; i < 6; i++) { free(g_cube.img[i]); g_cube.img[i] = 0; } return 0; }
            tex_decode(g_cube.img[f], src, n, fmt, type, tab);
        }
        g_cube.state = g_cube_state; g_cube.w = (int)w; g_cube.h = (int)h; g_cube.pal_h = pal_h; g_cube.has_a = tab_a || (fmt == 0x1908u || fmt == 0x1906u || fmt == 0x190Au || fmt == 0x8049u);
    }
    o->cube = 1; for (f = 0; f < 6; f++) o->face[f] = g_cube.img[f];
    o->img = g_cube.img[0]; o->w = g_cube.w; o->h = g_cube.h; o->wsh = (int)ilog2u((uint32_t)o->w); o->clamp_s = o->clamp_t = 1; o->has_a = g_cube.has_a;
    o->bil = *(const uint16_t *)(s + 0x18) == 0x2601u;
    o->mode = mach64_gli_u32(ctx, GLI_TEX_ENV_MODE + u) >> 16;
    { uint32_t a = mach64_gli_u32(ctx, 0x6750u + u); o->rgbf = a >> 16; o->alf = a & 0xffffu; }
    { uint32_t a = mach64_gli_u32(ctx, 0x6754u + u), b = mach64_gli_u32(ctx, 0x6758u + u), c = mach64_gli_u32(ctx, 0x675cu + u);
      o->src[0] = a >> 16; o->src[1] = a & 0xffffu; o->src[2] = b >> 16; o->asrc[0] = b & 0xffffu; o->asrc[1] = c >> 16; o->asrc[2] = c & 0xffffu; }
    { uint32_t a = mach64_gli_u32(ctx, 0x6760u + u), b = mach64_gli_u32(ctx, 0x6764u + u), c = mach64_gli_u32(ctx, 0x6768u + u);
      o->op[0] = a >> 16; o->op[1] = a & 0xffffu; o->op[2] = b >> 16; o->aop[0] = b & 0xffffu; o->aop[1] = c >> 16; o->aop[2] = c & 0xffffu; }
    o->rscale = (int)((fl_to_q8(mach64_gli_u32(ctx, 0x676cu + u)) + 128u) >> 8); o->ascale = (int)((fl_to_q8(mach64_gli_u32(ctx, 0x6770u + u)) + 128u) >> 8);
    if (o->rscale < 1) o->rscale = 1; if (o->ascale < 1) o->ascale = 1;
    for (k = 0; k < 4; k++) { uint32_t q = fl_to_q8(mach64_gli_u32(ctx, 0x6738u + u + k * 4u)); o->ec[k] = (int)(q > 255u ? 255u : q); }
    return 1;
}

/* 3D texture for the CPU shader: GLEngine's level-0 volume image (state + 0x9c: w, h, depth u16 at +0, +2, +4; format/type at +0xc/+0xe; source pointer +0x10, slices of w*h texels
 * one after another) decoded to ARGB8888 and cached until the texture is re-uploaded or deleted.  Wrap S/T = the halves of the word at state+0x10, wrap R = the high half of the
 * word at state+0x14 (glTexParameter 0x8072 stores at texobj+0x38 = state+0x14, GLEngine 0x4922c); 0x2900 GL_CLAMP and 0x812f CLAMP_TO_EDGE clamp, anything else repeats. */
static struct { uint32_t state; uint32_t *img; int w, h, d, has_a; uint32_t pal_h; } g_vol;
static void vol_cache_drop(uint32_t state)
{
    if (g_vol.state != state || !state) return;
    free(g_vol.img); g_vol.img = 0; g_vol.state = 0;
}
static int vol_env(gld_context *ctx, m64_cpuenv *o)
{
    const unsigned char *s = (const unsigned char *)(uintptr_t)g_vol_state; uint32_t u = g_cpu_unit * GLI_UNIT_STRIDE, k; uint32_t ws, wt, wr;
    uint32_t tab[256], pal_h = 0; int tab_a = 0;
    if (*(const uint16_t *)(s + 0x9c + 0x0c) == 0x1900u) tab_a = ci_argb_table(ctx, s, tab, &pal_h);
    if (g_vol.state != g_vol_state || g_vol.pal_h != pal_h) {
        uint32_t w = *(const uint16_t *)(s + 0x9c), h = *(const uint16_t *)(s + 0x9e), d = *(const uint16_t *)(s + 0x9c + 4), fmt = *(const uint16_t *)(s + 0x9c + 0x0c), type = *(const uint16_t *)(s + 0x9c + 0x0e);
        uint32_t src = *(const uint32_t *)(s + 0x9c + 0x10), n = w * h * d;
        vol_cache_drop(g_vol.state);
        if (!w || !h || !d || src < 0x10000u || src > M64_UADDR_MAX || n > (1u << 24)) return 0;
        g_vol.img = (uint32_t *)malloc((size_t)n * 4u);
        if (!g_vol.img) return 0;
        tex_decode(g_vol.img, src, n, fmt, type, tab);
        g_vol.state = g_vol_state; g_vol.w = (int)w; g_vol.h = (int)h; g_vol.d = (int)d; g_vol.pal_h = pal_h; g_vol.has_a = tab_a || (fmt == 0x1908u || fmt == 0x1906u || fmt == 0x190Au || fmt == 0x8049u);
    }
    ws = *(const uint16_t *)(s + 0x10); wt = *(const uint16_t *)(s + 0x12); wr = *(const uint16_t *)(s + 0x14);
    o->vol = 1; o->vimg = g_vol.img; o->w = g_vol.w; o->h = g_vol.h; o->depth = g_vol.d; o->img = g_vol.img; o->has_a = g_vol.has_a;
    o->clamp_s = (ws == 0x2900u || ws == 0x812fu); o->clamp_t = (wt == 0x2900u || wt == 0x812fu); o->clamp_r = (wr == 0x2900u || wr == 0x812fu);
    o->bil = *(const uint16_t *)(s + 0x18) == 0x2601u;
    o->mode = mach64_gli_u32(ctx, GLI_TEX_ENV_MODE + u) >> 16;
    { uint32_t a = mach64_gli_u32(ctx, 0x6750u + u); o->rgbf = a >> 16; o->alf = a & 0xffffu; }
    { uint32_t a = mach64_gli_u32(ctx, 0x6754u + u), b = mach64_gli_u32(ctx, 0x6758u + u), c = mach64_gli_u32(ctx, 0x675cu + u);
      o->src[0] = a >> 16; o->src[1] = a & 0xffffu; o->src[2] = b >> 16; o->asrc[0] = b & 0xffffu; o->asrc[1] = c >> 16; o->asrc[2] = c & 0xffffu; }
    { uint32_t a = mach64_gli_u32(ctx, 0x6760u + u), b = mach64_gli_u32(ctx, 0x6764u + u), c = mach64_gli_u32(ctx, 0x6768u + u);
      o->op[0] = a >> 16; o->op[1] = a & 0xffffu; o->op[2] = b >> 16; o->aop[0] = b & 0xffffu; o->aop[1] = c >> 16; o->aop[2] = c & 0xffffu; }
    o->rscale = (int)((fl_to_q8(mach64_gli_u32(ctx, 0x676cu + u)) + 128u) >> 8); o->ascale = (int)((fl_to_q8(mach64_gli_u32(ctx, 0x6770u + u)) + 128u) >> 8);
    if (o->rscale < 1) o->rscale = 1; if (o->ascale < 1) o->ascale = 1;
    for (k = 0; k < 4; k++) { uint32_t q = fl_to_q8(mach64_gli_u32(ctx, 0x6738u + u + k * 4u)); o->ec[k] = (int)(q > 255u ? 255u : q); }
    return 1;
}
/* Fill *o for the CPU rasteriser: the bound texture's level 0 as ARGB8888 and the environment.  Returns 0 if the texture cannot be sampled on the CPU. */
/* Decode level `lv` of a resident texture from VRAM into a malloc'd ARGB8888 image (0 on failure). */
static uint32_t *cpu_level(mach64_priv *p, const mach64_tex_slot *sl, uint32_t lv)
{
    uint32_t w = sl->lvl_w[lv], h = sl->lvl_h[lv], n = w * h, bytes = (n * sl->bpt + 3u) & ~3u, done = 0; unsigned char *raw; uint32_t *out; int rc = 0;
    if (!w || !h || !sl->bpt) return 0;
    raw = (unsigned char *)malloc(bytes); out = (uint32_t *)malloc((size_t)n * 4u);
    if (!raw || !out) { free(raw); free(out); return 0; }
    while (done < bytes && !rc) { uint32_t c = bytes - done; if (c > 0x80000u) c = 0x80000u; rc = rgb_readback2(&p->rb, sl->lvl_off[lv] + done, raw + done, c, sl->bpt == 4u ? 2u : sl->bpt == 2u ? 1u : 0u); done += c; }
    if (rc) { free(raw); free(out); return 0; }
    cpu_decode(sl, raw, n, out); free(raw);
    return out;
}
static int slot_env(gld_context *ctx, mach64_tex_slot *sl, uint32_t u, m64_cpuenv *o)
{
    mach64_priv *p = MACH64_PRIV(ctx); uint32_t k;
    memset(o, 0, sizeof *o);
    if (!sl || (!sl->rsize && !sl->cpu_only)) return 0;
    if (sl->hwfmt == 11u || sl->hwfmt == 12u) return 0;
    if (!sl->cpu) {
        uint32_t w = sl->lvl_w[0], h = sl->lvl_h[0];
        if (!w || !h || !sl->bpt) return 0;
        mach64_flush_batch(ctx);
        sl->cpu = cpu_level(p, sl, 0);
        if (!sl->cpu) return 0;
    }
    o->nlev = 1; o->limg[0] = sl->cpu; o->lw[0] = (int)sl->lvl_w[0]; o->lh[0] = (int)sl->lvl_h[0];
    if (sl->mipmapped && sl->nlevels > 1) {                          /* the whole chain, so the rasteriser can pick a level per triangle */
        int k;
        for (k = 1; k < sl->nlevels && k < 12; k++) {
            if (!sl->cpul[k]) sl->cpul[k] = cpu_level(p, sl, (uint32_t)k);
            if (!sl->cpul[k]) break;
            o->limg[k] = sl->cpul[k]; o->lw[k] = (int)sl->lvl_w[k]; o->lh[k] = (int)sl->lvl_h[k]; o->nlev = k + 1;
        }
    }
    o->img = sl->cpu; o->w = (int)sl->lvl_w[0]; o->h = (int)sl->lvl_h[0]; o->wsh = (int)ilog2u((uint32_t)o->w); o->clamp_s = (int)sl->clamp_s; o->clamp_t = (int)sl->clamp_t; o->bil = (int)sl->bilinear_mag; o->bsel = 1; o->bil_mag = (int)sl->bilinear_mag; o->bil_min = (int)sl->bilinear_min; o->has_a = (int)sl->has_alpha;
    o->mode = mach64_gli_u32(ctx, GLI_TEX_ENV_MODE + u) >> 16;
    { uint32_t f = mach64_gli_u32(ctx, 0x6750u + u); o->rgbf = f >> 16; o->alf = f & 0xffffu; }
    { uint32_t a = mach64_gli_u32(ctx, 0x6754u + u), b = mach64_gli_u32(ctx, 0x6758u + u), c = mach64_gli_u32(ctx, 0x675cu + u);
      o->src[0] = a >> 16; o->src[1] = a & 0xffffu; o->src[2] = b >> 16; o->asrc[0] = b & 0xffffu; o->asrc[1] = c >> 16; o->asrc[2] = c & 0xffffu; }
    { uint32_t a = mach64_gli_u32(ctx, 0x6760u + u), b = mach64_gli_u32(ctx, 0x6764u + u), c = mach64_gli_u32(ctx, 0x6768u + u);
      o->op[0] = a >> 16; o->op[1] = a & 0xffffu; o->op[2] = b >> 16; o->aop[0] = b & 0xffffu; o->aop[1] = c >> 16; o->aop[2] = c & 0xffffu; }
    o->rscale = (int)((fl_to_q8(mach64_gli_u32(ctx, 0x676cu + u)) + 128u) >> 8); o->ascale = (int)((fl_to_q8(mach64_gli_u32(ctx, 0x6770u + u)) + 128u) >> 8);
    if (o->rscale < 1) o->rscale = 1; if (o->ascale < 1) o->ascale = 1;
    for (k = 0; k < 4; k++) { uint32_t q = fl_to_q8(mach64_gli_u32(ctx, 0x6738u + u + k * 4u)); o->ec[k] = (int)(q > 255u ? 255u : q); }
    return 1;
}
static m64_cpuenv g_env2;      /* unit 1 of a two-unit CPU composite (single render thread) */
int mach64_cpu_env(gld_context *ctx, m64_cpuenv *o)
{
    mach64_tex_slot *sl = g_cpu_slot; uint32_t u = g_cpu_unit * GLI_UNIT_STRIDE;
    memset(o, 0, sizeof *o);
    if (g_cube_state) return cube_env(ctx, o);
    if (g_vol_state) return vol_env(ctx, o);
    if (!sl) return 0;
    if (g_cpu_multi) {                                    /* only reached for crossbar: unit 0 and unit 1 are both sampled and combined here */
        mach64_tex_slot *s2 = g_cpu_slot2;
        if (!s2 || g_cpu_unit != 0) return 0;
        if (!slot_env(ctx, s2, GLI_UNIT_STRIDE, &g_env2)) return 0;
        if (!slot_env(ctx, sl, u, o)) return 0;
        o->e2 = &g_env2; return 1;
    }
    return slot_env(ctx, sl, u, o);
}

/* glCopyTexSubImage (dispatch slot 0x74; reference glCopyTexSubImage_impl(ctx, texobj, face, level, xoff, yoff, zoff, srcx, srcy, w, h)): copy a rectangle of the colour buffer into a
 * level of the texture.  The rectangle is written into GLEngine's own image of that level (so the texture survives eviction and glGetTexImage) in its stored format, and the texture
 * is queued for re-upload.  GL_RGB / GL_RGBA / GL_LUMINANCE with GL_UNSIGNED_BYTE levels; other formats are left alone. */
int mach64_copy_tex_sub(gld_context *ctx, void *texobj, int face, uint32_t level, uint32_t xoff, uint32_t yoff, int zoff, uint32_t srcx, uint32_t srcy, int w, int h)
{
    mach64_priv *p = MACH64_PRIV(ctx); const unsigned char *t = (const unsigned char *)texobj, *s, *r; uint32_t state, lw, lh, fmt, type, bpp, dst; int H, i, j, fr0, nr; void *cbw;
    (void)face; (void)zoff;
    if (!p || !p->attached || !t || w <= 0 || h <= 0) return 0;
    state = *(const uint32_t *)(t + 0x30);
    if (state < 0x10000u || state > M64_UADDR_MAX) return 0;
    s = (const unsigned char *)(uintptr_t)state; r = s + 0x9c + ((uint32_t)s[0x5e] + level) * 0x14;
    lw = *(const uint16_t *)(r + 0); lh = *(const uint16_t *)(r + 2); fmt = *(const uint16_t *)(r + 0x0c); type = *(const uint16_t *)(r + 0x0e); dst = *(const uint32_t *)(r + 0x10);
    if (!lw || !lh || dst < 0x10000u || dst > M64_UADDR_MAX || type != 0x1401u) return 0;
    bpp = fmt == 0x1907u ? 3u : fmt == 0x1908u ? 4u : fmt == 0x1909u ? 1u : 0u;
    if (!bpp) return 0;
    if (xoff + (uint32_t)w > lw || yoff + (uint32_t)h > lh) return 0;
    H = (int)p->rb.h;
    mach64_flush_batch(ctx);
    fr0 = H - (int)(srcy + (uint32_t)h); nr = h; if (fr0 < 0) { nr += fr0; fr0 = 0; }
    if (fr0 + nr > H) nr = H - fr0;
    if (nr <= 0 || !(cbw = mach64_cb_open(ctx, fr0, nr))) return 0;
    for (j = 0; j < h; j++) for (i = 0; i < w; i++) {
        int fbrow = H - 1 - (int)(srcy + (uint32_t)j); uint32_t pv; unsigned R, G, B; unsigned char *o;
        if (!mach64_cb_get(cbw, fbrow, (int)(srcx + (uint32_t)i), &pv)) continue;
        mach64_cb_unpack(ctx, pv, &R, &G, &B);
        o = (unsigned char *)(uintptr_t)dst + ((size_t)(yoff + (uint32_t)j) * lw + xoff + (uint32_t)i) * bpp;
        if (bpp == 1u) o[0] = (unsigned char)R; else { o[0] = (unsigned char)R; o[1] = (unsigned char)G; o[2] = (unsigned char)B; if (bpp == 4u) o[3] = 255; }
    }
    mach64_cb_close(ctx, cbw, 0);
    mach64_texture_dirtied((void *)ctx, texobj);
    return 0;
}

/* ---- reclaim replay API (called by mach64_flush_batch) ---- */
int mach64_tex_replay_pending(const rgb_t *rb) { uint32_t i; for (i = 0; i < g_replay_n; i++) if (g_replay[i].rb == rb) return 1; return 0; }
void mach64_tex_replay_drop(const rgb_t *rb)
{
    uint32_t i, w = 0;
    for (i = 0; i < g_replay_n; i++) if (g_replay[i].rb != rb) g_replay[w++] = g_replay[i];
    g_replay_n = w;
}
void mach64_tex_note_batch_refs(rgb_t *rb) { tex_refresh(rb, 0); }
/* The texture block holding `off` for this context. */
int mach64_tex_at(const rgb_t *rb, uint32_t off, uint32_t *key, uint32_t *start, uint32_t *len)
{
    int i;
    for (i = 0; i < MACH64_TEX_SLOTS; i++) {
        const mach64_tex_slot *s = &g_slots[i];
        if (s->key && s->owner == rb && s->rsize && off >= s->off && off - s->off < s->rsize) { *key = s->key; *start = s->off; *len = s->rsize; return 1; }
    }
    return 0;
}
/* Split submit: make one segment's texture resident (it is the only one this submit needs) and describe where it is now.  0 = done. */
int mach64_tex_seg_restore(gld_context *ctx, rgb_t *rb, uint32_t key, uint32_t off, uint32_t len, rgb_remap *map)
{
    mach64_tex_slot *s = slot_find(key);
    if (s && (!s->rsize || s->owner != rb) && s->texobj) { if (s->cpu_only) s->hlen = 0;      /* an earlier refusal: defeat the unchanged-upload shortcut */
        mach64_upload_core(ctx, s->texobj); s = slot_find(key); }
    if (!s || s->rsize != len || s->owner != rb) return -1;
    slot_stamp(s);                                 /* a loss before the submit is noticed again */
    map->lo = off; map->len = len; map->key = key; map->delta = s->off - off; map->unbind = 0;
    return 0;
}
/* Blocks moved or were freed behind the draw path's back: the next draw binds again. */
void mach64_tex_evicted_hint(void) { g_moved++; }
/* bind_texture stamps the slots it binds with the batch generation, but mach64_hw_tri may flush (buffer full, or the sampler setup changed) between the bind and the draw, which moves the generation on:
 * the draw then lands in a batch whose generation the slot does not carry, and a reclaim of that slot would not be recorded for replay.  hw_tri restamps after such a flush. */
void mach64_tex_restamp(void) { int b; for (b = 0; b < 2; b++) if (g_bound_slot[b] && g_bound_slot[b]->key) slot_stamp(g_bound_slot[b]); if (g_cpu_slot) slot_stamp(g_cpu_slot); if (g_cpu_slot2) slot_stamp(g_cpu_slot2); }
/* Re-upload every texture the pending batch lost to a reclaim and describe where it went.  Slots the batch refers to are pinned for the duration: the batch is not flushed while we
 * upload (mach64_flush_batch is a no-op during a replay), so no eviction may touch a block it still reads.  A texture that cannot come back in the same hardware format and size
 * (heap full, compact retry) is unbound instead: the batch's state words describe the old layout. */
uint32_t mach64_tex_replay_prepare(gld_context *ctx, rgb_t *rb, rgb_remap *map, uint32_t maxmap, uint32_t nprev)
{
    uint32_t n = nprev, guard = 0, j2; int i;
    for (i = 0; i < MACH64_TEX_SLOTS; i++) if (g_slots[i].key && g_slots[i].owner == rb && g_slots[i].gen == rb->bgen && !g_slots[i].pinned) g_slots[i].pinned = rb->bgen;
    for (;;) {
        replay_ent e; uint32_t j; mach64_tex_slot *s;
        for (j = 0; j < g_replay_n; j++) if (g_replay[j].rb == rb) break;
        if (j == g_replay_n || guard++ > 2u * REPLAY_MAX) break;
        e = g_replay[j]; g_replay[j] = g_replay[--g_replay_n];
        s = slot_find(e.key);
        if (s && (!s->rsize || s->owner != rb) && s->texobj) { mach64_upload_core(ctx, s->texobj); s = slot_find(e.key); }
        for (j2 = 0; j2 < n; j2++) if (map[j2].key == e.key) break;      /* lost AGAIN after an earlier replay: the entry keeps the ORIGINAL offset.  By texture, not by offset: a re-upload can land in another lost texture's old block, and a batch names many blocks of one size */
        if (j2 == n) { if (n >= maxmap) { g_nreplay_lost++; continue; } map[n].lo = e.off; map[n].len = e.len; map[n].key = e.key; n++; }
        if (s && s->rsize == e.len && s->owner == rb && s->hwfmt == e.hwfmt && s->w == e.w && s->h == e.h) { map[j2].delta = s->off - map[j2].lo; map[j2].unbind = 0; slot_stamp(s); if (!s->pinned) s->pinned = rb->bgen; }   /* stamp: a further loss before the submit is recorded again; pin: a later re-upload of this replay must not evict it */
        else { map[j2].delta = 0; map[j2].unbind = 1; g_nreplay_lost++; }
    }
    for (i = 0; i < MACH64_TEX_SLOTS; i++) if (g_slots[i].pinned == rb->bgen) g_slots[i].pinned = 0;      /* only this replay's pins: another context's (nested) replay and the seed pool keep theirs */
    return n;
}
