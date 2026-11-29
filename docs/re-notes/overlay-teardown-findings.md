# Overlay teardown / freeze investigation (Nov 28) - synthesis

Symptom: intermittent whole-machine hard freeze (no panic, SSH/heartbeat dead) with the YUV overlay on. The user sees the overlay vanish while the other windows stay, then the machine is dead.
Seen at: end of title (nobody acting), stop mid-play via the framework (clean CloseDevice path), kill of a player holding the overlay.  Not seen in ~12 other close/kill cycles.  No freeze with the overlay never enabled.
Kernel-side last operation unknown (UDP marks only cover userspace).

Evidence gathered statically (nothing run): `win98-overlay-lifecycle.md` (Win98 ATID32AE.DLL / ATI2DRAE.DRV), `apple-teardown-init-lifecycle.md` (stock Panther R128 kext + DVD bundle; no Apple Rage Pro overlay code exists), `dvd-framework-sp.md`.

Both references agree:
- Hide = KEY_CNTL 0x110 only.  The scaler is switched off by ONE write (SCALE_EN/OVERLAY_EN cleared): Win98 only in DestroySurface (inside an LCD_INDEX 0x1d bit-3 bracket, Sleep(10) after), Apple stock `disable_overlay` is one read-modify-write.
- Neither writes zeros to geometry / buffer / pitch / coefficient / colour / planar-offset registers, neither clears VIDEO_FORMAT.SCALER_IN, neither touches anything after the scaler is off.
- Stock drains the engine (timestamps, bounded) before the client's memory is released.
- Init: enable bit last (PRG, Apple); Win98 enables first.  Ours is enable-last (kept).

Our teardown before this change: KEY=0x110, SCALE_CNTL=0, then 22 more register stores (0x048 read-modify-write + 21 zero stores) within microseconds, no idle wait, no delay; and in the uncommitted experiment a 40 ms spin under fLock.  The 22 stores were added by us while chasing a cb4 failure that turned out to need a reboot; neither reference does them.
Most plausible mechanism (hypothesis, NOT proven): scaler registers written right after the scaler is stopped (Win98 brackets the stop with a scaler-clock power-management bit and a 10 ms delay, so a gated/stopping scaler block may not answer, hanging the bus).

Change (this commit): `ovlDisableLocked` = KEY 0x110; engine idle; SCALE_CNTL = 0; IOSleep(10); nothing else.  `releaseOwner` waits for engine idle before freeing the client's VRAM.  Not adopted: the Win98 LCD_INDEX bracket (meaning of index 0x1d on LT Pro is inferred only; touching LCD registers is itself a risk).
Open (not established): who/what actually hangs; the LT Pro meaning of LCD index 0x1d; RRG chapter 7.  Validation plan: stress cycles of overlay on/off (with and without engine MC activity) on the new kext, counting freezes; the previous kext froze in ~3 of ~15 lifecycles.

## Validation (Nov 28 10:20-10:35, MDD, kext 3bd3835 teardown: KEY 0x110, idle, SCALE_CNTL=0, IOSleep(10), no zeroing)
Fresh boot, kext loaded manually.  Freezes: 0 in 46 overlay lifecycles - 30 bare ovl_yuv on/off cycles; 6 framework stops mid-play (12 s); 4 end-of-title closes (40 s); 6 kill -9 of the player with the overlay up (2 + 4 runs, each confirmed to have a live process).  Before the change: ~3 freezes in ~15 lifecycles of the DVD kinds.
Not proof of cause (the old failure was intermittent, ~1 in 5); 0/46 is strong but not conclusive evidence.  Keep counting during later DVD runs; if a freeze recurs, add kernel-side evidence capture before changing anything else.

## Re-validation after the M4 round 2 kext (Nov 28, mcfix16: write mode, blit runs, buffer pool)
14 cycles, 0 freezes: 6 framework stops mid-play (12 s), 4 end-of-title closes (40 s), 4 kill -9 of the player with the overlay up (the first attempt of the kill cycles hit wrapper shells, not the player, so it was discarded and redone with the player PID matched exactly; 4/4 killed the live player, process gone afterwards, machine alive).  Cumulative with the earlier 46: 0 freezes in 60 lifecycles of the new teardown.
