# What is left for the driver (after release 0.4, Nov 30)

**Resuming:** repo `ChrisBushman/RageProLT_PatherDriver`, branch `standalone-driver` (release v0.4 = 9f984ef). Rig: `ssh MDD` (sources `~/rage-p1`, `~/m0_rig.sh on|off|status`, `~/rungui.sh`, `~/mach64_arrange rage`); after any reboot run `tools/rig/redeploy_release.sh` + `tools/rig/inst_bundle.sh`, check `kextstat | grep ATIRageProLT`, and always reboot after installing the kext before rig tests. Regression run: `tools/rig/layout_exercise.sh OUTDIR 40 40 30 120` via `~/rungui.sh`, at 16 and 32 bpp (`cgmode ... force 16|32`). Release artifacts: tarballs of the kext, GL bundle, DVD bundle and RageStubFB built on the G4. The G4 was left rig OFF, Rage primary, 16 bpp.

Supersedes the *status* of `remaining-work.md` (Nov 26) where they differ; that file's items were not all re-checked for this list, see the last section.
Rig: G4 MDD with a PCI Rage LT Pro. No Lombard is available.

## 1. Known defects / limits from 0.4 testing
- **Overlay partly off the display**: a DVD Player window dragged partly off the display is clipped to the display and the scale is recomputed from the clipped size, so the picture is slightly distorted until the window is fully back. Fix: keep the full destination size and crop the source, or hide the overlay. (`ovlSetDst` / `geom_update`.)
- **Colour-key occlusion** (other windows over the DVD video) was not re-tested after the SET_DST change. Needs a visual check on the rig.
- **Overlay cost at idle**: the 4 Hz geometry check (two WindowServer calls) was never measured.
- **Intermediate SET_DST sizes** seen during window moves and resizes (e.g. 986x530 at 38,237 before the final 1010x566). Final rectangles were right and the user saw no problem; not investigated whether any glitch is visible.
- **Translucent windows over a GL window show a white box** (Speech feedback window); no clean fix (`re-notes/apple-ndrv-framebuffer.md` section 9).
- **Two large visible GL windows** that together exceed free VRAM (about 4.4 MB at 1024x768x32) cannot both be allocated.
- **Overlay scaler** is nearest-neighbour and hides the software pointer.
- **ARB fragment programs** not implemented.
- **Reload rule**: loading the kext into a running desktop leaves WindowServer's surface bind failing (`cb4 failed 1000`); DVD Player then silently falls back. Needs a reboot after install. Cause is a hypothesis (stale accelerator binding), not proven; an installer must require a restart.

## 2. DVD verification still open
- Visual pass of the rig-ON matrix (menus, PAL and NTSC, controls) with someone watching; screencapture cannot show the overlay.
- Stale pixels after leaving full screen, interlace/combing, display switching: noted earlier, not closed.
- DVD Player crashed once at `rewind` on rig OFF (DVD Player's own code, not repeated) and prints `malloc: Deallocation of a pointer not malloced`; both unexplained.
- The no-panic freeze of DVD Player on the G4 with the GeForce as primary reproduced with our kext unloaded: a Panther/GeForce platform problem, not ours. Workaround: quit DVD Player normally, one instance per boot.
- The packaged DVD bundle itself was not run; the DVD run used a development build of the same sources.
- G3 decode speed was never measured (static review only: no FP/AltiVec/64-bit, no hot divides).

## 3. Needs a Lombard (cannot be done here; others may test)
- Kext matches and attaches behind Apple's own framebuffer; Apple's `ATIRagePro.kext` disabled; which copy of Apple's NDRV the machine runs (file or Open Firmware ROM) is unknown.
- DVD framework choosing the hardware-assist path by itself (no `m0_rig.sh` patch of `DVD.framework`); install-and-reboot flow.
- 16 bpp, 24 bpp and 1024x768x32 modes, panel modes, sleep/wake, mode-change events.
- G3 performance of GL and DVD.

## 4. Release / packaging
- No installer script or install checklist exists; the release notes carry the manual steps. Writing a script that installs, rebuilds the kext cache and requires a restart, plus a clean-install dry-run checklist for a Lombard tester, would help.
- Bundle `Info.plist` versions still say 0.1; only the tarball names carry 0.4.
- The 0.3 and 0.4 release artifacts were not re-tested after packaging, except that the GL bundle was compared with the installed tested one.

## 5. Housekeeping
- Debug-only code stays out of release (`RAGE_HANG_WATCHDOG`, `RAGE_DEBUG_*` default 0; `make checkfp`).
- Memory/notes: findings are in `docs/re-notes/dvd-player-fullscreen-gl.md`.

## 6. The Nov 26 checklist (`remaining-work.md`) item by item
Status from `final-findings-nov27.md`, the re-notes and the git log. "Not found" means I looked and found no result, not that none exists.

**Closed or out of scope:** A1 screen-saver wedge (not reproduced); A3 bus-master wedge; A4 / D1 / D2 (Lombard only); B9 interrupt completion (polling stays; v-sync is sleep-then-spin, default since Nov 27); D4 hardware cursor check (cursor over the overlay is still open in `apple-ndrv-framebuffer.md` D4: on the G4 the software cursor is hidden by the overlay).

**Done:**
| Item | Result |
|---|---|
| A2 / L9 / O4 byte-order reconcile | reconciled from documents (923d83c) |
| A6 off-display GL context | bug found and fixed (type 0x35 off-screen contexts); `cgl_offscreen` passes |
| B1a Quartz study | done (`quartz-acceleration-study.md`) |
| B1b 2D client | built; about 36% less WindowServer CPU when scrolling, at most 10% for window moves |
| B1d `gld_renderer_info` layout | fixed, host test added |
| B1f windowserver.log | read |
| B1g memory-to-screen blit | not worth building; WindowServer write-combine measured, left off |
| B2 a, c, e, f (+b on demand) | gate, host test (72,085 checks), `sleep_sim` 19/19, aperture-endian check |
| B4 overlay and scaler | built (0.2), YUV overlay, now used by DVD |
| B5 FS_SCALE | policy built; blind A/B overlay vs bilinear quad showed no visible difference |
| B6 paletted textures, stencil | tested / implemented (`gl-feature-audit.md`, `gld_stencil.c`) |
| B8 DMA texture upload | dropped; write-combine upload is the default |
| B10 DVD assist | done, see section 2 for what is still open |
| D3 soak, D5 depths | passed; the stub offers only 16 bpp (5-5-5) and 32 bpp |
| Windowed GL (B3) in effect | windowed GL works (0.3 fixes); whether the "type-1 stock layout" protocol was implemented as written was not re-checked |

**Still open, or result not found:**
- **B2d real system sleep:** the MDD does not wake with the Rage card installed, even with none of our kexts loaded; unknown whether the card or the machine is the cause (a test with the card physically removed would tell). The wake path is verified only by `pm_test` and `sleep_sim`.
- **B7 ARB fragment programs:** deferred (`todo-arb-fragment-program.md`); `gl_probe` fails 1 of 129 because programs are accepted but not executed.
- **B6 front-end scaler blit:** `apple-ndrv-framebuffer.md` still lists it as an unchanged gap.
- **B1e Quartz Extreme enable experiment:** proposed only if 2D is not enough, "last" per the user; not done. Per the study QE at 32 bpp does not fit 8 MB.
- **D6 full regression pass** (T3, performance, GL suite, soak): not done as a whole. Before 0.4 I ran the four demos at 16 and 32 bpp; the GL suite 291/0 was run on the rebuilt kext before the release rebuild. T3 and a long soak were not re-run.
- **D7 TV-out via the composite port:** no test found.
- **A5 per-client 3D state:** `twod_bench` ran 2D and GL together (d7095fa) and a 2D client leak was fixed, but I did not find a stated result for the cross-client state-leak test or the save/restore cost. Design doc still lists per-client 3D state as not saved per context.
- **C1 / C2 / C3:** C3 panel decode is done (39ceae0; panel behaviour cannot be tested here). I did not find results for C1 (what GA and GLEngine look up) or C2 (IOAccelerator base for a third-party kext) beyond `framework-integration.md`; not checked in detail.
