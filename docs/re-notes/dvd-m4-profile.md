# M4 profile of the DVD bundle (Nov 28, MDD, disc16, 20.3 s, overlay on, 566 decodes / 541 shows)
Decode (avg 25.6 ms/frame, 14.5 s total): engine batches 8198 ms (56%), residual upload 3521 (24%), host IDCT+staging 2527 (17%), fix-ups 241 (2%).
ShowMPBuffer (avg 2.65 ms/frame, 1434 ms): snapshot copy (3 COPY_PLANE + idle wait) 1429 ms (99.7%); overlay flip 3 ms; SP blend 0 (no SP active in the run).
Framework between calls ~3 ms/frame.  Needed < 33.4 ms/frame total for 29.97 fps.

Engine-batch cost is NOT engine time: 2.06 M blocks / 8198 ms = 4.0 us per block.  mcBatch (kext/RageLTMode.cpp) issues 6 (one-way) to 7 (two-way) `eng_wq` per block, and eng_wq (kext/RageLTEngine.h) does one PCI READ of FIFO_STAT before EVERY write => ~6 PCI reads + 6 writes per block, all serial CPU programmed I/O.  The Linux mach64 DRM waits for N free FIFO slots once (`FIFO_STAT & mask <= 0x8000 >> N`) before N writes; our `<= 0x4000` is the N=1 case of the same rule.
Candidate reductions (estimated, not yet measured): one FIFO check per block (N = number of writes) instead of per write; skip the per-block rewrites of SCALE_PITCH_BOTH (0x780) and DST_OFF_PITCH (0x500) when unchanged since the previous block (context registers persist) => 3-4 writes + 1 read per block instead of 6 + 6.  Host-side phases (upload, IDCT) and the Show copy are the next items; engine work for frame N could overlap host work for frame N+1.

## Results of the approved steps 1-4 (Nov 28, MDD)
- Step 1 (one FIFO_STAT read per block instead of per write): bit-exact, NO gain (engine batches 2802 vs 2798 ms in BOTH mode).  The batch is engine-bound, not PIO-bound.  Reverted.
- Step 2 (skip unchanged 0x780/0x500 writes): no gain, and 2 decodes differed by 4 (baseline max 3).  Reverted.
- Copy in 32 bpp pixels (4x fewer pixels): copy exact (VERIFYCOPY) but no speed-up (1416 vs 1429 ms): the copy is memory-bandwidth bound.  Reverted.
- Step 3 replaced by "no copy in steady state": ShowMPBuffer shows the decode buffer directly; a private snapshot is made only (a) when a sub-picture must be blended (never modify a reference frame) and (b) by a rescue copy in rch_decode when a decode is about to overwrite the buffer on display.  Result: Show interval in subtitle-free seconds 33-35 ms (real time; was ~38), SP commands arrive at the right times (2.0/5.0/12.1/16.0 s).  Subtitle seconds still 40-44 ms (copy 2.6 + CPU blend 5.6 ms per frame).
- Step 4 (overlap host/engine with DMA): NOT done.  Reasons: (1) CPU writes into VRAM while the engine runs are unproven-safe (a CPU read mid-fill wedged the engine, Nov 24); only the IDCT/staging (~4.4 ms/frame) could overlap safely; (2) building DMA streams costs ~0.36 us per register pair on the CPU (~8 ms/frame) so the net gain is small or negative on a G3.

## MC command merging experiment (Nov 28): not viable
MERGESTAT (bundle, analysis only): on disc16, 2.08 M MC commands -> 380 K if x-adjacent blocks with identical refs/vectors are merged (5.5x), 364 K with y-merging.  Experiment: RageMcCmd got a merged width `mw` (kernel trigger = height<<16 | mw), bundle folded x-adjacent identical blocks at emission up to DVDSTUB_MERGEW pixels.  Result at 32 pixels: engine batch time only -20% (2248 vs ~2800 ms, BOTH mode) and the pictures were WRONG (191 of 232 decodes with samples off by > 8, worst 255; only the unmerged intra frames matched).  Wide scaler-pipe triggers do not behave like repeated 16-wide ones; per-command overhead is only ~40% of engine time.  Reverted (kernel + ABI + bundle); the statistics tool stays.

## Display without copies, and cheaper sub-picture blends (Nov 28, MDD)
- Direct display of the decode buffer raced the overlay's vblank latch: the framework decodes frame N+1 into the buffer shown one frame earlier, and the engine/upload began writing it before the scaler had latched the flip -> garbage in the lower area (user A/B: flicker with direct display, none with always-copy; always-copy gave no subtitles because it is too slow).  Fix: a physical buffer pool (RC_NBUF + 2 spare sets, logical -> physical map); a decode takes a set that is unmapped, not on display and off display for >= 25 ms (0 waits in a 20 s run).  Bit-exact (BOTH fingerprint 41/81/233, worst 3; hashes 93.6% in the baseline union, first 40 equal).  User: smooth, no flicker without subtitles.
- Sub-picture frames: B pictures are blended in place (never references), I/P through a private snapshot.  Kernel blend: opaque (alpha 16) spans are written without aperture reads (whole words, head/tail as byte stores): output identical (same hash pairs), 5.6 -> 1.85 ms per blend.  Subtitle-second pace 40-44 -> 34-37 ms, late frames halved; commands arrive at 1.9/5.0/13.5/16.0 s (disc 2.0/5.0/12.0/16.0 plus the framework's own latency).
- Source of the "flicker on static colour bars without subtitles" seen once: the engine path is not bit-exact (P/B within 3 levels of the exact decode, I frames exact), so static areas pulse slightly at the GOP rate.  Not investigated further.

## Nov 28 second optimisation round (MDD, disc16, all steps bit-exact vs the CPU decode: BOTH 41 identical / 81 <=1 / worst 3, first 40 hashes equal)
Per-picture-type profile (DVDSTUB_TRACE, PTYPE lines): P 3.8 K MC commands/pass, B 4.0 K; only 13-14% of MBs carry a residual, 81-86% are skipped (zero or integer-pel vectors, 86% of all commands blittable).  Engine time was ~3.7 us per command regardless of register traffic.
1. Write mode: blocks of an MB plane with no coded block use SCALE_3D_CNTL 0x8240 (write, no blend) instead of 0x98a40 (add): the destination needs no zeroed residual.  Engine time -2%, but it makes 2 possible.
2. Residual-only upload (RAGE_GL_VRAM_WRITE_RECTS, one kernel call for all rectangles; one call per rectangle was 2.5x slower than whole planes): upload 6.0 -> 3.5 ms (P/B).  I pictures keep ~7 ms (everything coded).
3. Integer-pel residual-free blocks go to the 2D blit engine (RAGE_GL_BLIT_RECTS), merged into runs along the MB row: engine 14-15 ms -> 4.6 (P) / 5.6 (B) ms per pass; engine batches over the 20 s run 2714 -> 930 ms.
Result with subtitles on (SUB=1, 25 s): mean show interval 33.9 ms (was 36.3), stdev 8.7 (was 37), 5 late frames (was 23); sub-picture commands arrive at 2.0 / 5.0 / 12.0 / 16.0 s = exactly the disc times.
Not done / ideas: I pictures (host 18 ms + upload 7 ms, 7% of frames); two-way and half-pel copies could also be merged into wider runs; MC commands for coded MBs remain ~530/pass.

## M5: buttons and CHG_COLCON (Nov 28)
- Buttons (PrepareButton rect/param + EnableButton) were already stored and applied in sp_px (inside the rect, colours/contrast = the button word); unit test (tools/dvd/sp_unittest.c): 180-pixel-wide highlight on two lines with palette 7, off restores normal.  Not exercised on a real disc (none of the test discs has a menu).
- CHG_COLCON: the bundle filled B but never read it, and only the first LN_CTLI group was parsed.  Now all groups (until 0x0f) are stored and sp_px applies, per line, the latest PX_CTLI entry whose start pixel (from the display-area left) is reached.  Unit-tested; the existing subtitle run is unchanged (589 shows, 100 snapshot, SP commands on time).

## I pictures (Nov 28)
I pass: host 18.4 ms (block decode 59%, store loop + staging memset the rest), upload 7.1 ms.  Changes (all bit-exact: BOTH fingerprint unchanged; IDCT paths unit-tested on 2-3 M random blocks against the old code, tools/dvd/idct_unittest.c): zero-column IDCT shortcut, DC-only blocks as a constant fill (odd coefficient sum, so mismatch control leaves F[7][7] alone), mismatch parity taken from the coefficient scatter instead of a 64-entry sum, pointer-based store loop, no staging memset for I pictures (every pixel is written).  Host 18.4 -> 14.2 ms.
Upload stays at 7.1 ms: a plain 32-bit unrolled aperture copy (instead of byte-assembled words) gave no change (reverted), so the limit is aperture write bandwidth (~72 MB/s); only DMA could beat it and that is unproven-safe with the engine running.
Per-frame cost now (MDD, disc16, 704x480): I ~21 ms + show, P ~13 ms, B ~13 ms (+ ~2 ms blend with subtitles).

## Real-content profile (Nov 28, MDD, 704x480, BOTH-mode HW vs CPU, 25 s each)
Discs: disc17 = 20 s of the 1941 Kodachrome "New Orleans Carnival Week" (Prelinger Archives, public domain, archive.org NewOrlea1941; colourfulness 21.8), disc18 = 20 s of Big Buck Bunny (CC-BY 3.0, 480p H.264 source), both re-encoded with ffmpeg mpeg2video 4 Mb/s, g15 bf2, authored with the local dvdauthor.  The older test discs (disc8-16) are synthetic testsrc2 (flat areas, 81-86% skipped MBs) and badly under-represent real load.
| per pass (ms) | disc16 synthetic | disc17 carnival | disc18 BBB |
| I host/upload | 14.2/7.1 | 14.6/7.1 | 15.3/7.1 |
| P host/upload/engine | 4.0/4.5/4.6 | 9.7/10.0/13.3 | 7.8/14.0/9.4 |
| B host/upload/engine | 3.1/3.3/5.5 | 4.8/4.4/15.5 | 3.1/5.4/15.1 |
| P MBs coded/skipped | 14%/81% | 81%/10% | 65%/31% |
| B two-way commands | 50% | 81% | 87% |
P pictures of real content cost ~33 ms per pass on the MDD (the whole frame budget); B ~25 ms.  Fidelity vs the CPU decode holds on real content (worst difference 4 and 3, none > 8).  Coefficients: 9+ per block in 25-50% of intra and 30-40% of inter blocks (carnival inter: 17% have 9-20); DC-only intra blocks are only 38% (carnival) / 12% (BBB) of intra blocks, versus 76% on the synthetic disc, so the DC-only IDCT shortcut matters far less than measured there.
