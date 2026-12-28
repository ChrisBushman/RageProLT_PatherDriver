# Two texture bugs found with a texture atlas (fixed in 0.13)

Found while porting OpenRCT2 (GL 1.1 engine, 512/1024 px CI8 atlas pages, thousands of sprites per frame) to the Rage LT Pro. Both reproduce with small standalone programs; both are covered by regression tests in `tools/ragegl`.

## 1. The S/T "half-texel inset" sampled the wrong texel at the ends of a texture

**Symptom.** A 1:1 draw of part of a texture showed the previous texel for the last N^2/65536 texels (1 texel at 256, 4 at 512, 16 at 1024, both axes, RGBA and CI8 alike). Magnified draws at the texture ends were wrong by up to half a texel.

**Cause.** `m64_inset()` remapped every triangle whose texcoords lay in [0,1] to `s' = s*(w-1)/w + 0.5/w`. That moves a sample by `(0.5 - s)` texels: +0.5 at s=0, -0.5 at s=1, i.e. onto a texel boundary at both ends. The chip interpolates S/T with a bias of about -1 LSB of a 16-bit fraction (2^-16 of the 0..1 range), which tips a boundary sample into the previous texel. The thresholds measured at 256/512/1024 (first bad texel 255/508/1008) agree with 2^-16 analytically.

**Proof.** With the inset skipped (texcoords above 1.001 and GL_REPEAT, which the driver never insets) every sample on the same textures was exact at 1x and 2x.

**Fix.** `s' = s*(1-2e) + e`, e = 2^-15: still keeps s' off 0 and 1 (the original purpose: no REPEAT wrap line at s=0), moves a sample by at most N*2^-15 texel. `gl_suite`'s slot-0x48 check had encoded the old formula as its expectation; it now expects the GL nearest mapping (texel k of an 8x8 texture covers pixels 8k..8k+7 of 64).

**Test.** `tools/ragegl/st_edge_test` (96 cases). 44 fail on 0.12.

## 2. A CI8 run longer than one kernel chunk lost its tail

**Symptom.** In one glBegin/glEnd (or glDrawArrays) of CI8 textured quads, quad 182 onward was never drawn (a 1024^2 atlas page rendered black columns). RGBA and flat-colour quads with the same register-pair count were fine.

**Cause.** `rgb_flush_ex` submits a batch in chunks of at most 8000 register pairs. For colour-index textures the kext runs the palette seed draw before every chunk; the seed draw is itself a textured quad and rewrites TEX_SIZE_PITCH, SCALE_3D_CNTL and the texture offset. Only the first chunk carries the state block, so every later chunk sampled with the seed's setup.

**Fix.** `mach64_hw_tri` flushes a CI8 batch before it can exceed one chunk (`GLD_BATCH_CI_LIMIT` = 7488 dwords; pairs never exceed dwords). A kernel-side fix (re-emit the state per chunk) would remove the limit but needs a kext reload; the batch cap keeps the invariant at the producer.

**Test.** `tools/ragegl/ci_batch_test` (16 cases). 6 fail on 0.12.

## Not a driver bug (checked)

`alpha_mag_cgl` hangs when the display has no 640-pixel-wide mode: the test passes a display mask of 0 and the spin is inside Apple's software renderer (`OpenGL.framework/.../GLDriver.bundle`, `gldChoosePixelFormat`), not in this bundle.

## glCopyPixels (0.14)

`mach64_ctl10` copied pixel by pixel through memory (read rows, float loop, write rows): ~490 ms for 700x500, which made a scrolling game engine unusable. 0.14 adds kext selector `RAGE_GL_COPY_TARGET` (45): `RageLTDevice::copyTarget` runs `eng_blit_dir` (the 2D client's self-blit with an explicit walk direction) inside the context's render target; xrev/yrev follow the sign of the offset so overlapping rectangles are correct. The bundle uses it for unzoomed, untransformed copies with both rectangles inside the target and otherwise falls back to the memory path. Test: `tools/ragegl/copypix_test`.
