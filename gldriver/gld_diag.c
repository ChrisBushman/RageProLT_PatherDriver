/* gld_diag.c - see gld_diag.h.  Diagnostic builds only (-DGLD_DIAG); counters are plain unlocked words: a lost increment only blurs a number. */
#ifdef GLD_DIAG
#include "gld_diag.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/time.h>
#include <crt_externs.h>

volatile uint32_t gd_cnt[GD_NCNT];
int gd_kr_;
static volatile uint32_t gd_ksel, gd_kbusy, gd_kmax_us, gd_kmax_sel, gd_kmax_us_total;
static volatile uint64_t gd_kt0, gd_wt0;
static volatile const char *gd_w = "init";
static volatile int gd_started;
static pthread_mutex_t gd_mu = PTHREAD_MUTEX_INITIALIZER;

static uint64_t now_us(void) { struct timeval tv; gettimeofday(&tv, 0); return (uint64_t)tv.tv_sec * 1000000ull + (uint64_t)tv.tv_usec; }
void gd_where(const char *w) { gd_w = w; gd_wt0 = now_us(); }
void gd_kenter(uint32_t sel) { gd_start(); gd_ksel = sel; gd_kt0 = now_us(); gd_kbusy = 1; gd_cnt[GD_KCALL]++; }
void gd_kleave(void)
{
    uint64_t d = now_us() - gd_kt0; uint32_t us = d > 0xffffffffull ? 0xffffffffu : (uint32_t)d;
    gd_kbusy = 0; gd_kmax_us_total += us / 1000u;
    if (us > gd_kmax_us) { gd_kmax_us = us; gd_kmax_sel = gd_ksel; }
}

static void emit(const char *s, size_t n)
{
    char path[512]; const char *h = getenv("HOME"); int fd; off_t sz;
    if (h && *h) snprintf(path, sizeof path, "%s/Library/Logs/RageGLDiag.log", h); else snprintf(path, sizeof path, "/tmp/RageGLDiag.log");
    fd = open(path, O_WRONLY | O_APPEND | O_CREAT, 0644);
    if (fd < 0) return;
    sz = lseek(fd, 0, SEEK_END);
    if (sz > 4 * 1024 * 1024) { close(fd); fd = open(path, O_WRONLY | O_TRUNC | O_CREAT, 0644); if (fd < 0) return; }   /* cap: start over rather than grow without bound */
    (void)write(fd, s, n); close(fd);
}

static void *beat(void *arg)
{
    uint32_t last[GD_NCNT]; uint32_t i, still = 0, quiet = 0; uint64_t t0 = now_us(); char line[480]; const char *nm = "?"; int n; (void)arg;
    { char ***av = _NSGetArgv(); if (av && *av && (*av)[0]) { nm = strrchr((*av)[0], '/'); nm = nm ? nm + 1 : (*av)[0]; } }
    memset(last, 0, sizeof last);
    n = snprintf(line, sizeof line, "== RageGLDiag start pid %d proc \"%s\" (diagnostic build)\n", (int)getpid(), nm); emit(line, (size_t)n);
    for (;;) {
        uint32_t cur[GD_NCNT], d[GD_NCNT], any = 0, kbusy, ksel, kmx, kmxs, ktot; uint64_t t = now_us(), kms = 0, wms; const char *w;
        sleep(1); t = now_us();
        for (i = 0; i < GD_NCNT; i++) { cur[i] = gd_cnt[i]; d[i] = cur[i] - last[i]; last[i] = cur[i]; if (i != GD_FRAME && d[i]) any = 1; }
        kbusy = gd_kbusy; ksel = gd_ksel; kmx = gd_kmax_us; kmxs = gd_kmax_sel; ktot = gd_kmax_us_total; gd_kmax_us = 0; gd_kmax_us_total = 0;
        if (kbusy) kms = (t - gd_kt0) / 1000u;
        w = (const char *)gd_w; wms = (t - gd_wt0) / 1000u;
        if (d[GD_FRAME]) still = 0; else if (cur[GD_FRAME] || any || kbusy) still++;
        if (!d[GD_FRAME] && !any && !kbusy) quiet++; else quiet = 0;
        if (quiet > 300) continue;                       /* an idle process (WindowServer on a still desktop): stop writing until it does something again */
        if (!cur[GD_FRAME] && !any && !kbusy) continue;  /* never drew: not a game */
        pthread_mutex_lock(&gd_mu);
        n = snprintf(line, sizeof line,
            "t=%4lus pid %d %-14.14s %s fr %2u | kcalls %4u (in-kernel %4u ms, worst %5u us sel %u) | sub %u refused %u upl %u allocfail %u evict %u cpudraw %u replay %u pres %u | phase \"%s\" %lu ms ago\n",
            (unsigned long)((t - t0) / 1000000ull), (int)getpid(), nm, still >= 2 ? "*STALL*" : "       ", d[GD_FRAME], d[GD_KCALL], ktot, kmx, kmxs,
            d[GD_SUBMIT], d[GD_REFUSED], d[GD_UPLOAD], d[GD_ALLOCFAIL], d[GD_EVICT], d[GD_CPUDRAW], d[GD_REPLAY], d[GD_PRESENT], w, (unsigned long)wms);
        emit(line, (size_t)n);
        if (kbusy) { n = snprintf(line, sizeof line, "          IN KERNEL CALL sel %u for %lu ms (still inside at this sample)\n", ksel, (unsigned long)kms); emit(line, (size_t)n); }
        pthread_mutex_unlock(&gd_mu);
    }
    return 0;
}

void gd_start(void)
{
    pthread_t t;
    if (gd_started) return;
    gd_started = 1;
    if (pthread_create(&t, 0, beat, 0) != 0) gd_started = 0; else pthread_detach(t);
}
#endif
