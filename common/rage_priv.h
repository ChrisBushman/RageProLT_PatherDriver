/* common/rage_priv.h - the private triangle interface, version 2: the application supplies vertices already in the chip's formats, the driver only writes packets.
 * OpenGL stays in charge of all state (texture binding, blending, depth ...).  Offered through the environment variable RAGE_PRIV2 (the address of a rage_priv2) by the Rage
 * driver when a context is made; any other renderer leaves it unset. */
#ifndef RAGE_PRIV_H
#define RAGE_PRIV_H
#include <stdint.h>

#define RAGE_PRIV2_VERSION 1u

typedef struct {               /* one vertex position, shared by every polygon that uses it */
    uint32_t xy;               /* x << 16 | (y & 0xffff), signed, 2 fraction bits, in the drawable's render target (see rage_target); the application keeps it inside the guard band */
    uint32_t z;                /* 16-bit depth in bits 30..15, see rage_pos_z */
    uint32_t argb;
    float    w;                /* 1/depth; any common scale */
} rage_pos;

typedef struct { float s, t; } rage_st;      /* texture coordinates of one polygon corner, in chip space (see tex_map) */

typedef struct { float ox, oy; int width, height; } rage_target;   /* target x = ox + x, target y = oy - y for a point (x, y) measured from the drawable's bottom left */

typedef struct {
    uint32_t version;
    int (*target)(rage_target *out);
    /* the bound texture's map: chip s = u * m[0] + m[1], t = v * m[2] + m[3]; inset[0..3] a second map applied to (s, t) when all of the polygon's s, t lie in 0..1 */
    int (*tex_map)(float m[4], float inset[4]);
    int (*fan)(const rage_pos *const *p, const rage_st *st, int n);      /* 0 = state this path does not do: draw with OpenGL */
} rage_priv2;

static inline uint32_t rage_pos_z(float z01) { int zi = (int)(z01 * 65535.0f + 0.5f); if (zi < 0) zi = 0; else if (zi > 0xffff) zi = 0xffff; return (uint32_t)zi << 15; }
static inline uint32_t rage_pos_xy(float tx, float ty)   /* target coordinates; the 1/256 bias matches the OpenGL path */
{
    int xi = (int)((tx + 1.0f / 256.0f) * 4.0f), yi = (int)((ty + 1.0f / 256.0f) * 4.0f);
    return (((uint32_t)xi & 0xffffu) << 16) | ((uint32_t)yi & 0xffffu);
}
#endif
