/* gldriver/rage_sprites.h - the application interface of gld_sprites.c.  Look the two functions up in the loaded ATIRageProGLDriver.bundle (CFBundleGetFunctionPointerForName).
 * Coordinates are whole window pixels, top-left origin, x1 > x0 and y1 > y0, already clipped; s, t are the texture coordinates of the two corners. */
#ifndef RAGE_SPRITES_H
#define RAGE_SPRITES_H
#include <stdint.h>
typedef struct { int16_t x0, y0, x1, y1; float s0, t0, s1, t1; } RageGLSprite;
#define RAGE_SPRITES_UNSEEN  0          /* the quad never reached the driver: draw the whole list with GL */
#define RAGE_SPRITES_REFUSED 1          /* the state is not expressible: the driver drew the one quad; draw the rest with GL */
#define RAGE_SPRITES_DRAWN   2          /* the whole list was taken */
void rageFramePace(int on);   /* the swap returns without waiting for the chip; the picture appears when the next frame starts drawing */
void rageSpritesArm(const RageGLSprite *list, uint32_t n);      /* then glDrawArrays(GL_QUADS) of the list's first sprite */
int  rageSpritesResult(void);                                   /* disarms */
#endif
