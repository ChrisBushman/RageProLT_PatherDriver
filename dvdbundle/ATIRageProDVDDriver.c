/*
 * ATIRageProDVDDriver - M0 stub (docs/rage-dvd-bundle-design.md).
 * Implements the full DVDDriver* export set of DVD.framework's hardware-assist interface (modelled on
 * Apple's ATIRage128DVDDriver, docs/re-notes/r128-dvd-driver/).  M0: no hardware, no decode - it only
 * proves DVD.framework selects, loads and calls the bundle, and logs every call (args as hex) to
 * $HOME/dvdstub.log (or $DVDSTUB_LOG).  Integer-only, no threads, no AltiVec (build with -mcpu=750).
 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdarg.h>
#include <sys/time.h>
#include <ApplicationServices/ApplicationServices.h>
#include "recon.h"
#include "sp.h"

typedef unsigned long u32;

static struct {                         /* mirrors Apple's G (spec C 1.2) */
    u32 displayMask, slotCount;
    void *services;
    void (*cb3)(u32, u32, u32);
    int (*cb4)(u32, u32, u32, u32, CGDirectDisplayID);
} G;

typedef struct { CGDirectDisplayID disp; u32 a4, a5, a6, flags, w, pitch, h; Recon rc; int last_idx, last_valid, dec_since_show; unsigned long last_show_us; int rc_ok, cpu_mode, both; unsigned long cmp_n, cmp_exact, cmp_le1, cmp_le3, cmp_big, cmp_worst; rc_u8 *cmpbuf; unsigned long ndec, nshow, ndump; Sp *sp; int geom_dirty; unsigned long geom_last; int g[4]; } Ctx;

/* Reconstruction path: default = Rage LT Pro motion compensation (docs/re-notes/mc-experiment-plan.md); the CPU path (recon.c) is bit-exact with MPEG-2.
 * The hardware rounds diagonal half-pel blocks twice (+1 in ~35% of their samples), so exactness-critical use selects the CPU path:
 * environment DVDSTUB_CPU=1 (tests) or Info.plist key RageDVDMode = "cpu".  If the hardware path cannot start, the CPU path is used. */
static int want_cpu_mode(void)
{
    const char *e = getenv("DVDSTUB_CPU");
    CFBundleRef b; CFTypeRef v;
    if (e) return atoi(e) != 0;
    b = CFBundleGetBundleWithIdentifier(CFSTR("com.local.ATIRageProDVDDriver"));
    if (b && (v = CFBundleGetValueForInfoDictionaryKey(b, CFSTR("RageDVDMode"))) && CFGetTypeID(v) == CFStringGetTypeID())
        return CFStringCompare((CFStringRef)v, CFSTR("cpu"), kCFCompareCaseInsensitive) == kCFCompareEqualTo;
    return 0;
}

/* Environment switches are read once (they used to be getenv() calls on every frame).  Logging is opt-in: DVDSTUB_LOG=file, or any of DVDSTUB_TS / DVDSTUB_TRACE / DVDSTUB_LOGON
 * (the test scripts set DVDSTUB_TS); without one of them the bundle does no file I/O at all. */
static int e_nodecode; static int envi, e_log, e_ts, e_noshow, e_dumpdec, e_nocb3, e_cb3sp, e_norefresh, e_spdump; static long e_mbdbg = -1;
static void envinit(void)
{
    const char *m = getenv("DVDSTUB_MBDBG");
    e_ts = getenv("DVDSTUB_TS") != 0; e_log = getenv("DVDSTUB_LOG") || e_ts || getenv("DVDSTUB_TRACE") || getenv("DVDSTUB_LOGON");
    e_noshow = getenv("DVDSTUB_NOSHOW") != 0; e_dumpdec = getenv("DVDSTUB_DUMPDEC") != 0; e_nocb3 = getenv("DVDSTUB_NOCB3") != 0; e_cb3sp = getenv("DVDSTUB_CB3SP") != 0; e_nodecode = getenv("DVDSTUB_NODECODE") != 0;
    e_norefresh = getenv("DVDSTUB_NOREFRESH") != 0; e_spdump = getenv("DVDSTUB_SPDUMP") != 0; e_mbdbg = m ? atol(m) : -1; envi = 1;
}
static void LOG(const char *fmt, ...)
{
    char buf[256], path[512]; const char *p, *h = getenv("HOME");
    va_list ap; int fd, n;
    if (!envi) envinit();
    if (!e_log) return;
    p = getenv("DVDSTUB_LOG");
    if (!p) { if (!h) return; snprintf(path, sizeof path, "%s/dvdstub.log", h); p = path; }
    fd = open(p, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    if (e_ts) { struct timeval tv; char ts[32]; int m; gettimeofday(&tv, 0); m = snprintf(ts, sizeof ts, "%ld.%03d ", (long)(tv.tv_sec % 10000), (int)(tv.tv_usec / 1000)); write(fd, ts, m); }
    va_start(ap, fmt); n = vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    if (n > 0) write(fd, buf, n < (int)sizeof buf ? n : (int)sizeof buf - 1);
    close(fd);
}


/* Diagnostic call trace (DVDSTUB_TRACE): in-memory ring, no I/O per call, dumped at CloseDevice.  Shows which thread is inside which bundle call and for how long. */
#include <pthread.h>
#define TRN 16384
static struct { unsigned sec, us; unsigned long th; unsigned char id, ex; } trc[TRN]; static volatile int trn; static int tron = -1;
static const char *trname[] = { "ShowMPBuffer", "Decode", "ClearSP", "GetSPBuffer", "ApplySPDCSQ", "SetSPBuffer", "ShowSPBuffer" };
static void tr(int id, int ex) { struct timeval tv; int k; if (tron < 0) tron = getenv("DVDSTUB_TRACE") != 0; if (!tron) return; k = trn++; if (k >= TRN) return; gettimeofday(&tv, 0); trc[k].sec = (unsigned)tv.tv_sec; trc[k].us = (unsigned)tv.tv_usec; trc[k].th = (unsigned long)pthread_self(); trc[k].id = (unsigned char)id; trc[k].ex = (unsigned char)ex; }
static void tr_dump(void) { int i, n = trn < TRN ? trn : TRN; for (i = 0; i < n; i++) LOG("TR %u.%06u th=%lx %s %s\n", trc[i].sec % 10000, trc[i].us, trc[i].th, trname[trc[i].id], trc[i].ex ? "exit" : "enter"); trn = 0; }
#define ARGS u32 a, u32 b, u32 c, u32 d, u32 e, u32 f
#define TRACE(name) LOG(name " %lx %lx %lx %lx %lx %lx\n", a, b, c, d, e, f)
#define STUB(name, ret) int DVDDriver##name(ARGS) { TRACE(#name); return (ret); }

void DVDInitializeLibrary(u32 services, u32 mask, void *cb3, void *cb4)
{
    G.services = (void *)services; G.displayMask = mask; G.cb3 = (void (*)(u32, u32, u32))cb3;
    G.cb4 = (int (*)(u32, u32, u32, u32, CGDirectDisplayID))cb4;
    { u32 i = 0, m = mask; G.slotCount = 0; while (m) { i++; if (m & 1) G.slotCount = i; m >>= 1; } }
    LOG("InitializeLibrary services=%lx mask=%lx cb3=%lx cb4=%lx slots=%lu\n", services, mask, (u32)cb3, (u32)cb4, G.slotCount);
}
void DVDTerminateLibrary(void) { LOG("TerminateLibrary\n"); memset(&G, 0, sizeof G); }

int DVDDriverGetVersion(int *a, int *b)
{
    LOG("GetVersion mask=%lx\n", G.displayMask);
    if (!G.displayMask) return (int)0xe00002bc;
    if (a) *a = 1;
    if (b) *b = 1;
    return 0;
}


/* Overlay destination = the viewer's video surface (window rect origin + surface bounds, display pixels).  Event driven: SetMPRects (called by the framework at every viewer size change and full-screen toggle)
 * marks the geometry dirty, and the next frames re-read it until it has settled; a window MOVE produces no call into the driver, so an idle check (4 Hz, two WindowServer calls) covers it. */
extern int CGSGetScreenRectForWindow(int cid, int wid, CGRect *r);
extern int CGSGetSurfaceBounds(int cid, int wid, int sid, CGRect *b);
static void geom_update(Ctx *c)
{
    struct timeval tv; unsigned long now; CGRect w, sb, db; int sx, sy, sw, sh;
    if (!c || !c->rc_ok) return;
    gettimeofday(&tv, 0); now = (unsigned long)tv.tv_sec * 1000ul + tv.tv_usec / 1000u;
    if (!c->geom_dirty && now - c->geom_last < 250ul) return;
    c->geom_last = now; if (c->geom_dirty) c->geom_dirty--;
    w.origin.x = w.origin.y = w.size.width = w.size.height = 0; sb = w;
    if (CGSGetScreenRectForWindow((int)c->a4, (int)c->a5, &w) || CGSGetSurfaceBounds((int)c->a4, (int)c->a5, (int)c->a6, &sb)) return;
    db = CGDisplayBounds(c->disp);
    sx = (int)(w.origin.x + sb.origin.x - db.origin.x); sy = (int)(w.origin.y + sb.origin.y - db.origin.y); sw = (int)sb.size.width; sh = (int)sb.size.height;
    if (sx < 0) { sw += sx; sx = 0; }
    if (sy < 0) { sh += sy; sy = 0; }
    if (sw <= 0 || sh <= 0) return;
    if (sx != c->g[0] || sy != c->g[1] || sw != c->g[2] || sh != c->g[3]) { c->g[0] = sx; c->g[1] = sy; c->g[2] = sw; c->g[3] = sh; LOG("GEOM video surface on display: %d,%d %dx%d (dirty %d)\n", sx, sy, sw, sh, c->geom_dirty); }
    rch_set_target(&c->rc, (unsigned)sx, (unsigned)sy, (unsigned)sw, (unsigned)sh);
}

int DVDDriverOpenDevice(Ctx **out, u32 *maxSize, CGDirectDisplayID disp, u32 a4, u32 a5, u32 a6,
                        u32 *flagsOut, u32 unused, short *nMP, short *nSP)
{
    Ctx *c; u32 mask;
    LOG("OpenDevice out=%lx maxSize=%lx disp=%lx a4=%lx a5=%lx a6=%lx flagsOut=%lx\n", (u32)out, (u32)maxSize, (u32)disp, a4, a5, a6, (u32)flagsOut);
    if (!out) return -7;
    *out = 0;
    mask = CGDisplayIDToOpenGLDisplayMask(disp);
    if (!mask || (mask & ~G.displayMask)) { LOG("OpenDevice: bad display mask %lx (G %lx)\n", mask, G.displayMask); return -5; }
    c = (Ctx *)calloc(1, sizeof *c);                   /* zeroed (Apple's is not) */
    if (!c) return -3;
    c->sp = sp_new(); c->rc.sp = c->sp;
    c->cpu_mode = want_cpu_mode();
    c->both = getenv("DVDSTUB_BOTH") != 0;       /* test mode: run the Rage MC path AND the CPU path on every Decode and compare the two pictures */
    LOG("OpenDevice: reconstruction mode %s\n", c->cpu_mode ? "CPU (exact)" : "Rage MC");
    c->disp = disp; c->a4 = a4; c->a5 = a5; c->a6 = a6;
    c->flags = 0x4020 | (CGDisplayBitsPerPixel(disp) == 16 ? 3 : 4);
    if (G.cb4) { int cr = G.cb4(a4, a5, a6, c->flags & 0x803f, disp); if (cr != 0) { LOG("OpenDevice: cb4 failed (%d = 0x%x) flags %lx\n", cr, (unsigned)cr, (u32)(c->flags & 0x803f)); free(c); return -5; } }
    c->w = 0x300; c->pitch = 0x300; c->h = 0x1e0;
    if (nMP) *nMP = 5;
    if (nSP) *nSP = 8;
    if (maxSize) { maxSize[0] = 0x300; maxSize[1] = 0x240; }
    if (flagsOut) *flagsOut = 0xf0;
    *out = c;
    LOG("OpenDevice ok ctx=%lx\n", (u32)c);
    return 0;
}
int DVDDriverCloseDevice(Ctx *c) { LOG("CloseDevice %lx\n", (u32)c); tr_dump(); rch_mark("CloseDevice\n"); if (c) { sp_free(c->sp); c->sp = 0; }
    if (c && c->rc_ok) LOG("stats: decodes=%lu mbs=%lu types[0..7]=%lu %lu %lu %lu %lu %lu %lu %lu fieldDCT=%lu unknown=%lu\n", c->ndec, c->rc.stat_mb,
        c->rc.stat_type[0], c->rc.stat_type[1], c->rc.stat_type[2], c->rc.stat_type[3], c->rc.stat_type[4], c->rc.stat_type[5], c->rc.stat_type[6], c->rc.stat_type[7], c->rc.stat_fielddct, c->rc.stat_unknown_type); if (!c) return (int)0xe00002c2;
    if (c->both && c->cmp_n) LOG("BOTH summary: %lu decodes compared HW vs CPU: %lu identical, %lu with max diff <= 1, %lu with max diff <= 3, %lu with samples off by more than 8, worst max diff %lu\n", c->cmp_n, c->cmp_exact, c->cmp_le1, c->cmp_le3, c->cmp_big, c->cmp_worst);
    if (c->rc_ok && !c->rc.hw) rch_free(&c->rc);
    if (c->rc_ok && c->rc.hw) { unsigned long s[12]; rch_stats(&c->rc, s); LOG("rage MC: batches=%lu cmds=%lu residual-excess samples=%lu blocks with vectors outside picture (host edge clamp)=%lu uploads=%lu unsupported MBs=%lu fixed-up blocks=%lu\n", s[0], s[1], s[2], s[3], s[4], s[5], s[6]);
        LOG("rage MC time (ms): host IDCT+staging %lu, upload %lu, engine batches %lu, fix-ups %lu, readback for dumps %lu\n", s[7] / 1000, s[8] / 1000, s[9] / 1000, s[10] / 1000, s[11] / 1000); rch_free(&c->rc); }
    free(c); return 0; }

int DVDDriverGetKeyColor(Ctx *c, u32 *key)
{
    int bpp = c ? CGDisplayBitsPerPixel(c->disp) : 32;
    LOG("GetKeyColor bpp=%d\n", bpp);
    if (key) *key = bpp == 16 ? 0x40 : bpp == 32 ? 0x1000 : 0xdeadbeef;
    return 0;
}
int DVDDriverSetMPRects(Ctx *c, short *r)
{
    LOG("SetMPRects %lx rect=%d,%d,%d,%d\n", (u32)c, r ? r[0] : 0, r ? r[1] : 0, r ? r[2] : 0, r ? r[3] : 0);
    if (c) c->geom_dirty = 12;
    if (c && r) { c->w = r[3] - r[1]; c->pitch = (c->w + 63) & ~63UL; c->h = r[2] - r[0]; }
    return 0;
}
static void dump_frame(Ctx *c, int idx)
{
    const char *path = getenv("DVDSTUB_YUV"), *mx = getenv("DVDSTUB_FRAMES");
    int fd, y, w, h;
    if (!path || !c->rc_ok || idx < 0 || idx >= RC_NBUF) return;
    if (c->ndump >= (unsigned long)(mx ? atoi(mx) : 0)) return;
    fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    w = c->rc.w; h = c->rc.h;
    if (c->rc.hw) rch_sync(&c->rc, idx);
    for (y = 0; y < h; y++) write(fd, c->rc.pl[idx][0] + (long)y * c->rc.pitchY, w);
    for (y = 0; y < h / 2; y++) write(fd, c->rc.pl[idx][1] + (long)y * c->rc.pitchC, w / 2);
    for (y = 0; y < h / 2; y++) write(fd, c->rc.pl[idx][2] + (long)y * c->rc.pitchC, w / 2);
    close(fd);
    c->ndump++;
}
static unsigned long us_now(void) { struct timeval tv; gettimeofday(&tv, 0); return (unsigned long)tv.tv_sec * 1000000UL + (unsigned long)tv.tv_usec; }
/* A still picture (menu) gets no further ShowMPBuffer calls, so a change of sub-picture or button state must re-present the last shown picture itself.
 * Allowed while that picture's buffer has not been decoded into since it was shown and no picture has been decoded since (during playback the next ShowMPBuffer carries the new state anyway; rch_show_again
 * refuses a B picture that already has an older sub-picture blended in). */
static void sp_refresh_still(Ctx *c)
{
    if (!c || !c->sp || !c->rc_ok || !c->nshow || !c->last_valid || c->dec_since_show || !c->sp->dirty || e_noshow || e_norefresh) return;
    if (rch_show_again(&c->rc, c->last_idx)) return;
    LOG("  refresh still idx %d\n", c->last_idx);
    c->last_show_us = us_now();
}
static int impl_ShowMPBuffer(Ctx *c, int idx, unsigned short *mode)
{
    geom_update(c);
    LOG("ShowMPBuffer idx=%d mode=%d\n", idx, mode ? *mode : 2); rch_mark("ShowMPBuffer idx=%d\n", idx);
    if (c) {
        c->nshow++; c->last_idx = idx; c->last_valid = 1; c->dec_since_show = 0; c->last_show_us = us_now();
        if (!e_dumpdec) dump_frame(c, idx);
        if (c->rc_ok && !e_noshow) { int sr = rch_show(&c->rc, idx); if (sr) LOG("  show failed %d\n", sr); }
    }
    /* Apple calls cb3 (CGSFlushSurface) only when the kernel buffer header flags say so (spec C 1.9); we call it after every shown frame and every SP operation unless DVDSTUB_NOCB3 is set.
     * Measured Nov 29 (menu disc): no frame-rate or SP-timing difference with NOCB3. */
    if (c && G.cb3 && !e_nocb3) G.cb3(c->a4, c->a5, c->a6);
    return 0;
}

/* everything else: log and succeed (0) - unsupported multiprocessor entries return -5 like Apple's R128 driver */
static int impl_Decode(Ctx *c, unsigned char *p, short *rect)
{
    int r = 0;
    if (!c || !p) return -7;
    if (p[2] != 0 && c->last_valid && (p[6] == 0xff ? 0 : p[6]) == c->last_idx) c->last_valid = 0;
    if (p[2] != 0) c->dec_since_show = 1;       /* the shown buffer is about to be overwritten: no re-presenting it any more */
    if (rect && (!c->rc_ok || c->rc.w != rect[3] - rect[1] || c->rc.h != rect[2] - rect[0])) {
        if (c->rc_ok) { rch_free(&c->rc); rc_free(&c->rc); }
        c->rc_ok = rc_init(&c->rc, rect[3] - rect[1], rect[2] - rect[0]) == 0; c->rc.sp = c->sp;
        LOG("Decode: recon %dx%d init %s\n", rect[3] - rect[1], rect[2] - rect[0], c->rc_ok ? "ok" : "FAILED");
        if (c->rc_ok && !c->cpu_mode) {
            int hr = rch_init(&c->rc);
            LOG("Decode: Rage MC path %s (%d)\n", hr == 0 ? "ACTIVE" : "unavailable, CPU path", hr);
        }
    }
    if (c->ndec < 1000) {
        rch_mark("Decode#%lu ptype=%d,%d st=%d,%d\n", c->ndec, p[0], p[1], p[2], p[3]);
    }
    LOG("Decode#%lu ptype=%d,%d st=%d,%d aux=%d,%d buf=%d,%d,%d\n", c->ndec, p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8]);
    if (e_nodecode) { c->ndec++; return 0; }          /* diagnostic only: skip the decode work (garbage picture) to test whether Decode time affects the framework's fiber scheduling */
    if (c->rc_ok) {
        { c->rc.dbg_dec = e_mbdbg; c->rc.dbg_n = (int)c->ndec; }
        if (c->rc.hw && c->both) {
            Recon *rc = &c->rc; rc_u8 *bufs[3]; size_t ysz = (size_t)rc->pitchY * rc->hY, csz = (size_t)rc->pitchC * rc->hC;
            int bd = p[6] == 0xff ? 0 : p[6], rr, pl;
            r = rch_decode(rc, p);
            if (r >= 0 && rc_decode(rc, p) >= 0 && bd < RC_NBUF) {
                if (!c->cmpbuf) c->cmpbuf = (rc_u8 *)malloc(ysz + 2 * csz);
                if (c->cmpbuf) {
                    unsigned long cnt1 = 0, cnt3 = 0, cntbig = 0; int mx = 0;
                    bufs[0] = c->cmpbuf; bufs[1] = c->cmpbuf + ysz; bufs[2] = c->cmpbuf + ysz + csz;
                    rch_read(rc, bd, bufs);
                    for (pl = 0; pl < 3; pl++) {                      /* visible area only: the pitch padding is not defined */
                        int pw = pl ? rc->w >> 1 : rc->w, ph = pl ? rc->h >> 1 : rc->h, pitch = pl ? rc->pitchC : rc->pitchY, xx, yy;
                        for (yy = 0; yy < ph; yy++) for (xx = 0; xx < pw; xx++) {
                            int df = (int)bufs[pl][yy * pitch + xx] - (int)rc->pl[bd][pl][yy * pitch + xx]; if (df < 0) df = -df;
                            if (df) { cnt1++; if (df > 3) cnt3++; if (df > 8) cntbig++; if (df > mx) mx = df; }
                        }
                    }
                    { unsigned long hsh = 2166136261UL; int xx2, yy2;            /* FNV-1a of the visible HW picture: lets a change to the HW path be proven bit-identical */
                      for (pl = 0; pl < 3; pl++) { int pw = pl ? rc->w >> 1 : rc->w, ph = pl ? rc->h >> 1 : rc->h, pitch = pl ? rc->pitchC : rc->pitchY;
                          for (yy2 = 0; yy2 < ph; yy2++) for (xx2 = 0; xx2 < pw; xx2++) hsh = (hsh ^ bufs[pl][yy2 * pitch + xx2]) * 16777619UL; }
                      LOG("HASH dec#%lu %08lx\n", c->ndec, hsh & 0xffffffffUL); }
                    (void)rr;
                    c->cmp_n++; if (!cnt1) c->cmp_exact++; if (mx <= 1) c->cmp_le1++; if (mx <= 3) c->cmp_le3++; if (cntbig) c->cmp_big++; if ((unsigned long)mx > c->cmp_worst) c->cmp_worst = mx;
                    if (mx > 3) LOG("  BOTH dec#%lu type %d,%d st %d,%d: HW vs CPU: %lu samples differ, %lu by >3, max %d\n", c->ndec, p[0], p[1], p[2], p[3], cnt1, cnt3, mx);
                }
            }
        } else
        r = c->rc.hw ? rch_decode(&c->rc, p) : rc_decode(&c->rc, p);
        if (e_dumpdec) dump_frame(c, p[6]);   /* decode-order dump (one entry per Decode call: frame, or both fields) */
        if (c->ndec < 1000) LOG("  mbs=%lu unknown_type=%lu rc=%d\n", c->rc.stat_mb, c->rc.stat_unknown_type, r);
    }
    c->ndec++;
    return r < 0 ? -3 : 0;
}
int DVDDriverEnableMP(ARGS) { TRACE("EnableMP"); rch_mark("EnableMP %lx\n", b); return 0; }
int DVDDriverClearMP(ARGS) { TRACE("ClearMP"); rch_mark("ClearMP\n"); return 0; }
STUB(BeginDecode, 0)
STUB(ContinueDecode, 0)  STUB(EndDecode, 0)
STUB(SetSPColorControl, 0) STUB(SetSPDefaultColorControl, 0)
STUB(SetMVLevel, 0)

/* ---- sub-pictures and buttons (spec C 1.10-1.18) ---- */
/* after SP operations cb3 (a synchronous WindowServer flush under the framework lock) is opt-in: DVDSTUB_CB3SP=1 (measured Nov 29: no visible or timing difference without it) */
#define CB3_AFTER(c) do { if ((c) && G.cb3 && e_cb3sp && !e_nocb3) { LOG("  cb3\n"); G.cb3((c)->a4, (c)->a5, (c)->a6); } } while (0)
int DVDDriverEnableSP(Ctx *c, int en) { LOG("EnableSP %d\n", en); rch_mark("EnableSP %d\n", en); if (c && c->sp) { c->sp->enabled = en > 0; c->sp->dirty = 1; } sp_refresh_still(c); CB3_AFTER(c); return 0; }
static int impl_ClearSP(Ctx *c, unsigned idx) { LOG("ClearSP %u\n", idx & 0xff); rch_mark("ClearSP %u\n", idx & 0xff); if (c && c->sp) sp_clear(c->sp, (int)(idx & 0xff)); CB3_AFTER(c); return 0; }
static int impl_GetSPBuffer(Ctx *c, u32 *outA, u32 *outD)
{
    int i; LOG("GetSPBuffer\n");
    if (!c || !c->sp) return -5;
    for (i = 0; i < SP_NBUF; i++) { if (outA) outA[i] = (u32)c->sp->A[i]; if (outD) outD[i] = (u32)c->sp->D[i]; }
    return 0;
}
static int impl_ApplySPDCSQ(Ctx *c, int idx, unsigned off, unsigned size)
{
    if (c && c->sp) {
        const unsigned char *d = c->sp->D[idx & 7]; int r = 0, cmd = off < SP_D_BYTES ? d[off] : 0xee;
        LOG("ApplySPDCSQ idx %d off %u size %u cmd %02x\n", idx, off, size, cmd);
        r = sp_dcsq(c->sp, idx, off, size);
        if (cmd == 1 && e_spdump && c->sp->n_dcsq < 40) {                  /* learn the bitmap format: raw A, B and D of the buffer that turns on */
            char path[600]; FILE *f; const char *h = getenv("HOME"); Sp *sp = c->sp;
            snprintf(path, sizeof path, "%s/sp_%lu.bin", h ? h : ".", sp->n_dcsq);
            if ((f = fopen(path, "wb"))) {
                fprintf(f, "%u %u %u %u %08x %04x\n", sp->top, sp->left, sp->bottom, sp->right, sp->colors, sp->contr);
                for (idx = 0; idx < 16; idx++) fprintf(f, "%08x ", sp->pal[idx]);
                fputc('\n', f); fwrite(sp->A[sp->cur], 1, SP_A_BYTES, f); fclose(f);
            }
        }
        CB3_AFTER(c);
        return r;
    }
    return 0;
}
int DVDDriverSetSPPalette(Ctx *c, const u32 *pal) { int i; LOG("SetSPPalette\n"); if (c && c->sp && pal) for (i = 0; i < 16; i++) c->sp->pal[i] = pal[i]; if (c && c->sp) c->sp->dirty = 1; return 0; }
static int impl_SetSPBuffer(Ctx *c, int idx, const unsigned short *r)
{
    LOG("SetSPBuffer %d rect %d,%d,%d,%d\n", idx, r ? r[0] : 0, r ? r[1] : 0, r ? r[2] : 0, r ? r[3] : 0);
    if (c && c->sp) { c->sp->cur = idx & 7; c->sp->dirty = 1; if (r) { c->sp->top = r[0]; c->sp->left = r[1]; c->sp->bottom = r[2]; c->sp->right = r[3]; } }
    return 0;
}
static int impl_ShowSPBuffer(Ctx *c, int idx, const unsigned short *r)
{
    LOG("ShowSPBuffer idx %d rect %d,%d,%d,%d display=%d\n", idx, r ? r[0] : 0, r ? r[1] : 0, r ? r[2] : 0, r ? r[3] : 0, c && c->sp ? c->sp->display : -1);
    if (c && c->sp) {
        Sp *s = c->sp; s->cur = idx & 7; s->n_show++; s->dirty = 1;
        if (r) { s->top = r[0]; s->left = r[1]; s->bottom = r[2]; s->right = r[3]; }
        if (e_spdump && s->n_show <= 6) {                       /* learn the bitmap format: raw A, B and D of the shown buffer */
            char path[600]; FILE *f; const char *h = getenv("HOME");
            snprintf(path, sizeof path, "%s/sp_%lu.bin", h ? h : ".", s->n_show);
            if ((f = fopen(path, "wb"))) { fwrite(s->A[idx & 7], 1, SP_A_BYTES, f); fwrite(s->B[idx & 7], 1, SP_B_BYTES, f); fwrite(s->D[idx & 7], 1, SP_D_BYTES, f); fclose(f); }
        }
    }
    sp_refresh_still(c);
    CB3_AFTER(c);
    return 0;
}
int DVDDriverPrepareButton(Ctx *c, const unsigned short *r, u32 x)
{
    LOG("PrepareButton rect %d,%d,%d,%d param %lx\n", r ? r[0] : 0, r ? r[1] : 0, r ? r[2] : 0, r ? r[3] : 0, x);
    if (c && c->sp && r) { int i, ch = c->sp->btn_param != x; for (i = 0; i < 4; i++) { if (c->sp->btn_rect[i] != r[i]) ch = 1; c->sp->btn_rect[i] = r[i]; } c->sp->btn_param = x; if (ch) c->sp->dirty = 1; }       /* the framework repeats identical calls: no rebuild for those */
    return 0;
}
int DVDDriverEnableButton(Ctx *c, int en) { LOG("EnableButton %d\n", en); if (c && c->sp) { if (c->sp->btn_on != (en != 0)) c->sp->dirty = 1; c->sp->btn_on = en != 0; } sp_refresh_still(c); CB3_AFTER(c); return 0; }
STUB(GetFeatureParam, -7) STUB(SetFeatureParam, -5)
STUB(FrontEndDecode, -5) STUB(BackEndDecode, -5) STUB(FrontEndAndBackEndDecode, -5)
STUB(Deinterlace, -5)    STUB(CreateRenderer, -5)

/* traced entry points */
int DVDDriverShowMPBuffer(Ctx *c, int idx, unsigned short *mode) { int rv_; tr(0, 0); rv_ = impl_ShowMPBuffer(c, idx, mode); tr(0, 1); return rv_; }
int DVDDriverDecode(Ctx *c, unsigned char *p, short *rect) { int rv_; tr(1, 0); rv_ = impl_Decode(c, p, rect); tr(1, 1); return rv_; }
int DVDDriverClearSP(Ctx *c, unsigned idx) { int rv_; tr(2, 0); rv_ = impl_ClearSP(c, idx); tr(2, 1); return rv_; }
int DVDDriverGetSPBuffer(Ctx *c, u32 *outA, u32 *outD) { int rv_; tr(3, 0); rv_ = impl_GetSPBuffer(c, outA, outD); tr(3, 1); return rv_; }
int DVDDriverApplySPDCSQ(Ctx *c, int idx, unsigned off, unsigned size) { int rv_; tr(4, 0); rv_ = impl_ApplySPDCSQ(c, idx, off, size); tr(4, 1); return rv_; }
int DVDDriverSetSPBuffer(Ctx *c, int idx, const unsigned short *r) { int rv_; tr(5, 0); rv_ = impl_SetSPBuffer(c, idx, r); tr(5, 1); return rv_; }
int DVDDriverShowSPBuffer(Ctx *c, int idx, const unsigned short *r) { int rv_; tr(6, 0); rv_ = impl_ShowSPBuffer(c, idx, r); tr(6, 1); return rv_; }
