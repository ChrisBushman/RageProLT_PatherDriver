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


## CI8 in the driver (Dec 18)

Implemented (branch tex-formats), ON by default (`RAGE_NATIVE_CI8=0` disables; needs a kext reporting `RAGE_FBIT_CI8`):
* Colour-index textures are stored natively (datatype 2, one byte per texel); the 4 KB palette seed texture (32x32 ARGB8888, entry c = low 16 bits of texel 4c + 2*((c>>3)&1)) is
  uploaded with the indices into the same VRAM block, **4 KB aligned** (the cache is indexed by address bits [11:2]).
* A colour-index batch names its seed through the pseudo register `MACH64_CI_SEED_PSEUDO` (0x77c, never written to the chip), which `rgb_flush_ex` turns into texture record 12; the
  kext (`submitBatchEx`) draws the seed itself (mask 0, 128x128 quad, NEAREST) immediately before the batch under the same lock and sends the batch by programmed I/O (a DMA submission
  between seed and batch destroys the palette).  Full state is re-emitted at the start of every colour-index batch.

**The overlay scaler shares that RAM.**  While the video overlay (`RAGE_GL_OVL_ON`) is enabled, palette entries 0..127 (the lower 2 KB of the texture-cache RAM; read back with
TEX_PALETTE_INDEX 0x740 / TEX_PALETTE 0x77c) are lost whatever the seed does; entries 128..255 survive.  Found by a ladder from a working experiment (`tex_probe pal2`, then `pal3`
stages adding, one at a time: the driver's captured 55-pair vertex stream through SUBMIT, the kext's own seed through SUBMIT_EX + PIO, a 16 bpp target, kernel FILL, Z buffer + CLEAR_Z,
256x256 geometry, back-to-back batches, SWAP_TARGET: all stayed exact) until OVL_ON broke it.  The failure is independent of overlay size, scale ratio, source format, interpolation
mode bits and coefficient set; OVL_OFF restores the palette on the next seed.  That is also why the first colour-index batch of a process always worked (the first present switched the
overlay on).  Everything chased before that (seed twice, scissor, 0x740 value, pixel-cache flush, CPU rewrite of the seed, SCALE_3D bits, DMA vs PIO, fills in between) was irrelevant.

Driver rule (same as the two-texture-unit case): no native colour-index storage while this client's overlay is on, and a native one is re-stored expanded at bind time when the overlay
turns on (remembered by key).  Not covered: another client's overlay (the kext does not refuse a colour-index batch while `fOvlOwner` is another client).  The game's 800x600 present
does not use the overlay (it is for drawables <= 720 wide), so native colour index stays in use there.

Result: `gl_suite` 356/0 (351 + 5 paletted/native tests) with the new kext; `tex_probe pal3` ladder: `STAGE=n KSEED=1 FILL=1 ZBUF=1 BIG=1 SWAP=1 [OVLPRE=1 OVLOFFAT=n]`.
Debug aids: `RAGE_GL_CONFIG` key 30 (RAGE_DEBUG_ENGTEST kext) bit3 skip seed, bit10 log palette-RAM readback; env `RAGE_TRACE=1` logs every kernel selector the backend calls.
