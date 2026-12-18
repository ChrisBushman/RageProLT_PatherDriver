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


## CI8 in the driver (Dec 18, status: opt-in, first batch only)

Implemented (all in branch tex-formats):
* gldriver stores colour-index textures natively (datatype 2, one byte per texel) when `RAGE_NATIVE_CI8` is set in the environment (default OFF).  The 4 KB palette seed texture
  (32x32 ARGB8888, entry c = low 16 bits of texel 4c + 2*((c>>3)&1)) is uploaded with the indices into the same VRAM block, **4 KB aligned** (entries shift if it is not: the cache
  is indexed by address bits [11:2]).
* A colour-index batch names its seed through the pseudo register `MACH64_CI_SEED_PSEUDO` (0x77c, never written to the chip) which `rgb_flush_ex` turns into texture record 12;
  the kext (`submitBatchEx`) draws the seed itself (mask 0, 128x128 px quad, NEAREST) immediately before the batch under the same lock and sends the batch by programmed I/O.
  A DMA (bus-master) submission between the seed draw and the batch destroys the palette (CI batch via DMA = black), which is why seed + batch are one PIO unit.
* Full state is re-emitted at the start of every colour-index batch (the seed draw rewrites the draw registers).

Result on the G4: `RAGE_NATIVE_CI8=1 ./gl_suite paletted_native` passes the 256-entry exactness check for the FIRST colour-index batch of a context, then every later batch
renders palette entries 0..127 as 0x00000000 (entries 128..255 are right).  The seed draw leaves identical post-seed state in every batch (TEX_PALETTE_INDEX 0x740 / TEX_PALETTE 0x77c
readback is the cache RAM: index 4k = entry k), the user batch's register stream is byte-identical for batch 1 and 2, and a stand-alone `tex_probe pal2` (seed draw + CI draw,
both from `eng_texquad`, repeated) never fails.  Ruled out by experiment: seed twice, narrower/wider scissor, 565 vs 8888 seed destination, seed quad position, TEX_PALETTE_INDEX
value, destination pixel-cache flush, CPU rewrite of the seed texels, SCALE_3D bits 20-22, intervening fills/Z clears (three CI draws in one frame fail the same way), DMA vs PIO.
After the user batch the cache RAM word at index 0 is the upper-half seed texel (0x83f0) instead of the lower-half one (0x07e0), i.e. the 4 KB seed aliases in a 2 KB cache and the
vertex-stream CI draw leaves the wrong half resident.  Open: why the vertex-stream CI draw (unlike `eng_texquad`'s) does this on every batch but the first, and how to re-prime.
Debug aids kept: `RAGE_GL_CONFIG` key 30 (RAGE_DEBUG_ENGTEST kext): bit3 skip seed, bit10 log palette-RAM readback; `tex_probe pal2`; env `CI_FIRST/CI_TWO/CI_REV/CI_DUMP`
in the suite.  Shipped behaviour is unchanged (CI textures expand through the palette; 351/0).
