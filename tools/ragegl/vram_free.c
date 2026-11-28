/* vram_free: count how much VRAM the allocator can still hand out (allocates 256 KB blocks until refused, frees them all) */
#include "ragegl.h"
#include <stdio.h>
int main(void)
{
    ragegl_t c; uint32_t gen, feat, end, fl, off[64]; int n = 0, i;
    if (ragegl_open(&c)) { printf("open failed\n"); return 1; }
    RGL_CALL(RAGE_GL_INFO, 0, 4, &gen, &feat, &end, &fl);
    printf("usable VRAM end 0x%x (%u KB)\n", end, end / 1024);
    while (n < 64 && !ragegl_alloc(c, 256 * 1024, 4096, &off[n])) n++;
    printf("allocatable: %d x 256 KB = %d KB\n", n, n * 256);
    for (i = 0; i < n; i++) ragegl_free(c, off[i]);
    ragegl_close(c);
    return 0;
}
