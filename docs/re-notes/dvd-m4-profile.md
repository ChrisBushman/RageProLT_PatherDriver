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
