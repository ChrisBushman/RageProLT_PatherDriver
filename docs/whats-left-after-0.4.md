# What is left for the driver (after release 0.4, Nov 30)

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

## 6. Older checklist (`remaining-work.md`): not re-checked for this list
Open items there that I did not re-verify: B2 sleep/wake (B2a-e proposals), B3 windowed-GL protocol, B5 FS_SCALE, B6 GL front-end scaler / paletted textures / stencil, B7 ARB programs, B1d `gld_renderer_info` layout fix, D7 TV-out via composite, C1/C2/C3 investigations, A5 per-client 3D state leak test, A6 off-display GL context (noted there as a BUG in `final-findings-nov27.md`). Check each against `final-findings-nov27.md` before relying on it.
