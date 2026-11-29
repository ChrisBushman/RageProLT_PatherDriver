# First-pass root-menu highlight missing in hardware-assist mode (Nov 29)

Disc: a commercial CSS menu disc (CHRISTMAS_STORY_DISC2).  Root menu = cell 1 (57.3 s, HLI + SP bitmap from 19.5 s) then cell 2 (56.7 s, loops).
Symptom (rig on): no highlight until about 114 s after menu entry (the first loop jump); with the rig off (stock path, Apple DVD Player under `/Library/TGL/tgl-run`) the highlight is there on first load.

## Probe method (live, read-only)
Apple's DVD framework calls `ptrace(PT_DENY_ATTACH)` (process exits with code 45 under gdb).  Workaround with the MDD's gdb-292: attach to the already running test app (it waits `DVDSTUB_DELAY` s before DVDInitialize), `break ptrace` with `if $r3==31` / `return 0`, and raw-address print-and-continue breakpoints in DVDPlayback (prebound at 0x8a640000): `tools/dvd/dpbp.gdb`, driver `tools/dvd/gdbrun_remote.sh` (output piped through a timestamping perl one-liner; same clock as the bundle log with DVDSTUB_TS).  Full run: `docs/re-notes/dvd-menu-sp-probe-run2.log`.

## Result (menu entry = SPU_Resume at 6150.23)
| t (s) | event |
|---|---|
| 6149.6-6150.2 | StartPlaying x2, SPU_Start/SPUDecoder_Start/Run, PlayerResume, SPU_Resume (start/resume are NOT deferred) |
| 6167.3 | first SP data written into the SPU ring (0x60 + 0x44c bytes: the 19.5 s packet pair), SP stream id 0x20 selected (SetStreamIds r8=0x20) |
| 6205.2 | second SP packet written (cell 2 start) |
| 6264.357 | FIRST SPImage constructor (slot allocation, ClearSP) = 114 s after menu entry |
| 6264.48 | SPU_Pause, StartPlaying (loop-jump flush) - after the first parse, not before |

(CORRECTED below - the 'non-yielding bundle call' explanation was an inference and is not what the later probes show.)

The SP data reaches the decoder on time; the SPU decoder fiber (lowest priority, cooperative scheduler, one OS thread) does not run until the video pump stops at the loop jump.  Around the menu the bundle log shows the video fiber inside Decode (~26 ms) plus ShowMPBuffer (~3 ms) of a ~36 ms frame period, i.e. >85% of the time inside non-yielding bundle calls, leaving only ~3 ms windows that the demux/audio fibers take.  The earlier disc16 measurement (docs/re-notes/dvd-framework-sp.md section 9: all SP calls at end of title with the overlay on, on time with NOSHOW) is the same mechanism.  In software mode decode runs in VSP worker threads and the fiber waits, so the SPU fiber gets CPU.
Ruled out: Open handshake ([dev+0x7c] set synchronously), flags/exports (identical to Apple's R128), deferred start (Resume fires at entry), stream selection, data delivery.

## Update (later Nov 29): measured scheduler state, HW-assist vs stock
Fibers (priority): IdleFiber 0, SPUStreamDecoder 1, SPUDisplay 1, MPEGVideoStreamDecoder 2, AC3StreamDecoder 2, DVDStreamDecoder (demux, dynamic 1-3), supervisors/GenericPictureDisplay 3-4.  Cooperative scheduler: runs the highest non-empty queue; the SPU fiber needs queues 2/3 empty.
The demux fiber (loop at 0x8a723eb0, mode 2) sets its own priority after reading two values (probe bps 0x8a723f44 = FUN_8a738c5c free space of the video stream buffer in bits, 0x8a723f5c = queued duration ms):
prio 3 if free > 0x300000 or dur <= 599; prio 2 if free <= 0x300000 and dur >= 600; prio 1 if free <= 0x200000 and dur >= 1000.
| | free (bits) | dur (ms) | demux prio |
|---|---|---|---|
| HW-assist (our bundle), unperturbed | 3.28M..5.21M | 1365..2422 | 3 (228/228) |
| Stock Apple bundle | 0.41M..2.43M | 2680..3076 | 1 (268), 2 (33) |
Stock: SPImage ctor fires at the first SP ring write (8278.270 vs ring write 8278.205), i.e. highlight at first load.  HW-assist: first SPImage ctor 114 s later.  Both runs are mode 2.
Logs: dvd-menu-sp-probe-stock.log, dvd-menu-sp-probe-hw-light.log; scripts tools/dvd/{dpbp.gdb,gdbrun_remote.sh,stock_gdbrun_remote.sh}.
OPEN: what makes the stream-buffer free space / queued duration differ (what populates the pointer read by FUN_8a738c5c).

## Causal test (Nov 29): DVDSTUB_NODECODE=1 (Decode returns at once, picture garbage)
Same probe, rig on, our bundle, Decode skipped: first SPImage ctor fires 52 ms after the first SP ring write (as on stock), demux priority 1, free 0.7-1.4M bits, queued duration 2.9-3.0 s (log dvd-menu-sp-probe-nodecode.log).
=> the highlight delay is caused by our Decode time on the framework's single fiber thread (CPU share of the demux/reader path), not by bundle exports, flags or SP handling.

## Fiber waits/yields, ours vs NODECODE (Nov 29; same 3.1 s window after the first SP ring write; logs dvd-menu-fiber-waits-{ours,nodecode}.log, probe tools/dvd/waitlog.gdb)
A fiber leaves the run queue only by WAITing (FUN_8a71ff74: input FIFO short, output queue full, timer/event); a yield (ticks<=0) keeps it ready.
| fiber | ours | NODECODE |
|---|---|---|
| demux 15307000 | 484 yields from the PES parser (lr 8a725c40), 17 waits | 506 yields, 17 waits (identical) |
| video 1530a29c | 23 yields, 0 waits | 63 yields, 0 waits |
| display (sink 188a000) | 0 waits | 25+ waits of 4-30 ticks (waits for presentation time) |
| SPU 15328940 | never runs | runs |
Reading: with real decoding pictures are already due when the display fiber looks (no waiting = pipeline behind the presentation clock), so the video fiber always has work and never waits; the SP fiber (prio 1) never gets the CPU.  Not yet verified: that the sink queue-full wait (FUN_8a720058) is covered by the breakpoint; the frame period vs per-picture cost.
NOTE: the Lombard has ONE CPU - a bundle worker thread only overlaps GPU waits there; total per-picture CPU is what has to fit the frame period.

## Where the per-picture time goes (Nov 29, clean run, 3235 pictures, no debugger)
Per pass (ms): I host 13.1 upload 8.1 = 21; P host 10.9 upload 4.4 engine 11.5 fixups 0.6 = 27; B host 6.0 upload 4.2 engine 18.8 = 29; avg 28 ms at 27.5 pictures/s = 77% of the fiber thread inside Decode.
"engine" = time inside the MC_BATCH / BLIT_RECTS kernel calls.  Kext counters (ragelt dump, marks d0060000/d0061000, 80 s = ~2200 pictures): dmaSubmit build 0.5 ms + wait-previous-stream 1.0 ms per picture; idleWait() from "other paths" 10.5 ms (DMA drain) + 0.6 ms (engine idle) per picture.  => the wait is the idleWait() at the top of RageLTDevice::mcBatch (kext/RageLTMode.cpp, before the mcViaDma branch): each band's MC call first drains the previous band's stream, because it saves the live engine registers (kSave) to restore them at the end of its own stream.
Experiment DVDSTUB_XFERNOIDLE (kext config key 12: scatter transfers start without draining): HW-vs-CPU fidelity unchanged (worst diff 3/4/3), per-pass times unchanged (P engine 11.15 vs 11.47, B 18.69 vs 18.79) => not the waiter; knob removed again.
Next (needs a kext change + MDD reboot, not started): (1) mcBatch/blitRects DMA branch: no entry drain - keep the saved register set of the stream chain in the device (saved when the chain starts on an idle engine, reused while streams are in flight); (2) queue a whole picture's streams without waiting (PEND_PAIRS 8000 pairs / 2 DMA buffers = ~5 streams per P/B picture today).  Expected: Decode ~12.5 ms (host+upload) instead of 28 on the G4, the chip's 15-20 ms overlapping the framework's other fibers.  G3: CPU-bound part scales with the CPU, chip part does not.

## Fix: one stream per picture, not waited for (Nov 29, commit e6044b5)
Cause recap: the per-band MC calls drained the engine (idleWait at the top of mcBatch, plus the CPU upload fence and the end-of-Decode wait), so Decode held the single fiber thread ~28 ms per picture and the demux/SP fibers starved.  Key 12 (transfer without idle) did nothing, as the drain was elsewhere.
Kext: 2 x 320 KB command buffers / 40000-pair stream (falls back to the old 8000), every chunk of an MC / blit call joins the held stream (BLIT_RECTS bit 31 = hold), mcBatch skips its entry drain while a held stream sits on an idle engine.
Bundle (default; DVDSTUB_NOPIPE=1 = old banded path): host decode -> fence_engine (previous stream + its deferred excess fix-ups) -> scatter upload of the residual -> host blocks -> ONE kick, not waited for.  Fix-ups are applied once, after the stream, by the next pass or by sync_pic() before a show / read of that picture.
Results (MDD): HW-vs-CPU fidelity unchanged (worst diff 3 / 4 / 4, none > 8); gl_suite 291/0, no engine errors.  Per pass P: host 11.2 + upload 2.5 + kernel call 9.7; B: 6.3 + 2.3 + 8.5 (was upload 4.4/4.2, engine 11.5/18.8).  Kernel counters: stream build 0.62 ms, wait for previous stream ~0; the remaining ~10 ms per picture of "other idleWait" is the show path (sub-picture snapshot copy waits for the picture just kicked, because decode runs at the presentation clock).
Menu probe (probe log dvd-menu-sp-probe-pipe.log): first SP ring write -> first SPImage ctor 275 ms (was ~97 s; NODECODE 52 ms).  Visual run on the rig (user, Nov 29): highlight appears at the first load, no stale frames, blockiness or tearing.  User note: playback is less smooth than on the GeForce; seen before this change too (not investigated).
Regression (Nov 29): freeze-stress soak with the new default, 6 stop + 4 end + 4 kill -9 cycles: 0 freezes, MDD up throughout, no engine errors.  Subtitle visual run (disc16, user-judged): subtitles present and readable, no flicker, sensible timing, no blockiness/tearing, clean end frame.

## Playback smoothness, Rage vs GeForce (Nov 29, CHRISTMAS_STORY_DISC2 menu loop)
User: playback less smooth than on the GeForce since this disc was first used.  Probe: gdb break at the framework's picture-present call (0x8a72b920, bctrl of the display-queue fiber FUN_8a72b688, r5 = presentation time in ms), logs dvd-present-rage.log / dvd-present-geforce.log (tools/dvd/prescad.gdb, stock_gdbrun_remote2.sh: rig off, tgl-run Tiger stack, window on the GeForce).
Rage: 1914 presents in 72 s; presentation times are the 29.97 fps grid (33/34 ms steps) with 67 ms steps (a frame not presented) after the first ~300 frames; wall-clock interval between presents mean 37.5 stdev 21.9 ms (p10 20, p90 62); each present lands 0..32 ms after its presentation time (steady state, n=1314: 51% < 5 ms, p90 20, p99 29, max 32).  One scaler flip latches at the next vertical blank (16.7 ms grid), so a 20-32 ms lateness moves a frame one or two blanks late = judder.  Sources of lateness: cooperative fibers (Decode 15-19 ms per picture, AC3, demux) and the 8-10 ms engine wait at show time.
GeForce: NOT comparable with this probe: the stock path presents every ~333 ms in 300 ms presentation-time steps (211 calls in 71 s), i.e. the framework sink is not the per-frame presenter there; a per-frame probe for the stock path needs a different hook (not found yet).
Hypothesis (not proven): flips landing off the vblank grid / late = the visible roughness.  Candidate fix: kext-side deferred flip (show returns at once; kernel flips at the first vblank after the picture's stream is done), which also removes the ~10 ms show-path wait per picture.

## Deferred overlay flip (Nov 29): implemented, measured, no effect
Kext: RAGE_GL_OVL_FLIP_YUV_ASYNC (selector 36): if a ring stream / transfer still runs, the flip is queued and a thread_call (1 ms) writes the scaler registers when the engine is done; cancelled by overlay off / plain flip / stop.  Bundle: a direct show of a rendering picture with no sub-picture work and no owed fix-ups uses it (DVDSTUB_NODEFERFLIP=1 disables).  HW-vs-CPU fidelity unchanged (worst diff 3/4/3), gl_suite 291/0.
Result: present lateness vs presentation time unchanged (p50 4, p90 19-20, p99 29-30, max 32 ms before and after; probe logs dvd-present-rage.log / dvd-present-rage-deferflip.log).  Reason (bundle counters, 60 s menu run, 1662 shows): only 19 shows were eligible (18 queued), the 209 show-time fences cost 673 ms in total (3 ms each, ~1% of the time).  The earlier belief that every show waited ~10 ms for the engine was wrong: most shows come after the picture's stream has finished, or are sub-picture shows (S path, 16%).
Where the time really goes (per P/B picture, pipe mode): host 6-11 ms, upload 2.3-2.5 ms, and the MC_BATCH + BLIT_RECTS kernel calls 8.3-9.4 ms.  The kernel counters show the stream build in dmaSubmit at 0.62 ms and no waiting there (wait-previous ~0, idle-before-kick 0.02 ms), so ~8 ms per picture is kernel CPU outside dmaSubmit: the validation loop (rage_vram_owns x3 + mcLinesDisjoint per block), the pair building (PR), copyin, and the pendPush bcopy.  Not yet profiled inside mcBatch.  On the Lombard (one CPU, 2-3x slower) this CPU is the largest single item.
Reverted (user decision, Nov 29): the deferred flip code is removed again (git revert of a297def; these notes stay).  The probe log dvd-present-rage-deferflip.log is not tracked (*.log).

## Profile of mcBatch / blitRects (Nov 29, kext counters pf2[], marks d0064000-d0068000, 80 s menu run, ~1700 pictures)
Per MC_BATCH call (one per P/B picture): total 7.58 ms = validate 1.09 + entry 6.01 (lock, idleWait, 28 register reads, IOMalloc) + PR build 0.24 + pendPush 0.18 (bcopy 0.19 per picture) + client IOMalloc/IOFree 0.26 + copyin 0.23.  Per BLIT_RECTS call: 0.98 ms (push 0.67 = the kick: pendKick/dmaSubmit 0.65 per picture, of which the stream build 0.62).  Kernel CPU per picture is therefore ~3.5 ms; the rest of the "engine" column is waiting.
The 6 ms "entry" is the idleWait at the top of mcBatch waiting for the residual scatter transfer (about 440 KB per picture, ~85 MB/s = ~5 ms) to finish.  Proof: DVDSTUB_NOUPLOADDMA=1 (CPU upload): entry 0.77 ms, but upload rises from 2.4 to 7-7.6 ms; per pass P 21.4 (23.2 with DMA), B 16.8 (17.1 with DMA): the DMA upload saves nothing now, because its whole transfer time is exposed (the transfer starts at the end of the host decode and the stream must follow it).  My earlier statement that the remaining "engine" time was kernel CPU was wrong.
Next candidate: overlap the transfer with the host decode again (kick scatter per band as the rows are decoded, the MC stream still one per picture at the end): the exposed part falls from ~5 ms to the last band (~1.3 ms); needs the previous stream finished before the first band's transfer (fence at the first boundary).  Smaller items: validation 1.1 ms (rage_vram_owns per block), client alloc+copyin 0.5 ms, blit kick 0.67 ms.

## Band overlap of the residual transfer (Nov 29)
Pipe mode now starts each band's scatter transfer at the MB-row band boundary (4 bands, DVDSTUB_NOBANDOVL=1 disables); the previous stream is fenced at the first boundary, the MC stream stays one per picture.  Menu run (80 s): P pass 23.2 -> 16.2 ms (host 10.9, upload 2.7, engine 2.6), B pass 17.1 -> 12.2 ms; passes in 80 s 2000 -> 2188.  HW-vs-CPU fidelity unchanged (worst diff 3/4/3, discs 18/17/16).  Present probe: lateness p90 19 -> 15 ms, interval stdev 15.5 -> 8.1 ms (p50/p99/max unchanged).  Pending: menu + subtitle visual runs, soak.
Verification of the band overlap (Nov 29, user-judged where visual): menu run (disc CHRISTMAS_STORY_DISC2, 120 s) highlight appears at once, video clean, menu navigation fine; subtitle run (disc16, SUB=1) subtitles present and good; freeze soak 6 stop + 4 end + 4 kill -9: 0 freezes.

## Host decode profile (Nov 29; DVDSTUB_TRACE "ABS ms/pass" line, menu run, timebase 41.66 MHz)
The old "host split %" line was wrong (32-bit overflow in 100*ticks: it reported 88-91% "other"); the new line prints absolute ms per pass.
| ms per pass | I | P | B |
| pass total | 13.7 | 15.2 | 9.2 |
| block decode (rc_decode_block: coefficient scatter, mismatch control, sparse IDCT) | 9.7 | 7.2 | 3.3 |
| residual store (range scan + byte stores + excess check) | 3.2 | 2.4 | 1.4 |
| emit (MC command building) | 0.0 | 0.7 | 0.8 |
| stats + rect merging + post | 0.4 | 0.5 | 0.5 |
| in-loop band submit (scatter transfers started per band) | 0 | 2.1 | 2.0 |
| first-boundary fence (previous stream still running) | 0 | 1.9 | 0.7 |
So pure host work is P ~11.2 ms, B ~6.4 ms, of which block decode is 64% / 52% and the store 21% / 22%.  A P pass has ~91% coded MBs (~7400 blocks, ~1 us = ~400 cycles per block on the G4, scalar C, no AltiVec); the IDCT is already sparse-row/column optimised, so it scales with the number of coded blocks.
Band count sweep (P total host+upload+engine, ms): 2 bands 18.2, 3 bands 16.8, 4 bands 16.4, 6 bands 16.7: 4 stays.
Remaining ideas, all small: fold the 64-sample range scan in the store loop (about 200 cycles per block) into the IDCT column pass; word-wise zero/stores; the fence wait (1.9 ms on P) is the previous stream's engine time and moves with the first band boundary.  Expected total gain about 1-1.5 ms of 16 ms per P picture.
