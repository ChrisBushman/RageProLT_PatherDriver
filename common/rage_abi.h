/* common/rage_abi.h - the user-space <-> kext contract of the NEW driver (kernel and tools include the same file).
 * User-client types and selectors are numbered here and nowhere else. */
#ifndef RAGE_ABI_H
#define RAGE_ABI_H

#include "rage_log.h"

#define RAGE_CLIENT_LOG   0x4c4f4700u            /* 'LOG': diagnostics client (Phase 2) */
#define RAGE_CLIENT_GL    0x474c0100u            /* 'GL' v1: the new GL bundle's client (Phase 3) */

/* GL client selectors (kIOUCScalarIScalarO; "in"/"out" = scalar counts).  Every call that needs a render target returns kIOReturnNotReady while the
 * display mode is changing or after it changed (the target was invalidated): re-read DISPLAY, set the target again.  All offsets are VRAM byte offsets
 * the client owns; the kernel owns scissor, addresses and pixel width.  User memory is passed as an address + length and copied with an
 * IOMemoryDescriptor of the calling task (never dereferenced raw). */
enum {
    RAGE_GL_INFO = 0,        /* in 0, out 4: mode_gen, feature bits, usable VRAM end, flags (bit0 engine live) */
    RAGE_GL_ALLOC = 1,       /* in 2 {length, align | RAGE_ALLOC_TEXTURE}, out 2 {offset, the caller's reclaim epoch (RAGE_EPOCH_ANY semantics: compare with the epoch you validated; a difference means blocks of yours were reclaimed and the new block may reuse a reclaimed offset: refresh with TEX_BLOCKS)}; when VRAM is short other contexts' cold texture blocks are reclaimed (docs/re-notes/qe-vram-reclaim-design.md) */
    RAGE_GL_FREE = 2,        /* in 2 {offset, epoch (RAGE_EPOCH_ANY = no check)}: refused with kIOReturnNotReady when the epoch is stale (the block may have been reclaimed and the offset reused: refresh with TEX_BLOCKS first) */
    RAGE_GL_SET_TARGET = 3,  /* in 5 {offset, pitch_px, bpp(2|4), width, height} */
    RAGE_GL_SET_SCISSOR = 4, /* in 4 {left, right, top, bottom} signed, inclusive; clamped to the target */
    RAGE_GL_SET_Z = 5,       /* in 2 {offset, pitch_px} (16-bit Z, height of the target) */
    RAGE_GL_FILL = 6,        /* in 5 {x, y, w, h, colour}; colour = rgb565 (16 bpp target) or 0xAARRGGBB (32 bpp target) */
    RAGE_GL_SUBMIT = 7,      /* in 2 {user address of {reg,val} pairs, number of pairs} */
    RAGE_GL_FENCE = 8,       /* in 1 {sequence}, out 1 {completed}; waits (bounded) */
    RAGE_GL_PRESENT = 9,     /* in 6 {sx, sy, w, h, dx, dy}: target -> scanout, clipped on both sides; a different pixel size (16 bpp target, 32 bpp scanout) goes through the textured-quad path (power-of-two target pitch) */
    RAGE_GL_VRAM_WRITE = 10, /* in 4 {offset, user address, length, flags}; offset/length multiples of 4, <= 1 MB */
    RAGE_GL_VRAM_READ = 11,  /* in 4 {offset, user address, length, flags} */
    RAGE_GL_DISPLAY = 12,    /* in 0, out 6: mode_gen, width, height, pitch_px, bpp, scanout base */
    RAGE_GL_SCANOUT_READ = 13, /* debug builds only (RAGE_DEBUG_ENGTEST): in 3 {byte offset into the scanout block, user address, length} */
    RAGE_GL_CONFIG = 14,       /* in 2 {key, value}: key 1 = use DMA submission (1) or PIO (0); a global switch, harmless to flip */
    RAGE_GL_SET_TEXTURE = 15,  /* in 3 {index 0..10 = TEX_n_OFF / 11 = SECONDARY_TEX_OFF, VRAM offset (0xffffffff unbinds, 0xfffffffe = set the format only), texel format 0/3/4/6/8/11/12/15 (0 = unchanged; 8 = Y8, 11/12 = YCbCr 4:2:2)} */
    RAGE_GL_CLEAR_Z = 16,      /* in 1 {value}: fill the whole bound 16-bit Z buffer (clipped to the scissor) with value */
    RAGE_GL_SUBMIT_EX = 17,    /* in 5 {user address of {reg,val} pairs, number of pairs (0 = textures only), user address of {index,offset} texture pairs,
                                * packed: primary texel format | secondary format << 8 (each 0/3/4/6/8/11/12/15, 0 = unchanged) | number of texture pairs (<= 12) << 16, the caller's validated reclaim epoch (RAGE_EPOCH_ANY = no check)}, out 1 {status: 0 = applied and submitted,
                                * else RAGE_SUBMIT_STALE and/or a mask of texture indices that are no longer owned; in that case NOTHING was bound or submitted and the caller re-uploads and resubmits}: every SET_TEXTURE of a flush plus
                                * the submit in ONE kernel call (a flush used to cost 13+ round trips); the texture records apply exactly as SET_TEXTURE would, failures ignored */
    RAGE_GL_PRESENT_SCALED = 18, /* in 5 {sx | sy << 16, sw | sh << 16, dx | dy << 16, dw | dh << 16, filter (0 nearest, 1 bilinear)}: target rectangle -> scanout rectangle through the 3D engine (any pixel formats; needs a power-of-two target pitch) */
    RAGE_GL_REG_DUMP = 19,     /* debug builds only (RAGE_DEBUG_ENGTEST), READ-ONLY: in 2 {user address, byte length}; fills {tag, value} word pairs for a fixed register list: tag 0x100|i = block-1 index i (overlay/scaler), tag 0x00..0xfc = block-0 byte offset, tag 0xf00 = PCI revision/class word (docs/re-notes/overlay-scaler-plan.md step A) */
    RAGE_GL_OVL_B0 = 20,       /* debug builds only (RAGE_DEBUG_ENGTEST): overlay plan step B0, the ONLY write: OVERLAY_VIDEO_KEY_CLR (block 1 off 0x008) <- 0x005A5A5A, read back, restore 0; out 3 {value before, value read back, value after restore} */
    RAGE_GL_OVL_ON = 21,       /* RAGE_FEAT_OVERLAY: show a client-owned VRAM buffer through the hardware scaler: in 6 {source VRAM offset, source pitch in pixels, srcW | srcH << 16, dstX | dstY << 16, dstW | dstH << 16, source bytes per pixel (2 = the target format of the 15/16 bpp scanout, 4 = ARGB8888)}; the block must belong to the caller; source width <= 720; one overlay, one owner. Disabled again on OVL_OFF, client close, mode change (docs/re-notes/overlay-scaler-plan.md) */
    RAGE_GL_OVL_OFF = 22,      /* in 0: hide and disable the overlay (owner only) */
    RAGE_GL_OVL_FLIP = 23,     /* in 1 {offset}: point the scaler at another buffer of the same size (owner only); applied by the chip at its next fetch (tearing possible) */
    RAGE_GL_SWAP_TARGET = 24,  /* in 1 {dstOffset}: copy the whole render target into another block of the caller's of the same size/pitch/format (2D engine blit) and make that block the render target; scissor, Z binding and every other state are kept (the overlay present: the target still holds the frame after the flip) */
    RAGE_GL_APERTURE_BENCH = 25, /* debug builds only (RAGE_DEBUG_ENGTEST), B1g-4: in 3 {offset, length, cache mode 0 inhibit/1 write-combine/2 write-through/3 copyback/4 default}, owner's own VRAM block; out 2 {ns per pass of 32-bit stores, ns per pass of 32-bit loads} (8 passes averaged) */
    RAGE_GL_VRAM_WRITE_ROWS = 26, /* in 6 {offset, user address, rowbytes | nrows << 16, source pitch (bytes), destination pitch (bytes), flags}: copy nrows rows of rowbytes from the user buffer to VRAM at the destination pitch
                                   * (rows need not be contiguous in either place).  rowbytes a multiple of 4, <= 4096; nrows 1..1024; flags bits 0-1 = swap as VRAM_WRITE, bits 8-12 = bytes (0, 4, 8, 12, 16) to replicate
                                   * after every row from its own last bytes, bits 16-17 = extra rows (0..3) replicated from the last row.  The whole destination span must belong to the caller. */
    RAGE_GL_MC_EXP = 27,       /* debug builds only (RAGE_DEBUG_ENGTEST): LT Pro motion-compensation experiment, stage 1 (docs/re-notes/mc-experiment-plan.md): ONE 16x16 luma prediction through the scaler pipe, kernel-built register sequence (Win98 values), caller's own 8-bit planes.
                                * in 5 {source offset, destination offset, pitch | height << 16, X | Y << 16 (destination block), mvx & 0xffff | mvy << 16 (half-pel, signed)}; out 1 {GUI_STAT afterwards with the low byte replaced by the status: 0 ok / 1 engine did not settle (reset) / 2 refused}.
                                * (IOConnectMethodScalarIScalarO takes at most 6 arguments IN TOTAL on Panther: the first version declared 6 + 2 and the kernel read garbage output pointers: panic Nov 28 22:35.) */
    RAGE_GL_MC_BATCH = 28,     /* RAGE_FEAT_DVD: MPEG-2 motion compensation through the LT Pro scaler pipe (docs/re-notes/mc-experiment-plan.md): in 2 {user address of RageMcCmd[], count (1..RAGE_MC_MAX_CMDS)}.
                                * Every command adds (ONE/ONE blend, signed destination clamp) a bilinear half-pel prediction block to the bytes already in the destination, so the caller first writes the
                                * residual there (signed bytes, two's complement, -128..127) or zero.  All blocks of a batch are validated before the first register is written; planes must belong to the caller.
                                * Measured on hardware: integer, h and v half-pel are bit-exact MPEG-2; hv half-pel rounds twice (+1 on ~35% of samples); two-reference blocks average with (a+b+1)>>1. */
    RAGE_GL_OVL_ON_YUV = 29,   /* RAGE_FEAT_OVERLAY (+ RAGE_FEAT_DVD): show planar YUV 4:2:0 (YV12 layout, three separate 8-bit planes) through the hardware scaler, no conversion by the CPU or the 3D engine:
                                * in 1 {user address of one RageOvlYuv}.  The Y, U and V blocks must belong to the caller; one overlay, one owner (the same one as OVL_ON); OVL_OFF turns it off. */
    RAGE_GL_OVL_FLIP_YUV = 30, /* in 3 {Y offset, U offset, V offset}: point the YUV overlay at another set of planes of the same geometry (owner only) */
    RAGE_GL_MC_FIX = 31,       /* RAGE_FEAT_DVD: in 2 {user address of RageMcFix[], count 1..RAGE_MC_MAX_FIX}: for every entry add ex[] (clipped to 0..255) to the 8x8 block of VRAM bytes at off (lines step bytes apart); owner VRAM only */
    RAGE_GL_COPY_PLANE = 32,   /* RAGE_FEAT_DVD: in 4 {source offset, destination offset, pitch (bytes, both), width bytes | rows << 16}: engine copy of an 8 bit plane between two blocks of the owner's VRAM (snapshot for the overlay) */
    RAGE_GL_SP_BLEND = 33,     /* RAGE_FEAT_DVD: in 4 {user address of RageSpSpan[], count 1..RAGE_SP_MAX_SPANS, plane base offset, plane byte size}: blend a constant into runs of bytes of an 8 bit plane of the owner's VRAM: out = (old * (16 - alpha) + val * alpha) >> 4 (sub-picture composite) */
    RAGE_GL_VRAM_WRITE_RECTS = 34, /* RAGE_FEAT_DVD: in 2 {user address of RageRectUp[], count 1..RAGE_RECT_MAX}: for every entry copy rows of width bytes (rows lines, srcPitch/dstPitch apart) from user memory to VRAM; owner VRAM only */
    RAGE_GL_BLIT_RECTS = 35,   /* RAGE_FEAT_DVD: in 2 {user address of RageBlit[], count 1..RAGE_BLIT_MAX}: 8 bit engine copies between two owner planes (one idle wait at the end); no overlap between source and destination allowed */
    RAGE_GL_OVL_SET_DST = 36,  /* RAGE_FEAT_OVERLAY + YUV overlay on: in 2 {dstX | dstY << 16, dstW | dstH << 16}: move/resize the destination rectangle of the running YUV overlay (owner only; the rectangle must lie inside the display; rewrites only the window and scale registers, no blanking) */
    RAGE_GL_CLEAR_Z_RECT = 37, /* in 5 {x, y, w, h, value}: fill a rectangle of the bound 16-bit Z buffer (clipped to the target) with value; the same engine fill as CLEAR_Z. Absent on kexts older than 0.7 (the call fails: fall back to a CPU copy) */
    RAGE_GL_TEX_BLOCKS = 38,   /* QE reclaim (docs/re-notes/qe-vram-reclaim-design.md 3.3): in 2 {user address of uint32[], capacity (1..RAGE_TEX_BLOCKS_MAX)}, out 2 {count, epoch}: the offsets of every texture-class block the caller still owns (ascending), and the caller's reclaim epoch read in the same lock hold. Absent on kexts older than this: the bundle then runs without reclaim handling */
    RAGE_GL_SET_TARGET_SCANOUT = 39, /* in 0: make the LIVE DISPLAY BLOCK (scanout base, pitch, depth, size from the CRTC) this context's render target: front-buffer rendering for a single-buffered full-screen
                                      * context (nothing is cleared, no whole-target copy is needed, whatever is on screen stays).  Resets scissor and Z binding like SET_TARGET.  RAGE_GL_PRESENT of such a target is a
                                      * no-op success, RAGE_GL_SWAP_TARGET is refused.  Fails (not ready / unsupported) while the display is not reserved or is not 16/32 bpp; absent on older kexts (the bundle falls back) */
    RAGE_GL_SURF_BOUNDS = 40,  /* QE display surfaces: in 1 {surface id as given in the attach descriptor word 2}, out 3 {x | y << 16, w | h << 16, shape generation}: the bounds WindowServer last set with set_shape on the
                                * IOAccel surface carrying that id (display-local pixels, y down).  QE renders each update into such a surface: GL viewport (0,0,w,h) = this rectangle of the display.  Fails (not found) if no surface has the id or it has no shape yet */
    RAGE_GL_COPY_FROM_SCANOUT = 41, /* in 6 {sx, sy, w, h, dx, dy}: the reverse of PRESENT: scanout rectangle (sx,sy,w,h) -> the same-size rectangle at (dx,dy) of this context's render target, clipped on both sides; same pixel size only
                                     * (16->16, 32->32).  Used to pre-fill a private QE target with what is on screen so that only the finished update is blitted back.  Absent on older kexts (the call fails) */
    RAGE_GL_SURF_RECT = 42,    /* QE display surfaces: in 2 {surface id, rectangle index}, out 3 {x | y << 16, w | h << 16, rectangle count}: rectangle `index` of the region WindowServer last set with set_shape on the surface
                                * carrying that id (display pixels, y down); a shape without rectangles reports one: its bounds.  The region is what the update draws; the rest of the bounds is not drawn (a 2D window-move
                                * copy fills it), so a private-target present must blit only these rectangles.  Fails (not found) like SURF_BOUNDS */
    RAGE_GL_SET_TARGET_BAND = 43, /* QE compose of a small update: in 4 {offset, pitch_px | bpp << 16, width | height << 16, y0 | y1 << 16}: like SET_TARGET for a target of `height` rows and `width` pixels whose pixel rows are
                                   * addressed like the display's but only rows [y0, y1) exist in VRAM: `offset` is the REAL start of those (y1 - y0) rows (owned, pitch_px * (y1 - y0) * bpp bytes).  The kernel keeps the whole
                                   * context inside the band: scissor, Z clears, present and copy-from-scanout are clamped to rows [y0, y1), SET_Z then takes the real start of (y1 - y0) rows of Z, SWAP_TARGET and
                                   * the scaled present are refused.  Needs offset >= y0 * pitch_px * bpp (the band's virtual origin must not go below VRAM 0).  Absent on older kexts (the call fails) */
    RAGE_GL_TEX_PROBE = 44,    /* debug builds only (RAGE_DEBUG_ENGTEST), texture-format / texture-palette experiment (docs/re-notes/texture-formats.md): in 4 {texture VRAM offset, destination VRAM offset,
                                * fmt | log2(size) << 4 | op << 8 | palette index << 16 | (repeat - 1) << 24, palette data}, out 2 {TEX_PALETTE_INDEX (0x740), TEX_PALETTE (0x77c)} read back AFTER the op.  Both blocks must be the caller's
                                * own and at least 16 KB (the destination is 64 x 64 ARGB8888, pitch 64 px; the texture is a square of 2^log2(size) texels, log2 <= 6).  op bits: 1 = write 0x740 <- index,
                                * 2 = write 0x77c <- data (after the index write), 8 = write the whole 0x740 <- data, 16 = repeat the 0x77c write `repeat` times, 32 = XOR (palette index byte << 24) into TEX_CNTL for the draw (e.g. 0x40 = CACHE_SIZE_4K), 64 = XOR the data word into SCALE_3D_CNTL for the draw (bit 30 = TEX_MAP_AEN), 4 = draw the texture 1:1 into the destination with DP_PIX_WIDTH[31:28] = fmt (any value 0..15: this selector does
                                * NOT use the format whitelist of SET_TEXTURE).  The engine is reset first and on a hang.  Nothing else a client chooses reaches a register. */
    RAGE_GL_COPY_TARGET = 45,  /* in 6 {sx, sy, w, h, dx, dy}: copy a rectangle of this context's render target onto another rectangle of the same target (2D engine blit inside one surface, walking in the direction that keeps overlapping
                                * rectangles correct; rows y down as in the target).  Both rectangles must lie inside the target: a partly outside rectangle is refused (bad argument), nothing is clipped.  Refused (unsupported) for a band or scanout
                                * target.  Used for glCopyPixels and so for scrolling.  Absent on older kexts (the call fails; the bundle then copies through memory) */
    RAGE_GL_SPRITES = 46,      /* experiment (sprite-list): in 2 {user address, byte length} of a RageSpriteHdr, then nstate RageSpriteState, then nsprite RageSprite.  Colour-index sprites only; the kernel builds the
                                * chip's command stream from the records in one pass, loading palettes inside the stream. */
    RAGE_GL_SEL_COUNT = 47
};
#define RAGE_SPRITE_PAIRS    24u
#define RAGE_SPRITE_SHARED   1u          /* RageSpriteHdr.flags: the second triangle reuses two vertices of the first (one vertex written, negated 1/area) */
#define RAGE_SPRITE_MAX_STATES 512u
#define RAGE_SPRITE_MAX_BYTES  0x100000u
typedef struct { uint32_t nstate, nsprite, flags, pad; } RageSpriteHdr;
typedef struct { uint32_t seed_off, npairs; uint32_t pairs[2u * RAGE_SPRITE_PAIRS]; } RageSpriteState;   /* seed_off: the palette seed texture; pairs: {reg,val}, checked like a batch */
typedef struct { uint32_t xy0, xy1, s0, t0, s1, t1, ooa, state; } RageSprite;   /* xy = x*4 << 16 | y*4 & 0xffff (top-left, bottom-right); s,t = float bits; ooa = float bits of 1/(w*h) */
#define RAGE_ALLOC_TEXTURE   0x80000000u  /* RAGE_GL_ALLOC: OR into the align argument: the block is a texture, so another context may reclaim it when VRAM is short */
#define RAGE_EPOCH_ANY       0xffffffffu  /* FREE / SUBMIT_EX epoch argument: skip the staleness check */
#define RAGE_SUBMIT_STALE    0x80000000u  /* RAGE_GL_SUBMIT_EX status bit: the owner's epoch moved (a block of its was reclaimed) since the epoch it passed; nothing was submitted. Low 12 bits: mask of texture indices whose offset is no longer owned (also nothing submitted) */
#define RAGE_TEX_BLOCKS_MAX  1024u
#define RAGE_RECLAIM_GRACE   8u           /* a texture bound in any of the last 8 submits is never reclaimed */
#define RAGE_RECLAIM_MAXV    32u

#define RAGE_XFER_SWAP16 1u      /* VRAM_WRITE/READ flag: swap bytes inside every 16-bit unit */
#define RAGE_XFER_SWAP32 2u      /* ... inside every 32-bit unit */

/* one block of RAGE_GL_MC_BATCH (32 bytes) */
#define RAGE_MC_MAX_CMDS 4096
#define RAGE_MC_TWOWAY   1u              /* flags: second reference srcOff2/mv2 averaged with the first */
#define RAGE_MC_WRITE    2u              /* flags: the destination holds no residual (nothing to add): write the prediction (SCALE_3D_CNTL 0x8240, Win98's intra setting) instead of adding to the destination */
typedef struct {
    uint32_t srcOff;        /* VRAM byte offset of line 0 of the reference plane in the coordinate system used (a field: first line of that parity) */
    uint32_t srcOff2;       /* second reference (RAGE_MC_TWOWAY), same stride/rows */
    uint32_t dstOff;        /* VRAM byte offset of destination line 0 of the system, multiple of 8 */
    uint16_t stride;        /* bytes between lines of the system (frame: plane pitch; field: 2 x pitch), multiple of 8 */
    uint16_t width;         /* valid pixels per line (<= stride) */
    uint16_t rows;          /* valid lines of the system */
    uint8_t  size;          /* 0 = 16x16, 1 = 16x8, 2 = 8x8, 3 = 8x4 (width x height) */
    uint8_t  flags;
    int16_t  x, y;          /* destination block origin in the system */
    int16_t  mvx, mvy;      /* half-sample vector of the first reference */
    int16_t  mv2x, mv2y;    /* second reference */
} RageMcCmd;

#define RAGE_SP_MAX_SPANS 2048
typedef struct { uint32_t off; uint16_t len; uint8_t alpha, val; } RageSpSpan;      /* 8 bytes: off relative to the plane base, len bytes, alpha 1..16 */
#define RAGE_MC_MAX_FIX 512
#define RAGE_RECT_MAX 1024
#define RAGE_BLIT_MAX 2048
typedef struct { uint32_t srcOff, dstOff; uint16_t pitch, sx, sy, dx, dy, w, h, pad; } RageBlit;   /* planes at srcOff/dstOff (multiples of 8) with the same pitch (multiple of 8); copy w x h from (sx,sy) to (dx,dy) */
typedef struct { uint32_t dstOff, srcAddr, dims, pitch; } RageRectUp;   /* dims = width bytes (multiple of 4) | rows << 16; pitch = line distance in both source and destination */
typedef struct { uint32_t off, step; int16_t ex[64]; } RageMcFix;     /* 136 bytes; ex row-major 8x8 */

/* RAGE_GL_INFO flags (4th output) */
#define RAGE_INFO_ENGINE  1u     /* engine live */
#define RAGE_INFO_DMA     2u     /* DMA submission active */
#define RAGE_INFO_OVL     8u     /* the hardware overlay scaler is currently enabled for some client (read-only status, e.g. for tests) */
#define RAGE_INFO_TGT555  4u     /* the scanout is ARGB1555 (Thousands of colours): colour targets are created as 1555, not 565 (read at SET_TARGET time; re-read after a mode change) */
enum { RAGE_LOG_SEL_INFO = 0, RAGE_LOG_SEL_READ = 1, RAGE_LOG_SEL_MARK = 2, RAGE_LOG_SEL_COUNT = 3, RAGE_LOG_SEL_PANIC = 3 /* only with RAGE_DEBUG_PANIC */, RAGE_LOG_SEL_ENGTEST = 4 /* only with RAGE_DEBUG_ENGTEST */ };

/* SEL_INFO: scalarI 0, scalarO 4 = { head, capacity, refused batches, feature bits } */
/* SEL_READ: scalarI 1 = from_seq, structO RAGE_LOG_READ_BYTES = struct rage_log_read_out */
/* SEL_PANIC (debug builds only): scalarI 1 = token; logs an ERROR event then calls panic().  Refused (bad index) in normal builds. */
/* SEL_ENGTEST (debug builds only): scalarI 1 = test mask, scalarO 4 = { pass mask, outside-changed words, inside-correct pixels, status }; details go to the event ring. */
/* SEL_MARK: scalarI 2 = { a0, a1 }: logs a RAGE_EV_MARK so test phases can be lined up with the driver's events */

#define RAGE_LOG_READ_EVENTS 31u
struct rage_log_read_out {                       /* exactly 1024 bytes */
    uint32_t count;                              /* events returned */
    uint32_t lost;                               /* events overwritten before they could be read */
    uint32_t head;                               /* ring head at the time of the read */
    uint32_t capacity;
    uint32_t pad[4];
    struct rage_log_ev ev[RAGE_LOG_READ_EVENTS];
};
#define RAGE_LOG_READ_BYTES ((uint32_t)sizeof(struct rage_log_read_out))

/* feature bits reported by SEL_INFO and published as the kext property "RageLTFeatures" */
#define RAGE_FBIT_PANIC_LOG 0x01u
#define RAGE_FBIT_2D_GA     0x02u
#define RAGE_FBIT_SLEEPWAKE 0x04u
#define RAGE_FBIT_DMA       0x08u
#define RAGE_FBIT_OVERLAY   0x10u
#define RAGE_FBIT_SCALER    0x20u
#define RAGE_FBIT_DVD       0x40u
#define RAGE_FBIT_FS_SCALE  0x80u
#define RAGE_FBIT_CI8       0x100u   /* texture record 12 (palette seed) is understood: native colour-index textures work (not while an overlay is on) */
#define RAGE_FBIT_TEXSTREAM 0x400u /* a batch may carry TEX_0_OFF..TEX_10_OFF writes: the kernel checks that the caller owns every one (status / refusal as for a texture record) and keeps the context's offsets current */
#define RAGE_FBIT_PACKETS   0x800u   /* SUBMIT_EX takes the chip's packet stream itself (RAGE_SUBMIT_PACKETS in fmts; the count is then in dwords, host order) */
#define RAGE_SUBMIT_PACKETS (1u << 24)     /* in SUBMIT_EX's fmts word */
#define RAGE_PACKET_MAX_DW  16384u         /* per submit */
#define RAGE_FBIT_SHARED    0x1000u        /* the connection has a packet buffer the client maps (IOConnectMapMemory type RAGE_MEM_PACKETS); RAGE_SUBMIT_SHARED submits from it without a copy-in */
#define RAGE_SUBMIT_SHARED  (1u << 25)     /* in SUBMIT_EX's fmts word, with RAGE_SUBMIT_PACKETS; the address argument is ignored */
#define RAGE_MEM_PACKETS    1u
#define RAGE_FBIT_SPRITES   0x2000u   /* RAGE_GL_SPRITES is there */
#define RAGE_FBIT_CIKEY     0x200u   /* the batch guard accepts CLR_CMP_CLR/MASK/CNTL: a colour-index texture's one transparent palette entry is removed by the chip's texel-source compare */

/* RAGE_GL_OVL_ON_YUV argument (48 bytes).  Chroma planes are half the width and height of luma with a chroma pitch of exactly pitchY / 2 (what the scaler assumes: Win98 layout). */
typedef struct {
    uint32_t offY, offU, offV;   /* VRAM byte offsets of the planes, multiples of 8 */
    uint32_t pitchY;             /* luma line pitch in bytes, multiple of 16 */
    uint16_t srcW, srcH;         /* source size in luma pixels: even, srcW <= 720 */
    uint16_t dstX, dstY, dstW, dstH;   /* destination rectangle on the scanout */
    uint32_t flags, reserved;    /* 0 */
} RageOvlYuv;

#endif
