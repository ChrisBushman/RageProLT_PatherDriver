/* tools/ragegl/ragecfg.c - ragecfg KEY VALUE: one RAGE_GL_CONFIG call (key 1: DMA submission 1 / PIO 0). */
#include <stdlib.h>
#include "ragegl.h"
int main(int argc, char **argv)
{
    ragegl_t c; kern_return_t kr;
    if (argc < 3 || ragegl_open(&c)) { printf("usage: ragecfg KEY VALUE (or cannot open)\n"); return 2; }
    kr = RGL_CALL(RAGE_GL_CONFIG, 2, 0, (uint32_t)strtoul(argv[1], 0, 0), (uint32_t)strtoul(argv[2], 0, 0));
    printf("config %s=%s -> 0x%x\n", argv[1], argv[2], (unsigned)kr);
    ragegl_close(c); return 0;
}
