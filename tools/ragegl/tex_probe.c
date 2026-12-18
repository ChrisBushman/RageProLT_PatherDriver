/* tools/ragegl/tex_probe.c - Rage LT Pro texture-format / texture-palette experiments (docs/re-notes/texture-formats.md).
 * Needs a kext built with RAGE_DEBUG_ENGTEST (RAGE_GL_TEX_PROBE).  Every call draws ONE 1:1 textured quad from a square texture into a 64x64 ARGB8888 block through the kernel's
 * proven recipe; the only things this tool chooses are the texel datatype code (DP_PIX_WIDTH[31:28]) and writes to TEX_PALETTE_INDEX (0x740) / TEX_PALETTE (0x77c).
 *   tex_probe regs                          read 0x740 and 0x77c (no write, no draw)
 *   tex_probe sweep [lg] [pattern]          draw the same texture bytes with every datatype code 0..15 and show what arrives
 *   tex_probe raw FMT LG OP IDX DATA [pat]  one call (numbers accept 0x...); OP bits: 1 write 0x740, 2 write 0x77c, 4 draw
 * pattern: ramp (default; byte k = k*37+11), zero, idx (byte k = k & 255), argb (texel k = ARGB8888 bytes B G R A = k, 2k, 3k, 255)
 * The destination is pre-filled with 0xA5; a pixel still 0xA5A5A5A5 was never written.  Texture bytes are placed in VRAM exactly as given (no swapping). */
#include "ragegl.h"
#include <stdlib.h>
#define TB 16384u
static uint32_t g_rep = 1;
static ragegl_t c; static uint32_t texOff, dstOff;
static unsigned char tex[TB], dst[TB];

static void fill(const char *pat, uint32_t lg)
{
    uint32_t k, n = 1u << (2 * lg);
    memset(tex, 0, TB);
    for (k = 0; k < TB; k++) {
        if (!strncmp(pat, "w=", 2)) { uint32_t w = (uint32_t)strtoul(pat + 2, 0, 16); tex[k] = (unsigned char)(w >> (8 * (3 - (k & 3)))); }   /* w=b0b1b2b3 hex: byte 0 is the first in memory */
        else if (!strcmp(pat, "u32")) { if ((k & 3) == 0) tex[k] = (unsigned char)((k >> 2) & 0xff); else if ((k & 3) == 1) tex[k] = (unsigned char)((k >> 2) >> 8); else tex[k] = 0; }
        else if (!strcmp(pat, "u16")) tex[k] = (k & 1) ? (unsigned char)((k >> 1) >> 8) : (unsigned char)((k >> 1) & 0xff);
        else if (!strncmp(pat, "c=", 2)) tex[k] = (unsigned char)strtoul(pat + 2, 0, 0);
        else if (!strcmp(pat, "zero")) tex[k] = 0;
        else if (!strcmp(pat, "idx")) tex[k] = (unsigned char)k;
        else tex[k] = (unsigned char)(k * 37u + 11u);
    }
    if (!strcmp(pat, "argb")) for (k = 0; k < n && k * 4 + 3 < TB; k++) { tex[4*k] = (unsigned char)k; tex[4*k+1] = (unsigned char)(2*k); tex[4*k+2] = (unsigned char)(3*k); tex[4*k+3] = 255; }
}
static uint32_t g_toff_add;   /* byte offset added to the texture block for the next probe draw (env SD for the seed, ID for the index texture in map mode) */
static int probe(uint32_t fmt, uint32_t lg, uint32_t op, uint32_t idx, uint32_t data, uint32_t *r740, uint32_t *r77c, int draw_prefill)
{
    kern_return_t kr;
    if (draw_prefill) {
        memset(dst, 0xA5, TB);
        if (ragegl_vwrite(c, dstOff, dst, TB, 0)) { printf("vwrite dst failed\n"); return -1; }
    }
    kr = RGL_CALL(RAGE_GL_TEX_PROBE, 4, 2, texOff + g_toff_add, dstOff, (fmt & 15u) | (lg << 4) | (op << 8) | (idx << 16) | ((g_rep - 1) << 24), data, r740, r77c);
    if (kr) { printf("TEX_PROBE failed 0x%x (0xe00002c2 bad arg, 0xe00002e2 not ready, 0xe00002d6 timeout/engine reset, 0xe00002c7 unsupported = kext lacks RAGE_DEBUG_ENGTEST)\n", (unsigned)kr); return -1; }
    if (op & 4u) if (ragegl_vread(c, dstOff, dst, TB, 0)) { printf("vread failed\n"); return -1; }
    return 0;
}
static void show(uint32_t lg)
{
    uint32_t S = 1u << lg, x, y, written = 0;
    for (y = 0; y < 64; y++) for (x = 0; x < 64; x++) { const unsigned char *p = dst + (y * 64 + x) * 4; if (!(p[0] == 0xA5 && p[1] == 0xA5 && p[2] == 0xA5 && p[3] == 0xA5)) written++; }
    printf("  pixels written %u (expected %u)\n", written, S * S);
    for (y = 0; y < (getenv("WIDE") ? 4u : 2u); y++) { printf("  row %u (B G R A):", y); for (x = 0; x < (getenv("WIDE") ? 16u : 8u); x++) { const unsigned char *p = dst + (y * 64 + x) * 4; printf(" %02x%02x%02x%02x", p[0], p[1], p[2], p[3]); } printf("\n"); }
}
int main(int argc, char **argv)
{
    uint32_t r740, r77c, gen, feat, end, fl, epoch; const char *mode = argc > 1 ? argv[1] : "regs";
    if (ragegl_open(&c)) { printf("cannot open the GL client\n"); return 99; }
    if (ragegl_info(c, &gen, &feat, &end, &fl)) { printf("info failed\n"); return 98; }
    if (0) {}
    if (RGL_CALL(RAGE_GL_ALLOC, 2, 2, TB, 4096u, &dstOff, &epoch) || RGL_CALL(RAGE_GL_ALLOC, 2, 2, 2u * TB, 4096u, &texOff, &epoch)) { printf("alloc failed\n"); return 97; }
    if (getenv("SHOWOFF")) printf("texOff 0x%x dstOff 0x%x\n", (unsigned)texOff, (unsigned)dstOff);
    if (!strcmp(mode, "regs")) {
        if (probe(0, 4, 0, 0, 0, &r740, &r77c, 0)) return 1;
        printf("TEX_PALETTE_INDEX(0x740)=0x%08x  TEX_PALETTE(0x77c)=0x%08x\n", (unsigned)r740, (unsigned)r77c);
    } else if (!strcmp(mode, "sweep")) {
        uint32_t lg = argc > 2 ? (uint32_t)strtoul(argv[2], 0, 0) : 4, f; const char *pat = argc > 3 ? argv[3] : "ramp";
        fill(pat, lg);
        if (ragegl_vwrite(c, texOff, tex, TB, 0)) { printf("vwrite tex failed\n"); return 1; }
        printf("sweep: %ux%u texture, pattern %s, texture bytes 0..7:", 1u << lg, 1u << lg, pat); { int i; for (i = 0; i < 8; i++) printf(" %02x", tex[i]); } printf("\n");
        for (f = 0; f < 16; f++) { printf("fmt %2u:\n", (unsigned)f); if (probe(f, lg, 4, 0, 0, &r740, &r77c, 1)) { printf("  (stopping: engine/kext refused fmt %u)\n", (unsigned)f); continue; } show(lg); }
    } else if (!strcmp(mode, "raw") && argc >= 7) {
        uint32_t fmt = (uint32_t)strtoul(argv[2], 0, 0), lg = (uint32_t)strtoul(argv[3], 0, 0), op = (uint32_t)strtoul(argv[4], 0, 0), idx = (uint32_t)strtoul(argv[5], 0, 0), data = (uint32_t)strtoul(argv[6], 0, 0);
        const char *pat = argc > 7 ? argv[7] : "ramp";
        if (argc > 8) g_rep = (uint32_t)strtoul(argv[8], 0, 0);
        fill(pat, lg);
        if (ragegl_vwrite(c, texOff, tex, TB, 0)) { printf("vwrite tex failed\n"); return 1; }
        if (probe(fmt, lg, op, idx, data, &r740, &r77c, 1)) return 1;
        printf("fmt %u lg %u op %u idx %u data 0x%08x -> 0x740=0x%08x 0x77c=0x%08x\n", (unsigned)fmt, (unsigned)lg, (unsigned)op, (unsigned)idx, (unsigned)data, (unsigned)r740, (unsigned)r77c);
        if (op & 4u) show(lg);
    } else if (!strcmp(mode, "map") && argc >= 3) {   /* map SEEDLG: seed the cache with a 2^SEEDLG square RGB565 texture whose texel t = t, then draw a 16x16 CI8 texture whose texel (x,y) = 16y+x and print, per index, the 565 value that came out */
        uint32_t sl = (uint32_t)strtoul(argv[2], 0, 0), x, y, txor = argc > 3 ? (uint32_t)strtoul(argv[3], 0, 0) : 0u; static unsigned char idxtex[TB];
        fill(getenv("SEEDPAT") ? getenv("SEEDPAT") : (argc > 4 ? "u32" : "u16"), sl); g_toff_add = getenv("SD") ? (uint32_t)strtoul(getenv("SD"), 0, 0) : 0u; if (ragegl_vwrite(c, texOff + g_toff_add, tex, TB - 0x2000, 0)) return 1;
        if (probe(argc > 4 ? 6u : 4u, sl, (txor ? 36u : 4u) | (getenv("SEEDMASK") ? 128u : 0u), txor >> 24, 0, &r740, &r77c, 1)) return 1;
        for (x = 0; x < 256; x++) idxtex[x] = (unsigned char)x; memset(idxtex + 256, 0, TB - 256);
        g_toff_add = getenv("ID") ? (uint32_t)strtoul(getenv("ID"), 0, 0) : 0u; if (ragegl_vwrite(c, texOff + g_toff_add, idxtex, TB - 0x2000, 0)) return 1;
        if (probe(2, 4, (txor ? 36u : 4u) | (getenv("AEN") ? 64u : 0u), txor >> 24, 0x40000000u, &r740, &r77c, 1)) return 1;
        if (getenv("AEN")) { for (y = 0; y < 16; y++) { for (x = 0; x < 16; x++) printf(" %02x", dst[(y * 64 + x) * 4 + 3]); printf("\n"); } return 0; }
        for (y = 0; y < 16; y++) { for (x = 0; x < 16; x++) { const unsigned char *p = dst + (y * 64 + x) * 4; uint32_t b5 = p[0] >> 3, g6 = p[1] >> 2, r5 = p[2] >> 3; printf(" %4u", (unsigned)((r5 << 11) | (g6 << 5) | b5)); } printf("\n"); }
    } else if (!strcmp(mode, "pal")) {   /* pal: build a 32x32 ARGB8888 seed so CI8 entry c = a chosen RGB565 value (seed texel T(c) = 4c + 2*((c>>3)&1) holds it in its low 16 bits), draw it (SEEDMASK=1: write mask 0), draw a CI8 index ramp, compare all 256 entries */
        static unsigned char idxtex[TB]; uint16_t want[256]; uint32_t ci, bad = 0, x, y; int seedw = getenv("SEEDMASK") != 0;
        memset(tex, 0, TB);
        for (ci = 0; ci < 256; ci++) {
            uint32_t T = 4 * ci + 2 * ((ci >> 3) & 1), v = (uint32_t)((ci * 2654435761u) >> 16) & 0xffffu;
            want[ci] = (uint16_t)v; tex[T * 4] = (unsigned char)v; tex[T * 4 + 1] = (unsigned char)(v >> 8);
        }
        { int rep, nrep = getenv("REP") ? atoi(getenv("REP")) : 1; for (rep = 0; rep < nrep; rep++) { bad = 0;
        if (ragegl_vwrite(c, texOff, tex, TB, 0)) return 1;
        if (probe(6u, 5, 4u | (seedw ? 128u : 0u), 0, 0, &r740, &r77c, 1)) return 1;
        for (x = 0; x < 256; x++) idxtex[x] = (unsigned char)x; memset(idxtex + 256, 0, TB - 256);
        if (ragegl_vwrite(c, texOff, idxtex, TB, 0)) return 1;
        if (probe(2, 4, 4u | (getenv("CIX") ? 64u : 0u), 0, getenv("CIX") ? (uint32_t)strtoul(getenv("CIX"), 0, 0) : 0u, &r740, &r77c, 1)) return 1;
        for (y = 0; y < 16; y++) for (x = 0; x < 16; x++) { const unsigned char *p = dst + (y * 64 + x) * 4; uint32_t b5 = p[0] >> 3, g6 = p[1] >> 2, r5 = p[2] >> 3, got = (r5 << 11) | (g6 << 5) | b5, w = want[y * 16 + x], wq = (((w >> 11) & 31) << 11) | (((w >> 5) & 63) << 5) | (w & 31); if (got != wq) { if (bad < 8) printf("entry %u: got %04x want %04x\n", y * 16 + x, got, wq); bad++; } }
        printf("pal round %d: %u of 256 entries wrong\n", rep, bad); } }
    } else if (!strcmp(mode, "pal2")) {   /* the driver's arrangement: index texture at +0, 4 KB-aligned seed at +0x1000, both written ONCE; then REP rounds of (seed draw, index draw).  PF=1: CPU-prefill the destination before each draw (the probe default) */
        static unsigned char seedb[4096], idxb[4096]; uint16_t want[256]; uint32_t ci, bad, x, y; int rep, nrep = getenv("REP") ? atoi(getenv("REP")) : 4, pf = getenv("PF") != 0;
        memset(seedb, 0, sizeof seedb); memset(idxb, 0, sizeof idxb);
        for (ci = 0; ci < 256; ci++) { uint32_t T = 4 * ci + 2 * ((ci >> 3) & 1), v = (uint32_t)((ci * 2654435761u) >> 16) & 0xffffu; want[ci] = (uint16_t)v; seedb[T * 4] = (unsigned char)v; seedb[T * 4 + 1] = (unsigned char)(v >> 8); idxb[ci] = (unsigned char)ci; }
        g_toff_add = 0; if (ragegl_vwrite(c, texOff, idxb, 4096, 0)) return 1;
        g_toff_add = 0x1000; if (ragegl_vwrite(c, texOff + 0x1000, seedb, 4096, 0)) return 1;
        for (rep = 0; rep < nrep; rep++) {
            g_toff_add = 0x1000; if (probe(6u, 5, 4u | 128u, 0, 0, &r740, &r77c, pf)) return 1;
            g_toff_add = 0; if (probe(2, 4, 4u | (getenv("CIX") ? 64u : 0u), 0, getenv("CIX") ? (uint32_t)strtoul(getenv("CIX"), 0, 0) : 0u, &r740, &r77c, getenv("NOPFC") ? 0 : 1)) return 1;
            bad = 0;
            for (y = 0; y < 16; y++) for (x = 0; x < 16; x++) { const unsigned char *p = dst + (y * 64 + x) * 4; uint32_t b5 = p[0] >> 3, g6 = p[1] >> 2, r5 = p[2] >> 3, got = (r5 << 11) | (g6 << 5) | b5, w = want[y * 16 + x]; if (((w ^ got) & 0xf7df) && ((got ^ w) != 0)) bad++; }
            printf("pal2 round %d: %u of 256 entries wrong (r740 %u)\n", rep, bad, (unsigned)r740);
        }
    } else if (!strcmp(mode, "key")) {   /* E1: texel-source colour compare (chroma key) on a colour-index draw.  Palette entry 0 = KEY565 (default 0xf81f), entries 1..3 distinct non-key colours; index texel = (x ^ y) & 3, so a quarter of the
                                          * texels are the key.  CNTL (default 0x02000005 = CLR_CMP_SRC 2 texel source, FN 5 equal), CLR (default key expanded, 0x00f800f8), MSK (default 0x00f8fcf8) via env.  Reports how many pixels were
                                          * NOT written (still 0xA5A5A5A5) and whether they are exactly the key texels, and whether the others carry their palette colour. */
        static unsigned char seedb[4096], idxb[4096]; uint16_t want[256]; uint32_t ci, x, y, kept = 0, keyed_ok = 0, keyed_bad = 0, other_ok = 0, other_bad = 0;
        uint32_t key565 = getenv("KEY565") ? (uint32_t)strtoul(getenv("KEY565"), 0, 0) : 0xf81fu;
        uint32_t cntl = getenv("CNTL") ? (uint32_t)strtoul(getenv("CNTL"), 0, 0) : 0x02000005u, clr = getenv("CLR") ? (uint32_t)strtoul(getenv("CLR"), 0, 0) : 0x00f800f8u, msk = getenv("MSK") ? (uint32_t)strtoul(getenv("MSK"), 0, 0) : 0x00f8fcf8u;
        static const uint16_t cols[4] = { 0, 0x07e0, 0x001f, 0xffe0 };      /* index 0 replaced by the key; 1 green, 2 blue, 3 yellow */
        memset(seedb, 0, sizeof seedb); memset(idxb, 0, sizeof idxb);
        for (ci = 0; ci < 256; ci++) { uint32_t T = 4 * ci + 2 * ((ci >> 3) & 1), v = ci == 0 ? key565 : ci < 4 ? cols[ci] : 0x1234u; want[ci] = (uint16_t)v; seedb[T * 4] = (unsigned char)v; seedb[T * 4 + 1] = (unsigned char)(v >> 8); }
        for (y = 0; y < 16; y++) for (x = 0; x < 16; x++) idxb[y * 16 + x] = (unsigned char)((x ^ y) & 3);
        g_toff_add = 0; if (ragegl_vwrite(c, texOff, idxb, 4096, 0)) return 1;
        g_toff_add = 0x1000; if (ragegl_vwrite(c, texOff + 0x1000, seedb, 4096, 0)) return 1;
        RGL_CALL(RAGE_GL_CONFIG, 2, 0, 31u, 0u);                                              /* compare OFF for the seed draw */
        g_toff_add = 0x1000; if (probe(6u, 5, 4u | 128u, 0, 0, &r740, &r77c, 0)) return 1;
        if (cntl) { RGL_CALL(RAGE_GL_CONFIG, 2, 0, 32u, clr); RGL_CALL(RAGE_GL_CONFIG, 2, 0, 33u, msk); RGL_CALL(RAGE_GL_CONFIG, 2, 0, 31u, cntl); }
        g_toff_add = 0; if (probe(2, 4, 4u, 0, 0, &r740, &r77c, 1)) return 1;
        RGL_CALL(RAGE_GL_CONFIG, 2, 0, 31u, 0u);
        for (y = 0; y < 16; y++) for (x = 0; x < 16; x++) {
            const unsigned char *p = dst + (y * 64 + x) * 4; uint32_t idx = (x ^ y) & 3, unwritten = (p[0] == 0xA5 && p[1] == 0xA5 && p[2] == 0xA5 && p[3] == 0xA5);
            uint32_t b5 = p[0] >> 3, g6 = p[1] >> 2, r5 = p[2] >> 3, got = (r5 << 11) | (g6 << 5) | b5, w = want[idx];
            if (unwritten) kept++;
            if (idx == 0) { if (unwritten) keyed_ok++; else keyed_bad++; }
            else { if (!unwritten && !((w ^ got) & 0xf7df)) other_ok++; else other_bad++; }
        }
        printf("key: CNTL 0x%08x CLR 0x%08x MSK 0x%08x key565 0x%04x -> unwritten pixels %u of 256 | key texels (64): discarded %u, drawn %u | other texels (192): correct %u, wrong/missing %u\n",
               (unsigned)cntl, (unsigned)clr, (unsigned)msk, (unsigned)key565, kept, keyed_ok, keyed_bad, other_ok, other_bad);
        if (getenv("WIDE")) { for (y = 0; y < 4; y++) { printf("  row %u (B G R A):", y); for (x = 0; x < 8; x++) { const unsigned char *p = dst + (y * 64 + x) * 4; printf(" %02x%02x%02x%02x", p[0], p[1], p[2], p[3]); } printf("\n"); } }
    } else if (!strcmp(mode, "pal3")) {   /* ladder from pal2 toward the driver.  STAGE 1: seed by TEX_PROBE, index draw = the driver's captured 55-pair vertex stream through RAGE_GL_SUBMIT (target 32 bpp, pitch 64, same block as the probe's destination) */
        static unsigned char seedb[4096], idxb[4096]; uint16_t want[256]; uint32_t ci, bad, x, y; int rep, nrep = getenv("REP") ? atoi(getenv("REP")) : 4;
        static const uint32_t stream[] = { 0x770,0x444, 0x774,0x200, 0x774,0x800200, 0x5fc,0x0101009b, 0x550,0x470, 0x304,0, 0x54c,0, 0x6c8,0xffffffff, 0x708,0, 0x6d4,0x70007, 0x6d8,0x505,
            0x240,0x3d000000, 0x244,0x3d000000, 0x248,0x3f800000, 0x24c,0, 0x250,0x40000000, 0x254,0xffffffff, 0x258,0, 0x260,0x3f780000, 0x264,0x3d000000, 0x268,0x3f800000, 0x26c,0, 0x270,0x40000000, 0x274,0xffffffff,
            0x278,0x400000, 0x280,0x3f780000, 0x284,0x3f780000, 0x288,0x3f800000, 0x28c,0, 0x290,0x40000000, 0x294,0xffffffff, 0x298,0x400040, 0x300,0x3b800000,
            0x240,0x3d000000, 0x244,0x3d000000, 0x248,0x3f800000, 0x24c,0, 0x250,0x40000000, 0x254,0xffffffff, 0x258,0, 0x260,0x3f780000, 0x264,0x3f780000, 0x268,0x3f800000, 0x26c,0, 0x270,0x40000000, 0x274,0xffffffff,
            0x278,0x400040, 0x280,0x3d000000, 0x284,0x3f780000, 0x288,0x3f800000, 0x28c,0, 0x290,0x40000000, 0x294,0xffffffff, 0x298,0x40, 0x300,0x3b800000 };
        kern_return_t kr;
        memset(seedb, 0, sizeof seedb); memset(idxb, 0, sizeof idxb);
        for (ci = 0; ci < 256; ci++) { uint32_t T = 4 * ci + 2 * ((ci >> 3) & 1), v = (uint32_t)((ci * 2654435761u) >> 16) & 0xffffu; want[ci] = (uint16_t)v; seedb[T * 4] = (unsigned char)v; seedb[T * 4 + 1] = (unsigned char)(v >> 8); idxb[ci] = (unsigned char)ci; }
        g_toff_add = 0; if (ragegl_vwrite(c, texOff, idxb, 4096, 0)) return 1;
        g_toff_add = 0x1000; if (ragegl_vwrite(c, texOff + 0x1000, seedb, 4096, 0)) return 1;
        int kseed = getenv("KSEED") != 0, bpp16 = getenv("BPP16") != 0; uint32_t pitch = 64u, tex12[4] = { 4u, 0, 12u, 0 };
        tex12[1] = texOff; tex12[3] = texOff + 0x1000;
        int big = getenv("BIG") != 0; uint32_t rdOff = dstOff, tw = 64u, ep0;
        if (big) { pitch = 256u; tw = 256u; if (RGL_CALL(RAGE_GL_ALLOC, 2, 2, 0x20000u, 4096u, &rdOff, &ep0)) { printf("alloc big failed\n"); return 1; } bpp16 = 1; }
        uint32_t altOff = 0; if (getenv("SWAP") && big) { if (RGL_CALL(RAGE_GL_ALLOC, 2, 2, 0x20000u, 4096u, &altOff, &ep0)) { printf("alloc alt failed\n"); return 1; } }
        kr = RGL_CALL(RAGE_GL_SET_TARGET, 5, 0, rdOff, tw, bpp16 ? 2u : 4u, tw, tw); printf("set_target 0x%x\n", (unsigned)kr);
        kr = RGL_CALL(RAGE_GL_SET_TEXTURE, 3, 0, 4u, texOff, 2u); printf("set_texture 0x%x\n", (unsigned)kr);
        if (getenv("ZBUF")) { uint32_t zOff = 0, zEp = 0; kr = RGL_CALL(RAGE_GL_ALLOC, 2, 2, big ? 0x20000u : TB, 4096u, &zOff, &zEp); if (kr) printf("alloc z 0x%x\n", (unsigned)kr); kr = RGL_CALL(RAGE_GL_SET_Z, 2, 0, zOff, tw); printf("set_z 0x%x\n", (unsigned)kr); }
        if (getenv("OVLPRE")) { { uint32_t sw_ = getenv("OVLSW") ? atoi(getenv("OVLSW")) : 256u, sh_ = getenv("OVLSH") ? atoi(getenv("OVLSH")) : 256u, dw_ = getenv("OVLDW") ? atoi(getenv("OVLDW")) : 256u, dh_ = getenv("OVLDH") ? atoi(getenv("OVLDH")) : 256u, ob_ = getenv("OVLBPP") ? atoi(getenv("OVLBPP")) : 2u; kr = RGL_CALL(RAGE_GL_OVL_ON, 6, 0, rdOff, 256u, sw_ | (sh_ << 16), 0u, dw_ | (dh_ << 16), ob_ | ((getenv("OVLFLAGS") ? (uint32_t)atoi(getenv("OVLFLAGS")) : 0u) << 8)); } printf("ovl_on (before the loop) 0x%x\n", (unsigned)kr); }
        for (rep = 0; rep < nrep; rep++) {
            if (!kseed) { g_toff_add = 0x1000; if (probe(6u, 5, 4u | 128u, 0, 0, &r740, &r77c, 0)) return 1; }      /* seed (mask 0) from the probe */
            if (getenv("ZBUF")) { kr = RGL_CALL(RAGE_GL_CLEAR_Z, 1, 0, 0xffffu); if (kr) printf("clear_z 0x%x\n", (unsigned)kr); }
            if (getenv("FILL")) { kr = RGL_CALL(RAGE_GL_FILL, 5, 0, 0u, 0u, tw, tw, 0u); if (kr) printf("fill 0x%x\n", (unsigned)kr); }       /* the kernel's own fill, asynchronous, as clear_rt does */
            else { memset(dst, 0, TB); if (ragegl_vwrite(c, rdOff, dst, TB, 0)) return 1; }          /* clear the destination (CPU write) */
            if (kseed) { uint32_t st = 0; kr = RGL_CALL(RAGE_GL_SUBMIT_EX, 5, 1, (uint32_t)(uintptr_t)stream, (uint32_t)(sizeof stream / 8), (uint32_t)(uintptr_t)tex12, 2u | (2u << 16), 0xffffffffu, &st); if (kr || st) printf("submit_ex 0x%x st 0x%x\n", (unsigned)kr, (unsigned)st); }   /* the kext seeds (record 12) and submits by PIO */
            else { kr = RGL_CALL(RAGE_GL_SUBMIT, 2, 0, (uint32_t)(uintptr_t)stream, (uint32_t)(sizeof stream / 8)); if (kr) printf("submit 0x%x\n", (unsigned)kr); }
            if (getenv("B2B")) { int extra = atoi(getenv("B2B")), e; for (e = 0; e < extra; e++) {        /* more identical batches with no readback, clear or Z clear in between */
                    if (kseed) { uint32_t st = 0; kr = RGL_CALL(RAGE_GL_SUBMIT_EX, 5, 1, (uint32_t)(uintptr_t)stream, (uint32_t)(sizeof stream / 8), (uint32_t)(uintptr_t)tex12, 2u | (2u << 16), 0xffffffffu, &st); if (kr || st) printf("submit_ex 0x%x st 0x%x\n", (unsigned)kr, (unsigned)st); }
                    else RGL_CALL(RAGE_GL_SUBMIT, 2, 0, (uint32_t)(uintptr_t)stream, (uint32_t)(sizeof stream / 8)); } }
            if (ragegl_vread(c, rdOff, dst, TB, 0)) return 1;
            bad = 0;
            for (y = 0; y < 16; y++) for (x = 0; x < 16; x++) { uint32_t got, w = want[y * 16 + x]; if (bpp16) { const unsigned char *p = dst + (y * pitch + x) * 2; got = p[0] | (p[1] << 8); } else { const unsigned char *p = dst + (y * 64 + x) * 4; uint32_t b5 = p[0] >> 3, g6 = p[1] >> 2, r5 = p[2] >> 3; got = (r5 << 11) | (g6 << 5) | b5; } if (bpp16) { int dr = (int)(got >> 11) - (int)(w >> 11), dg = (int)((got >> 5) & 63) - (int)((w >> 5) & 63), db = (int)(got & 31) - (int)(w & 31); if (dr < -3 || dr > 3 || dg < -6 || dg > 6 || db < -3 || db > 3) bad++; } else if (got != w) bad++; }
            if (bpp16 && getenv("SHOW") && rep == 0) { for (x = 0; x < 8; x++) { const unsigned char *p = dst + x * 2; printf(" got %04x want %04x |", p[0] | (p[1] << 8), want[x]); } printf("\n"); }
            if (getenv("OVL")) { kr = RGL_CALL(RAGE_GL_OVL_ON, 6, 0, rdOff, 256u, 256u | (256u << 16), 0u, 256u | (256u << 16), 2u); if (kr) printf("ovl_on 0x%x\n", (unsigned)kr); }
            if (getenv("SWAP") && altOff) { kr = RGL_CALL(RAGE_GL_SWAP_TARGET, 1, 0, altOff); if (kr) printf("swap_target 0x%x\n", (unsigned)kr); { uint32_t t_ = rdOff; rdOff = altOff; altOff = t_; } }      /* the overlay present's copy-to-the-other-block */
            if (getenv("OVLOFFAT") && rep == atoi(getenv("OVLOFFAT"))) { kr = RGL_CALL(RAGE_GL_OVL_OFF, 0, 0, 0); printf("ovl_off 0x%x\n", (unsigned)kr); }
            printf("pal3 stage %s round %d: %u of 256 entries wrong\n", getenv("STAGE") ? getenv("STAGE") : "1", rep, bad);
        }
    } else { printf("usage: tex_probe regs | sweep [lg] [pattern] | raw FMT LG OP IDX DATA [pattern]\n"); return 2; }
    ragegl_free(c, texOff); ragegl_free(c, dstOff); ragegl_close(c);
    return 0;
}
