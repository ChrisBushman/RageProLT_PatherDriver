/* gldriver/gld_sprites.c - sprite lists (RAGE_GL_SPRITES), a private door for 2D engines that draw thousands of 1:1 colour-index quads (OpenRCT2).
 *
 * The application sets its GL state exactly as for glDrawArrays, calls rageSpritesArm(list, n) and draws ONE quad (the first of the list) with GL.  The quad arrives here with
 * the right context and validated state; if that state is one a sprite list can express, the whole list is taken in its place and the quad is not drawn on its own.  Textures,
 * palettes, eviction and ordering stay the driver's: the list is submitted by mach64_flush_batch, and at most one of {packet batch, sprite list} is ever non-empty. */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include "gld.h"
#include "rage_abi.h"
#include "rage_sprites.h"

#define SPR_MAX    4096u                  /* sprites per submit */
#define SPR_STATES 96u                    /* distinct register states per submit */
typedef struct {
    uint32_t nstate, last;
    unsigned char head[sizeof(RageSpriteHdr) + SPR_STATES * sizeof(RageSpriteState)];   /* states are moved up against the sprites at submit */
    RageSprite s[SPR_MAX];
} spr_t;

static const RageGLSprite *g_list; static uint32_t g_n; static pthread_t g_thread; static int g_result;
int mach64_spr_armed;
extern int mach64_frame_pace;   /* rage_backend.c */
void rageFramePace(int on) { mach64_frame_pace = on != 0; }

void rageSpritesArm(const RageGLSprite *list, uint32_t n) { g_list = list; g_n = n; g_thread = pthread_self(); g_result = RAGE_SPRITES_UNSEEN; mach64_spr_armed = list && n; }
int  rageSpritesResult(void) { mach64_spr_armed = 0; g_list = 0; g_n = 0; return g_result; }

static RageSpriteState *states_of(spr_t *q) { return (RageSpriteState *)(q->head + sizeof(RageSpriteHdr)); }

void mach64_spr_submit(gld_context *ctx)
{
    mach64_priv *p = MACH64_PRIV(ctx); spr_t *q = (spr_t *)p->spr; uint32_t n = p->spr_n, sb, len; RageSpriteHdr h; unsigned char *blob; int tries, rc = 0;
    rgb_remap map[RGB_REMAP_MAX]; uint32_t nmap = 0;
    if (!q || !n) return;
    p->spr_n = 0;                                                    /* first: a re-upload below must not find the list pending */
    sb = q->nstate * (uint32_t)sizeof(RageSpriteState);
    blob = (unsigned char *)q->s - sb - sizeof h;
    memmove(blob + sizeof h, states_of(q), sb);
    h.nstate = q->nstate; h.nsprite = n; h.flags = RAGE_SPRITE_SHARED; h.pad = 0;
    memcpy(blob, &h, sizeof h);
    len = (uint32_t)sizeof h + sb + n * (uint32_t)sizeof(RageSprite);
    for (tries = 0; tries < 4; tries++) {
        rc = rgb_sprites(&p->rb, blob, len);
        if (!rc) break;
        /* refused: another context reclaimed texture blocks these states name.  Re-upload what was lost and rename the offsets, as for a packet batch. */
        {   uint32_t prev = nmap, i, k; RageSpriteState *st = (RageSpriteState *)(blob + sizeof h);
            mach64_tex_note_batch_refs(&p->rb);
            if (!mach64_tex_replay_pending(&p->rb)) break;
            p->in_replay = 1; nmap = mach64_tex_replay_prepare(ctx, &p->rb, map, RGB_REMAP_MAX, nmap); p->in_replay = 0;
            if (nmap <= prev) break;
            rgb_set_remap(&p->rb, map + prev, nmap - prev);
            for (i = 0; i < h.nstate; i++) for (k = 0; k < st[i].npairs; k++)
                if (st[i].pairs[2u * k] >= MACH64_TEX_0_OFF && st[i].pairs[2u * k] <= MACH64_TEX_0_OFF + 40u) st[i].pairs[2u * k + 1u] = rgb_remapped(&p->rb, st[i].pairs[2u * k + 1u]);
            rgb_set_remap(&p->rb, 0, 0);
        }
    }
    if (rc) { static int said; if (!said) { said = 1; fprintf(stderr, "ATIRagePro GL: sprite list refused (0x%x), %u sprites not drawn\n", rc, n); } }
    mach64_tex_replay_drop(&p->rb);
    q->nstate = 0; q->last = 0;
}

/* The register state of the current draw as a sprite state: what m64_emit_state would write, without the registers the kernel owns. */
static int state_now(mach64_priv *p, RageSpriteState *ss)
{
    uint32_t buf[192]; m64_cmdbuf cb;
    m64_cb_init(&cb, buf, 192);
    m64_emit_state(&cb, &p->hw);
    memset(ss, 0, sizeof *ss);
    return rgb_state_pairs(&p->rb, &cb, ss->pairs, RAGE_SPRITE_PAIRS, &ss->npairs, &ss->seed_off) && ss->seed_off;
}

static uint32_t fbits(float f) { uint32_t v; __builtin_memcpy(&v, &f, 4); return v; }

/* The armed list in place of the quad whose first vertex converted to v0.  0 = this state cannot be a sprite list (the caller draws the quad normally). */
int mach64_spr_take(gld_context *ctx, const m64_vertex *v0)
{
    mach64_priv *p = MACH64_PRIV(ctx); const m64_state *st = &p->hw; const RageGLSprite *l = g_list; uint32_t n = g_n, i, k, moved, ns; spr_t *q; RageSpriteState ss;
    int ox, oy; float ks, bs, kt, bt, e = 1.0f / 32768.0f;
    if (!pthread_equal(g_thread, pthread_self())) return 0;
    mach64_spr_armed = 0; g_result = RAGE_SPRITES_REFUSED;
    if (!p->attached || (p->rb.features & (RAGE_FBIT_SPRITES | RAGE_FBIT_TEXSTREAM)) != (RAGE_FBIT_SPRITES | RAGE_FBIT_TEXSTREAM)) return 0;
    if (!st->textured || st->tex_fmt != 2u || st->multitex || st->tex_mip || st->stipple || st->dp_fog_clr || (st->tex_scale_3d & (3u << 22)) /* REPLACE only */
        || (st->z_cntl & 1u) || p->zs_mode || p->query || mach64_tex_cpu2d || mach64_fog_pre || mach64_env_add || mach64_spec_mode || mach64_tex_cube) return 0;
    if (!p->spr) { p->spr = malloc(sizeof(spr_t)); if (!p->spr) return 0; ((spr_t *)p->spr)->nstate = 0; ((spr_t *)p->spr)->last = 0; }
    q = (spr_t *)p->spr;
    p->qe_dirty = 1;
    moved = mach64_tex_moved();
    mach64_frame_start(ctx);
    if (!p->attached) return 0;
    if (p->batch.n) { mach64_flush_batch(ctx); mach64_tex_restamp(); }
    if (moved != mach64_tex_moved()) { (void)mach64_bind_texture(ctx); mach64_tex_restamp(); }
    mach64_zs_note_hw(ctx);
    if (!state_now(p, &ss)) return 0;
    /* where GL put the first corner, in quarter pixels, against where the list says it is (display-surface origin and the like) */
    ox = (int16_t)(v0->x_y >> 16) - l[0].x0 * 4; oy = (int16_t)(v0->x_y & 0xffff) - l[0].y0 * 4;
    if (mach64_tex_noinset) { ks = 1.0f; bs = 0.0f; } else { ks = 1.0f - 2.0f * e; bs = e; }
    kt = ks; bt = bs;
    for (i = 0; i < n; ) {
        uint32_t room = SPR_MAX - p->spr_n;
        for (k = q->last; k < q->nstate && memcmp(&states_of(q)[k], &ss, sizeof ss); k++) { }
        if (k >= q->nstate) for (k = 0; k < q->nstate && memcmp(&states_of(q)[k], &ss, sizeof ss); k++) { }
        if (!room || (k == q->nstate && k == SPR_STATES)) { mach64_flush_batch(ctx); mach64_tex_restamp(); continue; }
        if (k == q->nstate) states_of(q)[q->nstate++] = ss;
        q->last = k; ns = n - i < room ? n - i : room;
        for (; ns; ns--, i++) {
            const RageGLSprite *g = &l[i]; RageSprite *r = &q->s[p->spr_n]; int x0 = g->x0 * 4 + ox, y0 = g->y0 * 4 + oy, x1 = g->x1 * 4 + ox, y1 = g->y1 * 4 + oy;
            if (g->x1 <= g->x0 || g->y1 <= g->y0) continue;
            r->xy0 = ((uint32_t)x0 << 16) | ((uint32_t)y0 & 0xffffu); r->xy1 = ((uint32_t)x1 << 16) | ((uint32_t)y1 & 0xffffu);
            r->s0 = fbits((g->s0 * mach64_tex_mscale[0] + mach64_tex_mbias[0]) * ks + bs); r->s1 = fbits((g->s1 * mach64_tex_mscale[0] + mach64_tex_mbias[0]) * ks + bs);
            r->t0 = fbits((g->t0 * mach64_tex_mscale[1] + mach64_tex_mbias[1]) * kt + bt); r->t1 = fbits((g->t1 * mach64_tex_mscale[1] + mach64_tex_mbias[1]) * kt + bt);
            r->ooa = fbits(1.0f / (float)((g->x1 - g->x0) * (g->y1 - g->y0))); r->state = k; p->spr_n++; p->triangles += 2;
        }
    }
    g_result = RAGE_SPRITES_DRAWN;
    return 1;
}
