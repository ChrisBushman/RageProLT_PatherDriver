/* tools/ragegl/vram_hog.c - pin VRAM so that nothing can be reclaimed: allocates plain (non-texture) blocks until only <leave_kb> KB are free, then holds them for <seconds>.
 * Used to test the P4 CPU fallback with a real out-of-VRAM condition (docs/re-notes/qe-vram-reclaim-design.md 3.4): run it, then run gl_suite / the GL tools in another shell.
 * Build/run on the Panther host: make -C tools/ragegl vram_hog; ./vram_hog 512 120 */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <IOKit/IOKitLib.h>
#include "rage_backend.h"
#include "rage_abi.h"
int main(int argc, char **argv)
{
    rgb_t A; uint32_t leave = (argc > 1 ? (uint32_t)atoi(argv[1]) : 4096u) * 1024u, secs = argc > 2 ? (uint32_t)atoi(argv[2]) : 60u, off, ep, n = 0, step = 256u * 1024u, held = 0, freed = 0;
    static uint32_t offs[4100], size[4100];
    if (rgb_open(&A)) { printf("cannot open a kernel GL client\n"); return 99; }
    while (step >= 4096u && n < 4096) {                               /* big blocks first, then smaller ones, until the allocator is exhausted */
        int rc = (int)IOConnectMethodScalarIScalarO(A.conn, RAGE_GL_ALLOC, 2, 2, step, 4096u, &off, &ep);
        if (rc) { step >>= 1; continue; }
        offs[n] = off; size[n] = step; n++; held += step;
    }
    while (n && freed < leave) {                                      /* give back `leave` bytes (the tool under test needs its own surfaces) */
        n--; if (IOConnectMethodScalarIScalarO(A.conn, RAGE_GL_FREE, 2, 0, offs[n], RAGE_EPOCH_ANY)) break;
        freed += size[n]; held -= size[n];
    }
    printf("hog: %u KB pinned, %u KB left free for the test process\n", held / 1024u, freed / 1024u);
    fflush(stdout); sleep(secs); return 0;
}
