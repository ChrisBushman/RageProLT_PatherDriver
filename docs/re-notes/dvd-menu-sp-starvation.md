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

The SP data reaches the decoder on time; the SPU decoder fiber (lowest priority, cooperative scheduler, one OS thread) does not run until the video pump stops at the loop jump.  Around the menu the bundle log shows the video fiber inside Decode (~26 ms) plus ShowMPBuffer (~3 ms) of a ~36 ms frame period, i.e. >85% of the time inside non-yielding bundle calls, leaving only ~3 ms windows that the demux/audio fibers take.  The earlier disc16 measurement (docs/re-notes/dvd-framework-sp.md section 9: all SP calls at end of title with the overlay on, on time with NOSHOW) is the same mechanism.  In software mode decode runs in VSP worker threads and the fiber waits, so the SPU fiber gets CPU.
Ruled out: Open handshake ([dev+0x7c] set synchronously), flags/exports (identical to Apple's R128), deferred start (Resume fires at entry), stream selection, data delivery.
