# GL feature audit (Nov 25)

Evidence: `tools/ragegl/gl_probe` (129 probes) on the G4 MDD against the standalone driver: **128 pass, 1 fail** (ARB fragment program); `gl_suite` 290/290.
Status words: **tested** = a probe draws and checks pixels; **accepted-only** = the call is accepted but the effect is not verified (weaker than tested);
**failing** = probe fails (driver gap); **unsupported** = GLEngine or the chip cannot do it; **untested** = no probe yet.

Resolved (Nov 25): three hardware-blend probes (func_separate, DST_COLOR, SRC_COLOR) used to fail after any run that had drawn with two texture units. Bisecting probe
groups (kext reload heals it) showed `TEX_CNTL` keeps the secondary-unit bits of the last multitexture draw, and untextured draws never rewrote it. They now write
`TEX_CNTL = 0` whenever their state is emitted (common/mach64_emit.c).

## OpenGL 1.1 core

| Area | Status | Evidence |
|---|---|---|
| Points: size, aliased wide, smooth | tested | wide point, point smooth |
| Lines: width, stipple, smooth | tested | wide line, line stipple (+factor), line smooth |
| Polygons: fill/line/point mode, cull, stipple, smooth, offset (fill/line/point) | tested | polygon mode LINE/POINT, cull, polygon stipple/smooth, three offset probes |
| Depth test, all 8 functions | tested | depth functions |
| Alpha test, all 8 functions | tested | alpha test functions; also on the CPU blend path |
| Blend: 9 source/dest factors, ADD | tested | blend probes, suite |
| Logic ops | tested (8 of 16) | logic ops, XOR |
| Scissor, user clip planes | tested | scissor, clip plane |
| Stencil (all ops, two-sided, wrap) | tested | stencil probes, suite |
| Fog LINEAR/EXP/EXP2 | tested | fog modes |
| Lighting, two-sided, colour material, spot | tested | lighting, two-sided, colour material |
| Texture 1D | tested (fixed today) | 1D texture, TexSubImage1D |
| Texture 2D: wrap, filters, env REPLACE/MODULATE/DECAL/BLEND/ADD | tested | wrap probes, env probes |
| Mipmaps, base-level clamp (`TEXTURE_MAX_LEVEL`) | tested | effective max byte at state+0x5f (GLEngine validate 0xd284c) |
| Texture border | tested (CLAMP and REPEAT) | border texels kept for CLAMP, cropped otherwise; no texel-centre inset |
| TexSubImage1D/2D, CopyTexImage2D, CopyTexSubImage2D | tested | probes |
| CopyTexImage1D | tested | |
| Texture objects, priorities, residency, delete while in flight | tested (residency result unchecked) | texture objects, tex_delete_before_read |
| texgen OBJECT_LINEAR, SPHERE_MAP, texture matrix | tested (sphere map: drawn only) | |
| texgen EYE_LINEAR | tested | |
| Display lists, vertex arrays, interleaved arrays | tested | |
| Selection, feedback | tested | |
| Pixel store, zoom, DrawPixels/ReadPixels, CopyPixels | tested (CopyPixels via suite) | |
| Pixel transfer scale/bias, colour matrix, post-matrix scale/bias | tested | DrawPixels, CopyPixels, ReadPixels; integer Q8/Q16 maths; state offsets from GLEngine glPixelTransferf 0x294b8, glMatrixMode 0x22088 |
| Pixel maps (R/G/B/A to R/G/B/A) | tested (R_TO_R) | tables at gli+0x6470.. (GLEngine 0x26bbc) |
| Draw/read buffer FRONT/BACK | tested | GLEngine needs descriptor byte +0x1d (copied to gli+0x4611): the double-buffer capability |
| Accumulation buffer | tested | |
| Evaluators, rasterpos, bitmaps | untested (GLEngine side) | |

## Extensions

Advertised today (driver mask): ARB_multitexture, texture_env_combine, texture_env_dot3, texture_env_add, texture_cube_map, texture_compression,
texture_mirrored_repeat, texture_border_clamp, texture_non_power_of_two, point_sprite, vertex_buffer_object; EXT_texture_rectangle, texture_env_add,
secondary_color, paletted_texture, texture_compression_s3tc, blend_color/minmax/subtract/func_separate/equation_separate, stencil_wrap, stencil_two_side,
separate_specular_color, texture_mirror_clamp, compiled_vertex_array, abgr, bgra; SGIS_texture_edge_clamp. Plus GLEngine's 24 fixed names.

| Extension | Status | Note |
|---|---|---|
| ARB_multitexture | tested | needs descriptor +0xae = 2; secondary textures 1x1..16x4 verified. Hardware multiplies with a 4-bit secondary factor (about +8% on mid values) |
| ARB_texture_env_combine | tested | ADD_SIGNED: the hardware approximation is the DEFAULT (exact needs the CPU compositor: one kernel round trip per triangle made Sonic R's title screen crawl). `RAGE_ADD_SIGNED=exact` in the environment selects exact CPU compositing (the probes set it); `-DGLD_EXACT_ADD_SIGNED` makes exact the build default |
| ARB_texture_env_dot3 | tested (CPU) | |
| ARB_texture_env_crossbar | tested (CPU two-unit compositor), not advertised (no extension bit identified) | primary colour and both texels nameable |
| ARB_point_parameters | tested, advertised | per-vertex size from eye distance (clip w / projection slot 3), min/max clamp, fade threshold |
| ARB_texture_cube_map, texture_rectangle, NPOT | tested (CPU shaded) | |
| ARB_texture_compression, S3TC | tested (DXT1; DXT3/5 via suite) | |
| EXT_paletted_texture | tested | |
| EXT_blend_color/minmax/subtract, func_separate, equation_separate | tested | CPU path for the ones the chip lacks |
| EXT_secondary_color, separate_specular_color | tested | |
| EXT_stencil_wrap/two_side | tested | |
| EXT_compiled_vertex_array, ARB_vertex_buffer_object | tested | |
| EXT_abgr, EXT_bgra | tested (upload) | |
| EXT_texture_filter_anisotropic | accepted-only, not advertised | filter ignored |
| ARB_point_sprite | tested | |
| ARB_occlusion_query, ARB_vertex_program, APPLE_* (fence, flush_render, VAO), multi_draw_arrays, draw_range_elements, SGIS_generate_mipmap, ARB_window_pos | tested | GLEngine-side or driver-assisted |
| ARB_fragment_program | **failing** (accepted, not executed: draws with the primary colour) | static analysis (GLEngine 0x9d104..0x9e488): programs are parsed by the external PP library (PPParserParse) and compiled to a PPEmulatorProgram kept in the context; the driver never receives the text. GLEngine keeps the fragment PPStream at program-object+0 (object = ctx+0x10000+0x8724+4*target index) and does not build an emulator program for it (vertex programs do, and run through PPEmulatorRun, 0xd9908). Two routes: (a) the driver dlopens libGLProgrammability (present on Panther: PPEmulatorProgramCreate/ConvertFromPPStream/InitialiseHandleBanks/Run, emulator struct fields +0x2d0 program, +0x2d8/+0x2dc data blocks, 0x100-byte stride; it also spawns a secondary thread, which conflicts with the single-core rule) or (b) decode the PP stream and write an own fixed-point interpreter. Neither is small; no target app uses ARB_fragment_program (2003-era Panther titles). GLEngine advertises ARB shader names in its fixed list, so they cannot be removed |
| 3D textures | tested (CPU shaded) | descriptor +0xb4 = MAX_3D_TEXTURE_SIZE; nearest/trilinear, wrap S/T/R; level 0 only |
| ARB_depth_texture | tested (DEPTH_COMPONENT FLOAT/UINT/USHORT/UBYTE sampled as luminance, 8-bit) | GLEngine stores float depth as UNSIGNED_INT; DEPTH_TEXTURE_MODE INTENSITY/ALPHA and TEXTURE_COMPARE (shadow) not implemented |
| ARB_multisample | pixel format offered only | no multisampling |
| SGI_color_matrix | tested for pixel transfer; not advertised (no extension bit identified) | |
| Register combiners, texture shaders, NV/ATI vendor bits | unsupported | no hardware path |
| Destination alpha | unsupported | chip is RGB565/1555, ALPHA_BITS 0 |

## Known limits of the CPU rasteriser path
CPU 2D textures use one mip level per triangle (nearest level from the texel/pixel area ratio; probe cpu_mip_level); cube, 3D and rectangle maps are level 0 only. Two-unit texturing on the CPU path only for crossbar COMBINE. Alpha test (before stencil/depth, so discarded fragments touch neither) and fog (vertex fog factor interpolated, blended with the fog colour) are applied on the CPU path (probes cpu_alpha_test, cpu_fog). Colour-mask nuances remain.

## Resolved (Nov 25): texture deleted while its draw was unsubmitted
glDeleteTextures freed the texture's VRAM immediately, but the draw that sampled it could still sit in the unsubmitted batch; the kernel validates texture offsets against live allocations, so that draw sampled garbage (a stale red block in the probes). Apps that delete a texture before the frame ends (common) were exposed. `mach64_texture_deleted` now takes the context and submits the batch first when the slot was bound in the current batch. Regression probe: `tex_delete_before_read`. The bug looked like a heisenbug (any extra getenv/fprintf call moved the batch flush) and took a long bisect; lesson: when a probe result changes with unrelated code, suspect batching/lifetime races before hardware state.

## Resolved (0.9): more than 512 live textures
The chip has 512 texture slots per process. They are a cache: when all are in use, the least recently used slot is reclaimed (evicted ones first, never a texture bound by the current draw) and the texture re-uploads from GLEngine's copy when bound again. A slot-exhaustion failure is not negative-cached. Test: gl_suite tex_many512 (700 live textures).

## Phase 4 notes
- Chess (windowed, Rage display): board, textured pieces, lighting correct.
- Sonic R (windowed): title screen renders; profiling with `sample` showed the CPU compositor (mach64_cb_open -> win_get kernel readback per triangle) took ~90% of the time under exact ADD_SIGNED, then `face_build` (stencil tables rebuilt every draw) ~25%. Fixed: hardware approximation default, face tables cached. Title is now frame-capped (WaitForFrameCap sleeping).
- Display setup: apps open on the main display, so `mach64_arrange rage` (tools/mach64_arrange.c, session scope) makes the Rage display primary; gl_probe then needs AGL_MAIN=1. `~/drag` and `~/key` on the MDD move the mouse / press keys through CGPostMouseEvent / CGPostKeyboardEvent.
- Atlantis (windowed, Rage display, GLUT shim): renders, about 63 display callbacks/s at 320x240. A fixed-layout copy (`ATL_LAYOUT=1..4`, scene frozen, tails still wag; kept on the G4 at ~/atlantis-layout) was used for the user's depth-order check; the user confirmed the result visually (nothing further tested).
- Flurry (ScreenSaverEngine, Flurry.saver on the Rage display, Nov 25): colour streams, additive glow and fading trails correct in two scanout captures (`scanshot`); 60 s run: about 28-30 presents/s, 2 flushes per frame averaging ~16K register pairs (submit ~650 ms/s: additive-blend fill bound), no engine errors in the event log, kext stays loaded. "invalid drawable" from the saver is the refused context for the other display (design 11.21 item 3), expected.

## Phase 4 soak (Nov 25, debug kext, `tools/soak.sh`, 17:13-17:44 on the G4)
Flurry 300 s, Atlantis 300 s, Sonic R 360 s, then 20 process cycles (Atlantis 6 s run to exit + Sonic R 12 s then killed), one session, no reboot.
- **Engine errors: 0** (cumulative kernel counter over every timeout/reset path, ~595K DMA submits). No panic, no crash report in the window, kext stayed loaded, WindowServer healthy. All 20 Atlantis exits were 0.
- **IOKitDiagnostics:** our classes constant before and after: RageLTDevice 1, RageLTGLClient 0 (all clients released), IOBufferMemoryDescriptor 53, IOMemoryMap 1, IOUserClient 10, IOMachPort 166. VRAM in use at the last submit of each Sonic R phase: 3,495,936 bytes at start, after the first Sonic R run's cycles and after the 20th cycle (no growth). System-wide IOMalloc allocation: 3,908,517 -> 3,914,485 bytes (+6 KB, bounces between 3.91 and 4.00 MB with app activity). "Container allocation" (system-wide) rose 1,779,121 -> 1,800,718 in steps (+4 KB per phase, +4.2 KB per 5 cycles for three checks, +35 bytes over the last 5 cycles): not attributable to our classes (their counts are constant); watch it in the longer soak.
- Rates: Flurry 24.8 presents/s over 300 s (27.9 in the earlier 60 s run), Atlantis (320x240) 127.4/s, Sonic R 21.2/s averaged over the title + race. Sonic R: 63% of submits found the chip already idle.
- Not done: the 100k-frame PIO/DMA soak variants, context churn, mode-switch tests under soak, hostile-argument selector tests (design section 6 item 3), and a release-kext soak.

## Resolved (0.9.1): terraced soft shadows / glows (magnified soft alpha)
The chip filters texel colour but not texel alpha, so a magnified soft-alpha texture (Boss Rally's car shadow, 64x64 over ground triangles at 5-25x the texel area) showed one flat block per texel. A 1-level, small (<= 4096 texels), soft-alpha ARGB8888 texture drawn magnified (>= 3x pixel area per texel area) with GL_LINEAR and SRC_ALPHA blending now binds a lazily built 2x/4x software-bilinear copy (`tex_variant`, cache slot key + 0x40000000). Hard 0/255 masks and GL_NEAREST draws are untouched; `RAGE_NO_UPSAMPLE=1` disables it. Test: `tools/ragegl/alpha_mag_cgl`. Also in 0.9.1: small 8-bit RGBA textures keep 8 bits of alpha (ARGB8888, not ARGB4444), and the kext stores texel format 6 (the sticky per-context format used to leave a 32-bit texture sampled as the previous 16-bit one).
