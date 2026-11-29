/* sp_build blank-row skip must give exactly the spans of the full scan: gcc -O2 -I dvdbundle -o skiptest tools/dvd/sp_skiptest.c dvdbundle/sp.c && ./skiptest */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sp.h"
extern int sp_noskip;
static unsigned rnd(void) { static unsigned x = 12345; x = x * 1664525u + 1013904223u; return x >> 8; }
static unsigned long hash(Sp *s) { unsigned long h = 2166136261UL; int i, k; for (i = 0; i < 3; i++) { h = (h ^ (unsigned long)s->lst[i].n) * 16777619UL; for (k = 0; k < s->lst[i].n; k++) { SpSpan *v = &s->lst[i].v[k]; h = (h ^ v->off) * 16777619UL; h = (h ^ v->len) * 16777619UL; h = (h ^ v->alpha) * 16777619UL; h = (h ^ v->val) * 16777619UL; } } return h; }
int main(void)
{
    int it, bad = 0, vw, vh, nonempty = 0;
    for (it = 0; it < 400; it++) {
        Sp *s = sp_new(); int r, k;
        vw = (it & 1) ? 720 : 352; vh = (it & 2) ? 480 : 240;
        s->enabled = s->display = 1; s->cur = 0; s->top = 2; s->left = 0; s->bottom = 480; s->right = 720;
        for (k = 0; k < 16; k++) s->pal[k] = 0x00808080u + (unsigned)k * 0x01010101u;
        s->colors = (rnd() & 0xffff) << 16; s->contr = (it & 4) ? (rnd() & 0xfff0) : (rnd() & 0xffff);
        for (r = 0; r < 576; r++) if ((rnd() % 7) == 0) { int c; for (c = 0; c < 48; c++) ((unsigned *)(s->A[0] + r * 192))[c] = (rnd() % 3) ? 0 : rnd() * 2654435761u; }
        if (it & 8) { int b; for (b = 0; b < 20; b++) { int rr = rnd() % 576; unsigned char *e = s->B[0] + rr * 64; memset(e, 0xff, 64); e[0] = rnd(); e[1] = rnd(); e[2] = rnd(); e[3] = rnd(); e[4] = 0; e[5] = rnd() % 100; if (b & 1) { e[8 + 4] = 0xff; e[8 + 5] = 0xff; } } }
        if (it & 16) { s->btn_on = 1; s->btn_rect[0] = rnd() % 300; s->btn_rect[1] = rnd() % 300; s->btn_rect[2] = s->btn_rect[0] + 30; s->btn_rect[3] = s->btn_rect[1] + 200; s->btn_param = (rnd() & 0xffff) << 16 | (rnd() & 0xffff); }
        sp_noskip = 1; s->dirty = 1; sp_build(s, vw, vh, 768, 384); { unsigned long h1 = hash(s); int n1 = s->lst[0].n + s->lst[1].n;
        sp_noskip = 0; s->dirty = 1; sp_build(s, vw, vh, 768, 384); if (hash(s) != h1) { bad++; printf("MISMATCH it %d\n", it); } if (n1) nonempty++; }
        sp_free(s);
    }
    printf("%d cases, %d with spans, %d mismatches\n", 400, nonempty, bad); return bad != 0;
}
