# Quartz Extreme VRAM reclaim and fallback: design (Dec 13)

Status: **DESIGN ONLY, nothing implemented.** Basis: `quartz-acceleration-study.md` section 7 (what CoreGraphics does with textures) and the code read on Dec 13
(`common/rage_vram.h`, `kext/RageLTDevice.cpp` vramAlloc/vramFree, `kext/RageLTEngine.cpp` setTexture(s)/submitBatch, `gldriver/gld_texture.c` slots/LRU).
User decisions (Dec 13): QE at 16 bpp only; banded shadows (ARGB4444 for GL_ALPHA) are acceptable; design before any kernel change.

## 1. Goal and non-goals

Goal: Quartz Extreme must never need 16 MB (or any fixed amount) of VRAM, and must degrade gracefully (slower, not broken) when VRAM is short.
Non-goals: 32 bpp QE (does not fit by arithmetic, study section 5); AGP texturing (the chip is PCI); changing CoreGraphics (system file, only its plist is touched).

Facts the design rests on (all measured or read, see the study):
* CoreGraphics creates window tiles as client-storage rectangle textures and never evicts, prioritises or checks for out-of-memory (it only logs `glGetError`).
* The user-space driver already evicts its **own** context's textures LRU and re-uploads from GLEngine's copy on the next bind.
* VRAM is one allocator (`rage_vram`), extents tagged with an owner id; a texture is resident for ONE context; the kernel validates every bound texture offset with `rage_vram_owns(owner)`.

## 2. What is missing

1. **Cross-context reclaim.** WindowServer (tiles) and a GL app (textures, colour buffer, Z) cannot evict each other. When VRAM is full the second allocator simply fails.
2. **A defined failure result.** After a failed allocation the draw runs untextured (`gld_texture.c` "could not be made resident: draw untextured").

## 3. Design

### 3.1 Extent class and age (kernel, `common/rage_vram.h`)

Add to `struct rage_vram_extent`: `uint32_t flags` and `uint32_t stamp`. 12 -> 20 bytes per extent, 192 extents = 3.8 KB, no problem.
* `RAGE_VX_TEXTURE` (reclaimable): set by `vramAlloc` when the caller says the block is a texture. Everything else (render target, Z, overlay source, DMA staging, reservations) is **never reclaimable**.
* `stamp`: a device-wide counter value, refreshed whenever the kernel sees the block bound: `setTexture`/`setTextures` already run `rage_vram_owns` on the offset, so the touch is free there. Bound-in-this-batch blocks are therefore always the youngest.

The class must be supplied by the caller: `RAGE_GL_ALLOC` currently takes `(length, align)`; add the class in the high bits of `align` (alignment is a power of two >= 8, so bit 31 is free) to keep the selector ABI.

### 3.2 Reclaim (kernel)

New `rage_vram_alloc_reclaim(v, len, align, owner, now, out, victims[], &nvictims)`:
1. Try the normal best-fit. If it succeeds, done.
2. Otherwise slide a window over the **sorted** extent table: a candidate span is a maximal run of gaps and `RAGE_VX_TEXTURE` extents **owned by other owners**, long enough for `len` at `align`, and containing no pinned extent. Cost of a candidate = sum over its textures of (age weight), so it prefers cold blocks and few victims. Pick the cheapest. O(n), n <= 192.
3. Refuse any victim whose `stamp` is within the last `RAGE_RECLAIM_GRACE` binds (default: the 16 most recent), so a frame being drawn right now is never torn up.
   Since 0.16 a request that fits no other way takes recently bound blocks too (a last pass with no grace): the drain and the epoch replay keep that correct, and refusing
   left a client with no textures at all.
4. Free the victims, then allocate in the freed span.

Contiguity is why a window scan is used instead of "free the oldest until it fits" (which can free many blocks and still not produce one big enough gap).

The caller must hold `fLock` and **drain first** exactly as `vramFree` does today (`idleWait`, overlay stop) before any victim is freed: a queued batch or DMA may still read the block.

### 3.3 Telling the victim (the hard part)

Problem: the victim context keeps `(offset, size)` in its user-space slot and in its kernel `rage_ctx.tex_off[]`. If its offset is later handed to another allocation of the *same* owner, a stale slot would silently bind a different texture. `rage_vram_owns` alone cannot catch that.

Protocol:
* Each owner has a **reclaim epoch** in its `rage_ctx` (`uint32_t reclaims`, incremented when any of its blocks is reclaimed). Kernel scrubs the victim ctx's `tex_off[]`/`tex_set` entries that fall inside a reclaimed span.
* `setTextures`/`submitBatch` return the owner's epoch in an existing output scalar (SUBMIT_EX has spare output room; if not, a new `RAGE_GL_EPOCH` get-scalar, called once per draw batch flush).
* User space (`gld_texture.c`) stores the epoch it last saw. On a change it calls a new `RAGE_GL_BLOCKS` query that returns the offsets still owned (bounded list, owner's own blocks only), marks every slot whose offset is missing as non-resident (`rsize = 0`, key and `texobj` kept, exactly the existing eviction state), and the normal bind path re-uploads from GLEngine's copy.
* **Submit race (REVISED by P2, Dec 13; the first draft assumed a refused batch could be replayed, which is false):** draws record `TEX_n_OFF` into the user-space command buffer at draw time; the offsets only reach the kernel at flush (`rgb_flush` pulls the TEX_OFF writes out of the stream and sends them in the same `SUBMIT_EX` call as the register pairs; the kernel applies them through `setTextures` and then `selSubmit` as two separate lock holds). `mach64_flush_batch` ignores the return code and re-initialises the buffer, so a refused batch is simply lost. A reclaim by another context between "texture made resident for this draw" and the flush therefore leaves the pending batch pointing at a block that is no longer owned or has been reused. Today's kernel refuses an unowned offset (the texture stays unbound, the draw uses the previous binding) and never crashes, but the pixels are wrong. Protocol that makes it correct:
  1. Kernel: do the ownership/epoch check and the submit under ONE lock hold; if any texture offset in the call is no longer owned, submit nothing and return a mask of the failed texture indices in a new output scalar (`SUBMIT_EX` becomes 6 in, 1 out; kext and bundle ship together).
  2. User space: `mach64_flush_batch` keeps the command buffer until the kernel accepts it. On a non-zero mask it re-uploads the slots the batch references (those with `gen == mach64_batch_gen`, already tracked for self-eviction), gets their new offsets, patches the old offsets in the buffered `TEX_n_OFF` writes (old->new map in `rgb_flush`), and resubmits. Bounded retries (3); after that the batch is dropped with a `GLD_TRACE` line and a counter.
  3. Cost: nothing on the common path (one extra output scalar). The expensive path only runs when another context reclaimed a block that a pending batch needs.
  Alternative considered and rejected: accept a one-frame wrong tile when two contexts compete. It is safe (no crash) but visible, and the project rule is to fix known flaws fully.
* **Extent table size (found in P2):** `RAGE_VRAM_MAX_EXTENTS` is 192, but one process may hold 512 texture slots (`MACH64_TEX_SLOTS`). A compositor with more than about 190 live tile blocks would fail `rage_vram_alloc` on the table limit with VRAM still free. Raise it (1024 extents = 20 KB inside the device object) in P3.

### 3.4 Fallback when nothing can be reclaimed

Reclaim cannot free surfaces. When even a full reclaim fails (VRAM is full of pinned blocks):
* user space marks the slot `non-resident, sampled-on-CPU`; the draw takes the CPU textured path that already exists for rectangle textures (`cpu_mip_level`, `cpu_fog`, `cpu_alpha_test` probes), sampling GLEngine's copy. Slow, but correct pixels, which is what a compositor tile needs.
* Never silently untextured. A counter (`g_nslot_cpu`) and a `GLD_TRACE` line record every such event so the soak in section 6 can prove it is rare.
* Open: whether the CPU path can sample a texture in the stored hardware format (ARGB4444) or needs the GLEngine image; and its cost for a full-window tile. Measure before relying on it.

### 3.5 Shadows and the alpha format (decision made)

`GL_ALPHA` stays converted and stored as ARGB4444 (2 B/texel, 16 alpha levels). Accepted: banded shadows. No work item. Revisit only if a measured budget shows shadows are the dominant VRAM user (they are about 2x CoreGraphics' own estimate, +0.6 MB for a 640x480 window).

### 3.6 Configuration (after 3.1-3.4 work and pass)

`Configuration.plist` (system file, reversible, installer step): `GLCompositorMinimumVRAM` 16 -> 4 (any value <= the VRAM mapping length works; the `min..2*min` single-display window still applies at 8 MB), drop `IOAGPDevice` from `GLCompositorRequiredClasses`, `GLCompositorMinimumDisplayDepth` stays 16. Plus the pixel-format nodes and `+8 |= 0x1000` renderer flag (study section 6, items 3 and 4).

## 4. Why this is enough to remove the 16 MB dependence

QE's VRAM use becomes a cache: tiles live in WindowServer's memory (client storage), GLEngine holds the image, VRAM holds whatever fits. Reclaim keeps both contexts allocating; the epoch protocol keeps stale bindings from drawing wrong data; the CPU fallback keeps pixels correct when VRAM is truly exhausted. The cost is re-upload traffic when the working set exceeds VRAM (measured upload rate about 80-90 MB/s; a full 1024x768 16 bpp screen is 1.5 MB, about 18 ms).

## 5. Risks

* Kernel change in the allocator and in submit validation: a bug can corrupt VRAM or hang the chip. Mitigation: the allocator code is header-only and host-testable (`hosttest`), the existing hostile-span guard suite (`mach64_pathb_suite guards`) must still pass, and no new path writes to VRAM, only frees.
* Starvation or thrash: two contexts evicting each other every frame. Mitigation: the grace window (3.2 step 3) and a per-owner reclaim rate limit; measure `g_nevict` and reclaim counts in the soak.
* ABI: `RAGE_GL_ALLOC` class bit, one new get-scalar for epoch, one for the block list. The user-space bundle and kext ship together.
* The submit-race handling depends on batch replay (3.3), unverified.

## 6. Test plan

1. Host tests for `rage_vram` reclaim (no hardware): window choice, grace window, pinned extents, contiguity, owner exclusion, fragmentation cases, no overlap and no reservation touched, property test with random alloc/free/reclaim sequences.
2. G4 `gl_suite` (currently 291/0) plus new cases: two contexts filling VRAM, reclaim during a bound texture, stale-binding detection, CPU-fallback pixel equality against a resident draw.
3. Soak: two GL contexts with window-sized rectangle textures re-dirtied every frame; zero untextured draws, bounded reclaim rate.
4. Only then the QE enable experiment (3.6) on the G4, one reversible change at a time, reboots announced.

## 7. Proposed phases (for agreement; nothing started)

* **P1** host-testable allocator reclaim in `common/rage_vram.h` + tests (no kernel, no hardware).
* **P2** verify the open questions by reading code only: batch replay after a refused submit; CPU path sampling from stored vs GLEngine image; spare output scalars in SUBMIT_EX.
* **P3** kernel + user-space protocol (3.1, 3.3), `gl_suite` on the G4.
* **P4** CPU fallback (3.4) and its measurement. DONE (Dec 13), see section 10.
* **P5** QE enable experiment and measurement (3.6, study section 6).

## 8. Results of P1 and P2 (Dec 13)

**P1 done:** `common/rage_vram.h` gains `RAGE_VX_TEXTURE`, extent `flags`/`stamp`, `rage_vram_alloc_ex`, `rage_vram_touch`, `rage_vram_reclaimable`, `rage_vram_plan_reclaim` (non-mutating, so the kernel can drain the engine before freeing), `rage_vram_alloc_reclaim`. `tests/vram_reclaim_test.c` (wired into `make hosttest`): 25 checks including a 200-sequence random property test (12,259 reclaims exercised): table stays sorted and in range, reservations and surfaces survive, victims are other owners' cold textures only, never the requester's, soundness (a successful plan always allocates) and completeness (when freeing every reclaimable extent would let a plain allocation succeed, the planner does not fail). All 12 host tests pass. No kernel or user-space code uses it yet.

**P2 answers:**
1. *Is a refused batch replayable?* No (see 3.3 revised). Flush discards the buffer regardless of the result. Replay must be added in user space.
2. *Can the CPU path sample a non-resident texture?* The CPU compositing rasteriser is in our driver (`gld_stencil.c`, `gld_cpuops.h`: `texel_at` over a per-draw `m64_cpuenv.img` of 32-bit texels) and per-slot host copies exist (`cpu_free(slot)`). Whether a slot that lost its VRAM block keeps its host copy, and how the rasteriser is selected per draw, is for P4; not yet read to the end.
3. *Spare output scalars?* `SUBMIT_EX` is registered with 0 outputs (`kIOUCScalarIScalarO, 6, 0`), so the mask needs an ABI change (it ended up 5 in + 1 out: see section 9, the shim passes at most 6 scalars in total). `RAGE_GL_ALLOC` has 1 output (offset); the texture-class bit goes in the top bit of `align` as designed.
4. *Extent cap:* see 3.3.

## 9. Results of P3 (Dec 13): kernel + user-space protocol on the G4

**Delivered:** texture-class extents and cross-context reclaim in `vramAlloc`; per-owner epoch (returned by `ALLOC`, checked by `FREE` and `SUBMIT_EX`); `RAGE_GL_TEX_BLOCKS`; atomic validate + bind + submit in `submitBatchEx`; user-space refresh (`tex_refresh`), replay with offset remap (`mach64_flush_batch`, `rgb_set_remap`) and a second-reclaim-safe retry loop (up to 6 tries, remap composed). ABI in `common/rage_abi.h`.

**Verification (logs in `~/g5logs/qe-reclaim-dec13/`):**
* `tools/ragegl/reclaim_test` (two kernel clients, 23 checks): young blocks protected, cold ones reclaimed, epoch moves, stale `FREE`/`SUBMIT_EX` refused with nothing bound or submitted, unowned offset reported in the mask, a block bound by a recent submit survives, surfaces never taken.
* `gl_suite` 329/0, `fb_layout`, `cursor_guard`, `ovl_gate` pass on the new kext and bundle; host tests pass (guard_test 63, vram_reclaim_test 25).
* `tools/ragegl/reclaim_stress` (new): 2-3 processes whose textures together exceed VRAM, every draw read back and compared: five consecutive 3-process runs at 4 textures per batch, about 19,000 draws, 0 wrong pixels, 0 dropped batches. The kernel event ring shows hundreds of cross-process reclaims (`vram_free` with a = 2) and `refused_batches=0`.

**Defects found by the hardware tests (all fixed; each would have been invisible to host tests):**
1. **`SUBMIT_EX` registered as 6 in + 1 out panicked the G4.** The 10.3.9 kernel's `shim_io_connect_method_scalarI_scalarO` (at 0x2806a4 in `/mach_kernel`) passes at most 6 scalars in total; for 6 inputs it leaves the target object in r10, so the 7th parameter (`*status`) pointed at the user client itself and `*status = 0` zeroed its vtable (panic: DAR 0x18 in a release thunk). Now 5 in + 1 out (`ntex` packed into bits 16-23 of the format word) and `M()` in `RageLTGLClient.cpp` rejects any shape over 6 scalars at compile time.
2. **A single retry was not enough.** Under continuous reclaim by other processes (every reclaim of any block bumps the epoch) a second refusal in the window after the refresh dropped about 1% of batches. The flush now retries up to 6 times with the remap composed across tries (a texture lost again after a replay is tracked from its original offset).
3. **Texture records for one register index are de-duplicated (last wins)** before submit: each batch starts by re-emitting the previous texture's state, whose block may have been reclaimed; the kernel validates every record, so a stale one that a later record overwrites refused the whole batch.
4. **Bound slots carried the previous batch generation.** The bind stamps a slot with the batch generation, but `mach64_hw_tri` may flush (buffer full, or the sampler setup changed) between the bind and the draw, so the draw landed in a batch whose generation the slot did not carry and a reclaim of it was never recorded for replay (permanent refusal, black draw). `mach64_tex_restamp()` runs after such flushes and after the state is written.
5. **A flush inside `hw_tri` can move the draw's own texture.** The flush replays lost textures; if the already-bound texture is itself reclaimed during that replay, it is re-uploaded at a new offset while `p->hw` still names the old one. `hw_tri` now compares `p->moved_seen` with `mach64_tex_moved()` and binds again.

**Evidence method note:** the failing counts equalled the "batches dropped" counter exactly; a bounded in-memory event ring (refresh drops, replay records, bind stamps, parse results, state emission) printed at the first refusal located defects 4 and 5; it was removed afterwards. `RAGE_RECLAIM_STATS=1` still prints the per-process summary and any dropped batch.

**Known limits (for P4):** when no cold block can be reclaimed the upload fails and the draw is untextured; a batch refused six times in a row is dropped (counted in `mach64_nreplay_dropped`). The kernel reclaims textures the user-space has bound but not yet submitted (they look cold to it); the replay hides this, but a bind-time hint to the kernel would avoid the re-upload. The epoch moves on every reclaim of any block of ours, so most batches under heavy reclaim cost one extra submit; a small per-owner ring of reclaimed spans would let the kernel accept batches whose textures are unaffected.

## 10. Results of P4 (Dec 13): CPU fallback when nothing can be reclaimed

**Answers to the open questions of 3.4 and P2-2.** (1) The CPU rasteriser samples ARGB8888 images (`m64_cpuenv.img`). A slot that lost its VRAM block does NOT keep a usable host copy (`cpu_free` runs on eviction), so the fallback builds one: `tex_texel_argb` over GLEngine's own image, at full precision (not the stored ARGB4444). (2) The rasteriser is chosen per draw: `mach64_zs_cpu_draw` runs when the stencil mode is 2 or a texture environment needs the CPU; the new `mach64_tex_cpu2d` flag adds "the bound 2D texture has no VRAM".

**Implementation.**
* `gld_texture.c`: when `slot_alloc` fails even after reclaim and eviction (the heap, not the slot table), `slot_cpu_only` gives the texture a slot with no block (`cpu_only`), and the upload keeps every level host-side (`cpu`, `cpul[]`, ARGB8888). Video (YCbCr / strided) textures are excluded: they still fail as before. An unchanged re-upload of a `cpu_only` slot is skipped like a resident one; every 200 binds the driver retries for VRAM (`cpu_retry`).
* `bind_texture_full`: a bound `cpu_only` slot sets `mach64_tex_cpu2d`, counts the bind and traces it (`GLD_TRACE tex: key ... sampled on the CPU`), and returns before any hardware texture state is programmed. A two-unit draw that involves a `cpu_only` texture is drawn untextured (counted and traced: `multitexture skipped`).
* `gld_core.c` `mach64_tri` sends the triangle to the new `mach64_zs_cpu_tex_draw` (gld_stencil.c), which forces stencil mode 2 for that triangle and restores it. `mach64_zs_prepare` no longer returns early without a chip Z buffer for the CPU mode (a context with no Z buffer would otherwise have had its CPU draws dropped: `zs_cpu_draw` needs the planes).
* The CPU path now picks bilinear per triangle: the min filter when the triangle minifies, the mag filter otherwise (`bsel`, `bil_min`, `bil_mag`). This also changes the existing CPU-shaded draws (GL_BLEND env, cube, combine) for the better; gl_suite normal is unchanged.
* Point sprites on a CPU-sampled texture (the expansion was gated on the hardware-textured flag).
* Counters in the `RAGE_RECLAIM_STATS` line: cpu-only textures, cpu-sampled binds, retries that got VRAM, build failures, multitexture skipped.
* Test knob: `RAGE_FORCE_CPU_TEX=1` (or `mach64_force_cpu_tex` in tests) makes every texture take the no-VRAM path. `tools/ragegl/vram_hog.c` pins VRAM from a second process.

**Evidence** (`~/g5logs/qe-p4-dec13/`): gl_suite normal 337 passed / 0 failed (329 earlier + 8 new `cpufallback` checks); reclaim_test 23/0; fb_layout, cursor_guard, ovl_gate pass; host tests pass (vram_reclaim_test 25 checks); 3-process reclaim_stress 1920 draws / 0 bad / 0 batches dropped; 2-process stress with VRAM pinned 960 draws / 0 bad. The `cpufallback` test covers the natural trigger with no knob (every free block pinned from the same connection, a 1024x1024 texture drawn 1:1: CPU path taken, 0 of 667 sampled pixels wrong), a pixel-exact 1:1 NEAREST quad, RGBA modulate + alpha blend with the 8-bit alpha (the hardware stores 4 bits: banded), LINEAR magnification and minification.

**Cost** (256x256 RGBA texture, alpha blended, partly clipped by the 256 px test target, 8 draws): hardware 2.58 ms/draw, CPU-sampled 59.4 ms/draw, about 23x. A full-window tile (1024x768, 12x the pixels) is therefore on the order of 0.7 s on the G4. Usable as a correctness fallback for a rare event, not for steady state: the soak must show it rare (the counter exists for that).

**Forced run** (every texture CPU-sampled, 22 differences of 334 checks), classified:
* two-unit draws, 9 checks (multitex, 16-bit secondary): the documented limit above.
* YCbCr, 4: video textures are never CPU-fallback.
* specular, 1: the CPU path does not add the separate specular colour (not established whether anything QE-related uses it).
* alpha-edge LINEAR, 2: the tests assert the chip's limit (texel alpha not filtered); the CPU path filters it, which is what GL specifies.
* mipmap / LOD, 6: trilinear blending is not implemented on the CPU (nearest level per triangle) and the LOD-bias tests assert the chip's level choice; a compositor does not use mip levels.
* clipped-polygon half-texel (slot 0x48), 1: the test expects the chip's half-texel inset; the CPU path is GL-exact (the 1:1 test above is pixel exact). Not a defect in the fallback; not proven independently of the 1:1 test.

**Known limits.** Two-unit draws involving a CPU-only texture are untextured (counted). Specular and trilinear are missing on the CPU path. Each CPU-sampled triangle flushes the batch and reads/writes the colour buffer through the CPU, so many small triangles are slower than one big one.

