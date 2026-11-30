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
