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
* **P4** CPU fallback (3.4) and its measurement.
* **P5** QE enable experiment and measurement (3.6, study section 6).

## 8. Results of P1 and P2 (Dec 13)

**P1 done:** `common/rage_vram.h` gains `RAGE_VX_TEXTURE`, extent `flags`/`stamp`, `rage_vram_alloc_ex`, `rage_vram_touch`, `rage_vram_reclaimable`, `rage_vram_plan_reclaim` (non-mutating, so the kernel can drain the engine before freeing), `rage_vram_alloc_reclaim`. `tests/vram_reclaim_test.c` (wired into `make hosttest`): 25 checks including a 200-sequence random property test (12,259 reclaims exercised): table stays sorted and in range, reservations and surfaces survive, victims are other owners' cold textures only, never the requester's, soundness (a successful plan always allocates) and completeness (when freeing every reclaimable extent would let a plain allocation succeed, the planner does not fail). All 12 host tests pass. No kernel or user-space code uses it yet.

**P2 answers:**
1. *Is a refused batch replayable?* No (see 3.3 revised). Flush discards the buffer regardless of the result. Replay must be added in user space.
2. *Can the CPU path sample a non-resident texture?* The CPU compositing rasteriser is in our driver (`gld_stencil.c`, `gld_cpuops.h`: `texel_at` over a per-draw `m64_cpuenv.img` of 32-bit texels) and per-slot host copies exist (`cpu_free(slot)`). Whether a slot that lost its VRAM block keeps its host copy, and how the rasteriser is selected per draw, is for P4; not yet read to the end.
3. *Spare output scalars?* `SUBMIT_EX` is registered with 0 outputs (`kIOUCScalarIScalarO, 6, 0`), so the mask needs an ABI change (6 in, 1 out). `RAGE_GL_ALLOC` has 1 output (offset); the texture-class bit goes in the top bit of `align` as designed.
4. *Extent cap:* see 3.3.
