# 0.16: the submit path, and a private triangle path

Measured with Sonic R's attract demo (frames 150-599) in a 640x480 window on the PowerBook1,1 "Lombard" (G3 333 MHz, Panther 10.3.9).

| Step | ms per frame |
|---|---|
| 0.15 behaviour | 192.8 |
| textures of any format change inside a batch, short state block | 182.1 |
| the packet stream goes to the kernel as built | 145.8 |
| it is built in a kernel-mapped buffer (no copy in) | 136.5 |

The private path was measured later with a different build of the game, so compare it only with its own baseline: 141.1 ms off, 119.0 ms on (one run each).

## Switches (all on; NAME=0 in the application's environment turns one off)
- `RAGE_JOIN`: a batch continues across a texture change when only the address and size differ.
- `RAGE_SLIM`: after such a change only the address is rewritten.
- `RAGE_PACKETS`: the kernel checks and copies the chip's packet stream in one pass (`RAGE_SUBMIT_PACKETS`).
- `RAGE_SHARED`: the stream is built in a buffer the kernel maps into the client (`RAGE_SUBMIT_SHARED`). The client can still write it, so the kernel reads each word once.
- `RAGE_PRIVATE`: the private triangle path is offered.
- `RAGE_COUNTS=1` prints how often each was used; `RAGE_AB=1` re-reads the switches at every use (test programs).

The bundle uses the packet and shared submits only when the loaded kext reports `RAGE_FBIT_PACKETS` / `RAGE_FBIT_SHARED`.

## A texture address change inside a batch needs a register write ahead of it
The chip applies a new texture address to triangles it is still drawing: their last pixels sample the next texture. One register write (`SCALE_3D_CNTL`) ahead of the address
stops it (`SETUP_CNTL` does not; the rule is not documented). 0.15 has this fault for colour-index textures. Test: `tools/ragegl/tex_edge_test.c`.

## A batch that names many textures
Letting textures of any format share a batch exposed two faults in the texture bookkeeping (Quartz Extreme drew white blocks on the desktop). Test: `tools/ragegl/tex_ctx_test.c`.
- "Is this texture named by an unsent batch?" was one counter for the whole process, so another context's submit made a pending batch look sent: its textures were rewritten or
  freed under it. Each context now has its own batch number (`rgb_t.bgen`), and a release flushes the context that owns the block.
- A reclaim replay recognised a texture lost twice by its VRAM offset; a re-upload can land in another lost texture's old block. It now goes by texture.
- A batch can name more textures than fit at once after another context takes video memory (a game starting its surface while the desktop's batch is queued). The replay then
  left some quads without their texture: white tiles on the desktop that stayed until something repainted them, and those textures stayed on the CPU path afterwards. Such a batch
  is now submitted one texture's stretch at a time, each behind the render state it started with (`flush_split`), so no submit needs more than one texture resident.
  Test: `tools/ragegl/tex_split_test.c` (4 of 96 quads wrong before, none after).
- With video memory full, a refusal can also hit when nothing of ours is left to evict: the desktop's textures are inside the kernel's grace window (8 submits, or 8 x 33 ms
  idle), and joining means we submit far less often than before. `flush_split` therefore waits 40 ms and asks again (up to 8 times), and it takes one-texture batches too.
  Outside a replay the texture goes to the CPU path as before, but is retried at the next bind, doubling up to 200: at CPU speed 200 binds never went by, and Sonic R stayed
  in software drawing (the screen captured mostly black, mid-frame).

## Private triangle path
Not OpenGL, and only for an application that asks for it. The bundle puts the address of `rage_priv_fan` (decimal) in the environment variable `RAGE_PRIV` when a context
installs its dispatch table; the signature and vertex layout are at the function in `gldriver/gld_prims.c`. It returns 0 when the state needs something it does not do
(fog, separate specular, environment add, cube maps, flat shading, a second texture, forced Z): draw those with OpenGL.

Limits:
- One context per process: the draw goes to the context that installed its dispatch table last.
- Vertices are not transformed by GLEngine, so edges and texels can fall a pixel differently from the same draw through OpenGL (GLEngine's own float transform is off by up to
  a few hundredths of a pixel).
- Clipped triangles differ from GLEngine's clipping by texel shifts and colour steps; the clipper has not been checked against an exact reference.
Clipping matches GLEngine's so that the chip samples the same texels: each triangle of the fan is clipped on its own, and a new vertex on the right or bottom edge sits a
quarter pixel inside. Clipping the fan as one polygon put checker edges up to 3 pixels off in quads crossing the bottom edge. Test: `tools/ragegl/priv_test.c`, 0 of 18
cases differ from GL.

**Direct words (later).**  A fan is written into the batch as chip words, each vertex converted once.  Slot 0 keeps the apex and each later triangle writes only its new
vertex; the chip takes the sign of the area from the slot order.  W is passed as given: drawing does not depend on a common scale of W (checked 2^-24..2^24, and large
quads down to rhw 1e-5).  At an edge of the clip rectangle that coincides with the window's edge the chip's scissor does the clipping (guard band -1024..2048 x
-1024..1792); an edge inside the window is clipped in software, because the chip knows nothing of it (GL_SCISSOR_TEST is not in the hardware either).  The chip's clipping
is not exact but is closer to the unclipped picture than GL's software clipping.  `RAGE_AB=1 RAGE_PRIVDIRECT=0` goes back to the triangle-at-a-time path.
