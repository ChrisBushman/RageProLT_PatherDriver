/* qe_pf_probe: what CoreGraphics' Quartz Extreme gate C sees.  Issues the exact pixel-format request the compositor makes (quartz-acceleration-study.md 1.4:
 * {Window, R/G/B 8, depth 0, stencil 0}) for every display mask and prints, per virtual screen, the fields the gate tests (window, accelerated, colour, depth, stencil, aux, renderer id,
 * display mask).  Read-only: creates no context.  Build: cc -o qe_pf_probe qe_pf_probe.c -framework ApplicationServices -framework OpenGL */
#include <stdio.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
int main(void)
{
    CGDirectDisplayID ids[8]; CGDisplayCount n = 0, i;
    /* CoreGraphics' own call goes through the internal cglsChoosePixelFormat with attribute numbers the public CGL rejects (0x14-0x16); the public equivalent is Window + ColorSize 24 + depth 0 + stencil 0 */
    static const CGLPixelFormatAttribute at[] = { (CGLPixelFormatAttribute)80, (CGLPixelFormatAttribute)8, (CGLPixelFormatAttribute)24, (CGLPixelFormatAttribute)12, (CGLPixelFormatAttribute)0,
                                                  (CGLPixelFormatAttribute)13, (CGLPixelFormatAttribute)0 };
    CGGetActiveDisplayList(8, ids, &n);
    for (i = 0; i < n; i++) {
        CGOpenGLDisplayMask mask = CGDisplayIDToOpenGLDisplayMask(ids[i]); CGLPixelFormatObj pf = 0; long npix = 0, vs, nvs = 0; CGLError e;
        CGLPixelFormatAttribute at2[16]; int k; for (k = 0; k < 7; k++) at2[k] = at[k]; at2[7] = (CGLPixelFormatAttribute)84; at2[8] = (CGLPixelFormatAttribute)mask; at2[9] = (CGLPixelFormatAttribute)0;
        e = CGLChoosePixelFormat(at2, &pf, &npix);
        printf("display %u mask 0x%x: CGLChoosePixelFormat err %d npix %ld\n", (unsigned)ids[i], (unsigned)mask, (int)e, npix);
        if (e || !pf) continue;
        CGLDescribePixelFormat(pf, 0, (CGLPixelFormatAttribute)128, &nvs);
        for (vs = 0; vs < nvs; vs++) {
            long w = 0, acc = 0, col = 0, dep = 0, sten = 0, aux = 0, rid = 0, dm = 0;
            CGLDescribePixelFormat(pf, vs, (CGLPixelFormatAttribute)80, &w);  CGLDescribePixelFormat(pf, vs, (CGLPixelFormatAttribute)73, &acc);
            CGLDescribePixelFormat(pf, vs, (CGLPixelFormatAttribute)8, &col); CGLDescribePixelFormat(pf, vs, (CGLPixelFormatAttribute)12, &dep);
            CGLDescribePixelFormat(pf, vs, (CGLPixelFormatAttribute)13, &sten); CGLDescribePixelFormat(pf, vs, (CGLPixelFormatAttribute)7, &aux);
            CGLDescribePixelFormat(pf, vs, (CGLPixelFormatAttribute)70, &rid); CGLDescribePixelFormat(pf, vs, (CGLPixelFormatAttribute)84, &dm);
            printf("  vs %ld: window %ld accelerated %ld colour %ld depth %ld stencil %ld aux %ld renderer 0x%lx displaymask 0x%lx\n", vs, w, acc, col, dep, sten, aux, rid, dm);
        }
        CGLDestroyPixelFormat(pf);
    }
    return 0;
}
