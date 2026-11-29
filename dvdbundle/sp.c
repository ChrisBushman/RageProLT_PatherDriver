#include <stdlib.h>
#include <string.h>
#include "sp.h"

Sp *sp_new(void)
{
    Sp *s = (Sp *)calloc(1, sizeof *s); int i;
    if (!s) return 0;
    s->pool = (unsigned char *)malloc((size_t)SP_NBUF * (SP_A_BYTES + SP_B_BYTES + SP_D_BYTES) + 64);       /* (Apple's pool is 0xe0 bytes too short) */
    if (!s->pool) { free(s); return 0; }
    for (i = 0; i < SP_NBUF; i++) {
        unsigned char *base = (unsigned char *)(((unsigned long)s->pool + 31u) & ~31ul) + (size_t)i * (SP_A_BYTES + SP_B_BYTES + SP_D_BYTES);
        s->A[i] = base; s->B[i] = base + SP_A_BYTES; s->D[i] = base + SP_A_BYTES + SP_B_BYTES;
        sp_clear(s, i);
    }
    return s;
}
void sp_free(Sp *s) { int i; if (s) { for (i = 0; i < 3; i++) free(s->lst[i].v); free(s->pool); free(s); } }
void sp_clear(Sp *s, int idx)
{
    if (!s || idx < 0 || idx >= SP_NBUF) return;
    memset(s->A[idx], 0, SP_A_BYTES); memset(s->B[idx], 0xff, SP_B_BYTES); s->dirty = 1;
}

/* One display control command at D[idx][off] (spec 6.3).  Returns 0. */
int sp_dcsq(Sp *s, int idx, unsigned off, unsigned size)
{
    const unsigned char *d; unsigned end = off + size;
    if (!s || idx < 0 || idx >= SP_NBUF || off >= SP_D_BYTES) return 0;
    if (end > SP_D_BYTES) end = SP_D_BYTES;
    d = s->D[idx]; s->n_dcsq++; s->dirty = 1;
    switch (d[off]) {
    case 0: case 1: s->display = 1; break;                                      /* FSTA_DSP / STA_DSP */
    case 2: s->display = 0; break;                                              /* STP_DSP */
    case 3: if (off + 2 < end) s->colors = (s->colors & ~0xffff0000u) | ((unsigned)(d[off + 2] & 15) << 16) | ((unsigned)(d[off + 2] >> 4) << 20) | ((unsigned)(d[off + 1] & 15) << 24) | ((unsigned)(d[off + 1] >> 4) << 28); break;
    case 4: if (off + 2 < end) s->contr = ((unsigned)(d[off + 2] & 15)) | ((unsigned)(d[off + 2] >> 4) << 4) | ((unsigned)(d[off + 1] & 15) << 8) | ((unsigned)(d[off + 1] >> 4) << 12); break;
    case 5: if (off + 6 < end) {                                                /* SET_DAREA: 10-bit x/y pairs */
        unsigned sx = ((unsigned)d[off + 1] << 4 & 0x3f0) | (d[off + 2] >> 4), ex = ((unsigned)(d[off + 2] & 3) << 8) | d[off + 3];
        unsigned sy = ((unsigned)d[off + 4] << 4 & 0x3f0) | (d[off + 5] >> 4), ey = ((unsigned)(d[off + 5] & 3) << 8) | d[off + 6];
        s->left = sx; s->right = ex + 1; s->top = sy; s->bottom = ey + 1; } break;
    case 6: break;                                                              /* SET_DSPXA: the framework has already decoded the bitmap into A */
    case 7: {                                                                   /* CHG_COLCON: every LN_CTLI group (lines csln..ctln, ncon PX_CTLI entries) into B (spec 6.3) */
        unsigned p = off + 3; unsigned char *B = s->B[idx];
        while (p + 4 <= end && d[p] != 0x0f) {
            unsigned csln = ((unsigned)(d[p] & 3) << 8) | d[p + 1], ncon = d[p + 2] >> 4, ctln = ((unsigned)(d[p + 2] & 3) << 8) | d[p + 3], k, ln;
            if (p + 4 + 6 * ncon > end) break;
            for (k = 0; k < ncon && k < 8; k++) {
                const unsigned char *px = d + p + 4 + 6 * k; unsigned col = ((unsigned)px[0] << 8 | px[1]) & 0x3ff;
                for (ln = csln; ln <= ctln && ln < 576; ln++) { unsigned char *e = B + ((size_t)ln * 8 + k) * 8; memcpy(e, px + 2, 4); e[4] = (unsigned char)(col >> 8); e[5] = (unsigned char)col; e[6] = e[7] = 0; }
            }
            p += 4 + 6 * ncon;
        }
        } break;
    default: break;
    }
    return 0;
}

/* ---- composite span lists ---- */
static void lpush(SpList *l, unsigned off, unsigned len, unsigned alpha, unsigned val)
{
    if (l->n && l->v[l->n - 1].alpha == alpha && l->v[l->n - 1].val == val && l->v[l->n - 1].off + l->v[l->n - 1].len == off && l->v[l->n - 1].len + len < 65535u) { l->v[l->n - 1].len = (unsigned short)(l->v[l->n - 1].len + len); return; }
    if (l->n == l->cap) { int nc = l->cap ? l->cap * 2 : 1024; SpSpan *nv = (SpSpan *)realloc(l->v, (size_t)nc * sizeof *nv); if (!nv) return; l->v = nv; l->cap = nc; }
    l->v[l->n].off = off; l->v[l->n].len = (unsigned short)len; l->v[l->n].alpha = (unsigned char)alpha; l->v[l->n].val = (unsigned char)val; l->n++;
}

/* The sub-picture pixel at SP coordinates (x, y): 0..3 code -> alpha 0..16 and the palette colour (0x00YYCrCb).  Pixel order inside a 32-bit
 * big-endian word is LSB first (flags 0xf0, docs/re-notes/dvd-framework-sp.md); row 0 / column 0 = top / (left & ~15) of the display area. */
static int sp_px(const Sp *s, int x, int y, unsigned *col)
{
    int row = y - (int)s->top, c = x - (int)(s->left & ~15u), v; unsigned colors, contr, a, ci; const unsigned char *w;
    if (row < 0 || row >= 576 || c < 0 || c >= 768 || x < (int)s->left || x >= (int)s->right || y >= (int)s->bottom) return 0;
    w = s->A[s->cur] + (size_t)row * 192 + (size_t)(c >> 4) * 4;
    v = (w[3 - ((c & 15) >> 2)] >> (2 * (c & 3))) & 3;
    colors = s->colors; contr = s->contr;
    if (s->btn_on && x >= (int)s->btn_rect[1] && x < (int)s->btn_rect[3] && y >= (int)s->btn_rect[0] && y < (int)s->btn_rect[2]) { colors = s->btn_param & 0xffff0000u; contr = s->btn_param & 0xffffu; }
    {   /* CHG_COLCON: from the start pixel of the latest entry of this line on, that entry's colours / contrasts apply (start pixels count from the left edge of the display area) */
        const unsigned char *e = s->B[s->cur] + (size_t)row * 64; int k, px = x - (int)s->left;
        for (k = 0; k < 8; k++) { unsigned st = ((unsigned)e[k * 8 + 4] << 8) | e[k * 8 + 5]; if (st == 0xffffu) break; if ((int)st <= px) { colors = (((unsigned)e[k * 8] << 8) | e[k * 8 + 1]) << 16; contr = ((unsigned)e[k * 8 + 2] << 8) | e[k * 8 + 3]; } }
    }
    a = (contr >> (4 * v)) & 15u; if (!a) return 0;
    ci = (colors >> (16 + 4 * v)) & 15u; *col = s->pal[ci];
    return a == 15 ? 16 : (int)a;
}

int sp_noskip;            /* test hook: 1 = scan every row (reference for the blank-row skip) */
/* A row whose bitmap words are all zero shows only pixel value 0: it is blank when value 0 is transparent in every contrast source that can apply to it
 * (the global contrast, the button contrast inside the button rows, a CHG_COLCON entry of the row). */
static int row_blank(const Sp *s, int sy)
{
    int row = sy - (int)s->top, k; const unsigned *w; const unsigned char *e;
    if (sp_noskip) return 0;
    if (row < 0 || row >= 576) return 1;
    if (s->contr & 0xfu) return 0;
    if (s->btn_on && (s->btn_param & 0xfu) && sy >= (int)s->btn_rect[0] && sy < (int)s->btn_rect[2]) return 0;
    e = s->B[s->cur] + (size_t)row * 64;
    for (k = 0; k < 8; k++) { unsigned st = ((unsigned)e[k * 8 + 4] << 8) | e[k * 8 + 5]; if (st == 0xffffu) break; if (e[k * 8 + 3] & 0xfu) return 0; }
    w = (const unsigned *)(s->A[s->cur] + (size_t)row * 192);
    for (k = 0; k < 48; k++) if (w[k]) return 0;
    return 1;
}

int sp_build(Sp *s, int vw, int vh, int pitchY, int pitchC)
{
    int i, x, y, *xm = 0;
    if (!s) return 0;
    if (!s->dirty && s->b_w == vw && s->b_h == vh && s->b_py == pitchY && s->b_pc == pitchC) return s->any;
    for (i = 0; i < 3; i++) s->lst[i].n = 0;
    s->dirty = 0; s->b_w = vw; s->b_h = vh; s->b_py = pitchY; s->b_pc = pitchC; s->any = 0;
    if (!s->enabled || !s->display || s->right <= s->left || s->bottom <= s->top) return 0;
    {   /* video -> SP coordinates: the SP grid is 720 wide; half-height formats (240 / 288 lines) double the line number */
/* column map computed once per build (no per-pixel divide on a CPU without a fast divider) */
    xm = (int *)malloc(sizeof(int) * ((size_t)vw + 2));
    if (!xm) return 0;
    for (x = 0; x < vw + 2; x++) xm[x] = vw >= 704 ? x : (int)(((long)x * 720) / vw);
#define SPX(vx) (xm[(vx)])
#define SPY(vy) ((vh) <= 288 ? (vy) * 2 : (vy))
        for (y = 0; y < vh; y++) {
            int sy = SPY(y);
            if (sy < (int)s->top || sy >= (int)s->bottom || row_blank(s, sy)) continue;
            for (x = 0; x < vw; x++) {
                unsigned col = 0; int a = sp_px(s, SPX(x), sy, &col);
                if (a) lpush(&s->lst[0], (unsigned)(y * pitchY + x), 1, (unsigned)a, (col >> 16) & 0xff);
            }
        }
        for (y = 0; y < vh / 2; y++) {
            int sy0 = SPY(2 * y);
            if (sy0 + 2 < (int)s->top || sy0 >= (int)s->bottom || (row_blank(s, sy0) && row_blank(s, SPY(2 * y + 1)))) continue;
            for (x = 0; x < vw / 2; x++) {
                unsigned col = 0, c1; int a = 0, a1, k;
                for (k = 0; k < 4; k++) {                                  /* the covering luma pixel with the highest alpha decides the chroma sample */
                    a1 = sp_px(s, SPX(2 * x + (k & 1)), SPY(2 * y + (k >> 1)), &c1);
                    if (a1 > a) { a = a1; col = c1; }
                }
                if (a) { lpush(&s->lst[1], (unsigned)(y * pitchC + x), 1, (unsigned)a, col & 0xff); lpush(&s->lst[2], (unsigned)(y * pitchC + x), 1, (unsigned)a, (col >> 8) & 0xff); }
            }
        }
    }
    free(xm);
    s->any = s->lst[0].n > 0;
    return s->any;
}
