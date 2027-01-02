# Batching, frame pacing and sprite lists (0.17)

Work done for an OpenGL 1.1 renderer of OpenRCT2 on a G4 with the card at 8 MB: thousands of small colour-index quads a frame from many
large textures.  Merged with the submit changes of 0.16 (`submit-speed.md`).

On for every program:

* **Chained batches** (`kext/RageLTChain.h`).  GL batches are added to one bus-master stream and started by whatever next needs the engine
  (upload, fill, present, free, full buffer), instead of each being started after an engine-idle wait.  The packet submit of 0.16 joins the same
  chain.
* **Command buffers** are 2 x 3840 KB of non-contiguous pages, one descriptor per page.  Dword n of a stream is at byte `CMD_AT(n)`: the
  last word of every page is unused (a descriptor holds at most 4092 bytes).  Code that writes a command buffer must use `CMD_AT`.
* **Delayed free** of video memory: a freed block is marked dead and released once the engine is idle, so deleting a texture does not wait.
  An allocation that fails waits for idle and releases dead blocks before it takes anything from another program.
* **Stream wait bound**: counted from the last progress of the engine's table pointer, not from the start of the wait.
* GL bundle: the last palette check is reused while the table is unchanged; 8-bit texels are uploaded without a staging copy.

Opt-in, for applications written to use them (`gldriver/rage_sprites.h`, looked up in the loaded bundle; other programs are unaffected):

* **Frame pacing** (`rageFramePace`): the swap returns without waiting for the chip and the picture appears when the next frame starts drawing.
* **Sprite lists** (`rageSpritesArm` / `rageSpritesResult`): a list of 1:1 textured rectangles is handed to the kext in one call.
  Benchmark: `tools/ragegl/sprite_bench.c`.
