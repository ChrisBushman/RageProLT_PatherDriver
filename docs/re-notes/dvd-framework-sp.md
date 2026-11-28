# How the Panther (10.3.9 PPC) DVD stack drives a hardware-assist DVD driver bundle: sub-pictures (SP) and buttons

Static analysis only. Tags: **[E]** established from disassembly (address given), **[I]** inferred (reasoning given), **[N]** not established.
Companion to `r128-dvd-driver/C_setup_ring_overlay.md` (bundle side).

## 0. Scope correction: two binaries, not one

* **`DVD.framework/DVD`** (56 KB, VM base 0x8f000000, backup of the real file from MDD) is only a **loader + thunk layer**.
  It `CFBundle`-loads the driver bundle, looks up `DVDDriver*Impl` / `DVDInitializeLibrary` by name and exports `DVDVideo*`.
  Each `DVDVideoXxx` is a ~5-instruction thunk: `r12 = handle->vtbl[off]; r3 = handle->ctx; bctr` [E 0x8f0021b8-0x8f003490].
  **It contains no SP/button logic, no bitmap, no scheduler.**
  Handle layout: `[0]` = bundle ctx (the `DVDDriverRef`), `[0xc]` = table of bundle fn pointers (offsets 0x10 GetKeyColor, 0x14 SetMPRects, 0x18 EnableMP, 0x1c ClearMP, 0x20 ShowMPBuffer, 0x28 EnableSP, 0x2c ClearSP, 0x30 ShowSPBuffer, 0x34 SetSPPalette, 0x38 SetSPColorControl, 0x3c SetSPDefaultColorControl, 0x40 PrepareButton, 0x44 EnableButton, 0x48 SetSPBuffer, 0x4c GetSPBuffer, 0x50 ApplySPDCSQ, 0x84 GetFrame) [E].
* **`DVDPlayback.framework/DVDPlayback`** (1.7 MB, VM base 0x8a640000; copy in `scratchpad/dvdpb/DVDPlayback`, byte-identical to the one in `scratchpad/av/dvdpb.bin`) is the real player (a Windows DDP/ST20-derived C++ engine: `DVDSPUManager`, `DVDSPUDisplayBuffer`, `SPUDecoder`, `DVDHighlightControl`...). It resolves the 26 `DVDVideo*` names from `com.apple.DVDFramework` with `CFBundleGetFunctionPointerForName` into a table T at 0x8a7a8278 (loader 0x8a73a17c-0x8a73a420; slot = 8+4*k: Open +8, Close +0xc, SetMVLevel +0x10, GetKeyColor +0x14, SetMPRects +0x18, EnableMP +0x1c, ClearMP +0x20, ShowMPBuffer +0x24, Decode +0x28, EnableSP +0x30, ClearSP +0x34, ShowSPBuffer +0x38, SetSPColorControl +0x3c, PrepareButton +0x40, EnableButton +0x44, SetSPDefaultColorControl +0x48, GetSPBuffer +0x4c, ApplySPDCSQ +0x50, SetSPPalette +0x54, SetSPBuffer +0x58...) [E].
  **Everything the bundle sees for SP/buttons is generated here.**

Call chain for SP commands [E]: `DVDSPUManager` (0x8a757fa4..) -> `VideoDevice` methods (0x8a737d08-0x8a737f74) -> locked wrappers 0x8a73c9d4-0x8a73d07c (global mutex 0x8a7da214, spin-with-1 ms-sleep) -> thunks 0x8a758ca0-0x8a758fa0 (`lwz r12,slot(T)`) -> DVD.framework thunk -> bundle.
The manager always passes a NULL completion callback for SP calls (`li r5/r6/r7,0` at 0x8a737d64, 0x8a737da0, ...), so the framework's callback-struct feature (see Q1) is not used for SP.

---------------------------------------------------------------------------------------------------
## 1. cb3 / cb4 and the "scheduler"

**What cb3 is [E]:** `DVD.framework` passes two function pointers to `DVDInitializeLibrary(services, mask, cb3, cb4)` at 0x8f002f80 (`r5 = [0x8f00b66c] = 0x8f002ffc`, `r6 = [0x8f00b668] = 0x8f003004`):
```
cb3 @0x8f002ffc:  li r6,0 ; b stub 0x8f009b00      => CGSFlushSurface(a4, a5, a6, 0)
cb4 @0x8f003004:  r8=r7 ; r7=r6 ; r6=2 ; b 0x8f009ae0  => CGSBindSurface(a4, a5, a6, 2, flags, display)
```
(stub->import identified through the indirect symbol table: stub index 14 = `_CGSFlushSurface`, 13 = `_CGSBindSurface`). So `cb3` is a **plain WindowServer call "flush this surface"**; `(a4,a5,a6)` are the opaque triple the host passed to OpenDevice and the bundle echoes back, i.e. (CGSConnectionID, window id, surface id) [I - naming from the CGS prototypes; the values are whatever DVDPlayback's OpenDevice call site passes in r6/r7/r8, 0x8a73b918]. `cb4` binds the overlay surface (kind 2) with the 0x803f-masked flags and the display id at open time.
There is **no state machine, semaphore or timer** in DVD.framework behind cb3/cb4 [E: the whole 33 KB text was read; only CGS/CF/pthread-tsd imports].

**Is `*(ctx[0x40]+0x14)&2` read/set by the framework? [E] No.** Neither binary maps or references the ring (type-1 `IOConnectMapMemory` memory); DVD.framework has no IOConnect imports at all. The bit is a kext->bundle private signal ("overlay changed, tell WindowServer"); the bundle acts on it by calling cb3 = CGSFlushSurface. The framework neither requires nor checks that cb3 is ever called.

**What the SP scheduler waits for [E, mechanism] / [N, why cb3 matters]:**
* DCSQ commands of an SP packet are parsed by `SPUDecoder` (0x8a75f648) into a per-buffer FIFO of nodes `{next, buf, off, size, time}` (ctor 0x8a758c50, enqueue 0x8a758bb4); `time = baseTime + STM*1024/90000 s-ish` (0x8a75f814-0x8a75f874).
* They are *executed* (-> `ApplySPDCSQ`) only by `Update(now)` (per-buffer loop 0x8a758a54; manager 0x8a758530/0x8a758690), which runs from exactly two places:
  1. at the end of parsing each SP packet (0x8a75fd90), and
  2. in the **picture-present path**: `DVDDisplayBuffer` vtbl slots 0x8a757d94 and 0x8a757e60 (vtbl 0x8a7b53f8) call `Update(GetCurrentTime)` then the VideoDevice display routine that issues `ShowMPBuffer` (0x8a736f38 -> wrapper 0x8a73c804).
* A node runs when `now+1 >= node.time` (0x8a758aa0 `blt` skip); `now` = the player clock `0x8a73fdd8(display)`: pausable wall clock object at `display+0x268` {+4 base, +8 frozen value, +0xc scale, +0x10 stopped flag}; returns `frozen` if stopped, else `(wallclock*scale)-base` (start 0x8a73fe30, stop 0x8a73fe8c, reset 0x8a73fee8 sets "stopped"=1).
* **So the SP commands are driven by picture presentation (and packet arrival) with a free-running clock; the framework never waits on the bundle for SP.** The wrappers only serialise calls under the global lock 0x8a7da214 (spin with 1 ms sleeps).
* What a driver must guarantee from the framework's point of view: calls return (they are made synchronously under the lock); `GetSPBuffer` pointers valid; `ShowMPBuffer` returns promptly so the present path keeps running. Nothing in these binaries says cb3 must be called.
* **Not established statically:** why the live system delays SP commands until end-of-title when cb3 is not called. Everything here says commands are due-time driven by the present path, so the likely culprit is that picture presentation / clock start (0x8a73fe30 is the only place the clock is started) is gated by something the WindowServer flush releases (the video window/surface), not by an SP-specific wait. Minimal live observation: log (timestamp, entry point) for `ShowMPBuffer`, `EnableSP`, `ApplySPDCSQ` with and without cb3. If ShowMPBuffer cadence is normal but ApplySPDCSQ batches at the end -> clock/start issue; if ShowMPBuffer itself bunches up -> the present path is blocked by the surface.

**Other framework-side callback (not cb3):** the locked wrappers for ShowMPBuffer/Deinterlace take an optional `{fn,arg}` struct; after the driver call they run `fn(arg)` synchronously (0x8a73c8b0-0x8a73c8c4; same shape in DVD.framework 0x8f002208-0x8f002288: NULL = plain tail call, -1 = call then return 0). Not used for SP.

---------------------------------------------------------------------------------------------------
## 2. Bitmap A as the framework writes it

Producer: `DVDSPUDisplayBuffer` "blit" 0x8a7443d4 (virtual +0x30 of vtbl 0x8a7b4af8), called from Setup 0x8a743ffc, called once per SP packet from the SPU decoder (0x8a75fcb8) once START/DAREA/DSPXA/COLOR/CONTR have all been seen (flags checked at 0x8a75fc50-0x8a75fc88). Output buffer = the `outA[idx]` pointer from `GetSPBuffer` (manager ctor 0x8a7580c8 stores arrays at `mgr+0x74` (A) / `mgr+0x78` (D); per-buffer A = `obj+0x14`, D = `obj+0x10`, ctor 0x8a7588a8) [E].

* **2 bits per pixel**, **16 pixels per 32-bit word**, **192 bytes per line (0xc0)** [E: `li r5,0xc0` 0x8a744434 -> `this+0x114`; stride r11 used by the writers 0x8a75d1d4/0x8a75d534]. Pixel value = the raw RLE colour code (0 background, 1 pattern, 2 emphasis-1, 3 emphasis-2); **no palette/colour mapping is applied to A** [E: tables at 0x8a7aa72c `00000000 55555555 aaaaaaaa ffffffff` replicate the 2-bit code].
* **Pixel order [E for the code, I for the consumer]:** the writer is chosen by `0x8a737f88` = bit 6 (0x40) of the VideoDevice flags word `[dev+0x80]` (= the `*flagsOut` the bundle returns from OpenDevice; R128 returns 0xf0 so bit 6 is set) [E that bit 6 selects; I that [dev+0x80] is the OpenDevice flags word]:
  * bit6 = 1 (**hardware**, R128): `0x8a75d51c`. New pixels enter at the top of the accumulator and it shifts right, masks `0x8a7aa73c` = `c0000000, f0000000, ...`. Result: in each host uint32 word **pixel 0 is bits 1:0, pixel k is bits 2k+1:2k** (LSB-first). The word is stored with `stw` (host big-endian), so in memory byte 0 holds pixels 12-15, byte 3 pixels 0-3 (within a byte lowest pixel = lowest bits). A consumer that reads the buffer through a 32-bit byte-swapped path sees exactly the host word.
  * bit6 = 0 (software): `0x8a75d1bc`, accumulator shifts left, low masks `0x8a7aa6e8`: MSB-first (pixel 0 = bits 31:30 = top 2 bits of byte 0).
  Pixel (col `j`, row `l`) for the hardware format: `(be32(A + l*192 + (j>>4)*4) >> (2*(j&15))) & 3`.
* **Lines: interlaced frame bitmap, both fields written [E].** Decoder called twice (0x8a744484 and 0x8a7444a8): first call RLE data of the **top field** (`SET_DSPXA` first u16) with start line 0, second call **bottom field** (second u16) with start line 1; each call steps the line index by 2 (0x8a75d4f8 `addi r26,r26,2`) and skips one stride after each line (0x8a75d4b4 `add r29,r29,r19`). So A row 0,2,4.. = top field, 1,3,5.. = bottom field; no field doubling. Rows `0 .. h-1` where `h = ey-sy+1` (loop bound `this+0x10`).
* **Vertical origin:** A row 0 = the **top line of the SET_DAREA rectangle** (decoding starts at row 0; no y offset is added; the rect top is passed separately via `SetSPBuffer`/`ShowSPBuffer`; R128 uses `top` as the line bias for CHG_COLCON). [E for "starts at row 0, no y offset", I for "= rect.top in frame lines" (consistent with R128 0x6188/0x61f8 using `ctx[0x160]=top`)].
* **Horizontal origin:** A column 0 = screen x **`rect.left & ~15`**. The first run starts at bit-position `x & 15` of word 0 (`r5 = left & 15`, `subfic r20,r5,16` 0x8a75d5ac), `this+4 = left & ~15` (0x8a744440) and the display rect passed to the kext is `left & ~15` (R128 `sel 0xf`). [E code; I for the x equivalence]. Row width written = `ceil(((left&15)+w)/16)` words; bits left of the first pixel and right of the last are 0.
* **RLE decode [E 0x8a75d51c, matches the DVD-Video SPU spec]:** nibble stream, one 16-bit shift window; by leading-zero count: `LLCC` (1 nibble, run 1-3), `00LL LLCC` (2 nibbles, run 4-15), `0000 LLLL LLCC` (3 nibbles, run 16-63), `0000 00LL LLLL LLCC` (4 nibbles, run 64-255), `0000 0000 0000 00CC` (4 nibbles, run = rest of the line `w - x`). Each line starts byte aligned (`slw r30,r30,r27` at 0x8a75d5c4). Runs are not clipped to `w`.
* Buffer is NOT cleared by the framework before the decode (rows outside the rect, and trailing words, keep whatever `ClearSP` left): **the driver's `ClearSP(idx)` must blank A to value 0** (framework calls `ClearSP` on every slot allocation, 0x8a758940/0x8a737d40, and for slot `count-1` at reset, see Q7) [E].
* D (outD[idx]) = the **raw SP packet as in the stream**: bytes 0-1 = SPDSZ, 2-3 = DCSQT, ..., copied byte-for-byte by the decoder (0x8a75f754-0x8a75f7d8, `0x8a74c2dc`); packets > 0xd2ef (53999) bytes are rejected (0x8a75f764) [E]. All DCSQ commands are read by the bundle from D at `off` (BE bytes).
* B (colour-change map) is **never touched by the framework**: `GetSPBuffer` hands out only A and D (`0x8a758f5c` -> slot 0x4c; outputs stored at `mgr+0x74/+0x78`) [E]. B is entirely bundle/kext-owned.

---------------------------------------------------------------------------------------------------
## 3. Rect conventions

All SP/button rects are 4 x u16 **`{top, left, bottom, right}` (Mac `Rect`), bottom/right EXCLUSIVE**, in **frame/screen pixels of the video** (x 0..720, y 0..480/576 - NOT relative to A). [E]
* `SetSPBuffer`/`ShowSPBuffer` rect is built in `0x8a743ffc` from `SET_DAREA`: `sx = (b0<<4)|(b1>>4)`, `ex = ((b1&0xf)<<8)|b2`, `sy = (b3<<4)|(b4>>4)`, `ey = ((b4&0xf)<<8)|b5` (12-bit, no mask; 0x8a75fabc-0x8a75fb0c), then `w = ex-sx+1`, `h = ey-sy+1` and the rect `{s0 = sy, s1 = sx, s2 = sy+h, s3 = sx+w}` (0x8a74404c-0x8a74405c) stored at `spbuf+0x18` (0x8a7589d0/0x8a758a10).
* Observed `SetSPBuffer {346,128,396,576}` = top 346, left 128, bottom 396, right 576 -> subtitle area x 128..575, y 346..395 (448x50) inside 720x480: consistent; the other reading (x=346..396 or y=128..576) is impossible in a 480-line picture.
* `ShowSPBuffer(7,{2,0,480,720})` at init [E 0x8a7581d8]: manager "Reset" does `ClearSP(count-1)`; then copies the video rect given to the manager ctor (`mgr+0x64/+0x68` = {top?,left=0,bottom=480,right=720}), **overwrites s0 with 2** (`sth 2,0x40(r1)` 0x8a758254) and calls `ShowSPBuffer(count-1, rect)`. So top=2 is hard-coded; left/bottom/right = the video rect [E]; why 2 [N] (probably "mode/first line" tag or a 2-line skip).
* `PrepareButton`: the wrapper 0x8a758df4 first forces non-empty (`if right<=left: right=left+1; if bottom<=top: bottom=top+1`, 0x8a758e0c-0x8a758e48) then calls the driver's PrepareButton and then **`EnableButton(handle,1)`** in the same wrapper (0x8a758e60) [E]. R128 turns this into `(top<<16)|left`, `(bottom<<16)|(right-1)` (inclusive end), consistent with exclusive end here.
* Button rect origin of the values: set from `DVDSPUDisplayBuffer::SetHighlight(x,y,w,h,colcon)` (0x8a7442f8): `{top=y, left=x, bottom=y+h, right=x+w}` (0x8a744330-0x8a744350) [E].

---------------------------------------------------------------------------------------------------
## 4. SetSPPalette

* `uint32 pal[16]`, **`0x00YYCrCb`** (host value `(Y<<16)|(Cr<<8)|Cb`): `DVDSPUDisplayBuffer::SetPalette` 0x8a74427c reads the 16 PGC palette entries (IFO format `00 Y Cr Cb`, stride 4) as `(b0<<16)|(b1<<8)|b2` from bytes 1..3 of each entry (0x8a7442a8-0x8a7442d0) and calls `VideoDevice::SetSPPalette` (0x8a737db8 -> thunk 0x8a758d6c slot 0x54) [E]. That is exactly the bundle's expected input (R128 swaps Cr/Cb to 0x00YYCbCr).
* Call sites [E]: (a) per buffer 0x8a74427c (virtual +8 of vtbl 0x8a7b4af8; first copies 16 words to `this+0x144` via 0x8a75cd38); (b) `DVDSPUManager::SetPalette` 0x8a7584c8 (copies 0x40 bytes to `mgr+0xa0`, calls 0x8a737db8) reached from `VideoDevice::SetPalette` 0x8a737b70, which **only forwards if the 64 bytes differ from the cached copy** (`0x8a7667fc` compare, 0x8a737bb0-0x8a737bb4). Two different producers, hence "twice per subtitle" is plausible [I]; which two events precisely [N].

---------------------------------------------------------------------------------------------------
## 5. Colour / contrast, CHG_COLCON, which DCSQ commands reach the bundle

* **The framework does not translate SET_COLOR/SET_CONTR for the hardware path**: it forwards every command as raw bytes through `ApplySPDCSQ`. (It also stores `colors<<16 | contrasts` in spbuf+0x28 and the base class `this+0xfc`, used by the software renderers only.)
* **Forwarded commands [E, 0x8a75f8cc jump table]:** every DCSQ command except the 0xFF terminator becomes one node and one `ApplySPDCSQ(handle, idx, off, size)`: 00 FSTA_DSP (size 1), 01 STA_DSP (1), 02 STP_DSP (1), 03 SET_COLOR (3), 04 SET_CONTR (3), 05 SET_DAREA (7), 06 SET_DSPXA (5), 07 CHG_COLCON (`u16 size field + 1`, i.e. opcode+size bytes+LN_CTLI/PX_CTLI data), commands > 7 (`u16+1`). `off` = byte offset of the **opcode** inside D (`pos-1-D`), `size` = opcode byte + operand bytes (0x8a758c70: `ApplySPDCSQ(handle, buf.idx, node.off, node.size)`). The bundle reads D[off..off+size); it must execute one command per call (as R128 does).
* Order per SP packet [E 0x8a758a54]: `ClearSP(slot)` (at slot allocation) -> [decode A, copy D] -> at the first due node `SetSPBuffer(slot, rect)` (only if the extents have been set, flag `obj+0x40`; once, flag `obj+0x34`) -> `ApplySPDCSQ` for each due node in time order -> after the loop, **`ShowSPBuffer(slot, rect)` once** (`obj+0x38`==0 and display flag `obj+0x3c`!=0, i.e. after a FSTA/STA_DSP was applied; same rect as SetSPBuffer).
  Flag bookkeeping after each applied command (0x8a758adc-0x8a758b20, opcode = `D[off]`): cmd 0: `0x44=1, 0x3c=0x34`; cmd 1: `0x44=0, 0x3c=0x34`; cmd 2: `0x44=0, 0x3c=0`.
* **Pixel -> colour/contrast mapping** (framework passes raw; mapping defined by bundle, R128 doc §6.3): `SET_COLOR 03 b1 b2`, `b2` low nibble = colour index for **pixel 0 (background)**, `b2` high nibble = pixel 1 (pattern), `b1` low = pixel 2 (emphasis-1), `b1` high = pixel 3 (emphasis-2); `SET_CONTR 04 b1 b2` identical nibble order, **0 = transparent, 15 = opaque** [E for the nibble order via the R128 interpreter 0x6328; I for the 0..15 scale (DVD-Video spec); the framework neither scales nor interprets it]. Reg 0x544 layout: colours in bits 31:16 (pixel p at bits 16+4p), contrasts in bits 15:0 (pixel p at bits 4p).
* **B / CHG_COLCON:** the framework does NOT fill B; it only forwards command 07 (+data) to `ApplySPDCSQ` and R128's 0x6188 builds B from it [E]. Software renderer: apply the LN_CTLI/PX_CTLI lists from D yourself.

---------------------------------------------------------------------------------------------------
## 6. Buttons

* The only framework-side producer is `DVDSPUDisplayBuffer::SetHighlight(this, x, y, w, h, colcon)` (0x8a7442f8, virtual +0x10 of vtbl 0x8a7b4af8) -> `VideoDevice::SetHighlight` 0x8a737ae8 (stores rect at `+0xac`, colcon at `+0xb4`) -> `DVDSPUManager::SetButton` 0x8a7583d0 (rect `mgr+0x90..0x97`, colcon `mgr+0x98`, active flag `mgr+0x8c`=1) -> 0x8a758440: **`PrepareButton(handle, &rect, colcon)` (+`EnableButton(1)`)** when active; when cleared (flag 0 and previous flag `mgr+0x9c`!=0) -> **`EnableButton(handle, 0)`** [E].
* The SPU display (0x8a71d554-0x8a71d5f0) calls SetHighlight with the buffer's own colours for state 0, the **selected** word (`0x118`) for state 1, the **action** word (`0x11c`) for state 2 [E code; I mapping to "select/activate" states]; the rect and two colour words come from the highlight control (rect via 0x8a71df38, colours via 0x8a71df74).
* `colcon` (the u32 third argument, = R128 reg 0x570): **a 32-bit word laid out exactly like reg 0x544 / `(SET_COLOR<<16)|SET_CONTR`**: bits 31:16 four colour nibbles, bits 15:0 four contrast nibbles, pixel p's nibble at position p (p0 = lowest nibble of each half) [I: identical to the `r10` word the same class builds from SET_COLOR/SET_CONTR (0x8a75fcc8 `(colours<<16)|contrasts`) and to what R128 stores raw; the HLI BTN_COLI word has the same layout in the DVD spec].
* Software semantics to implement [I]: while EnableButton(1): for every pixel inside `[left,right) x [top,bottom)` whose A value is p, replace that pixel's colour index and contrast by nibble p of `colcon` (colour index = into the SetSPPalette table), independently of the SP's own SET_COLOR/SET_CONTR (and of CHG_COLCON); outside the rect nothing changes. EnableButton(0) restores normal rendering. A SetSPBuffer/ShowSPBuffer of another buffer does not touch the button state.

---------------------------------------------------------------------------------------------------
## 7. Other driver duties / behaviours

* **`GetSPBuffer(ctx, outA[8], outD[8])`**: called once at manager construction (0x8a7580c8); needs 8 non-NULL A pointers (>= 0x1b000 B each, 4-byte aligned - `stw` writes) and 8 non-NULL D pointers (>= 0xd2f0 B; R128 gives 0xe000). The count comes from `OpenDevice`'s `*nSPBuffers` (=8) -> `mgr+0x6c`; the framework allocates the first free slot (in-use array `mgr+0x70`, 0x8a758820/0x8a7588a8; if none is free `A=D=NULL` and the SP packet is dropped).
* **ClearSP**: framework calls it on every slot allocation (0x8a758940, `idx = obj+0xf`) and at reset for slot `count-1` (7). Must zero A (and set B to "no change"). **Not** called on slot release (0x8a758978 only frees the queue and marks the slot free).
* **Reset / init (0x8a7581d8)**: flush queues, `EnableSP(0)`, `ClearSP(7)`, `ShowSPBuffer(7, {2, left, bottom, right})` (see Q3), then restore the enable state: slot 7 therefore becomes the "blank current buffer".
* **EnableSP(en)** is computed by 0x8a758348: `v = (userEnable | activeBuffer.forcedDisplay) != 0` (forced = FSTA_DSP seen and not yet cancelled by 01/02, `obj+0x44`), sent only when it differs from the last sent value (`mgr+0xe4`). `userEnable` = `mgr+0xe0` (DVDDisplaySubPicture / subtitle on-off). So: EnableSP(1) while subtitles are on or a forced subtitle is active, else EnableSP(0); re-evaluated at the end of every Update and on buffer switches [E code; I naming].
* **SetSPColorControl / SetSPDefaultColorControl**: thunks exist (slots 0x3c/0x48, wrappers 0x8a758db0/0x8a758ed4) but the R128 bundle no-ops them; no HW path needs them.
* **ShowMPBuffer(ctx, idx, uint16 *mode)** (0x8a73c804 wrapper, called from 0x8a737028/0x8a73723c with `mode = this+0x24`, `mode[0]=2` normally, 0 for field-type 1/3, per byte `this+6`; 6 words total [E 0x8a736f9c-0x8a736fc8]): this is the per-picture "present"; SP commands due at that moment are applied just before it (Q1).
* The framework never reads back anything from the bundle for SP (all returns ignored; wrappers return 0 when a callback struct is used).
* Flags word from OpenDevice (`*flagsOut`): DVD.framework additionally clears bits 3, 8, 9, 10, 12 when the bundle lacks the corresponding optional export (0x8f001c5c-0x8f001cdc); bits 4-7 are the bundle's own (R128: 0xf0). Known meaning: **bit 6 = A uses LSB-first-in-word packing (hardware)** [E]. Meaning of bits 4, 5, 7 (queried at 0x8a737cdc bit 8, 0x8a737cfc bit 7, 0x8a737fdc bit 4) [N].

## Open items / what would settle them (live, read-only)
1. Why SP commands are batched at end-of-title without cb3 [N]: timestamp-log bundle entry points (`ShowMPBuffer`, `ApplySPDCSQ`, `EnableSP`) with/without cb3; compare ShowMPBuffer cadence. Statically the framework has no dependency on cb3.
2. Pixel byte order of A as consumed by the GPU/kext [I]: dump A for a known simple subtitle (e.g. one 1-pixel-wide line at x=left) and check which bit pair of which byte lights up; expect bits 1:0 of byte 3 of word 0 for the first pixel.
3. Exact producers of the two palette calls per subtitle and the 4 nibble/contrast scale [N/I]: log `SetSPPalette` arguments with caller context.

---------------------------------------------------------------------------------------------------
## 8. Follow-up: what gates the DCSQ scheduler (observations A/B/C), static only

Correction to Q1: 0x8a73fe30 is RESUME (not "start"), 0x8a73fe8c PAUSE, 0x8a73fee8 RESET, 0x8a740004 SetTime, 0x8a73fdd8 GetTime.

### 8.1 The clock [E]
Object at `display+0x268`: `+0` last SetTime value, `+4` base, `+8` frozen value, `+0xc` scale (0x10000 = 1.0), `+0x10` stopped flag, `+0x14` "fresh" flag.
* `GetTime` 0x8a73fdd8: stopped ? frozen : `(wallclock(0x8a6cf7f8) * scale >> 16) - base`. Unit: **milliseconds in the PES-PTS domain** (PES PTS is divided by 90 at the demux, 0x8a724dbc-0x8a724e50).
* `RESET` 0x8a73fee8 (caller 0x8a73ea54): base=0, frozen=0, scale=1.0, stopped=1, fresh=1.
* `PAUSE` 0x8a73fe8c (callers 0x8a722008 = Stop path, 0x8a73ed20): frozen = now; stopped = 1.
* `RESUME` 0x8a73fe30 (callers 0x8a721c14 / 0x8a721e7c / 0x8a723070 / 0x8a72359c ... = the Start paths): base = wallclock - frozen; stopped = 0. So after RESUME the clock free-runs on **wall time**.
* `SetTime(t)` 0x8a740004: stopped -> frozen = t; running -> if fresh==0 and |(wall-t) - base| < 500 ms then base is low-pass filtered ((31*base + new)/32), else base is hard-set (and waiters woken); then `+0 = t`, fresh = 0. Callers: 0x8a72b970 and 0x8a73e36c, both in the video presentation pump, only while the one-shot flag `[pump+0xf0]` is set (= "first frame after start/seek": present it, SetTime(its PTS), clear the flag; 0x8a72b95c-0x8a72b97c). And 0x8a73fd74 (SetTimeIfGreater, no direct bl caller; vtable).
* Start sequence (0x8a721bbc-0x8a721c54, 0x8a723040-0x8a723074 ...): the clock is RESUMEd only after the demuxer has seen **> 500 ms of PTS span** since the first PTS (`0x20a8` first PTS; `cmpwi r20,0x1f4` at 0x8a722f94) and `0x8a729d44` succeeded; right before the RESUME the video decoder is primed with the start PTS (vtbl+0x78 on `[0x19ac]` with `[0x20a0]`), so the clock starts in the video-PTS domain.
* After the first frame the clock is NOT driven by ShowMPBuffer/Decode timing; it is wall time. The pump slaves frame release to it (`now+1 < nextFramePTS` -> wait, 0x8a72b744-0x8a72b76c) and drops a frame (skips present AND Update) if it is later than 29 ms in normal speed mode (0x8a72b8a4-0x8a72b8ac).

### 8.2 DCSQ node due time [E]
`node.time = SPPTS + 1 + ((delay16 << 10) / 90)` ms, `delay16` = first 2 bytes of the DCSQ header (0x8a75f814-0x8a75f874); `SPPTS` = PTS of the SP PES that contains the read position (ring lookup 0x8a7386e8; entries added by `AddTimestamp` 0x8a7385fc from the demux; "none" returns 0x80000000 -> node is immediately due). It is **not** elapsed-wall-since-an-event and not the video PTS: it is the SP packet's own PTS, compared with the clock above. Due when `now + 1 >= node.time` (signed, 0x8a758a8c-0x8a758aa4). So with a healthy clock a command is applied within one present interval (36 ms) of its authored time.
Drain order: the manager (`mgr+0x80` list) services buffers strictly in arrival order; a buffer's nodes are all applied before the next buffer is touched (0x8a758530-0x8a758614). A not-yet-due last node of packet N therefore blocks packet N+1.

### 8.3 Who calls Update(now) [E]
1. The SPU thread, right after parsing each packet: `GetTime` -> `Enqueue(mgr, now, buf)` 0x8a75fd70-0x8a75fd90 -> 0x8a758690 (appends then drains).
2. The video thread, once per presented frame, inside the display-object method 0x8a757d94 (vtbl slot 0x48 of vtbl 0x8a7b5448; called at 0x8a72b918 and 0x8a73e344) immediately before `ShowMPBuffer`; and 0x8a757e60 (Update only).
Both reach `ApplySPDCSQ` through the same wrappers. The SPU thread also performs `ClearSP` (buffer ctor 0x8a7588a8 -> tail call 0x8a737d40 -> wrapper 0x8a73ca78) **at parse time, before any DCSQ exists**. So "ClearSP also arrives at the end" means the SPU thread itself was delayed, not just the scheduler. That excludes a pure clock/due-time explanation for observations A and C.

### 8.4 What does NOT influence it [E unless noted]
* ShowMPBuffer's duration or return value: ignored (0x8a737028/0x8a73723c discard r3; 0x8a736f38 returns void).
* ShowMPBuffer idx/mode: mode word is built from the field type only (0x8a736f74-0x8a736fc8); idx = `this+0x4c`. No SP code reads them back.
* EnableSP / ClearSP(7) at init: reset 0x8a7581d8 is one-shot; EnableSP value only changes what is sent (0x8a758348).
* cb3 / cb4 and their results: DVDPlayback never references them; DVD.framework passes them to the bundle only. The CGS notify procs (types 0x70/0x71, 0x8a73a068/0x8a73a078) were not followed to the end [N], but nothing in the SP path reads state they could set.
* `[dev+0x90]` (software fallback flag, set once by 0x8a7365a8) makes the SP/MP wrappers silently skip the bundle (drops, never delays).

### 8.5 The one framework mechanism that couples bundle call duration to SP latency [E mechanism, I that it is the cause]
**Every bundle entry point from every thread is serialised by one global lock, `0x8a7da214`** (all 17 wrappers 0x8a73c324-0x8a73d134: SetMPRects, ShowMPBuffer 0x8a73c804, Decode 0x8a73c8ec, ClearSP, ApplySPDCSQ, ...). It is an atomic counter, not a mutex: `IncrementAtomic(lock) > 0` -> `DecrementAtomic`, `usleep(1000)` (0x8a6d004c), retry; no queue, no fairness. Callers:
* video thread: `Decode` (0x8a737164 -> 0x8a73c8ec), `Update`/`ApplySPDCSQ`, `ShowMPBuffer`, back to back every frame;
* SPU thread: `ClearSP` (+ `SetSPBuffer`, `ApplySPDCSQ`, `ShowSPBuffer` when it drains).
A thread that finds the counter taken sleeps >= 1 ms and then polls again; it only wins if the lock happens to be free at the instant of its poll. The video thread re-takes it immediately after each release. Whenever the video thread's lock duty cycle (Decode + ShowMPBuffer + Apply per ~36 ms frame) approaches 100%, the SPU thread can be starved for the whole clip and is released only when the video thread stops calling the bundle (end of title) -> ClearSP, then parse, then Update with a clock far past all due times -> **one burst of ClearSP/SetSPBuffer/ApplySPDCSQ/ShowSPBuffer for all 3 subtitles**. This reproduces the exact shape of A and C, and B (ShowMPBuffer ~0 time) would leave enough free windows. It is consistent with "ShowMPBuffer cadence steady ~28/s in all cases" (the video thread is never starved, only the other thread). It also explains why cb3 looked relevant (adding or removing flush time changes the duty cycle). It cannot be proven statically: the Decode hold time is bundle-dependent. [I]
Test that does not need the framework: in the bundle, timestamp entry and exit of every entry point with the thread id; if the idle gaps between exit of one call and entry of the next (any thread) are always well under ~1 ms during C, the lock is never free for the 1 ms poll and starvation is established. Remedy to try: return from Decode/ShowMPBuffer immediately and do the kernel work on a bundle-owned thread (or shorten it), so the global lock is free for a few ms per frame. Alternatively confirm directly: log in the bundle the first-call time of `ClearSP` vs the demux time of the first SP PES (the SPU thread blocks in the wrapper before the bundle sees the call).

### 8.6 Other things that could hold the SPU scheduler back [E mechanism, bundle-side trigger N]
* Slot allocation: the buffer ctor takes the first free index from `mgr+0x70` and requires `outD[i]` non-NULL (0x8a758944-0x8a758968); on failure the SPU thread sleeps 50 ms and retries forever (0x8a75f71c-0x8a75f730). Trigger: GetSPBuffer returning NULL D/A for an index, or indices never released (release only when the manager moves past a buffer).
* In-order head-of-line blocking (8.2): a packet whose last DCSQ has a very late time (or an unterminated display) stalls all later packets.
* SPU data wake-up: the decoder waits for data with timeout `[0x928]` ms (100 while playing, infinite when stopped; 0x8a755b5c, 0x8a7559d0/0x8a7559e0), woken by an event the demux signals on data arrival; the reader/demux side was not traced to the end [N].

### 8.7 Minimal live observations (do not run on the fragile Mac without a plan)
1. Per bundle entry point: thread id, time of entry, time of exit (relative to the first ShowMPBuffer). Settles 8.5 (gaps) and shows whether ClearSP's first call comes from a different thread than ShowMPBuffer.
2. Same run as C but with the ShowMPBuffer kernel work moved to a bundle-owned thread (return at once). If the bursts disappear, 8.5 is confirmed.

## 9. Measured: SP timing is a throughput problem, not lock starvation (Nov 28)
Trace (DVDSTUB_TRACE=1, in-memory ring, dumped at CloseDevice; run_show.sh TRACE=1): one thread (video thread) makes ALL Decode/ShowMPBuffer/ClearSP/ApplySPDCSQ calls; no cross-thread overlap; the bundle is idle 17% of the time with 988 gaps >= 1 ms - so the §8 lock-starvation theory is REFUTED.
Disc16 SP packets are in the VOB at 2.4/7.4/12.4 s (PTS 2.53/7.53/12.53) - disc is correct.
- Overlay ON: Decode avg 26.1 ms (max 65), ShowMPBuffer avg 3.6 ms, framework ~3 ms => ~36 ms/frame vs 33.4 needed; 566 decodes/538 shows in 20.3 s (behind real time); ALL SP calls arrive at 20.09 s (end of title).
- NOSHOW: Show 0.96 ms, 596 decodes (real time); ApplySPDCSQ at 2.1, 5.1, 7.1, 10.2, 12.2, 16.2 s = correct start/stop times.
Conclusion [E measured, I mechanism: late frames skip the SP update, §8 pt 3]: the bundle must keep up with real time; ShowMPBuffer's extra ~2.7 ms (snapshot copy + overlay flip + idle wait) tips it over.  Fix = reduce per-frame cost (M4), not threading.  A G3 will be slower still.
