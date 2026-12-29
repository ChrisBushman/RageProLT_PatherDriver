# Quartz Extreme on the Rage LT Pro (default since 0.11)

Panther's Quartz Extreme (QE) composites the desktop with OpenGL instead of the CPU. Apple only enables it on cards with 16 MB or more of VRAM and an AGP
bus; the Rage LT Pro is an 8 MB PCI card. From 0.11 the driver supports QE on it and the release installs the configuration that turns it on.

## What you get
WindowServer draws window updates through `ATIRageProGLDriver.bundle`: window content is textured quads, drop shadows and the dock's magnification are drawn by
the chip, and window moves, minimise/maximise (genie) and menus no longer need the CPU for the compositing arithmetic.

## Turning it on and off
QE is on when the CoreGraphics `Configuration.plist` is the one in `config/Configuration.plist.qe`. It differs from Apple's file in two keys:
`GLCompositorMinimumVRAM` 16 -> 4 and an empty `GLCompositorRequiredClasses` (Apple lists `IOAGPDevice`, which a PCI card does not have).

    sudo sh tools/install/rage-qe-config.sh on       # backs up Apple's plist once, installs ours
    sudo sh tools/install/rage-qe-config.sh off      # puts Apple's plist back byte for byte
         sh tools/install/rage-qe-config.sh status

Either change takes effect at the next WindowServer start: log out and back in, or reboot. The kernel driver and the GL bundle from the same release
must both be installed first (the bundle and kext are an ABI pair); without them WindowServer would select QE and find no renderer.
The release tarball `RageProLT-QE-config-0.11.tar.gz` carries the plist, this script and this document.

## How it fits in 8 MB (what changed in the driver)
* **Band compose target.** Each update draws into a private target shaped like the display but backed only by the rows the update touches (the dock's
  magnification is about 100 rows, not 768). The finished rectangles are copied back to the screen at present. Kernel selector `RAGE_GL_SET_TARGET_BAND`.
* **The band is transient.** After each committed update the private target (and its Z) is given back; the next draw rebuilds it and copies the screen
  in. An idle desktop therefore holds no compose memory, which is what lets a full-screen GL client (Flurry, Sonic R) allocate its own target at
  1024x768x32 next to the 3 MB scanout.
* **Lazy Z.** No surface has a depth buffer until something uses depth or stencil (the QE compose target never does; this now holds for every context, so an application without depth keeps that memory for textures).
* **VRAM reclaim.** Textures are cache blocks: another context, or the requester's own cold textures, may be reclaimed for a target; a texture batch whose
  blocks were reclaimed is replayed after re-upload (epoch protocol). If a target still cannot be placed, even after displacing its own fresh textures,
  the driver falls back to drawing on the live display, which can flicker. Idle time also ages cached textures (every ~34 ms without a textured
  submit counts as one tick of the reclaim clock), so an idle desktop's cache cannot pin all of VRAM against a new client.
* **Vertex pack.** Float vertex positions get a 1/256 pixel bias before truncation to the chip's 2 sub-pixel bits, so exact pixel edges (menu highlights,
  window borders) no longer lose a sub-pixel.
* **First update after login.** GLEngine's capability descriptor is filled at the first driver entry points, so the viewport of the first update (the desktop
  picture) is not clamped to 0x0.

## Checking it is working
* `ioreg -l -w0 | grep RQ`: `RQsurfFail` counts display-sized allocations that did not fit (should stay at or near 0 in normal use), `RQallocFail`
  counts every failed VRAM allocation including harmless texture retries, `RQstale` replayed stale texture batches.
* `tools/ragelt/ragelt dump | grep e0050001` counts fallbacks to the direct scanout target (flicker path); `e0050002` marks band targets
  (the last field is the row range, `00000001` means the band could not be set).
* A 40-cycle Finder window drag + minimise/restore + dock sweep soak (`tools/rig`, release 0.11 notes) ran at 1024x768 32 bpp with no direct-scanout fallbacks
  (`e0050001` absent) and WindowServer alive throughout; `RQsurfFail` still counts a few harmless full-size retries.

## Limits
* Tested on the G4 test rig only (Rage LT Pro 8 MB PCI): the release gate suite and the real-application exercise (Atlantis, Flurry, Chess, Sonic R) at
  1024x768 in 16 and 32 bpp, and the soak at 1024x768 32 bpp. Other modes use the same code but were not run as a release gate.
* The driver is not loaded automatically at boot (docs/INSTALL.md). After a reboot, load the kext first and then log out and in, so WindowServer starts
  with the driver present and selects QE.
* A display-sized target needs free VRAM next to the scanout; a screen full of large GL windows can still force the direct-draw fallback (flicker, never
  wrong pixels).
* Debug switches (files under `/Library/RageProLT/`): `qe-no-band` disables the band target, `eager-z` makes every surface build with Z at attach again (Z is otherwise bound on first depth/stencil use; `lazy-z` is a no-op now), `qe-log`
  is unused in release builds.
