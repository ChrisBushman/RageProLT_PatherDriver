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

## Private triangle path
Not OpenGL, and only for an application that asks for it. The bundle puts the address of `rage_priv_fan` (decimal) in the environment variable `RAGE_PRIV` when a context
installs its dispatch table; the signature and vertex layout are at the function in `gldriver/gld_prims.c`. It returns 0 when the state needs something it does not do
(fog, separate specular, environment add, cube maps, flat shading, a second texture, forced Z): draw those with OpenGL.

Limits:
- One context per process: the draw goes to the context that installed its dispatch table last.
- Vertices are not transformed by GLEngine, so edges and texels can fall a pixel differently from the same draw through OpenGL (GLEngine's own float transform is off by up to
  a few hundredths of a pixel).
- Clipped triangles differ from GLEngine's clipping by texel shifts and colour steps; the clipper has not been checked against an exact reference.
