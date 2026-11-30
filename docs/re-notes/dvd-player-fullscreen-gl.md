# Apple DVD Player full screen on the Rage (rig OFF = AppleAltiVecDVDDriver through our GL driver) - Nov 29

Symptom (user): DVD Player started from the dock plays full screen automatically; the picture covers only a part of the screen (left aligned, low on the screen); the WB logo looks right but slow; the menu shows only a row of coloured pixels at the top of the drawn image, black below.  Only with the rig OFF.  With the rig ON (our DVD bundle, overlay) playback is correct, including full screen.  (The first resume-or-restart prompt of DVD Player spoils the test: clear `~/Library/Application Support/DVD Player Bookmarks/*.plist` first.)

## Evidence (RAGE_SURF_LOG / RAGE_PTRACE / RAGE_TRILOG, dvgl.command; logs in ~/dvgl on the MDD)
- Surface sequence: 640x480 window, then 1024x768 full-screen drawable, then a 1024x575 window-mode drawable (the full-screen viewer window, 16:9 fit) on the 1024x768, 16 bpp scanout.  Present geometry is right: window at 0,97 1024x575, fully visible.
- Every video triangle's screen box is x 0..719, y 95..574 (and 97..574): the quad is drawn at the VIDEO size, 720x480, at the bottom-left of the 1024x575 drawable.  Textured, tex_size_pitch 0x9aa.
- Static (AppleAltiVecDVDDriver, Capstone word-wise, tools in the scratchpad `altivec/`): at 0x5a70 `CGLSetParameter(ctx, 0x12a, {7, ctx[0x28], ctx[0x2c]})` (video width/height), at 0x5c08-0x5c28 `glViewport(0, 0, ctx[0x28], ctx[0x2c])` + glOrtho; CGSGetSurfaceBounds at 0x5ae8/0x5ef0 stores the surface bounds in ctx[0x2ce4..] and calls CGLUpdateContext.  So the app renders at the video's native size and relies on the system to scale that back buffer to the (larger) surface bounds.
- Our driver: `gldSetInteger` / `gldGetInteger` are stubs (gld_entry.c); nothing implements a back-buffer size smaller than the surface, so the 720x480 rendering is presented 1:1 at the corner of the 1024x575 window.  (FS_SCALE exists only for a full-screen, non-window drawable smaller than the display.)

## Not yet established
- How CGL delivers parameter 0x12a to the driver (gldSetInteger pname/value?) and the exact meaning of the {7, w, h} array.
- The menu symptom (one row of pixels): not analysed yet.
- A hard freeze (no panic) happened at the end of the traced run (~75 s, the script kills DVD Player); cause unknown, not reproduced, kernel log lost with the reboot.

## Resolution (Nov 29 evening)

**Scaling (window-mode back-buffer size).**  The AltiVec DVD driver calls `CGLSetParameter(ctx, 0x12a, {7, 720, 480})` (our `gldSetInteger(ctx, 0x12a, ptr)`; the words are `{7, width, height}`), renders at 720x480 and expects the system to stretch that to the window (1024x575 on the Rage).  We ignored it and presented the 720x480 target 1:1 at the window origin.  Now `gldSetInteger` stores the size (`bk_set/bk_w/bk_h`); at attach, in window mode, a differing size makes the render target bk_w x bk_h and `win_w/win_h` the real window (`bk_scale`); `present_rects` maps each visible rectangle to a source rectangle and presents it with the kernel's scaled blit (`rgb_present_scaled`, power-of-two pitch).  `RAGE_NO_BACKING=1` disables it.

**Menu drawing black below row 2.**  Measured with `RAGE_DUMP` (render-target dump), `RAGE_DRAWLOG` (per-draw state) and `RAGE_TEXLOG`: every frame is two quads (video, then the subpicture overlay `GL_BGRA / GL_UNSIGNED_INT_8_8_8_8_REV`, y 2..479).  The overlay texture was handled as plain RGB: `tex_src_bytes` gave 3 bytes/texel instead of 4, `tex_texel_argb` fell into the RGB default (alpha forced to 255, bytes read at the wrong stride), the hardware format was RGB565 and `has_alpha` was false, so the all-transparent overlay painted opaque black over the video.  Fixed: `0x80E1` is 4 bytes, decodes as A R G B (big-endian `8_8_8_8_REV`) or B G R A (`UNSIGNED_BYTE`), takes the ARGB4444 path, and sets `has_alpha`.  The dump after the fix shows a complete menu frame.

**Crash on window move between displays.**  `mach64_upload` (reached from `mach64_bind_texture`) read a freed texture: `gldDeleteTexture` freed the object but left it in the pending-upload queue.  Deleting now purges the queue, and the queue records the owning context so one context's draw never uploads another's texture.  Not reproduced afterwards (the crash needs the window dragged across displays; not yet re-tested by hand).

**Open.**  `gl_suite`: four YCbCr 422 tests fail (287/4) in the current environment, including when built from the commit before these changes (2268b9b), so they are not caused by this work; cause not yet investigated.  DVD-controller area stale/black pixels during full-screen intro: not yet re-checked after the scaling change.
