/*
 * gld_pixelformat.c - gldChoosePixelFormat / gldDestroyPixelFormat.
 *
 * OpenGL.framework calls gldChoosePixelFormat(pf_out, attribs) to ask which
 * pixel-format configs our renderer offers; we return a linked list of config
 * nodes.  gliChoosePixelFormat links our list into a combined list (walking to
 * our tail and appending the next renderer), then glcPluginChoosePixelFormat's
 * filter matches each node against the request to compute npix.
 *
 * NODE FORMAT (0x34 bytes / 13 words) -- recovered by dumping a live framework
 * pf list under gdb (tools/capture-node.gdb): the accelerated request enumerated
 * a second renderer whose valid nodes sat right after our (empty) one.  Word[0]
 * is the linked-list next pointer; words[1..12] encode the config.  See the
 * per-field notes in docs/re-notes.  We emit the captured configs verbatim as
 * the configs OUR (accelerated) renderer offers -- the framework's matcher then
 * accepts the one matching the app's request (color 32 / depth 16) -> npix > 0.
 */
#include "gld.h"
#include "../common/cgl_attribs.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>

/* Captured valid config nodes (words [1..12]; [0]=next, set at runtime).  From
 * the live pf-list dump -- these are configs the framework's matcher accepts.
 * node4's word[11] (0x2c) held a renderer-private pointer (0xfffaf0) in the
 * capture; we zero it so the framework never derefs a pointer into a renderer
 * that isn't ours. */
#define GLD_NODE_WORDS 13
#define GLD_NNODES     6
/* node[0x08] = the config CAPABILITY bitmask.  The scorer disqualifies a node
 * unless request[0x08] is a SUBSET (andc. request,~node -> reject), so node[0x08]
 * must advertise every capability any request can ask for.  Bits recovered by
 * dumping request[0x08] at the scorer:
 *   0x100 = HARDWARE/ACCELERATED (also gates the primary scoring loop + a +0x258
 *           score bonus); the captured software "Generic" configs lacked it.
 *   0x002 = FULL-SCREEN capability (full-screen requests set request[0x08]=0x502).
 * Base captured value 0x6dd | 0x100 (accel) | 0x002 (fullscreen) = 0x7df. */
#define GLD_NODE_ACCEL 0x000007df

/* node[0x04]: bits 16-23 = 0x02 (a gliCreateContext gate), bits 8-15 = RENDERER
 * TYPE CODE gliCreateContext looks up in GLEngine's registry ([renderer+0x104]),
 * bits 0-7 = per-config id.  Runtime trace proved OUR renderer is registered at
 * type 0x1000 (software Generic = 0x200/0x400).  The captured nodes claimed the
 * software 0x200/0x400 -> context creation picked software; stamping type 0x1000
 * (byte 0x10 at bits 8-15) makes gliCreateContext instantiate OUR renderer, so
 * gldCreateContext finally gets called.  (The CGL scorer skips the node[0x04]
 * match when the request doesn't set it, so the winning score is unaffected.) */
/* node[0x14] = the finalized COLOR-BUFFER depth code (ref sub_de00: 0x800000 for
 * 32bpp, 0x8000 for 16bpp).  gldCreateContext's caps decode reads it to set
 * ctx+0x5f (1=16bpp, 2=32bpp); a 0 there is INVALID and GLEngine won't hardware-
 * render.  Our configs are 32-bit color -> 0x800000.  (The CGL scorer does not
 * read node[0x14], so this doesn't affect the winning score.) */
#define GLD_NODE_CBPP32 0x00800000
static const uint32_t gld_node_templates[GLD_NNODES][GLD_NODE_WORDS] = {
  /* next   [1]  0x04   [2]  0x08         [3] [4] 0x10    [5]0x14          [6] 0x18  [7]0x1c [8]0x20 [9][10][11] [12]0x30 */
  { 0, 0x00021041, GLD_NODE_ACCEL, 0, 0x00000200, GLD_NODE_CBPP32, 0x00000400, 0x00000001, 4, 0,0,0, 7 },
  { 0, 0x00021042, GLD_NODE_ACCEL, 0, 0x00000200, GLD_NODE_CBPP32, 0x00001000, 0x00000001, 4, 0,0,0, 7 },
  { 0, 0x00021048, GLD_NODE_ACCEL, 0, 0x00004000, GLD_NODE_CBPP32, 0x00001000, 0x00000001, 4, 0,0,0, 7 },
  { 0, 0x00021000, GLD_NODE_ACCEL, 0, 0x00008000, 0x20000000, 0x00001000, 0x00000080, 4, 0,0,0, 7 },
  /* Quartz Extreme nodes (quartz-acceleration-study.md 1.4): the compositor asks for a Window format with 8/8/8 colour, NO depth, NO stencil, NO aux and accepts the head renderer only if it
   * offers one such node in a 16-bit (ARGB1555 0x400) and one in a 32-bit (ARGB8888 0x8000) colour mode: node[0x18] = 1 (the 0-bit depth mode), node[0x1c] = 1 (0-bit stencil), halfword @0x22 = 0
   * (aux buffers), display mask in node[0x30].  Last in the list, so an application's ordinary request still scores the older nodes first. */
  { 0, 0x00021050, GLD_NODE_ACCEL, 0, 0x00000400, 0x00008000, 0x00000001, 0x00000001, 0, 0,0,0, 0xff },
  { 0, 0x00021051, GLD_NODE_ACCEL, 0, 0x00008000, GLD_NODE_CBPP32, 0x00000001, 0x00000001, 0, 0,0,0, 0xff },
};

int gldChoosePixelFormat(void **pf_out, const int *attribs)
{
    uint32_t *node[GLD_NNODES];
    int i, nn = GLD_NNODES, want_db;

    /* Scan the CGL attribute list value-aware (common/cgl_attribs.h, host-tested): value words (DepthSize's 16, a zero
     * StencilSize, ...) are skipped, so they neither end the scan early nor get mistaken for kCGLPFADoubleBuffer (=5). */
    want_db = cgl_attribs_double_buffer(attribs, 48, 0);
    if (!pf_out) return 0x271e;
    *pf_out = 0;

    /* Each node is a SEPARATE malloc: glcAddFormatToCache memcpy's every node
     * into its own cache and then frees our originals one-by-one (free() on each
     * list link) -- a contiguous block gave it mid-block pointers to free, which
     * tripped malloc's "pointer not malloced" guard.  We do NOT free these
     * ourselves (the framework owns them after return -> gldDestroyPixelFormat
     * is a no-op).  0x40 bytes each (>= the 0x34 the framework reads/copies). */
    for (i = 0; i < nn; i++) {
        node[i] = (uint32_t *)calloc(1, 0x40);
        if (!node[i]) return 0x2720;
        memcpy(node[i], gld_node_templates[i], GLD_NODE_WORDS * 4);
        /* display-mask word: the displays this renderer drives (g_gld_display_mask, learnt in gldInitializeLibrary).  WindowServer picks, for display i, the first nodes in the combined list whose mask has bit i
         * without checking which renderer they belong to, so a node claiming displays that are not ours steals them.  Unknown (0): the older nodes keep their captured value, the QE nodes are offered for no display. */
        if (g_gld_display_mask) node[i][12] = g_gld_display_mask; else if (i >= 4) node[i][12] = 0;
        if (want_db) {
#ifdef GLD_DBUF
            /* Mark the config DOUBLE-BUFFERED via node[0x0c] bit 3 -- the field
             * gldCreateContext's caps decode uses to pick double- (caps 0x400) vs
             * single-buffer (caps 0x800); this alone is the CGL scorer's DB gate
             * (node[0x08] must stay at its normal value; broadening it corrupts
             * fmt_caps and routes the context off the hardware path).
             * Double-buffering IS implemented and HW-validated (dbanim, atlantis):
             * the old "DB routes to slot 0x60 -> black" wall was cracked -- the real
             * gate is a GLI FLAG, not the dispatch table.  gldAttachDrawable's type-0x36
             * back-buffer attach sets *(a7)|=2 + ctx+0x1e4=1 + caps-0x20-clear, and
             * GLEngine then dispatches the DB context's geometry through the normal
             * primitive slots; present is a race-free back->front 2D blit at frame
             * boundary (mach64_dispatch_render_ctl).  See docs/re-notes/double-buffer.md.
             * Kept behind -DGLD_DBUF as the enable switch (all test runners define it). */
            node[i][3] |= 0x8u;         /* node[0x0c] bit 3 = double-buffered */
#endif
        }
    }
    for (i = 0; i < nn - 1; i++)
        node[i][0] = (uint32_t)node[i + 1];   /* PPC32: pointer fits in a word */
    node[nn - 1][0] = 0;               /* our tail (framework appends here) */

    *pf_out = node[0];
    return 0;
}

int gldDestroyPixelFormat(void *pf)
{
    /* No-op: glcAddFormatToCache already freed the nodes we returned (it takes
     * ownership after copying them into its cache).  Freeing here would be a
     * double free. */
    (void)pf;
    return 0;
}
