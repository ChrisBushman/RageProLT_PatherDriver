/* tools/ragegl/sprite_bench.c - draw one recorded OpenRCT2 frame (GL11_DUMP) through (A) OpenGL exactly as the game's GL11 engine does and (B) RAGE_GL_SPRITES; compare pixels and time.
 * Build: cc -O2 -Wall -I../../common -o sprite_bench sprite_bench.c -framework ApplicationServices -framework OpenGL -framework IOKit -framework CoreFoundation ; GUI session.
 * usage: sprite_bench dump [width height [iterations]] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <unistd.h>
#include <sys/time.h>
#include <sys/resource.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl.h>
#include "ragegl.h"
#define GL_COLOR_INDEX8_EXT 0x80E5
#define GL_SHARED_TEXTURE_PALETTE_EXT 0x81FB
typedef void (*ctab_fn)(GLenum, GLenum, GLsizei, GLenum, GLenum, const GLvoid *);
static ctab_fn ctab;
typedef struct { uint32_t sub; int32_t page, blend; uint64_t pal; float v[16]; } Quad;
typedef struct { int size; unsigned char *px; GLuint tex; uint32_t off; } Page;
typedef struct { uint64_t key; unsigned char rgba[1024]; uint32_t seed; } Pal;
static Quad *Q; static uint32_t nQ; static Page P[256]; static int nP; static Pal L[1024]; static int nL; static int W = 640, H = 480;

static void die(const char *m) { fprintf(stderr, "%s\n", m); exit(1); }
static double now(void) { struct timeval t; gettimeofday(&t, 0); return t.tv_sec * 1000.0 + t.tv_usec / 1000.0; }
static double cpu(void) { struct rusage r; getrusage(RUSAGE_SELF, &r); return (r.ru_utime.tv_sec + r.ru_stime.tv_sec) * 1000.0 + (r.ru_utime.tv_usec + r.ru_stime.tv_usec) / 1000.0; }
static uint32_t r32(FILE *f) { uint32_t v = 0; if (fread(&v, 4, 1, f) != 1) die("short dump"); return v; }
static void load(const char *path)
{
    FILE *f = fopen(path, "rb"); uint32_t i, tag; if (!f) die("no dump");
    if (r32(f) != 0x51554144) die("bad dump");
    nQ = r32(f); Q = malloc(sizeof *Q * nQ);
    for (i = 0; i < nQ; i++) { Q[i].sub = r32(f); Q[i].page = (int)r32(f); Q[i].blend = (int)r32(f); (void)r32(f); fread(&Q[i].pal, 8, 1, f); if (fread(Q[i].v, 4, 16, f) != 16) die("short quads"); }
    while (fread(&tag, 4, 1, f) == 1) {
        if (tag == 0x50414745) { uint32_t ix = r32(f), sz = r32(f); if (ix >= 255) die("pages"); P[ix].size = sz; P[ix].px = malloc(sz * sz); if (fread(P[ix].px, 1, sz * sz, f) != sz * sz) die("short page"); if ((int)ix >= nP) nP = ix + 1; }
        else if (tag == 0x50414C20) { (void)r32(f); if (nL >= 1000) die("palettes"); fread(&L[nL].key, 8, 1, f); fread(L[nL].rgba, 1, 1024, f); nL++; }
        else die("bad section");
    }
    fclose(f);
    if (getenv("STRESS")) {
        for (i = 0; i < nQ; i++) if (Q[i].page >= 0 && !Q[i].blend && Q[i].pal == 0 && (i & 1)) Q[i].pal = 0x7777ull;
        { int k, c; for (k = 0; k < nL && L[k].key != 0; k++) { } if (k == nL) die("no palette 0"); L[nL].key = 0x7777ull; for (c = 0; c < 256; c++) { unsigned char *d = L[nL].rgba + 4 * c, *o = L[k].rgba + 4 * c; d[0] = o[1]; d[1] = o[2]; d[2] = o[0]; d[3] = o[3]; } nL++; }
    }
}
static Pal *pal_of(uint64_t key) { int i; for (i = 0; i < nL; i++) if (L[i].key == key) return &L[i]; die("missing palette"); return 0; }

/* ---- A: OpenGL, as GL11DrawingEngine ---- */
static void gl_setup(void)
{
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i; CGLPixelFormatObj pf = 0; CGLContextObj ctx = 0; long npix = 0; unsigned char *mem = calloc((size_t)W * H, 4);
    CGGetActiveDisplayList(8, ids, &n);
    for (i = 0; i < n; i++) {
        CGLPixelFormatAttribute at[] = { kCGLPFAOffScreen, kCGLPFAAccelerated, kCGLPFAColorSize, (CGLPixelFormatAttribute)32, kCGLPFADisplayMask, (CGLPixelFormatAttribute)CGDisplayIDToOpenGLDisplayMask(ids[i]), (CGLPixelFormatAttribute)0 };
        if (CGLChoosePixelFormat(at, &pf, &npix) || !pf) { pf = 0; continue; }
        if (CGLCreateContext(pf, NULL, &ctx) || !ctx) continue;
        if (CGLSetOffScreen(ctx, W, H, W * 4, mem)) die("CGLSetOffScreen failed");
        CGLSetCurrentContext(ctx);
        if (strstr((const char *)glGetString(GL_RENDERER), "Rage")) break;
        ctx = 0;
    }
    if (!ctx) die("no Rage context");
    ctab = (ctab_fn)dlsym(RTLD_DEFAULT, "glColorTableEXT");
    glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glEnable(GL_SCISSOR_TEST); glScissor(0, 0, W, H); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glEnable(GL_SHARED_TEXTURE_PALETTE_EXT);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE); glAlphaFunc(GL_GREATER, 0.0f); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (i = 0; i < (CGDisplayCount)nP; i++) {
        glGenTextures(1, &P[i].tex); glBindTexture(GL_TEXTURE_2D, P[i].tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, P[i].size, P[i].size, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, P[i].px);
    }
    glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_TEXTURE_COORD_ARRAY);
}
static int noflush;
static void gl_frame(const float *verts)
{
    uint64_t curpal = ~0ull; int curpage = -1, curblend = -2, tex = -1; uint32_t a, b;
    for (a = 0; a < nQ; a = b) {
        const Quad *m = &Q[a];
        for (b = a + 1; b < nQ && Q[b].pal == m->pal && Q[b].blend == m->blend && Q[b].page == m->page; b++) { }
        if (tex != (m->page >= 0)) { tex = m->page >= 0; if (tex) glEnable(GL_TEXTURE_2D); else { glDisable(GL_TEXTURE_2D); glDisable(GL_ALPHA_TEST); } curblend = -2; }
        if (tex && curpal != m->pal) { curpal = m->pal; ctab(GL_SHARED_TEXTURE_PALETTE_EXT, GL_RGBA8, 256, GL_RGBA, GL_UNSIGNED_BYTE, pal_of(m->pal)->rgba); }
        if (curblend != m->blend) { curblend = m->blend; if (curblend == 1) { glEnable(GL_BLEND); glBlendFunc(GL_DST_COLOR, GL_ZERO); glDisable(GL_ALPHA_TEST); } else { glDisable(GL_BLEND); if (tex) glEnable(GL_ALPHA_TEST); } }
        if (tex && curpage != m->page) { curpage = m->page; glBindTexture(GL_TEXTURE_2D, P[m->page].tex); }
        if (!tex) glColor3ub((m->pal >> 16) & 0xFF, (m->pal >> 8) & 0xFF, m->pal & 0xFF);
        glVertexPointer(2, GL_FLOAT, 16, verts + 16 * a); glTexCoordPointer(2, GL_FLOAT, 16, verts + 16 * a + 2); glDrawArrays(GL_QUADS, 0, (b - a) * 4);
    }
    if (!noflush) glFlush();
}

/* ---- B: the sprite list ---- */
static ragegl_t C; static uint32_t target;
static uint32_t vram(uint32_t len, uint32_t align) { uint32_t off = 0; if (ragegl_alloc(C, len, align, &off)) die("out of video memory"); return off; }
static void vput(uint32_t off, const void *p, uint32_t len, uint32_t fl)
{ uint32_t d = 0; while (d < len) { uint32_t n = len - d > 0x80000u ? 0x80000u : len - d; if (ragegl_vwrite(C, off + d, (const char *)p + d, n, fl)) die("vwrite"); d += n; } }
static uint32_t seed_of(const unsigned char *rgba)
{
    static uint32_t seed[1024]; uint32_t c, off = vram(4096, 4096); memset(seed, 0, sizeof seed);
    for (c = 0; c < 256; c++) seed[4 * c + 2 * ((c >> 3) & 1)] = ((rgba[4 * c] >> 3) << 11) | ((rgba[4 * c + 1] >> 2) << 5) | (rgba[4 * c + 2] >> 3);
    vput(off, seed, 4096, 2); return off;
}
static uint32_t fbits(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
static uint32_t lg(uint32_t n) { uint32_t l = 0; while ((1u << l) < n) l++; return l; }
static void pair(RageSpriteState *s, uint32_t r, uint32_t v) { s->pairs[2 * s->npairs] = r; s->pairs[2 * s->npairs + 1] = v; s->npairs++; }
static void state_make(RageSpriteState *s, uint32_t tex_off, int size, uint32_t seed, int blend)
{
    uint32_t l = lg(size), tc = (1u << 9) | (1u << 17) | (1u << 18);
    memset(s, 0, sizeof *s); s->seed_off = seed;
    pair(s, 0x05c0 + 4 * l, tex_off);                                       /* TEX_[log2]_OFF */
    pair(s, 0x0770, l | (l << 4) | (l << 8));                               /* TEX_SIZE_PITCH */
    pair(s, 0x0774, tc); pair(s, 0x0774, tc | (1u << 23));                  /* TEX_CNTL: 0 -> 1 flushes the texture cache */
    pair(s, 0x05fc, blend ? 0x0102089bu : 0x0101009bu);                     /* SCALE_3D_CNTL: textured, replace; DST_COLOR/ZERO or opaque */
    pair(s, 0x0550, blend ? 0x470u : 0x451u);                               /* ALPHA_TST_CNTL: off / texel alpha > 0 */
    pair(s, 0x0304, 0); pair(s, 0x054c, 0); pair(s, 0x06c8, 0xffffffffu);   /* SETUP_CNTL, Z_CNTL, DP_WRITE_MASK */
    if (!blend) { pair(s, 0x0700, 0); pair(s, 0x0704, 0xff); pair(s, 0x0708, 0x02000005u); } else pair(s, 0x0708, 0);   /* index 0 is transparent */
    pair(s, 0x06d4, 0x00070007u); pair(s, 0x06d8, 0x00000505u);             /* DP_MIX, DP_SRC */
}
static int by_sub(const void *a, const void *b) { uint32_t x = (*(const Quad *const *)a)->sub, y = (*(const Quad *const *)b)->sub; return x < y ? -1 : x > y; }
static unsigned xflags; static unsigned char *blob; static uint32_t blob_len; static int nseedchg;
static void vget(uint32_t off, void *p, uint32_t len) { uint32_t d = 0; while (d < len) { uint32_t n = len - d > 0x80000u ? 0x80000u : len - d; if (ragegl_vread(C, off + d, (char *)p + d, n, 2)) die("vread"); d += n; } }
static int fb;                                     /* bytes per pixel of the pixel-check target: 4, or 2 (SMALL=1) */
static void grab(uint16_t *got, uint32_t *got32)
{
    int i;
    if (fb == 4) { vget(target, got32, (uint32_t)W * H * 4); for (i = 0; i < W * H; i++) got[i] = (uint16_t)(((got32[i] >> 8) & 0xf800) | ((got32[i] >> 5) & 0x07e0) | ((got32[i] >> 3) & 0x1f)); }
    else { uint32_t d = 0, len = (uint32_t)W * H * 2; while (d < len) { uint32_t n = len - d > 0x80000u ? 0x80000u : len - d; if (ragegl_vread(C, target + d, (char *)got + d, n, 1)) die("vread"); d += n; } }
}
static void sprites_build(int subm, int shared, int tiny, RageSpriteState *states, uint32_t nstate, const int *qstate)
{
    const Quad **o = malloc(sizeof *o * nQ); uint32_t i, ns = 0, lastseed = 0; RageSpriteHdr *h; RageSprite *sp; const float e = 1.0f / 32768.0f;
    for (i = 0; i < nQ; i++) o[i] = &Q[i];
    if (subm) qsort(o, nQ, sizeof *o, by_sub);
    free(blob); blob = malloc(sizeof *h + nstate * sizeof *states + nQ * sizeof *sp); h = (RageSpriteHdr *)blob;
    memcpy(blob + sizeof *h, states, nstate * sizeof *states); sp = (RageSprite *)(blob + sizeof *h + nstate * sizeof *states); nseedchg = 0;
    for (i = 0; i < nQ; i++) {
        const Quad *q = o[i]; int x0 = (int)q->v[0], y0 = (int)q->v[1], x1 = (int)q->v[8], y1 = (int)q->v[9]; RageSprite *s = &sp[ns];
        if (tiny) { x1 = x0 + 1; y1 = y0 + 1; }
        if (x1 <= x0 || y1 <= y0) continue;
        s->xy0 = ((uint32_t)(x0 * 4) << 16) | ((uint32_t)(y0 * 4) & 0xffffu); s->xy1 = ((uint32_t)(x1 * 4) << 16) | ((uint32_t)(y1 * 4) & 0xffffu);
        s->s0 = fbits(q->v[2] * (1.0f - 2.0f * e) + e); s->t0 = fbits(q->v[3] * (1.0f - 2.0f * e) + e); s->s1 = fbits(q->v[10] * (1.0f - 2.0f * e) + e); s->t1 = fbits(q->v[11] * (1.0f - 2.0f * e) + e);
        s->ooa = fbits(1.0f / (float)((x1 - x0) * (y1 - y0))); s->state = qstate[q - Q]; ns++;
        if (states[s->state].seed_off != lastseed) { lastseed = states[s->state].seed_off; nseedchg++; }
    }
    h->nstate = nstate; h->nsprite = ns; h->flags = (shared ? RAGE_SPRITE_SHARED : 0) | xflags; h->pad = 0;
    blob_len = sizeof *h + nstate * sizeof *states + ns * sizeof *sp; free(o);
}
static void sprites_frame(void) { ragegl_t c = C; kern_return_t kr = RGL_CALL(RAGE_GL_SPRITES, 2, 0, (uint32_t)(uintptr_t)blob, blob_len); if (kr) { fprintf(stderr, "RAGE_GL_SPRITES: 0x%x\n", (unsigned)kr); exit(1); } }
static void drain(void) { uint32_t x; (void)ragegl_vread(C, target, &x, 4, 2); }
static void retarget(int bpp) { if (ragegl_target(C, target, W, bpp, W, H) || ragegl_scissor(C, 0, W - 1, 0, H - 1)) die("target"); }

/* 565 compare against the reference */
static int diff_count(const uint16_t *a, const uint16_t *b, int *fx, int *fy) { int x, y, n = 0; for (y = 0; y < H; y++) for (x = 0; x < W; x++) if (a[y * W + x] != b[y * W + x]) { if (!n) { *fx = x; *fy = y; } n++; } return n; }
static void save(const char *name, const uint16_t *p) { FILE *f = fopen(name, "wb"); int i; if (!f) return; fprintf(f, "P6\n%d %d\n255\n", W, H); for (i = 0; i < W * H; i++) { unsigned v = p[i]; fputc((v >> 11) * 255 / 31, f); fputc(((v >> 5) & 63) * 255 / 63, f); fputc((v & 31) * 255 / 31, f); } fclose(f); }

int main(int argc, char **argv)
{
    uint32_t i, j; int iters, it, mode, tiny, fx = 0, fy = 0, fails = 0; float *va; uint16_t *ref, *got; unsigned char *rgb; double t0, c0; uint32_t *got32;
    RageSpriteState *states; uint32_t nstate = 0; int *qstate; int (*skey)[3];
    if (argc < 2) die("usage: sprite_bench dump [width height [iterations]]");
    if (argc > 3) { W = atoi(argv[2]); H = atoi(argv[3]); }
    iters = argc > 4 ? atoi(argv[4]) : 30;
    setvbuf(stdout, 0, _IONBF, 0);
    load(argv[1]); printf("dump: %u quads, %d pages, %d palettes, target %dx%d\n", nQ, nP, nL, W, H);
    va = malloc(sizeof(float) * 16 * nQ); ref = malloc((size_t)W * H * 2); got = malloc((size_t)W * H * 2); got32 = malloc((size_t)W * H * 4); rgb = malloc((size_t)W * H * 4);

    /* A (NOGL=1: skip it and take the reference picture from an earlier REFONLY=1 run, so its textures are not in video memory) */
    if (getenv("NOGL")) { FILE *f = fopen("sprite_ref.ppm", "rb"); int w, h, m; if (!f || fscanf(f, "P6 %d %d %d", &w, &h, &m) != 3 || w != W || h != H) die("no reference"); fgetc(f);
        for (i = 0; i < (uint32_t)(W * H); i++) { int r = fgetc(f), g = fgetc(f), bl = fgetc(f); ref[i] = (uint16_t)((((r * 31 + 127) / 255) << 11) | (((g * 63 + 127) / 255) << 5) | ((bl * 31 + 127) / 255)); } fclose(f); }
    else {
    gl_setup();
    for (tiny = 0; tiny < 2; tiny++) {
        for (i = 0; i < nQ; i++) { float *v = va + 16 * i; memcpy(v, Q[i].v, 64); if (tiny) { v[4] = v[8] = v[0] + 1; v[9] = v[13] = v[1] + 1; } }
        glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); gl_frame(va); glFinish();
        noflush = 1; t0 = now(); c0 = cpu(); for (it = 0; it < iters; it++) gl_frame(va); glFinish(); noflush = 0;
        printf("A OpenGL               %s: %7.1f ms/frame wall, %7.1f ms processor\n", tiny ? "1-pixel quads" : "full frame   ", (now() - t0) / iters, (cpu() - c0) / iters);
        if (!tiny) {
            uint32_t keep = nQ; nQ = 0; noflush = 1; t0 = now(); c0 = cpu(); for (it = 0; it < iters; it++) gl_frame(va); glFinish(); noflush = 0; nQ = keep;
            printf("A OpenGL               empty frame  : %7.1f ms/frame wall, %7.1f ms processor (the off-screen context's own cost per flush)\n", (now() - t0) / iters, (cpu() - c0) / iters);
            glClear(GL_COLOR_BUFFER_BIT); gl_frame(va); glFinish(); glPixelStorei(GL_PACK_ALIGNMENT, 1); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rgb);
            for (j = 0; j < (uint32_t)H; j++) for (i = 0; i < (uint32_t)W; i++) { const unsigned char *p = rgb + ((size_t)(H - 1 - j) * W + i) * 4; ref[j * W + i] = (uint16_t)(((p[0] >> 3) << 11) | ((p[1] >> 2) << 5) | (p[2] >> 3)); }
            save("sprite_ref.ppm", ref);
            {   int n2, k; glClear(GL_COLOR_BUFFER_BIT); gl_frame(va); glFinish(); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, rgb);
                for (k = 0, n2 = 0; k < W * H; k++) { const unsigned char *p = rgb + ((size_t)(H - 1 - k / W) * W + k % W) * 4; if (ref[k] != (uint16_t)(((p[0] >> 3) << 11) | ((p[1] >> 2) << 5) | (p[2] >> 3))) n2++; }
                printf("A drawn a second time: %d pixels differ from the first\n", n2); }
        }
    }
    { CGLContextObj cc = CGLGetCurrentContext(); CGLSetCurrentContext(NULL); CGLDestroyContext(cc); }
    if (getenv("REFONLY")) return 0;
    }

    /* B */
    if (ragegl_open(&C)) die("open");
    fb = getenv("SMALL") ? 2 : 4; target = vram((uint32_t)W * H * fb, 4096);
    retarget(fb);
    for (i = 0; i < (uint32_t)nP; i++) { if (getenv("SHAREPAGES") && i >= 32) { P[i].off = P[1 + i % 31].off; continue; }   /* timing only: the picture is wrong */
        P[i].off = vram((uint32_t)P[i].size * P[i].size, 4096); vput(P[i].off, P[i].px, (uint32_t)P[i].size * P[i].size, 0); }
    for (i = 0; i < (uint32_t)nL; i++) L[i].seed = 0;
    states = malloc(sizeof *states * RAGE_SPRITE_MAX_STATES); skey = malloc(sizeof *skey * RAGE_SPRITE_MAX_STATES); qstate = malloc(sizeof *qstate * nQ);
    {   static unsigned char white[64]; uint32_t flatoff; static struct { uint64_t pal; uint32_t seed; } fl[64]; int nfl = 0, k, palix; 
        memset(white, 1, sizeof white); flatoff = vram(64, 32); vput(flatoff, white, 64, 0);
        for (i = 0; i < nQ; i++) {
            const Quad *q = &Q[i]; uint32_t seed, toff; int size;
            if (q->page >= 0) { Pal *p = pal_of(q->pal); if (!p->seed) p->seed = seed_of(p->rgba); seed = p->seed; toff = P[q->page].off; size = P[q->page].size; palix = (int)(p - L); }
            else {                                       /* a flat rectangle: an 8x8 page of index 1 with the colour as that palette entry */
                for (k = 0; k < nfl && fl[k].pal != q->pal; k++) { }
                if (k == nfl) { unsigned char c[1024]; if (nfl == 64) die("flat colours"); memset(c, 0, sizeof c); c[4] = (q->pal >> 16) & 255; c[5] = (q->pal >> 8) & 255; c[6] = q->pal & 255; fl[nfl].pal = q->pal; fl[nfl].seed = seed_of(c); nfl++; }
                seed = fl[k].seed; toff = flatoff; size = 8; palix = 1000 + k;
            }
            for (j = 0; j < nstate; j++) if (skey[j][0] == q->page && skey[j][1] == palix && skey[j][2] == q->blend) break;
            if (j == nstate) { if (nstate == RAGE_SPRITE_MAX_STATES) die("states"); skey[j][0] = q->page; skey[j][1] = palix; skey[j][2] = q->blend; state_make(&states[j], toff, size, seed, q->blend); nstate++; }
            qstate[i] = j;
        }
    }
    printf("B: %u register states\n", nstate);
    /* pixel check of every variant first: which in-stream changes draw what OpenGL draws */
    for (mode = 0; mode < 2; mode++) for (it = 0; it < 12; it++) {
        int n, bar = it >> 1, pro = it & 1;
        xflags = (bar << 8) | (pro ? RAGE_SPRITE_PROLOGUE : 0); sprites_build(mode, 0, 0, states, nstate, qstate);
        retarget(fb); ragegl_fill(C, 0, 0, W, H, 0); sprites_frame(); grab(got, got32);
        n = diff_count(ref, got, &fx, &fy);
        printf("check %s barrier %d prologue-every %d: %d pixels differ\n", mode ? "draw order " : "game's sort", bar, pro, n);
    }
    xflags = argc > 5 ? (unsigned)strtoul(argv[5], 0, 0) : 0;
    for (mode = 0; mode < 4; mode++) {
        int subm = mode & 1, shared = mode >> 1, n;
        char name[64]; sprintf(name, "%s, %s", subm ? "draw order " : "game's sort", shared ? "4 vertices" : "6 vertices");
        for (tiny = 0; tiny < 2; tiny++) {
            int bpp;
            sprites_build(subm, shared, tiny, states, nstate, qstate);
            for (bpp = fb; bpp >= 2; bpp -= 2) {
                retarget(bpp); ragegl_fill(C, 0, 0, W, H, 0); sprites_frame(); drain();
                t0 = now(); c0 = cpu(); for (it = 0; it < iters; it++) sprites_frame(); drain();
                printf("B %s %d-bit %s: %7.1f ms/frame wall, %7.1f ms processor (%d palette loads)\n", name, bpp * 8, tiny ? "1-pixel quads" : "full frame   ", (now() - t0) / iters, (cpu() - c0) / iters, nseedchg);
            }
            if (!tiny) {
                retarget(fb); ragegl_fill(C, 0, 0, W, H, 0); sprites_frame(); grab(got, got32);
                n = diff_count(ref, got, &fx, &fy);
                printf("  pixels differing from A: %d of %d%s", n, W * H, n ? "" : "\n"); if (n) { printf(" (first at %d,%d: A %04x B %04x)\n", fx, fy, ref[fy * W + fx], got[fy * W + fx]); fails++; }
                { char fn[64]; sprintf(fn, "sprite_b%d.ppm", mode); save(fn, got); }
            }
        }
    }
    if (getenv("REPEAT")) {
        int rep = atoi(getenv("REPEAT")), k, most = 0, bad = 0; long loads = 0; uint16_t *first = malloc((size_t)W * H * 2 + 4);
        sprites_build(1, 1, 0, states, nstate, qstate); retarget(fb);
        for (it = 0; it < rep; it++) {
            ragegl_fill(C, 0, 0, W, H, 0); sprites_frame(); loads += nseedchg; grab(got, got32);
            if (!it) memcpy(first, got, (size_t)W * H * 2);
            k = diff_count(first, got, &fx, &fy); if (k) bad++; if (k > most) most = k;
        }
        printf("repeat: %d identical frames in draw order, %ld palette loads; %d frames differ from the first one, at most %d pixels\n", rep, loads, bad, most);
        printf("first frame against OpenGL: %d pixels differ\n", diff_count(ref, first, &fx, &fy));
    }
    ragegl_close(C);
    return fails ? 2 : 0;
}
