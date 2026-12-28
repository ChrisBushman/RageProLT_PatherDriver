# Installing the Rage LT Pro driver (Panther 10.3.9, PPC)

Everything below is what is verified on the G4 test rig (`ssh MDD`, Rage LT Pro, Panther 10.3.9, gcc 3.3). It builds natively on Panther.
Build on the Mac itself; use `sudo` for the install steps.

## What is installed where

| Piece | Source | Installed as |
|---|---|---|
| Kernel driver | `kext/` | `ATIRageProLT.kext` (loaded with `kextload`, see below) |
| Boot-time chip init (rig only, not part of the product) | `rig/stubfb/` | `/System/Library/Extensions/RageStubFB.kext` |
| OpenGL driver | `gldriver/` | `/System/Library/Extensions/ATIRageProGLDriver.bundle` |
| DVD hardware-assist driver (optional) | `dvdbundle/` | `/System/Library/Extensions/ATIRageProDVDDriver.bundle` |

Apple's `ATIRageProGA.plugin` stays as it is (the kext publishes the accelerator class it expects).

## Build

    make -C kext kext checkfp          # checkfp must print "no floating-point instructions"
    make -C gldriver                   # ATIRageProGLDriver.bundle
    make -C dvdbundle                  # ATIRageProDVDDriver.bundle (optional, DVD)
    make -C rig/stubfb kext            # RageStubFB.kext (rig only)

## Install

GL bundle:

    sudo rm -rf /System/Library/Extensions/ATIRageProGLDriver.bundle
    sudo cp -R gldriver/ATIRageProGLDriver.bundle /System/Library/Extensions/
    sudo chown -R root:wheel /System/Library/Extensions/ATIRageProGLDriver.bundle

On a running desktop (WindowServer, Quartz Extreme and any GL application have the old file mapped), replace the bundle by rename instead of overwriting or deleting it in place,
and keep the previous one for rollback; a process started afterwards loads the new bundle, the others keep the old one until they restart:

    cd /System/Library/Extensions
    sudo cp -R /path/to/ATIRageProGLDriver.bundle ATIRageProGLDriver.bundle.new && sudo chown -R root:wheel ATIRageProGLDriver.bundle.new
    sudo mv ATIRageProGLDriver.bundle ATIRageProGLDriver.bundle.old && sudo mv ATIRageProGLDriver.bundle.new ATIRageProGLDriver.bundle

Kernel driver. **Load it soon after boot, before any program has used the display, and reboot to replace it.**
Unloading and reloading it in a running desktop breaks WindowServer's accelerator-surface bind; DVD Player then silently falls
back to software decoding and the windowed GL paths misbehave until the next reboot.

    sudo chown -R root:wheel kext/ATIRageProLT.kext
    sudo kextload kext/ATIRageProLT.kext
    kextstat | grep ATIRageProLT       # must be listed

## Quartz Extreme (default since 0.11)

After the kext and GL bundle are in place, enable QE for the desktop:

    sudo sh tools/install/rage-qe-config.sh on        # or `off` to go back to Apple's configuration

Log out and in (or reboot). Details, diagnostics and limits: `docs/QUARTZ-EXTREME.md`. The release tarball `RageProLT-QE-config-<version>.tar.gz`
contains the script, the plist and the document, so no source tree is needed.

## DVD hardware assist (optional)

DVD Player only asks a third-party bundle for hardware assist when its built-in VSP probe fails. The rig script
`tools/dvd/m0_rig.sh on` therefore (1) backs up `DVD.framework`'s binary to `~/dvdfw_backup/DVD`, (2) patches the string
`VSPMaximumThreads` to `VSPMaximumThreadX` in it, and (3) installs `ATIRageProDVDDriver.bundle`. `m0_rig.sh off` restores the original
binary byte for byte and removes the bundle; `m0_rig.sh status` compares the system binary with the backup. It patches a system
framework: keep the backup, and run `off` before any system update.

Before playing a disc, delete `~/Library/Application Support/DVD Player Bookmarks/*.plist`; a remembered position makes DVD Player
show a "Playback Location" prompt that blocks playback.

The overlay is colour-keyed to the video surface WindowServer reports, so DVD Player's controller and dialogs draw over the video.
The video is not captured by `screencapture`; judge it on the screen.

## Not covered here

- Loading the kernel driver automatically at boot (the rig loads it by hand after boot).
- Removing or setting aside Apple's stock `ATIRagePro.kext` on a machine that has it loaded.
- Machines other than the G4 test rig: no other machine has run this driver.
