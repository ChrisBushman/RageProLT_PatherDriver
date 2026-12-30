# Z_SWITCH_EN (HW_DEBUG bit 23): the whole-machine freeze on the Lombard

Machine: PowerBook1,1 (Lombard, G3 333 MHz, Grackle host bridge), Rage LT Pro 8 MB, Mac OS X 10.3.9.

Symptom: some Z-tested triangle streams froze the whole machine (no panic, no log) when written by PIO; by DMA the
engine stayed busy (GUI_STAT 0x800201) until the kext's timeout.

Cause and fix: HW_DEBUG (0x047c) bit 23, Z_SWITCH_EN ("flush the Z-buffer before accepting new data"), is clear at
boot (HW_DEBUG 0x08000800).  ATI's Windows 98 ATI3DCIF.DLL sets it.  engineEnable() now sets it, which covers boot,
mode change and wake.  Why the chip locks up without it was not established.

Measured with a diagnostic build of the driver, bit off against bit on:
- 23-triangle PIO stream, 200 repeats, fresh boot: froze 4/4 off, 0/14 on.
- Whole captured game session (174,073 calls) by PIO: froze off; completed 5/5 on, plus 3/3 with the driver setting the bit.
- The same session by DMA with no batch limit: completed 3/3 on (27,606 DMA submits each, no timeouts).
- DMA streams that hung the engine with the bit off ran 500 and 3000 submits clean with it on.
- Snowball Run, up-arrow held about 14 minutes: survived 3/3 (PIO for batches over 3 triangles) and 2/2 (DMA); froze at
  5.4 minutes with the bit off.

Not tested: sleep/wake, and whether machines other than this one were ever affected.
