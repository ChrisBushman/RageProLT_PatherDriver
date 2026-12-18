# Rage LT Pro texture datatypes - measured truth table (Dec 18)

Method: debug-only selector `RAGE_GL_TEX_PROBE` (44, kext built with `-DRAGE_DEBUG_ENGTEST=1`) draws a 1:1 textured quad
(`eng_texquad`, nearest filter) into a scratch ARGB8888 target with DP_PIX_WIDTH[31:28] = the datatype under test; `tools/ragegl/tex_probe`
drives it (`raw FMT LG OP IDX DATA pattern`, `map`, `sweep`, `regs`). Every byte pattern is chosen so each output channel identifies its source byte.

| code | datatype | result | driver |
|---|---|---|---|
| 2 | CI8 (colour index) | works, palette = texture-cache RAM (below) | **not exposed** (CPU expands GL_COLOR_INDEX) |
| 3 | ARGB1555 | works | yes |
| 4 | RGB565 | works | yes |
| 6 | ARGB8888 | works | yes |
| 7 | RGB332 (RRRGGGBB) | works, bit replication | **added Dec 18**: GL_RGB + GL_UNSIGNED_BYTE_3_3_2 |
| 8 | Y8 | works, video-range (255 -> 0xf6, 0 -> 0x00) | kept in whitelist, no longer used for GL_LUMINANCE |
| 9 | 8-bit grey, full range (255/128/64/0 exact) | works | **added Dec 18**: GL_LUMINANCE/GL_UNSIGNED_BYTE (was Y8) |
| 11, 12 | YCbCr 4:2:2 (two byte orders) | works | yes (GL_APPLE_ycbcr_422) |
| 14 | AYUV444, memory bytes [Cb, Y, Cr, ignored], video-range YCbCr->RGB | works | not exposed (no GL type) |
| 15 | ARGB4444 | works | yes |
| 0, 1, 5, 10, 13 | - | identical, broken output (the fetch returns the same garbage whatever the data; 5 is RGB888 in ATI's table) | unusable |

Texel alpha reaches the output only with SCALE_3D_CNTL bit 30 (TEX_MAP_AEN); without it alpha is 0xff. Verified for ARGB8888/1555/4444.

## CI8 palette
* 0x740 TEX_PALETTE_INDEX / 0x77c TEX_PALETTE are a read-back window only: writes are ignored; reading 0x77c returns cache data and advances the index.
* The palette is the **texture cache RAM**: an ordinary textured draw immediately before the CI8 draw leaves it behind. With a 32x32 ARGB8888 seed
  texture (default 2 KB cache mode) entry *c* (c = 0..255, all distinct) is the low 16 bits (RGB565) of seed texel `4c + 2*((c>>3)&1)`.
  `tools/ragegl/tex_probe map 5 0 u32` prints the full table. With TEX_CNTL bit 30 (4 KB cache) entries alias above 128.
* The palette survives repeated CI8 draws; any other textured draw overwrites it.
* Entries are RGB565 only. With TEX_MAP_AEN the CI8 alpha is always 0, whatever the seed (all-ones seed included): no per-entry alpha.
  Index transparency would need chroma key (CLR_CMP) or alpha test, untested.
* How ATI's Win98 `ATI3DRAE.DLL` loads it was not traced; the seed-draw method above is empirical.
* Not yet integrated in the GL driver: a native CI8 path needs a palette seed draw before every draw that uses the texture, and invalidation when another texture draws.
