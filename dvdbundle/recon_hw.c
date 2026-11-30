/* recon_hw.c - MPEG-2 picture reconstruction with the prediction done by the Rage LT Pro scaler pipe (milestone M2).
 *
 * Pipeline per decode pass (frame picture or one field):
 *   1. host: per macroblock the IDCT (recon.c rc_decode_block); intra macroblocks produce final pixels, inter macroblocks the residual as signed bytes
 *      (two's complement, clamped to -128..127) in a staging copy of the destination planes;
 *   2. the staging planes are uploaded into the destination frame in VRAM (a field: only its lines);
 *   3. one RAGE_GL_MC_BATCH adds the half-pel / bidirectional prediction of every inter block onto it: out = clip(prediction + residual).
 * Hardware behaviour (docs/re-notes/mc-experiment-plan.md): integer, h and v half-pel are MPEG-2 exact, hv half-pel rounds twice (+1 in ~35% of samples),
 * two-reference blocks average with (a+b+1)>>1.  The bit-exact alternative is the CPU path (recon.c), selected by the caller.
 * Integer only, no threads, no AltiVec. */
#include <stdlib.h>
#include <string.h>
#include "recon.h"
#include "sp.h"
#include "ragegl.h"
#include <stdio.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <stdarg.h>
#include <fcntl.h>
#include <unistd.h>

static int hwforce;
static void hwlog(const char *fmt, ...)            /* DVDSTUB_HWDBG=1: one line per batch into the bundle log */
{
    char buf[256], path[512]; const char *p = getenv("DVDSTUB_LOG"), *hm = getenv("HOME"); va_list ap; int fd, n;
    if (!hwforce && !getenv("DVDSTUB_HWDBG")) return;
    if (!p) { if (!hm) return; snprintf(path, sizeof path, "%s/dvdstub.log", hm); p = path; }
    fd = open(p, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    va_start(ap, fmt); n = vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    if (n > 0) write(fd, buf, n < (int)sizeof buf ? n : (int)sizeof buf - 1);
    close(fd);
}

#define NPHYS (RC_NBUF + 2)
#define LATCH_US 25000UL                 /* > one refresh period at 60 Hz: the flipped address has been latched by then */
#define POFF(h, i) ((h)->off[(h)->map[(i)]])
typedef struct {
    ragegl_t c;
    /* Picture buffers: the framework names RC_NBUF logical buffers; each is mapped to one of NPHYS physical VRAM sets.  A decode takes a FREE physical set (unmapped, not on
     * display, and off display for at least LATCH_US) so the scaler (which latches a flipped buffer address only at the next vertical blank) never reads a buffer the engine
     * or the upload is already writing: no copy and no wait in ShowMPBuffer. */
    uint32_t off[NPHYS][3];              /* VRAM offsets of the planes of each physical set */
    int map[RC_NBUF];                    /* logical buffer -> physical set */
    int nphys;                           /* physical sets allocated (RC_NBUF .. NPHYS; fewer spares = less protection) */
    int dispphys;                        /* physical set on display (-1: none or a private snapshot) */
    unsigned long gone_us[NPHYS];        /* when the overlay stopped showing the set (0 = never shown, ~0 = on display now) */
    unsigned char isB[RC_NBUF], blended[RC_NBUF];   /* picture in the logical buffer is B-only (never a reference) / already has the sub-picture blended in */
    struct PT { unsigned long n_bl, n_bl0, n_blruns, tb_dec, tb_pass, passes, us[4], cmds, cmd2, mbs, mb_res, mb_skip, mb_intra, bands, bands_dirty, nbands_run, tb_band, tb_memset, tb_stat, tb_rect, tb_emit, tb_store, tb_post, tb_bandgo, tb_fence, tb_clamp, units[3], units_res[3]; } pt[4];   /* DVDSTUB_TRACE: per picture type (1 I, 2 P, 3 B): passes, us host/upload/engine/fixups, commands, two-way commands, MBs, MBs with residual / skipped / intra, MB-row bands, bands with residual, per-plane units and units with residual */
    struct URect { int plane, x0, w, l0, rows, step; } *rect; int nrect, caprect, norect;   /* residual-bearing MB rectangles of the pass (DVDSTUB_FULLUPLOAD uploads whole planes instead) */
    int stage_dirty, stagecheck, stage_bad, prof, mcdma, bands, bandrows, scatter, bandovl, bandno, bandlog; unsigned long bl_up, bl_fl;   /* DVDSTUB_BANDS=N: P/B passes in N bands of MB rows, engine work of a band overlapping the host decode of the next (needs DVDSTUB_MCDMA) */
    RageBlit *bl; int nbl, capbl, noblit; int lastbl[3];   /* integer-pel copies of unchanged areas go to the 2D blit engine (DVDSTUB_NOBLIT disables); lastbl = index of the latest blit of each plane for run merging */
    unsigned long n_blit_units;
    int fullup;
    int gap;                                                /* DVDSTUB_GAP: MBs of gap bridged inside one upload rectangle (default 64 = whole MB-row bands) */
    int nowrite;                         /* DVDSTUB_NOWRITEMODE: always add (the pre-Nov-28 behaviour) */
    unsigned long n_acq_wait, us_acq_wait;
    unsigned long ms_cmds, ms_runs, ms_vruns;     /* DVDSTUB_MERGESTAT: commands, and commands left after merging x-adjacent / x- and y-adjacent identical-vector blocks */
    rc_u8 *stage[3];
    RageMcCmd *cmds; int ncmd, cap;
    RageMcCmd *pcmd; int pncmd, pcap; RageBlit *pbl; int pnbl, pbcap;   /* the parked previous band of the scatter pipeline */
    unsigned long n_batches, n_cmds, n_clamp, n_badvec, n_upload, n_unsup, n_fix;
    unsigned long us[5];                    /* microseconds: host (IDCT + staging + commands), upload, engine batches, fix-ups, sync */
    RageMcCmd *esc; int nesc, capesc; unsigned long n_esc;   /* blocks whose vectors leave the picture: predicted on the host with edge clamping */
    RageMcFix *fxbuf;
    int pipe;                           /* default on with the ring (DVDSTUB_NOPIPE=1: the banded pipeline of Nov 29): a pass is host decode, then residual upload, then ONE MC+blit stream that is kicked and NOT waited for; the excess fix-ups of the stream are applied lazily (fence_engine) */
    RageMcFix *dfix; int ndfix, capdfix;    /* fix-ups of the last kicked pass, applied after its stream finished */
    int inflight, kickphys;             /* a stream of the last pass may still run / the physical set it writes */
    struct Fix *fix; int nfix, capfix;      /* blocks whose residual exceeded the signed byte: corrected after the engine pass (see pass()) */
} Hw;


/* DVDSTUB_UDP=ip:port : one datagram per mark, so the last line the host received names the operation a frozen machine was in (files do not survive a hard freeze) */
static int mk_fd = -2; static struct sockaddr_in mk_to;
void rch_mark(const char *fmt, ...)
{
    char buf[200]; va_list ap; int n;
    if (mk_fd == -2) {
        const char *e = getenv("DVDSTUB_UDP"); char ip[64]; int port;
        mk_fd = -1;
        if (e && sscanf(e, "%63[^:]:%d", ip, &port) == 2) { mk_fd = socket(AF_INET, SOCK_DGRAM, 0); memset(&mk_to, 0, sizeof mk_to); mk_to.sin_family = AF_INET; mk_to.sin_port = htons((unsigned short)port); mk_to.sin_addr.s_addr = inet_addr(ip); }
    }
    if (mk_fd < 0) return;
    { struct timeval tv; gettimeofday(&tv, 0); n = snprintf(buf, sizeof buf, "%ld.%03d ", (long)(tv.tv_sec % 10000), (int)(tv.tv_usec / 1000)); }
    va_start(ap, fmt); n += vsnprintf(buf + n, sizeof buf - n, fmt, ap); va_end(ap);
    sendto(mk_fd, buf, n, 0, (struct sockaddr *)&mk_to, sizeof mk_to);
}
static inline unsigned long tbl(void) { unsigned long v; __asm__ volatile ("mftb %0" : "=r" (v)); return v; }
static unsigned long now_us(void) { struct timeval tv; gettimeofday(&tv, 0); return (unsigned long)tv.tv_sec * 1000000UL + (unsigned long)tv.tv_usec; }
typedef struct { int buf, par, mvx, mvy; } Ref;
struct Fix { int plane; unsigned off, step; rc_s16 ex[64]; };      /* off = byte offset of the block's first pixel in the plane, step = bytes between its lines */

static int be16s(const rc_u8 *p) { return (rc_s16)((p[0] << 8) | p[1]); }
static int clip8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
static int esc_all = -1;
static int half_trunc(int v) { return v / 2; }

int rch_init(Recon *rc)
{
    Hw *h = (Hw *)calloc(1, sizeof *h); int i, p;
    uint32_t sz[3];
    if (!h) return -1;
    if (ragegl_open(&h->c)) { free(h); return -2; }
    { const char *bs = getenv("DVDSTUB_BANDS"); h->bands = bs ? atoi(bs) : 4; if (h->bands < 1 || h->bands > 16) h->bands = 1; if (getenv("DVDSTUB_NOMCDMA")) h->bands = 1; }      /* default: 4 bands with the ring (DVDSTUB_NOMCDMA=1 or DVDSTUB_BANDS=1 turn it off) */
    h->mcdma = getenv("DVDSTUB_NOMCDMA") == 0; (void)ragegl_config(h->c, 11, h->mcdma);
    h->bandlog = getenv("DVDSTUB_BANDLOG") != 0; h->prof = getenv("DVDSTUB_TRACE") != 0; h->stagecheck = getenv("DVDSTUB_STAGECHECK") != 0; h->stage_dirty = 1;
    h->bandovl = getenv("DVDSTUB_NOBANDOVL") == 0;
    h->scatter = h->mcdma && h->bands > 1 && getenv("DVDSTUB_NOUPLOADDMA") == 0;      /* default on: residual rows by bus-master transfer (DVDSTUB_NOUPLOADDMA=1: CPU stores) */ (void)ragegl_config(h->c, 13, h->scatter);       /* bands after the first: residual rows by DMA while the engine runs the previous band */       /* MC / blit batches through the bus-master ring (asynchronous) */
    h->pipe = h->mcdma && getenv("DVDSTUB_NOPIPE") == 0; h->kickphys = -1;
    sz[0] = (uint32_t)rc->pitchY * (rc->hY + 3); sz[1] = sz[2] = (uint32_t)rc->pitchC * (rc->hC + 3);
    for (i = 0; i < RC_NBUF; i++) for (p = 0; p < 3; p++)
        if (ragegl_alloc(h->c, (sz[p] + 7) & ~7u, 8, &h->off[i][p])) goto fail;     /* the kext frees everything when the client closes */
    h->nphys = RC_NBUF;
    for (i = RC_NBUF; i < NPHYS; i++) {                                         /* spare sets (best effort: without them display falls back to private snapshots) */
        int ok = 1; for (p = 0; p < 3 && ok; p++) if (ragegl_alloc(h->c, (sz[p] + 7) & ~7u, 8, &h->off[i][p])) ok = 0;
        if (!ok) break;
        h->nphys = i + 1;
    }
    for (i = 0; i < RC_NBUF; i++) h->map[i] = i;
    h->dispphys = -1;
    h->nowrite = getenv("DVDSTUB_NOWRITEMODE") != 0; { const char *g = getenv("DVDSTUB_GAP"); h->gap = g ? atoi(g) : 64; } h->noblit = h->nowrite || getenv("DVDSTUB_NOBLIT") != 0; h->norect = h->nowrite || getenv("DVDSTUB_FULLUPLOAD") != 0;
    h->stage[0] = (rc_u8 *)malloc((size_t)rc->pitchY * (rc->hY + 3)); h->stage[1] = (rc_u8 *)malloc((size_t)rc->pitchC * (rc->hC + 3)); h->stage[2] = (rc_u8 *)malloc((size_t)rc->pitchC * (rc->hC + 3));
    h->cap = 8192; h->cmds = (RageMcCmd *)malloc(h->cap * sizeof(RageMcCmd)); h->pcap = 8192; h->pcmd = (RageMcCmd *)malloc(h->pcap * sizeof(RageMcCmd));
    if (!h->stage[0] || !h->stage[1] || !h->stage[2] || !h->cmds) goto fail;
    /* grey start, like the CPU path */
    for (p = 0; p < 3; p++) memset(h->stage[p], 128, p ? (size_t)rc->pitchC * rc->hC : (size_t)rc->pitchY * rc->hY);
    for (i = 0; i < h->nphys; i++) for (p = 0; p < 3; p++)
        ragegl_vwrite(h->c, h->off[i][p], h->stage[p], (uint32_t)((p ? (size_t)rc->pitchC * rc->hC : (size_t)rc->pitchY * rc->hY) & ~3u), 0);
    rc->hw = h;
    return 0;
fail:
    for (p = 0; p < 3; p++) free(h->stage[p]);
    free(h->cmds); free(h->pcmd); free(h->pbl); ragegl_close(h->c); free(h);
    return -3;
}

/* ---------------------------------------------------------------- display through the scaler overlay (docs/re-notes/overlay-yuv-plan.md)
 * Hardware mode: the picture planes already are in VRAM (same client), the overlay just points at them.
 * CPU mode: the host-side planes are uploaded into a two-set VRAM ring first.  Destination: the picture fitted into the display (square pixels), centred; integer math. */
typedef struct { ragegl_t c; uint32_t off[2][3]; int owns_client, on, cur, have_sets, nosnap, shown, gen_seen, flip_err; unsigned long n_show, us, ph[3], n_direct, n_snap, n_rescue; char path[2048]; int npath; unsigned long hs[1024][3]; int nhs; unsigned short sbn[4096]; unsigned char sbk[4096], sbp[4096]; int nsb; } Ov;   /* shown: decode buffer on display (0..RC_NBUF-1), 100+set for a private set, -1 none */   /* ph: copy, sub-picture blend, flip/on (us) */

/* The viewer's video surface (display pixels) clipped to the display, even x / width / height (the scaler's constraint); non-zero = nothing usable (outside the display or too small): keep the previous destination. */
static int ov_clip_target(Recon *rc, uint32_t dw, uint32_t dh, uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h)
{
    uint32_t tx = rc->tgt_x, ty = rc->tgt_y, tw = rc->tgt_w, th = rc->tgt_h;
    if (tx >= dw || ty >= dh || tw < 16 || th < 16) return -1;
    if (tx + tw > dw) tw = dw - tx;
    if (ty + th > dh) th = dh - ty;
    *x = tx & ~1u; *y = ty; *w = tw & ~1u; *h = th & ~1u;
    return (*w < 16 || *h < 16) ? -1 : 0;
}

static void ov_fit(Recon *rc, ragegl_t c, RageOvlYuv *a)
{
    uint32_t gen, dw, dh, pitch, bpp, base, w = (uint32_t)rc->w & ~1u, hh = (uint32_t)rc->h & ~1u, tw, th;
    if (ragegl_display(c, &gen, &dw, &dh, &pitch, &bpp, &base)) { dw = w; dh = hh; }
    tw = dw; th = hh * dw / w;
    if (th > dh) { th = dh; tw = w * dh / hh; }
    tw &= ~1u; th &= ~1u;
    a->srcW = (uint16_t)w; a->srcH = (uint16_t)hh; a->dstW = (uint16_t)tw; a->dstH = (uint16_t)th;
    a->dstX = (uint16_t)((dw - tw) / 2 & ~1u); a->dstY = (uint16_t)((dh - th) / 2);
    if (rc->tgt_have) { uint32_t x, y, ww, hh2; if (ov_clip_target(rc, dw, dh, &x, &y, &ww, &hh2) == 0) { a->dstX = (uint16_t)x; a->dstY = (uint16_t)y; a->dstW = (uint16_t)ww; a->dstH = (uint16_t)hh2; tw = ww; th = hh2; } }
    hwforce = 1; hwlog("OVL FIT: display gen %u %ux%u pitch %u bpp %u base 0x%x; source %ux%u (rc %dx%d) -> dst %u,%u %ux%u\n", (unsigned)gen, (unsigned)dw, (unsigned)dh, (unsigned)pitch, (unsigned)bpp, (unsigned)base, (unsigned)w, (unsigned)hh, rc->w, rc->h, (unsigned)a->dstX, (unsigned)a->dstY, (unsigned)tw, (unsigned)th); hwforce = 0;
}


/* ---- lazy fence (pipe mode): the engine stream of the last pass runs after rch_decode returned.  Everything that reads a picture on the CPU or shows it first calls sync_pic();
 * the next pass calls fence_engine() before it uploads (the stream is the only one in flight, and the excess fix-ups of the picture it wrote are applied exactly once, after it) */
static int apply_fix(Hw *h)
{
    int n = 0; unsigned long t1 = now_us();
    while (n < h->ndfix) {
        int m = h->ndfix - n > 256 ? 256 : h->ndfix - n;
        if (IOConnectMethodScalarIScalarO(h->c, RAGE_GL_MC_FIX, 2, 0, (uint32_t)(uintptr_t)(h->dfix + n), (uint32_t)m)) { h->ndfix = 0; h->inflight = 0; return -1; }      /* the kernel drains the engine before it touches the aperture */
        h->n_fix += m; n += m;
    }
    h->ndfix = 0; h->inflight = 0; h->us[3] += now_us() - t1;
    return 0;
}
static int fence_engine(Hw *h)
{
    if (h->ndfix) return apply_fix(h);
    if (h->inflight) { rc_u8 t[8]; unsigned long t1 = now_us(); ragegl_vread(h->c, h->off[0][0], t, 8, 0); h->inflight = 0; h->us[3] += now_us() - t1; }      /* any aperture read drains the engine in the kernel */
    return 0;
}
static void sync_pic(Hw *h, int idx)        /* picture idx (logical buffer) is about to be read / shown: finish what the engine and the deferred fix-ups still owe it */
{
    if (h && h->pipe && (h->inflight || h->ndfix) && h->map[idx] == h->kickphys) fence_engine(h);
}

static unsigned long fnv_planes(Recon *rc, Hw *h, uint32_t off[3], unsigned char *buf)    /* test: FNV-1a of one caption rectangle of the luma plane (rows 56..116, cols 36..364) read back from VRAM */
{
    unsigned long hsh = 2166136261UL; int xx, yy; size_t n = (size_t)rc->pitchY * rc->hY;
    if (ragegl_vread(h->c, off[0], buf, (uint32_t)(n & ~3u), 0)) return 0;
    for (yy = 56; yy < 116; yy++) for (xx = 36; xx < 364; xx++) hsh = (hsh ^ buf[yy * rc->pitchY + xx]) * 16777619UL;
    return hsh & 0xffffffffUL;
}

void rch_set_target(Recon *rc, unsigned x, unsigned y, unsigned w, unsigned h)
{
    Ov *o = (Ov *)rc->ov;
    if (rc->tgt_have && rc->tgt_x == x && rc->tgt_y == y && rc->tgt_w == w && rc->tgt_h == h) return;
    rc->tgt_have = 1; rc->tgt_x = x; rc->tgt_y = y; rc->tgt_w = w; rc->tgt_h = h;
    if (o && o->on) {                                                   /* a running overlay: move/scale it now (registers only, no blanking) */
        uint32_t gen, dw, dh, pitch, bpp, base, cx, cy, cw, ch; kern_return_t kr;
        if (ragegl_display(o->c, &gen, &dw, &dh, &pitch, &bpp, &base) || ov_clip_target(rc, dw, dh, &cx, &cy, &cw, &ch)) return;
        kr = IOConnectMethodScalarIScalarO(o->c, RAGE_GL_OVL_SET_DST, 2, 0, cx | (cy << 16), cw | (ch << 16));
        hwforce = 1; hwlog("OVL SET_DST %u,%u %ux%u kr=0x%x\n", (unsigned)cx, (unsigned)cy, (unsigned)cw, (unsigned)ch, (unsigned)kr); hwforce = 0;
    }
}

int rch_show_again(Recon *rc, int idx)      /* re-present a shown picture after a sub-picture / button change; non-zero = not done */
{
    Hw *h = (Hw *)rc->hw;
    if (idx < 0 || idx >= RC_NBUF) return -1;
    if (h && h->blended[idx]) return -2;        /* an older sub-picture is already in the buffer */
    return rch_show(rc, idx);
}
int rch_show(Recon *rc, int idx)
{
    rch_mark("show idx %d\n", idx);
    Hw *h = (Hw *)rc->hw; Ov *o = (Ov *)rc->ov; const uint32_t *off; unsigned long t0 = now_us(), t1, t2; int p;
    kern_return_t kr;
    if (idx < 0 || idx >= RC_NBUF) return -1;
    sync_pic(h, idx);                                                   /* the picture may still be rendered by the engine (and its fix-ups pending): never present it before */
    if (!o) {
        o = (Ov *)calloc(1, sizeof *o); if (!o) return -1;
        o->shown = -1;
        rc->ov = o;
        if (h) o->c = h->c;
        else {
            if (ragegl_open(&o->c)) { rc->ov = 0; free(o); return -2; }
            o->owns_client = 1;
        }
        {
            int s;
            for (s = 0; s < 2; s++) for (p = 0; p < 3; p++) {
                uint32_t sz = p ? (uint32_t)rc->pitchC * (rc->hC + 3) : (uint32_t)rc->pitchY * (rc->hY + 3);
                if (ragegl_alloc(o->c, (sz + 7) & ~7u, 8, &o->off[s][p])) {
                    if (h) { o->nosnap = 1; hwlog("  overlay snapshot sets do not fit in VRAM: showing the decode buffers directly\n"); goto sets_done; }
                    ragegl_close(o->c); rc->ov = 0; free(o); return -3;
                }
            }
            o->have_sets = 1;
            sets_done: ;
        }
    }
    /* Steady state shows the decode buffer itself (no copy).  A private snapshot is used only (a) when a sub-picture must be blended in (a reference frame is never modified) and
     * (b) by rch_decode's rescue when a decode is about to overwrite the buffer on display.  The CPU path (no h) always uploads its host picture to a private set. */
    int usesp = (rc->sp && !(h && o->nosnap)) ? sp_build((Sp *)rc->sp, rc->w, rc->h, rc->pitchY, rc->pitchC) : 0;
    if (rc->sp && getenv("DVDSTUB_SPSTATE")) { Sp *q = (Sp *)rc->sp; static unsigned long lastsig; unsigned long sig = (unsigned long)(q->enabled | q->display << 1 | q->btn_on << 2 | usesp << 3) ^ (q->btn_rect[0] * 31UL + q->btn_rect[1] * 7UL + q->btn_rect[2] * 131UL + q->btn_param) ^ ((unsigned long)q->lst[0].n << 12) ^ (unsigned long)q->cur << 28;
        if (sig != lastsig) { lastsig = sig; hwforce = 1; hwlog("SPSTATE show#%lu usesp %d enabled %d display %d btn_on %d btn %u,%u,%u,%u param %08x area %u,%u,%u,%u colors %08x contr %04x cur %d spans Y %d\n", o->n_show, usesp, q->enabled, q->display, q->btn_on, q->btn_rect[0], q->btn_rect[1], q->btn_rect[2], q->btn_rect[3], q->btn_param, q->top, q->left, q->bottom, q->right, q->colors, q->contr, q->cur, q->lst[0].n); hwforce = 0; } }
    /* B pictures are never references: a sub-picture can be blended into their buffer in place (no snapshot copy); I / P pictures need a snapshot */
    int inplace = usesp && h && !o->nosnap && h->nphys > RC_NBUF && h->isB[idx] && !getenv("DVDSTUB_FORCESNAP") && !getenv("DVDSTUB_NOINPLACE");
    int direct = h && (o->nosnap || inplace || (!usesp && h->nphys > RC_NBUF && !getenv("DVDSTUB_FORCESNAP")));      /* FORCESNAP: A/B test, always copy (the pre-Nov-28 behaviour) */
    if (direct) { off = POFF(h, idx); o->shown = idx; o->n_direct++; }
    else { o->cur ^= 1; off = o->off[o->cur]; o->shown = 100 + o->cur; o->n_snap++; }
    if (h) {                                                                    /* which physical set the overlay is about to show (see acquire_set) */
        int np = direct ? h->map[idx] : -1;
        if (h->dispphys >= 0 && h->dispphys != np) h->gone_us[h->dispphys] = now_us();
        if (np >= 0) h->gone_us[np] = ~0UL;
        h->dispphys = np;
    }
    if (o->npath < (int)sizeof o->path - 1) o->path[o->npath++] = direct ? 'D' : (usesp ? 'S' : 'C');   /* diagnostic: D direct, S snapshot+sub-picture, C snapshot copy only */
    t1 = now_us();
    if (direct) { /* nothing to copy */ }
    else if (h) {
        for (p = 0; p < 3; p++) {
            uint32_t pitch = p ? (uint32_t)rc->pitchC : (uint32_t)rc->pitchY, w = pitch, rows = p ? (uint32_t)rc->hC : (uint32_t)rc->hY;
            if (IOConnectMethodScalarIScalarO(h->c, RAGE_GL_COPY_PLANE, 4, 0, POFF(h, idx)[p], off[p], pitch, w | (rows << 16))) return -4;
        }
    } else {
        for (p = 0; p < 3; p++) {
            size_t n = p ? (size_t)rc->pitchC * rc->hC : (size_t)rc->pitchY * rc->hY;
            if (ragegl_vwrite(o->c, off[p], rc->pl[idx][p], (uint32_t)(n & ~3u), 0)) return -4;
        }
    }
    t2 = now_us(); o->ph[0] += t2 - t1;
    if (h && !direct && getenv("DVDSTUB_VERIFYCOPY")) {         /* test: the snapshot must equal the decoded buffer byte for byte */
        static rc_u8 *va, *vb; static size_t vn; size_t need = (size_t)rc->pitchY * rc->hY;
        if (need > vn) { free(va); free(vb); va = (rc_u8 *)malloc(need); vb = (rc_u8 *)malloc(need); vn = va && vb ? need : 0; }
        if (vn) for (p = 0; p < 3; p++) {
            size_t n = (p ? (size_t)rc->pitchC * rc->hC : (size_t)rc->pitchY * rc->hY) & ~3u;
            if (!ragegl_vread(h->c, POFF(h, idx)[p], va, (uint32_t)n, 0) && !ragegl_vread(h->c, off[p], vb, (uint32_t)n, 0) && memcmp(va, vb, n)) { size_t k, bad = 0; for (k = 0; k < n; k++) bad += va[k] != vb[k]; hwforce = 1; hwlog("COPYCHECK show#%lu plane %d: %lu bytes differ\n", o->n_show, p, (unsigned long)bad); hwforce = 0; }
        }
    }
    if ((usesp && !direct) || (inplace && !h->blended[idx])) {   /* sub-picture composite: onto the private snapshot, or in place for a B picture */
        if (inplace) h->blended[idx] = 1;
        Sp *sp = (Sp *)rc->sp;
        {
            int pl;
            for (pl = 0; pl < 3; pl++) {
                SpList *l = &sp->lst[pl]; int done = 0; uint32_t bytes = pl ? (uint32_t)rc->pitchC * rc->hC : (uint32_t)rc->pitchY * rc->hY;
                while (done < l->n) {
                    int m = l->n - done > 2048 ? 2048 : l->n - done;
                    kr = IOConnectMethodScalarIScalarO(o->c, RAGE_GL_SP_BLEND, 4, 0, (uint32_t)(uintptr_t)(l->v + done), (uint32_t)m, off[pl], bytes);
                    if (o->nsb < 4096) { o->sbn[o->nsb] = (unsigned short)(l->n > 65535 ? 65535 : l->n); o->sbk[o->nsb] = (unsigned char)(kr & 0xff); o->sbp[o->nsb++] = (unsigned char)pl; }   /* diagnostic ring: span count and result per blend call */
                    if (kr) { hwlog("  SP_BLEND plane %d failed 0x%x\n", pl, (unsigned)kr); break; }
                    done += m;
                }
            }
        }
    }
    t1 = now_us(); o->ph[1] += t1 - t2;
    if (h && getenv("DVDSTUB_SNAPHASH") && o->nhs < 1024) {      /* test: source hash vs what is about to be displayed */
        static unsigned char *hb; if (!hb) hb = (unsigned char *)malloc((size_t)rc->pitchY * rc->hY);
        if (hb) { o->hs[o->nhs][0] = (unsigned long)(direct ? 'D' : usesp ? 'S' : 'C'); o->hs[o->nhs][1] = fnv_planes(rc, h, (uint32_t *)POFF(h, idx), hb); o->hs[o->nhs][2] = fnv_planes(rc, h, (uint32_t *)off, hb); o->nhs++; }
    }
    if (!o->on) {
        RageOvlYuv a; memset(&a, 0, sizeof a);
        a.offY = off[0]; a.offU = off[1]; a.offV = off[2];            /* planes 1 / 2 are Cb / Cr (the M1 dumps are I420) */
        a.pitchY = (uint32_t)rc->pitchY; ov_fit(rc, o->c, &a);
        rch_mark("OVL_ON_YUV start\n");
        kr = IOConnectMethodScalarIScalarO(o->c, RAGE_GL_OVL_ON_YUV, 1, 0, (uint32_t)(uintptr_t)&a);
        rch_mark("OVL_ON_YUV done kr=0x%x\n", (unsigned)kr);
        if (kr) { hwlog("  OVL_ON_YUV failed 0x%x\n", (unsigned)kr); return -5; }
        o->on = 1; { uint32_t g2, w2, h2, p2, b2, ba2; if (!ragegl_display(o->c, &g2, &w2, &h2, &p2, &b2, &ba2)) o->gen_seen = (int)g2; }
    } else {
        rch_mark("OVL_FLIP start idx %d\n", idx);
        kr = IOConnectMethodScalarIScalarO(o->c, RAGE_GL_OVL_FLIP_YUV, 3, 0, off[0], off[1], off[2]);
        rch_mark("OVL_FLIP done kr=0x%x\n", (unsigned)kr);
        if (kr) { if (o->flip_err++ < 8) { hwforce = 1; hwlog("OVL FLIP failed kr=0x%x (show %lu)\n", (unsigned)kr, o->n_show); hwforce = 0; } return -6; }
        if (!(o->n_show % 30)) { uint32_t g2, w2, h2, p2, b2, ba2; if (!ragegl_display(o->c, &g2, &w2, &h2, &p2, &b2, &ba2) && g2 != (uint32_t)o->gen_seen) { hwforce = 1; hwlog("OVL: display changed at show %lu: gen %u -> %u, now %ux%u pitch %u bpp %u\n", o->n_show, (unsigned)o->gen_seen, (unsigned)g2, (unsigned)w2, (unsigned)h2, (unsigned)p2, (unsigned)b2); hwforce = 0; o->gen_seen = (int)g2; } }
    }
    o->ph[2] += now_us() - t1; o->n_show++; o->us += now_us() - t0;
    return 0;
}

void rch_free(Recon *rc)
{
    Ov *o = (Ov *)rc->ov; Hw *h = (Hw *)rc->hw; int p;
    rch_mark("rch_free start (overlay %d)\n", o ? o->on : -1);
    if (o && o->n_show && getenv("DVDSTUB_TRACE")) { int pi; hwforce = 1; for (pi = 0; pi < o->npath; pi += 100) { char ln[104]; int k = o->npath - pi > 100 ? 100 : o->npath - pi; memcpy(ln, o->path + pi, k); ln[k] = 0; hwlog("SHOWPATH %d %s\n", pi, ln); } for (pi = 0; pi < o->nhs; pi++) hwlog("SNAPHASH %d %c src=%08lx shown=%08lx\n", pi, (char)o->hs[pi][0], o->hs[pi][1], o->hs[pi][2]); hwlog("ShowMPBuffer work: %lu shows (%lu direct, %lu snapshot, %lu decode waits for a free set (%lu us total)), total %lu ms (copy %lu, sub-picture %lu, flip/on %lu ms)\n", o->n_show, o->n_direct, o->n_snap, h ? h->n_acq_wait : 0UL, h ? h->us_acq_wait : 0UL, o->us / 1000, o->ph[0] / 1000, o->ph[1] / 1000, o->ph[2] / 1000); for (pi = 0; pi < o->nsb; pi++) hwlog("SPBLEND %d plane %d spans %d kr 0x%02x\n", pi, o->sbp[pi], o->sbn[pi], o->sbk[pi]); hwforce = 0; }
    if (h && getenv("DVDSTUB_TRACE")) {
        int ty; hwforce = 1;
        for (ty = 1; ty <= 3; ty++) { struct PT *q = &h->pt[ty]; if (!q->passes) continue;
            { unsigned long T = q->tb_pass > q->tb_band ? q->tb_pass - q->tb_band : 1UL; long sum = (long)(100 * q->tb_memset / T + 100 * q->tb_stat / T + 100 * q->tb_rect / T + 100 * q->tb_emit / T + 100 * q->tb_dec / T + 100 * q->tb_store / T + 100 * q->tb_post / T); hwlog("PTYPE %d: ABS ms/pass (timebase): pass %.2f memset %.2f stat %.2f rect %.2f emit %.2f IDCT %.2f store %.2f post %.2f | in-loop band submit %.2f, first-boundary fence %.2f | clamps %lu\n", ty, q->passes ? q->tb_pass / 41660.0 / q->passes : 0.0, q->passes ? q->tb_memset / 41660.0 / q->passes : 0.0, q->passes ? q->tb_stat / 41660.0 / q->passes : 0.0, q->passes ? q->tb_rect / 41660.0 / q->passes : 0.0, q->passes ? q->tb_emit / 41660.0 / q->passes : 0.0, q->passes ? q->tb_dec / 41660.0 / q->passes : 0.0, q->passes ? q->tb_store / 41660.0 / q->passes : 0.0, q->passes ? q->tb_post / 41660.0 / q->passes : 0.0, q->passes ? q->tb_bandgo / 41660.0 / q->passes : 0.0, q->passes ? q->tb_fence / 41660.0 / q->passes : 0.0, (unsigned long)h->n_clamp);
            hwlog("PTYPE %d: host split (%% of host time, band submits excluded): staging clear %lu stats %lu rects %lu emit %lu IDCT %lu store %lu post-loop %lu other %ld\n", ty, 100 * q->tb_memset / T, 100 * q->tb_stat / T, 100 * q->tb_rect / T, 100 * q->tb_emit / T, 100 * q->tb_dec / T, 100 * q->tb_store / T, 100 * q->tb_post / T, 100 - sum); }
            hwlog("PTYPE %d: block decode (IDCT) = %lu%% of the host pass; ", ty, q->tb_pass ? 100 * q->tb_dec / q->tb_pass : 0UL); hwlog("PTYPE %d: blittable cmds/pass %lu (mv 0: %lu, runs %lu); ", ty, q->n_bl / q->passes, q->n_bl0 / q->passes, q->n_blruns / q->passes); hwlog("PTYPE %d: %lu passes; ms per pass: host %lu.%02lu upload %lu.%02lu engine %lu.%02lu fixups %lu.%02lu; cmds/pass %lu (two-way %lu%%); MBs/pass %lu: coded %lu%% skipped %lu%% intra %lu%%; bands with residual %lu%%; units with residual Y %lu%% Cb %lu%% Cr %lu%%\n", ty, q->passes,
                q->us[0] / q->passes / 1000, q->us[0] / q->passes / 10 % 100, q->us[1] / q->passes / 1000, q->us[1] / q->passes / 10 % 100, q->us[2] / q->passes / 1000, q->us[2] / q->passes / 10 % 100, q->us[3] / q->passes / 1000, q->us[3] / q->passes / 10 % 100,
                q->cmds / q->passes, q->cmds ? 100 * q->cmd2 / q->cmds : 0UL, q->mbs / q->passes, q->mbs ? 100 * q->mb_res / q->mbs : 0UL, q->mbs ? 100 * q->mb_skip / q->mbs : 0UL, q->mbs ? 100 * q->mb_intra / q->mbs : 0UL,
                q->bands ? 100 * q->bands_dirty / q->bands : 0UL, q->units[0] ? 100 * q->units_res[0] / q->units[0] : 0UL, q->units[1] ? 100 * q->units_res[1] / q->units[1] : 0UL, q->units[2] ? 100 * q->units_res[2] / q->units[2] : 0UL); }
        hwforce = 0;
    }
    if (h && h->ms_cmds) { hwforce = 1; hwlog("MERGESTAT: %lu commands, %lu after x-merging, %lu after y-merging runs of equal shape\n", h->ms_cmds, h->ms_runs, h->ms_vruns); hwforce = 0; }
    if (o) { if (o->on) { kern_return_t k = IOConnectMethodScalarIScalarO(o->c, RAGE_GL_OVL_OFF, 0, 0); rch_mark("OVL_OFF done kr=0x%x\n", (unsigned)k); } if (o->owns_client) ragegl_close(o->c); free(o); rc->ov = 0; }
    if (!h) return;
    for (p = 0; p < 3; p++) free(h->stage[p]);
    free(h->cmds); free(h->pcmd); free(h->pbl); free(h->fxbuf); free(h->dfix); free(h->fix); free(h->esc); rch_mark("closing GL client\n"); ragegl_close(h->c);                  /* closing the client releases its VRAM blocks */
    rch_mark("GL client closed\n"); free(h); rc->hw = 0;
}
void rch_stats(Recon *rc, unsigned long *s)
{
    Hw *h = (Hw *)rc->hw;
    if (!h) { memset(s, 0, 12 * sizeof *s); return; }
    s[0] = h->n_batches; s[1] = h->n_cmds; s[2] = h->n_clamp; s[3] = h->n_badvec + h->n_esc; s[4] = h->n_upload; s[5] = h->n_unsup; s[6] = h->n_fix;
    s[7] = h->us[0]; s[8] = h->us[1]; s[9] = h->us[2]; s[10] = h->us[3]; s[11] = h->us[4];
}
void rch_sync(Recon *rc, int idx)
{
    Hw *h = (Hw *)rc->hw; int p;
    unsigned long t0;
    if (!h || idx < 0 || idx >= RC_NBUF) return;
    sync_pic(h, idx);
    t0 = now_us();
    for (p = 0; p < 3; p++) ragegl_vread(h->c, POFF(h, idx)[p], rc->pl[idx][p], (uint32_t)((p ? (size_t)rc->pitchC * rc->hC : (size_t)rc->pitchY * rc->hY) & ~3u), 0);
    h->us[4] += now_us() - t0;
}

void rch_read(Recon *rc, int idx, rc_u8 *dst[3])
{
    Hw *h = (Hw *)rc->hw; int p;
    if (!h || idx < 0 || idx >= RC_NBUF) return;
    sync_pic(h, idx);
    for (p = 0; p < 3; p++) ragegl_vread(h->c, POFF(h, idx)[p], dst[p], (uint32_t)((p ? (size_t)rc->pitchC * rc->hC : (size_t)rc->pitchY * rc->hY) & ~3u), 0);
}

static int cmp_mc(const void *pa, const void *pb)
{
    const RageMcCmd *a = (const RageMcCmd *)pa, *b = (const RageMcCmd *)pb;
    if (a->dstOff != b->dstOff) return a->dstOff < b->dstOff ? -1 : 1;
    if (a->size != b->size) return (int)a->size - (int)b->size;
    if (a->y != b->y) return a->y - b->y;
    return a->x - b->x;
}
static int same_mc(const RageMcCmd *a, const RageMcCmd *b)
{ return a->srcOff == b->srcOff && a->srcOff2 == b->srcOff2 && a->dstOff == b->dstOff && a->stride == b->stride && a->size == b->size && a->flags == b->flags && a->mvx == b->mvx && a->mvy == b->mvy && a->mv2x == b->mv2x && a->mv2y == b->mv2y; }
static void merge_stats(Hw *h)      /* test only: how many commands could be merged into wider blocks (same plane, size, vectors, refs; x-adjacent, then y-adjacent runs of equal width) */
{
    static const int bw[4] = { 16, 16, 8, 8 }, bh[4] = { 16, 8, 8, 4 };
    RageMcCmd *c = (RageMcCmd *)malloc((size_t)h->ncmd * sizeof *c); int i, n = h->ncmd, runs = 0, vruns = 0;
    if (!c) return;
    memcpy(c, h->cmds, (size_t)n * sizeof *c); qsort(c, (size_t)n, sizeof *c, cmp_mc);
    for (i = 0; i < n; i++) if (!(i && same_mc(&c[i - 1], &c[i]) && c[i - 1].y == c[i].y && c[i - 1].x + bw[c[i].size] == c[i].x)) runs++;
    {   /* y-merging of identical-width runs: count runs whose (x start, run length, vectors) equal the run of the row above (same plane) */
        int *rs = (int *)malloc((size_t)n * sizeof(int) * 2), nr = 0, j;
        if (rs) {
            for (i = 0; i < n; i++) if (!(i && same_mc(&c[i - 1], &c[i]) && c[i - 1].y == c[i].y && c[i - 1].x + bw[c[i].size] == c[i].x)) { rs[nr * 2] = i; nr++; }
            for (j = 0; j < nr; j++) {
                int a = rs[j * 2], e = (j + 1 < nr) ? rs[(j + 1) * 2] : n, k, hit = 0;
                for (k = 0; k < j; k++) {                                   /* earlier run directly above (same x, same length, y - bh) */
                    int a2 = rs[k * 2], e2 = (k + 1 < nr) ? rs[(k + 1) * 2] : n;
                    if (e2 - a2 == e - a && c[a2].x == c[a].x && c[a2].y + bh[c[a].size] == c[a].y && same_mc(&c[a2], &c[a])) { hit = 1; break; }
                    if (c[a2].dstOff != c[a].dstOff) break;
                }
                if (!hit) vruns++;
            }
            free(rs);
        }
    }
    h->ms_cmds += n; h->ms_runs += runs; h->ms_vruns += vruns; free(c);
}
static int flush(Hw *h)
{
    if (getenv("DVDSTUB_MERGESTAT") && h->ncmd) merge_stats(h);
    int done = 0, rc = 0; unsigned long t0 = now_us();
    while (done < h->ncmd) {
        int n = h->ncmd - done > RAGE_MC_MAX_CMDS ? RAGE_MC_MAX_CMDS : h->ncmd - done;
        kern_return_t kr; rch_mark("MC_BATCH start n=%d\n", n);
        kr = IOConnectMethodScalarIScalarO(h->c, RAGE_GL_MC_BATCH, 2, 0, (uint32_t)(uintptr_t)(h->cmds + done), (uint32_t)n | ((h->mcdma && (h->nbl > 0 || done + n < h->ncmd)) ? 0x80000000u : 0u));      /* bit 31: the blits that follow join the same ring stream */
        rch_mark("MC_BATCH done kr=0x%x\n", (unsigned)kr);
        hwlog("  MC_BATCH n=%d kr=0x%x\n", n, (unsigned)kr);
        h->n_batches++; h->n_cmds += n; done += n;
        if (kr) { rc = -1; break; }
    }
    for (done = 0; rc == 0 && done < h->nbl; ) {                       /* the unchanged areas: engine copies, merged into runs along the MB row */
        int n = h->nbl - done > RAGE_BLIT_MAX ? RAGE_BLIT_MAX : h->nbl - done;
        if (IOConnectMethodScalarIScalarO(h->c, RAGE_GL_BLIT_RECTS, 2, 0, (uint32_t)(uintptr_t)(h->bl + done), (uint32_t)n | ((h->mcdma && done + n < h->nbl) ? 0x80000000u : 0u))) { hwlog("  BLIT_RECTS FAILED n=%d\n", n); rc = -1; }
        done += n;
    }
    h->nbl = 0;
    h->ncmd = 0; h->us[2] += now_us() - t0;
    return rc;
}

/* 1 = engine can do it; 0 = destination invalid (dropped); 2 = a vector leaves the picture (edge clamping needed: done on the host) */
static int cmd_ok(const RageMcCmd *c)
{
    static const int bwT[4] = { 16, 16, 8, 8 }, bhT[4] = { 16, 8, 8, 4 };
    int bw = bwT[c->size], bh = bhT[c->size], k, nref = (c->flags & RAGE_MC_TWOWAY) ? 2 : 1, res = 1;
    if (c->x < 0 || c->y < 0 || c->x + bw > c->width || c->y + bh > c->rows) return 0;
    for (k = 0; k < nref; k++) {
        int sx = (k ? c->mv2x : c->mvx) + 2 * c->x, sy = (k ? c->mv2y : c->mvy) + 2 * c->y;
        if (sx < 0 || sy < 0 || (sx >> 1) + bw + (sx & 1) > c->width || (sy >> 1) + bh + (sy & 1) > c->rows) res = 2;
    }
    return res;
}

/* Host prediction of one block with edge replication (ISO 13818-2 rounding), result = clip(pred + residual byte already in the destination).
 * Runs before the excess fix-ups so the decomposition is the same as for engine blocks. */
static int host_block(Hw *h, const RageMcCmd *c)
{
    static const int bwT[4] = { 16, 16, 8, 8 }, bhT[4] = { 16, 8, 8, 4 };
    int bw = bwT[c->size], bh = bhT[c->size], nref = (c->flags & RAGE_MC_TWOWAY) ? 2 : 1, k, x, y, rd = (c->width + 7) & ~7;
    int pred[2][16 * 16], res[16 * 16];
    rc_u8 line[1024];
    if (rd > c->stride) rd = c->stride;
    if (rd > (int)sizeof line) return -1;
    for (k = 0; k < nref; k++) {
        uint32_t so = k ? c->srcOff2 : c->srcOff; int mvx = k ? c->mv2x : c->mvx, mvy = k ? c->mv2y : c->mvy;
        int sx = mvx + 2 * c->x, sy = mvy + 2 * c->y, ix = sx >> 1, iy = sy >> 1, fx = sx & 1, fy = sy & 1;
        rc_u8 rows[17][1024]; int have[17], yy;
        memset(have, 0, sizeof have);
        for (yy = 0; yy <= bh; yy++) {
            int l = iy + yy; if (l < 0) l = 0; else if (l >= c->rows) l = c->rows - 1;
            if (yy == bh && !fy) break;
            if (ragegl_vread(h->c, so + (uint32_t)l * c->stride, line, (uint32_t)rd, 0)) return -1;
            memcpy(rows[yy], line, rd); have[yy] = 1;
        }
        for (y = 0; y < bh; y++) for (x = 0; x < bw; x++) {
            int x0 = ix + x, x1 = x0 + 1, a, b = 0, cc = 0, d = 0, v;
            if (x0 < 0) x0 = 0; else if (x0 >= c->width) x0 = c->width - 1;
            if (x1 < 0) x1 = 0; else if (x1 >= c->width) x1 = c->width - 1;
            a = rows[y][x0]; if (fx) b = rows[y][x1]; if (fy) cc = rows[y + 1][x0]; if (fx && fy) d = rows[y + 1][x1];
            v = (fx && fy) ? (a + b + cc + d + 2) >> 2 : fx ? (a + b + 1) >> 1 : fy ? (a + cc + 1) >> 1 : a;
            pred[k][y * 16 + x] = v;
        }
    }
    for (y = 0; y < bh; y++) {
        uint32_t o = c->dstOff + (uint32_t)(c->y + y) * c->stride + (uint32_t)c->x; rc_u8 t[16];
        if (!(c->flags & RAGE_MC_WRITE) && ragegl_vread(h->c, o, t, (uint32_t)bw, 0)) return -1;
        for (x = 0; x < bw; x++) {
            int p = nref == 2 ? (pred[0][y * 16 + x] + pred[1][y * 16 + x] + 1) >> 1 : pred[0][y * 16 + x];
            res[x] = (c->flags & RAGE_MC_WRITE) ? 0 : (signed char)t[x]; t[x] = (rc_u8)clip8(p + res[x]);
        }
        if (ragegl_vwrite(h->c, o, t, (uint32_t)bw, 0)) return -1;
    }
    return 0;
}

/* One prediction unit: luma block (16 wide, bh = 16 or 8 lines) at x, ylum of the system, and its chroma blocks.
 * dpar < 0: frame system; dpar >= 0: field system of that parity (references then carry their own parity). */
static void emit_unit(Recon *rc, Hw *h, int bd, int nref, const Ref *r, int dpar, int x, int ylum, int bh, int wmask)
{
    int pl, k;
    for (pl = 0; pl < 3; pl++) {
        RageMcCmd *c; int pitch = pl ? rc->pitchC : rc->pitchY, width = pl ? rc->w >> 1 : rc->w, rows = pl ? rc->hC : rc->hY;
        int fld = dpar >= 0;
        if (h->ncmd + 1 > h->cap) {                      /* commands are only executed after the residual upload (the upload would overwrite them): grow, never flush here */
            RageMcCmd *nc = (RageMcCmd *)realloc(h->cmds, (size_t)h->cap * 2 * sizeof(RageMcCmd));
            if (!nc) return;
            h->cmds = nc; h->cap *= 2;
        }
        c = &h->cmds[h->ncmd];
        memset(c, 0, sizeof *c);
        c->stride = (uint16_t)(fld ? 2 * pitch : pitch); c->width = (uint16_t)width; c->rows = (uint16_t)(fld ? rows >> 1 : rows);
        c->dstOff = POFF(h, bd)[pl] + (fld ? (uint32_t)dpar * pitch : 0);
        c->size = (uint8_t)(pl == 0 ? (bh == 16 ? 0 : 1) : (bh == 16 ? 2 : 3));
        c->x = (int16_t)(pl ? x >> 1 : x); c->y = (int16_t)(pl ? ylum >> 1 : ylum);
        for (k = 0; k < nref; k++) {
            uint32_t so = POFF(h, r[k].buf)[pl] + (fld ? (uint32_t)r[k].par * pitch : 0);
            int mx = pl ? half_trunc(r[k].mvx) : r[k].mvx, my = pl ? half_trunc(r[k].mvy) : r[k].mvy;
            if (k == 0) { c->srcOff = so; c->mvx = (int16_t)mx; c->mvy = (int16_t)my; }
            else { c->srcOff2 = so; c->mv2x = (int16_t)mx; c->mv2y = (int16_t)my; c->flags |= RAGE_MC_TWOWAY; }
        }
        if (nref == 1) c->srcOff2 = c->srcOff;
        if ((wmask >> pl) & 1) c->flags |= RAGE_MC_WRITE;
        k = cmd_ok(c);
        if (k == 1 && esc_all) k = 2;                 /* DVDSTUB_ESCALL: test hook, route every block through the host path */
        if (!k) { h->n_badvec++; continue; }
        if (k == 2) {
            if (h->nesc == h->capesc) { h->capesc = h->capesc ? h->capesc * 2 : 64; h->esc = (RageMcCmd *)realloc(h->esc, h->capesc * sizeof *h->esc); if (!h->esc) { h->capesc = h->nesc = 0; continue; } }
            h->esc[h->nesc++] = *c; h->n_esc++; continue;
        }
        if (!h->noblit && k == 1 && (c->flags & RAGE_MC_WRITE) && !(c->flags & RAGE_MC_TWOWAY) && !(c->mvx & 1) && !(c->mvy & 1) && !((c->srcOff | c->dstOff | c->stride) & 7u)) {
            static const int bwT[4] = { 16, 16, 8, 8 }, bhT[4] = { 16, 8, 8, 4 };
            int bwc = bwT[c->size], bhc = bhT[c->size], sx = c->x + (c->mvx >> 1), sy = c->y + (c->mvy >> 1);
            if (sx >= 0 && sy >= 0 && sx + bwc <= c->width && sy + bhc <= c->rows && c->srcOff != c->dstOff) {
                RageBlit *lb = h->lastbl[pl] >= 0 ? &h->bl[h->lastbl[pl]] : 0;
                if (lb && lb->srcOff == c->srcOff && lb->dstOff == c->dstOff && lb->pitch == c->stride && lb->h == bhc && lb->dy == c->y && lb->sy == sy && lb->dx + lb->w == c->x && lb->sx + lb->w == sx && lb->w + bwc <= 2048) { lb->w += (uint16_t)bwc; h->n_blit_units++; continue; }
                if (h->nbl == h->capbl) { h->capbl = h->capbl ? h->capbl * 2 : 1024; h->bl = (RageBlit *)realloc(h->bl, h->capbl * sizeof *h->bl); if (!h->bl) { h->capbl = h->nbl = 0; continue; } }
                lb = &h->bl[h->nbl]; memset(lb, 0, sizeof *lb); lb->srcOff = c->srcOff; lb->dstOff = c->dstOff; lb->pitch = c->stride; lb->sx = (uint16_t)sx; lb->sy = (uint16_t)sy; lb->dx = (uint16_t)c->x; lb->dy = (uint16_t)c->y; lb->w = (uint16_t)bwc; lb->h = (uint16_t)bhc;
                h->lastbl[pl] = h->nbl++; h->n_blit_units++; continue;
            }
        }
        h->ncmd++;
    }
}


/* DVDSTUB_HWDBG: after a batch, recompute the first few single-reference luma blocks on the host from the VRAM contents and compare with what the engine wrote */
static void selfcheck(Recon *rc, Hw *h, int bd, const RageMcCmd *cm, int ncm)
{
    int i, checked = 0;
    for (i = 0; i < ncm && checked < 6; i++) {
        const RageMcCmd *c = &cm[i]; int bw, bh, x, y, bad = 0, tot = 0; rc_u8 *sb, *db;
        if (c->size > 1 || (c->flags & RAGE_MC_TWOWAY) || c->stride != rc->pitchY) continue;
        bw = 16; bh = c->size == 0 ? 16 : 8;
        sb = (rc_u8 *)malloc((size_t)c->stride * (c->rows + 1)); db = (rc_u8 *)malloc((size_t)c->stride * c->rows);
        if (!sb || !db) { free(sb); free(db); return; }
        ragegl_vread(h->c, c->srcOff, sb, (uint32_t)(c->stride * (c->rows + 1)) & ~3u, 0); ragegl_vread(h->c, c->dstOff, db, (uint32_t)(c->stride * c->rows) & ~3u, 0);
        for (y = 0; y < bh; y++) for (x = 0; x < bw; x++) {
            int sx = c->mvx + 2 * c->x, sy = c->mvy + 2 * c->y, ax = sx >> 1, ay = sy >> 1, fx = sx & 1, fy = sy & 1, p;
            int a = sb[(ay + y) * c->stride + ax + x], b2 = fx ? sb[(ay + y) * c->stride + ax + x + 1] : 0, cc = fy ? sb[(ay + y + 1) * c->stride + ax + x] : 0, d = (fx && fy) ? sb[(ay + y + 1) * c->stride + ax + x + 1] : 0;
            int res = (signed char)h->stage[0][(c->y + y) * c->stride + c->x + x];
            p = fx && fy ? (((a + b2 + 1) >> 1) + ((cc + d + 1) >> 1) + 1) >> 1 : fx ? (a + b2 + 1) >> 1 : fy ? (a + cc + 1) >> 1 : a;
            p = clip8(p + res); tot++; if (db[(c->y + y) * c->stride + c->x + x] != p) bad++;
        }
        hwlog("    selfcheck cmd%d at %d,%d mv %d,%d: %d of %d differ (dst[0]=%02x expect residual+pred)\n", i, c->x, c->y, c->mvx, c->mvy, bad, tot, db[c->y * c->stride + c->x]);
        free(sb); free(db); checked++;
    }
}

/* Parked band (scatter pipeline): the MC commands and blits of the previous band wait here until the next boundary, so their kick follows the residual transfer of THAT band without the CPU waiting for it. */
static void park(Hw *h)
{
    RageMcCmd *tc = h->pcmd; int tcap = h->pcap; RageBlit *tb = h->pbl; int tbcap = h->pbcap;
    h->pcmd = h->cmds; h->pncmd = h->ncmd; h->pcap = h->cap; h->pbl = h->bl; h->pnbl = h->nbl; h->pbcap = h->capbl;
    h->cmds = tc; h->ncmd = 0; h->cap = tcap; h->bl = tb; h->nbl = 0; h->capbl = tbcap;
    h->nrect = 0; h->lastbl[0] = h->lastbl[1] = h->lastbl[2] = -1;
}
static int flush_pending(Hw *h, int ptype)
{
    unsigned long tf = now_us();
    RageMcCmd *tc = h->cmds; int tn = h->ncmd, tcap = h->cap; RageBlit *tb = h->bl; int tnb = h->nbl, tbcap = h->capbl; int rc;
    if (!h->pncmd && !h->pnbl) return 0;
    h->cmds = h->pcmd; h->ncmd = h->pncmd; h->cap = h->pcap; h->bl = h->pbl; h->nbl = h->pnbl; h->capbl = h->pbcap;
    rc = flush(h);
    h->pcmd = h->cmds; h->pncmd = 0; h->pcap = h->cap; h->pbl = h->bl; h->pnbl = 0; h->pbcap = h->capbl;
    h->cmds = tc; h->ncmd = tn; h->cap = tcap; h->bl = tb; h->nbl = tnb; h->capbl = tbcap;
    h->pt[ptype & 3].us[2] += now_us() - tf;
    return rc;
}

/* Upload the residual / intra rectangles collected so far, then run the engine commands: the end of a pass, or of one band of MB rows (banded: the engine runs on while the caller decodes the next band;
   the next upload fences it first, so the CPU never writes the aperture under a running engine). */
static int band_go(Recon *rc, Hw *h, int st, int ptype, int bd, int cp, int banded, int doflush)
{
    struct PT *pt = &h->pt[ptype & 3]; unsigned long t1 = now_us(), t2; int b;
    int sc = (banded && h->scatter && h->bandno > 0) || (h->pipe && h->scatter && ptype != 1);      /* residual rows by bus-master transfer (the engine is idle or running disjoint rows) */
    /* ---- upload the residual / intra planes, then let the engine add the predictions ---- */
    if (!h->norect && !banded) {                                       /* mostly-covered pictures go as whole planes (fewer, longer copies); sparse ones as the rectangles that carry a residual */
        unsigned long rb = 0, tb = (unsigned long)rc->pitchY * rc->hY + 2UL * rc->pitchC * rc->hC; int ri2;
        for (ri2 = 0; ri2 < h->nrect; ri2++) rb += (unsigned long)h->rect[ri2].w * h->rect[ri2].rows;
        h->fullup = rb * 100 >= tb * 85 && st == 3;
    } else h->fullup = h->norect;
    if (!h->fullup) {
        int ri, done = 0; static RageRectUp ul[RAGE_RECT_MAX];
        while (done < h->nrect) {                              /* only the MBs that carry a residual (the rest are written by the engine, never read); one kernel call per 1024 rectangles */
            int m = h->nrect - done > RAGE_RECT_MAX ? RAGE_RECT_MAX : h->nrect - done;
            for (ri = 0; ri < m; ri++) {
                const struct URect *rr = &h->rect[done + ri]; int pitch = rr->plane ? rc->pitchC : rc->pitchY; uint32_t o = (uint32_t)rr->l0 * pitch + rr->x0;
                ul[ri].dstOff = POFF(h, bd)[rr->plane] + o; ul[ri].srcAddr = (uint32_t)(uintptr_t)(h->stage[rr->plane] + o); ul[ri].dims = (uint32_t)rr->w | ((uint32_t)rr->rows << 16); ul[ri].pitch = (uint32_t)(rr->step * pitch);
            }
            if (IOConnectMethodScalarIScalarO(h->c, RAGE_GL_VRAM_WRITE_RECTS, 2, 0, (uint32_t)(uintptr_t)ul, (uint32_t)m | (sc ? 0x80000000u : 0u))) hwlog("  RECT UPLOAD FAILED\n");
            h->n_upload++; done += m;
        }
    } else
    for (b = 0; b < 3; b++) {
        int pitch = b ? rc->pitchC : rc->pitchY, rows = b ? rc->hC : rc->hY;
        if (st == 3) { kern_return_t ur = ragegl_vwrite(h->c, POFF(h, bd)[b], h->stage[b], (uint32_t)(pitch * rows), 0); if (ur) hwlog("  UPLOAD plane %d len %d FAILED 0x%x\n", b, pitch * rows, (unsigned)ur); }
        else IOConnectMethodScalarIScalarO(h->c, RAGE_GL_VRAM_WRITE_ROWS, 6, 0, POFF(h, bd)[b] + cp * pitch, (uint32_t)(uintptr_t)(h->stage[b] + cp * pitch),
                                           (uint32_t)pitch | ((uint32_t)(rows >> 1) << 16), 2u * pitch, 2u * pitch, 0u);
        h->n_upload++;
    }
    if (getenv("DVDSTUB_HWDBG") && st == 3) for (b = 0; b < 3; b++) {          /* verify the upload landed */
        int pitch = b ? rc->pitchC : rc->pitchY, rows = b ? rc->hC : rc->hY, i, bad = 0; rc_u8 *chk = (rc_u8 *)malloc((size_t)pitch * rows);
        if (chk) { ragegl_vread(h->c, POFF(h, bd)[b], chk, (uint32_t)(pitch * rows), 0); for (i = 0; i < pitch * rows; i++) if (chk[i] != h->stage[b][i]) bad++; free(chk); }
        hwlog("  VERIFY plane %d: %d of %d bytes differ after upload\n", b, bad, pitch * rows);
    }
    if (!sc) { rc_u8 t[8]; for (b = 0; b < 3; b++) ragegl_vread(h->c, POFF(h, bd)[b], t, 8, 0); }      /* (never read the aperture while the engine may run: the scatter upload is fenced in the kernel) */      /* a read from the aperture pushes the posted upload writes out before the engine starts */
    rch_mark("upload done\n");
    if (ptype != 1 && !h->nowrite && !h->norect) {            /* the uploads have copied their data: zero what this band's store loop wrote (only the recorded rectangles) so the next pass needs no full clear */
        int ri3;
        for (ri3 = 0; ri3 < h->nrect; ri3++) {
            const struct URect *rr = &h->rect[ri3]; int pitch = rr->plane ? rc->pitchC : rc->pitchY, j; rc_u8 *base = h->stage[rr->plane] + (size_t)rr->l0 * pitch + rr->x0;
            for (j = 0; j < rr->rows; j++) memset(base + (size_t)j * rr->step * pitch, 0, (size_t)rr->w);
        }
    }
    t2 = now_us(); h->us[1] += t2 - t1; pt->us[1] += t2 - t1; h->bl_up = t2 - t1;
    if (!doflush) { h->bl_fl = 0; return 0; }
    if (getenv("DVDSTUB_HWDBG") && st == 3) { RageMcCmd keep[16]; int nk = h->ncmd < 16 ? h->ncmd : 16; memcpy(keep, h->cmds, nk * sizeof(RageMcCmd)); if (flush(h)) return -1; selfcheck(rc, h, bd, keep, nk); }
    else if (flush(h)) return -1;
    rch_mark("flush done, fixups start (esc %d fix %d)\n", h->nesc, h->nfix);
    pt->us[2] += now_us() - t2; h->bl_fl = now_us() - t2;
    return 0;
}

#define PTT() (h->prof ? tbl() : 0UL)                    /* host-phase timers only with DVDSTUB_TRACE (an mftb read per phase per MB otherwise) */
static int pass(Recon *rc, Hw *h, int st, int ptype, int second, int bd, int bf, int bb, const rc_u8 **mbp, const rc_u8 **cop)
{
    int nmb = rc->mbw * rc->mbh, n, x = 0, y = 0, cp = st == 2 ? 1 : 0, b;
    const rc_u8 *mb = *mbp, *co = *cop;
    rc_s16 blk[64]; unsigned long t0 = now_us(), t1, t2, tpass = PTT(); struct PT *pt = &h->pt[ptype & 3]; int bandres = 0, bandrow = -1, bandrows; unsigned long tstore = 0, tpost;
    if (st != 3) nmb >>= 1;
    { unsigned long tm0 = PTT();
      if (ptype != 1 || h->nowrite) {
          if (h->stage_dirty || h->nowrite || h->norect) { memset(h->stage[0], 0, (size_t)rc->pitchY * rc->hY); memset(h->stage[1], 0, (size_t)rc->pitchC * rc->hC); memset(h->stage[2], 0, (size_t)rc->pitchC * rc->hC); }
          else if (h->stagecheck) { int pl; for (pl = 0; pl < 3; pl++) { size_t n2 = (size_t)(pl ? rc->pitchC : rc->pitchY) * (pl ? rc->hC : rc->hY), q2, bad = 0; for (q2 = 0; q2 < n2; q2++) bad += h->stage[pl][q2] != 0; if (bad) { hwforce = 1; hwlog("STAGECHECK plane %d: %lu stale non-zero bytes before pass type %d\n", pl, (unsigned long)bad, ptype); hwforce = 0; h->stage_bad++; } } }
      }
      h->stage_dirty = 1;                                       /* clean again only when the pass's rectangles have been uploaded and cleared (an early return leaves it dirty) */
            /* an I picture writes every pixel of every plane */
      pt->tb_memset += PTT() - tm0; }
    { int nrows = nmb / rc->mbw; bandrows = h->bands > 1 ? (nrows + h->bands - 1) / h->bands : nrows + 1; if (bandrows < 1) bandrows = 1; }
    if (esc_all < 0) esc_all = getenv("DVDSTUB_ESCALL") != 0;
    h->bandno = 0; h->pncmd = 0; h->pnbl = 0; h->ncmd = 0; h->nfix = 0; h->nesc = 0; h->nrect = 0; h->nbl = 0; h->lastbl[0] = h->lastbl[1] = h->lastbl[2] = -1;
#define FWD_BUF(par) ((ptype == 2 && second && (par) != cp) ? bd : bf)
    for (n = 0; n < nmb; n++, mb += 0x1c) {
        int type = mb[0x14], flags = mb[0x15], fieldDct = (st == 3) && (flags != 0), r;
        Ref rf[2]; int wmask;
        if (h->bands > 1 && !h->pipe && n && !(n % rc->mbw) && ptype != 1 && (n / rc->mbw) % bandrows == 0) {      /* a band of MB rows is complete: upload it and start its engine work */
            unsigned long tb1 = now_us(), tbb0 = PTT(); int ci;
            h->us[0] += tb1 - t0; pt->us[0] += tb1 - t0; pt->cmds += h->ncmd; for (ci = 0; ci < h->ncmd; ci++) if (h->cmds[ci].flags & RAGE_MC_TWOWAY) pt->cmd2++;
            if (h->scatter) { unsigned long tfp = now_us(); if (flush_pending(h, ptype)) return -1; tfp = now_us() - tfp; if (band_go(rc, h, st, ptype, bd, cp, 1, 0)) return -1; h->bl_fl = tfp; park(h); }      /* MC of the previous band first (its residual transfer is long done), then this band's residual by DMA; its own MC waits for the next boundary */
            else if (band_go(rc, h, st, ptype, bd, cp, 1, 1)) return -1;
            if (h->bandlog) { hwforce = 1; hwlog("BAND t%d n%d cmds %d rects %d bl %d: host %lu upload %lu flush %lu us\n", ptype, h->bandno, h->ncmd, h->nrect, h->nbl, tb1 - t0, h->bl_up, h->bl_fl); hwforce = 0; }
            h->nrect = 0; h->nbl = 0; h->ncmd = 0; h->lastbl[0] = h->lastbl[1] = h->lastbl[2] = -1; pt->nbands_run++; h->bandno++; t0 = now_us(); pt->tb_band += PTT() - tbb0;
        }
        if (h->bands > 1 && h->pipe && h->scatter && h->bandovl && n && !(n % rc->mbw) && ptype != 1 && (n / rc->mbw) % bandrows == 0) {      /* pipe mode: a band of MB rows is complete: start its residual transfer now, overlapped with the host decode of the next band; the MC stream is still one per picture, kicked at the end */
            unsigned long tb1 = now_us(), tbx = PTT();
            if (h->bandno == 0 && fence_engine(h)) return -1; pt->tb_fence += PTT() - tbx; tbx = PTT();                            /* the previous stream must be finished (and its fix-ups in) before the first transfer */
            h->us[0] += tb1 - t0; pt->us[0] += tb1 - t0;
            if (band_go(rc, h, st, ptype, bd, cp, 1, 0)) return -1; pt->tb_bandgo += PTT() - tbx;
            h->nrect = 0; h->bandno++; t0 = now_us();
        }
        unsigned long ta = PTT(), tb2, tc, td;
        rc->stat_mb++;
        { int bb2, anyres = 0, lres = 0, cres = 0; for (bb2 = 0; bb2 < 6; bb2++) if (mb[0x16 + bb2]) { anyres = 1; if (bb2 < 4) lres = 1; else cres = 1; }
          pt->mbs++; if (type == 0) pt->mb_intra++; else if (anyres) pt->mb_res++; else pt->mb_skip++;
          pt->units[0]++; pt->units[1]++; pt->units[2]++; if (type == 0 || lres) pt->units_res[0]++; { int c1 = type == 0, c2 = type == 0; for (bb2 = 4; bb2 < 6; bb2++) if (mb[0x16 + bb2]) { if (bb2 == 4) c1 = 1; else c2 = 1; } pt->units_res[1] += c1; pt->units_res[2] += c2; }
          { int row = y >> 4; if (row != bandrow) { if (bandrow >= 0) { pt->bands++; pt->bands_dirty += bandres; } bandrow = row; bandres = 0; } if (anyres || type == 0) bandres = 1; (void)cres; } }
        if (type < 8) rc->stat_type[type]++;
        if (st == 3 && flags) rc->stat_fielddct++;
        tb2 = PTT(); pt->tb_stat += tb2 - ta;
        /* planes of this MB with no coded block have a zero residual: their prediction is written, not added (DVDSTUB_NOWRITEMODE disables) */
        wmask = (!mb[0x16] && !mb[0x17] && !mb[0x18] && !mb[0x19] ? 1 : 0) | (!mb[0x1a] ? 2 : 0) | (!mb[0x1b] ? 4 : 0);
        if (type == 0 || h->nowrite) wmask = 0;
        if (st == 3 || 1) { int q;                                 /* record the planes of this MB that carry a residual / intra pixels, merging with the MB to the left */
            for (q = 0; q < 3; q++) if (!((wmask >> q) & 1)) {
                int mw2 = q ? 8 : 16, mx = q ? x >> 1 : x, my = q ? y >> 1 : y, l0 = st == 3 ? my : 2 * my + cp, step = st == 3 ? 1 : 2, nrows = q ? 8 : 16;
                struct URect *lr = h->nrect ? &h->rect[h->nrect - 1] : 0; int qq;
                for (qq = h->nrect - 1; qq >= 0 && qq >= h->nrect - 3; qq--) if (h->rect[qq].plane == q) { lr = &h->rect[qq]; break; }
                if (qq >= 0 && qq >= h->nrect - 3 && lr->l0 == l0 && mx >= lr->x0 + lr->w && mx - (lr->x0 + lr->w) <= h->gap * mw2) { lr->w = mx + mw2 - lr->x0; continue; }      /* adjacent, or a small gap of residual-free MBs (zeros in the staging, rewritten by the engine afterwards) */
                if (h->nrect == h->caprect) { h->caprect = h->caprect ? h->caprect * 2 : 1024; h->rect = (struct URect *)realloc(h->rect, h->caprect * sizeof *h->rect); if (!h->rect) { h->caprect = h->nrect = 0; return -1; } }
                lr = &h->rect[h->nrect++]; lr->plane = q; lr->x0 = mx; lr->w = mw2; lr->l0 = l0; lr->rows = nrows; lr->step = step;
            }
        }
        tc = PTT(); pt->tb_rect += tc - tb2;
        /* ---- prediction commands ---- */
        if (st == 3) {
            if (type == 1 || type == 2) {
                int s = type - 1;
                rf[0].buf = s ? bb : bf; rf[0].par = -1; rf[0].mvx = be16s(mb + 4 * s); rf[0].mvy = be16s(mb + 4 * s + 2);
                emit_unit(rc, h, bd, 1, rf, -1, x, y, 16, wmask);
            } else if (type == 3) {
                rf[0].buf = bf; rf[0].par = -1; rf[0].mvx = be16s(mb); rf[0].mvy = be16s(mb + 2);
                rf[1].buf = bb; rf[1].par = -1; rf[1].mvx = be16s(mb + 4); rf[1].mvy = be16s(mb + 6);
                emit_unit(rc, h, bd, 2, rf, -1, x, y, 16, wmask);
            } else if (type == 5 || type == 6 || type == 7) {
                for (r = 0; r < 2; r++) {
                    int k = 0;
                    if (type != 6) { rf[k].buf = bf; rf[k].par = mb[0x10 + 2 * r]; rf[k].mvx = be16s(mb + 8 * r); rf[k].mvy = be16s(mb + 8 * r + 2); k++; }
                    if (type >= 6) { rf[k].buf = bb; rf[k].par = mb[0x10 + 2 * r + 1]; rf[k].mvx = be16s(mb + 8 * r + 4); rf[k].mvy = be16s(mb + 8 * r + 6); k++; }
                    emit_unit(rc, h, bd, k, rf, r, x, y >> 1, 8, wmask);
                }
            } else if (type != 0) { rc->stat_unknown_type++; h->n_unsup++; }
        } else {
            if (type == 1 || type == 2) {
                int s = type - 1, par = mb[0x10 + s];
                rf[0].buf = s ? bb : FWD_BUF(par); rf[0].par = par; rf[0].mvx = be16s(mb + 4 * s); rf[0].mvy = be16s(mb + 4 * s + 2);
                emit_unit(rc, h, bd, 1, rf, cp, x, y, 16, wmask);
            } else if (type == 3) {
                rf[0].buf = FWD_BUF(mb[0x10]); rf[0].par = mb[0x10]; rf[0].mvx = be16s(mb); rf[0].mvy = be16s(mb + 2);
                rf[1].buf = bb; rf[1].par = mb[0x11]; rf[1].mvx = be16s(mb + 4); rf[1].mvy = be16s(mb + 6);
                emit_unit(rc, h, bd, 2, rf, cp, x, y, 16, wmask);
            } else if (type == 5 || type == 6 || type == 7) {
                for (r = 0; r < 2; r++) {
                    int k = 0;
                    if (type != 6) { rf[k].buf = FWD_BUF(mb[0x10 + 2 * r]); rf[k].par = mb[0x10 + 2 * r]; rf[k].mvx = be16s(mb + 8 * r); rf[k].mvy = be16s(mb + 8 * r + 2); k++; }
                    if (type >= 6) { rf[k].buf = bb; rf[k].par = mb[0x10 + 2 * r + 1]; rf[k].mvx = be16s(mb + 8 * r + 4); rf[k].mvy = be16s(mb + 8 * r + 6); k++; }
                    emit_unit(rc, h, bd, k, rf, cp, x, y + 8 * r, 8, wmask);
                }
            } else if (type != 0) { rc->stat_unknown_type++; h->n_unsup++; }
        }
        td = PTT(); pt->tb_emit += td - tc;
        /* ---- residual / intra pixels into the staging planes ---- */
        for (b = 0; b < 6; b++) {
            int cnt = mb[0x16 + b], have = cnt || type == 0;
            int plane = b < 4 ? 0 : b - 3, bx = b < 4 ? (b & 1) * 8 : 0, by = b < 4 ? (b >> 1) * 8 : 0;
            int pitch = plane ? rc->pitchC : rc->pitchY, mbx = plane ? x >> 1 : x, mby = plane ? y >> 1 : y, rr, cc;
            rc_u8 *dst = h->stage[plane];
            if (have) { unsigned long tq = PTT(); co = rc_decode_block(rc, co, cnt, type, blk); pt->tb_dec += PTT() - tq; tstore = PTT(); }
            else continue;                                    /* no residual: the staging stays 0 (inter) */
            {
                int step = 1, line0, anyex = 0; rc_s16 ex[64];
                line0 = mby + by;
                if (plane == 0 && fieldDct) { line0 = mby + (b >> 1); step = 2; }
                if (st != 3) { line0 = 2 * line0 + cp; step *= 2; }
                if (type == 0) {
                    unsigned orv = 0; int k2; for (k2 = 0; k2 < 64; k2++) orv |= (unsigned)blk[k2];      /* all samples inside 0..255 (the usual case): plain byte stores */
                    for (rr = 0; rr < 8; rr++) {
                        rc_u8 *dp = dst + (line0 + rr * step) * pitch + mbx + bx; const rc_s16 *bp = blk + rr * 8;
                        if (!(orv & ~255u)) { dp[0] = (rc_u8)bp[0]; dp[1] = (rc_u8)bp[1]; dp[2] = (rc_u8)bp[2]; dp[3] = (rc_u8)bp[3]; dp[4] = (rc_u8)bp[4]; dp[5] = (rc_u8)bp[5]; dp[6] = (rc_u8)bp[6]; dp[7] = (rc_u8)bp[7]; }
                        else for (cc = 0; cc < 8; cc++) { int v = bp[cc]; dp[cc] = (rc_u8)(v < 0 ? 0 : v > 255 ? 255 : v); }
                    }
                } else {
                    unsigned orv = 0; int k2; for (k2 = 0; k2 < 64; k2++) orv |= (unsigned)(blk[k2] + 128);      /* all residuals inside -128..127: no excess to record */
                    if (!(orv & ~255u)) {
                        for (rr = 0; rr < 8; rr++) {
                            rc_u8 *dp = dst + (line0 + rr * step) * pitch + mbx + bx; const rc_s16 *bp = blk + rr * 8;
                            dp[0] = (rc_u8)bp[0]; dp[1] = (rc_u8)bp[1]; dp[2] = (rc_u8)bp[2]; dp[3] = (rc_u8)bp[3]; dp[4] = (rc_u8)bp[4]; dp[5] = (rc_u8)bp[5]; dp[6] = (rc_u8)bp[6]; dp[7] = (rc_u8)bp[7];
                        }
                    } else
                    for (rr = 0; rr < 8; rr++) {
                        rc_u8 *dp = dst + (line0 + rr * step) * pitch + mbx + bx; const rc_s16 *bp = blk + rr * 8;
                        for (cc = 0; cc < 8; cc++) {
                            int v = bp[cc];
                            if ((unsigned)(v + 128) > 255u) { int e = v < -128 ? v + 128 : v - 127; v = v < -128 ? -128 : 127; ex[rr * 8 + cc] = (rc_s16)e; anyex = 1; h->n_clamp++; }
                            else ex[rr * 8 + cc] = 0;
                            dp[cc] = (rc_u8)(v & 0xff);
                        }
                    }
                }
                /* A residual outside -128..127 cannot be stored in the destination byte.  The engine then produces clip(pred + clamped); because that clip is
                 * monotone the exact result is clip(out + excess) (out saturated at 0/255 stays there), applied after the pass. */
                if (anyex) {
                    struct Fix *f;
                    if (h->nfix == h->capfix) { h->capfix = h->capfix ? h->capfix * 2 : 256; h->fix = (struct Fix *)realloc(h->fix, h->capfix * sizeof *h->fix); if (!h->fix) { h->capfix = h->nfix = 0; return -1; } }
                    f = &h->fix[h->nfix++];
                    f->plane = plane; f->off = (unsigned)(line0 * pitch + mbx + bx); f->step = (unsigned)(step * pitch); memcpy(f->ex, ex, sizeof ex);
                }
                pt->tb_store += PTT() - tstore;
            }
        }
        x += 16; if (x >= rc->w) { x = 0; y += 16; }
    }
    tpost = PTT();
    if (bandrow >= 0) { pt->bands++; pt->bands_dirty += bandres; }
    { int ci, lastk = -1; for (ci = 0; ci < h->ncmd; ci++) { const RageMcCmd *q = &h->cmds[ci];
        if ((q->flags & RAGE_MC_WRITE) && !(q->flags & RAGE_MC_TWOWAY) && !(q->mvx & 1) && !(q->mvy & 1) && q->srcOff != q->dstOff) {
            int bwq = q->size < 2 ? 16 : 8, bhq = (q->size & 1) ? (q->size < 2 ? 8 : 4) : (q->size < 2 ? 16 : 8);
            int sx = q->x + (q->mvx >> 1), sy = q->y + (q->mvy >> 1);
            if (sx >= 0 && sy >= 0 && sx + bwq <= q->width && sy + bhq <= q->rows) { pt->n_bl++; if (!q->mvx && !q->mvy) pt->n_bl0++; if (lastk >= 0 && h->cmds[lastk].srcOff == q->srcOff && h->cmds[lastk].mvx == q->mvx && h->cmds[lastk].mvy == q->mvy && h->cmds[lastk].size == q->size && h->cmds[lastk].y == q->y && h->cmds[lastk].x + bwq == q->x) {} else pt->n_blruns++; lastk = ci; }
        } } }
    pt->tb_post += PTT() - tpost; pt->tb_pass += PTT() - tpass;
    pt->passes++; pt->cmds += h->ncmd; { int ci; for (ci = 0; ci < h->ncmd; ci++) if (h->cmds[ci].flags & RAGE_MC_TWOWAY) pt->cmd2++; }
    *mbp = mb; *cop = co;
    t1 = now_us(); h->us[0] += t1 - t0; pt->us[0] += t1 - t0;
    rch_mark("pass st=%d type=%d host done, upload start\n", st, ptype);
    t1 = now_us();
    if (h->pipe) {
        int had = h->ncmd > 0 || h->nbl > 0; unsigned long tf;
        if (fence_engine(h)) return -1;                                             /* the previous pass's stream is finished and its fix-ups are in: refs, host reads and the upload below see final pictures */
        if (ptype == 1) { if (band_go(rc, h, st, ptype, bd, cp, h->bands > 1, 1)) return -1; }
        else {
            if (band_go(rc, h, st, ptype, bd, cp, 1, 0)) return -1;                   /* residual rows (scatter or CPU), no flush yet */
            if (ptype != 1 && !h->nowrite && !h->norect) h->stage_dirty = 0;
            t1 = now_us();
            for (n = 0; n < h->nesc; n++) if (host_block(h, &h->esc[n])) return -1;   /* the blocks whose vectors leave the picture: host prediction while the engine has not started */
            if (h->nesc) { rc_u8 tq[8]; ragegl_vread(h->c, POFF(h, bd)[0], tq, 8, 0); }   /* push the host stores out before the engine starts */
            h->us[3] += now_us() - t1; pt->us[3] += now_us() - t1;
            tf = now_us(); if (flush(h)) return -1; pt->us[2] += now_us() - tf;      /* ONE stream for the whole pass: kicked here, not waited for */
            rch_mark("flush done (pipe), fixups deferred (esc %d fix %d)\n", h->nesc, h->nfix);
            if (had) { h->inflight = 1; h->kickphys = h->map[bd]; }
            if (h->nfix) {                                                                 /* deferred: the stream must finish before an excess is added to its blocks */
                if (h->ndfix + h->nfix > h->capdfix) { h->capdfix = (h->ndfix + h->nfix) * 2; h->dfix = (RageMcFix *)realloc(h->dfix, (size_t)h->capdfix * sizeof *h->dfix); if (!h->dfix) { h->capdfix = h->ndfix = 0; return -1; } }
                for (n = 0; n < h->nfix; n++) {
                    const struct Fix *f = &h->fix[n]; RageMcFix *d = &h->dfix[h->ndfix++]; int q;
                    d->off = POFF(h, bd)[f->plane] + f->off; d->step = f->step;
                    for (q = 0; q < 64; q++) d->ex[q] = (int16_t)f->ex[q];
                }
                h->nfix = 0;
            }
        }
        rch_mark("pass done (pipe)\n");
        return 0;
    }
    if (h->scatter && h->bands > 1 && ptype != 1) { if (flush_pending(h, ptype) || band_go(rc, h, st, ptype, bd, cp, 1, 0)) return -1; park(h); if (flush_pending(h, ptype)) return -1; }
    else if (band_go(rc, h, st, ptype, bd, cp, h->bands > 1, 1)) return -1;
    if (ptype != 1 && !h->nowrite && !h->norect) h->stage_dirty = 0;               /* every rectangle of the pass has been uploaded and cleared */
    t1 = now_us();
    for (n = 0; n < h->nesc; n++) if (host_block(h, &h->esc[n])) return -1;
    for (n = 0; n < h->nfix; ) {                          /* residual excess fix-ups: one kernel call per batch (read-modify-write of 8x8 blocks done under the device lock) */
        int m = h->nfix - n > 256 ? 256 : h->nfix - n, i; RageMcFix *fx = h->fxbuf;
        if (!fx) { fx = h->fxbuf = (RageMcFix *)malloc(256 * sizeof *fx); if (!fx) return -1; }
        for (i = 0; i < m; i++) {
            const struct Fix *f = &h->fix[n + i]; int q;
            fx[i].off = POFF(h, bd)[f->plane] + f->off; fx[i].step = f->step;
            for (q = 0; q < 64; q++) fx[i].ex[q] = (int16_t)f->ex[q];
        }
        if (IOConnectMethodScalarIScalarO(h->c, RAGE_GL_MC_FIX, 2, 0, (uint32_t)(uintptr_t)fx, (uint32_t)m)) return -1;
        h->n_fix += m; n += m;
    }
    h->us[3] += now_us() - t1; pt->us[3] += now_us() - t1;
    rch_mark("pass done\n");
    return 0;
}

/* A decode into logical buffer bd gets a physical set nobody is scanning (see Hw): unmapped, not on display, off display for LATCH_US.  Normally one of the spares is free at once. */
static int acquire_set(Hw *h, int bd)
{
    unsigned long t0 = 0; int i, k, best = -1, waited = 0;
    if (h->nphys <= RC_NBUF) return 0;                                  /* no spare sets: display uses private snapshots instead */
    for (;;) {
        unsigned long now = now_us();
        best = -1;
        for (i = 0; i < h->nphys; i++) {
            int used = 0; for (k = 0; k < RC_NBUF; k++) if (h->map[k] == i) used = 1;
            if (used || i == h->dispphys) continue;
            if (h->gone_us[i] == 0 || now - h->gone_us[i] >= LATCH_US) { best = i; break; }
        }
        if (best >= 0) break;
        if (!t0) t0 = now;
        if (now - t0 > 80000UL) {                                       /* never expected; do not hang the video thread: take the set that left the display longest ago */
            unsigned long old = ~0UL;
            for (i = 0; i < h->nphys; i++) {
                int used = 0; for (k = 0; k < RC_NBUF; k++) if (h->map[k] == i) used = 1;
                if (!used && i != h->dispphys && h->gone_us[i] < old) { old = h->gone_us[i]; best = i; }
            }
            break;
        }
        usleep(500); waited = 1;
    }
    if (waited) { h->n_acq_wait++; h->us_acq_wait += now_us() - t0; }
    if (best < 0) return -1;
    h->map[bd] = best;
    return 0;
}

int rch_decode(Recon *rc, rc_u8 *p)
{
    Hw *h = (Hw *)rc->hw;
    int f, passes = (p[2] == 3) ? 1 : 2;
    const rc_u8 *mb, *co;
    int ptype, st, bd, bf, bb;
    if (!h) return -1;
    if (p[2] != 0 && acquire_set(h, p[6] == 0xff ? 0 : p[6])) return -1;      /* a fresh physical set for this picture: the one on display is never written */
    if (p[2] != 0) { int b0 = p[6] == 0xff ? 0 : p[6]; if (b0 < RC_NBUF) { h->isB[b0] = (unsigned char)(p[0] == 3 && (p[1] == 0 || p[1] == 3)); h->blended[b0] = 0; } }
    for (f = 0; f < passes; f++) {
        st = p[2 + f]; ptype = p[f];
        if (p[2] == 0 && f == 0) return 0;
        if (f == 1 && st != 1 && st != 2) break;
        bd = p[6]; bf = p[7]; bb = p[8];
        if (bd == 0xff) bd = p[6] = 0;
        if (bf == 0xff) bf = p[7] = 0;
        if (bb == 0xff) bb = p[8] = 0;
        if (bd >= RC_NBUF || bf >= RC_NBUF || bb >= RC_NBUF) return -1;
        if (f == 0) { memcpy(&mb, p + 12, sizeof mb); memcpy(&co, p + 16, sizeof co); }
        else { mb = rc->mb_next; co = rc->coef_next; }
        rc->alt_scan = p[4 + f] & 1;
        if (pass(rc, h, st, ptype, f, bd, bf, bb, &mb, &co) < 0) return -1;
        rc->mb_next = mb; rc->coef_next = co;
    }
    return 0;
}
