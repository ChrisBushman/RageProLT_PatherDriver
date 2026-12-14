/* gld_glue.c - library lifecycle entry points OpenGL.framework calls at load/unload. */
#include "gld.h"
#include <IOKit/IOKitLib.h>
#include <CoreFoundation/CoreFoundation.h>

/* The framework's interface pointers, saved for later gld* use. */
void *g_gld_iface = 0;

/* gldInitializeLibrary: the framework passes its interface pointers (r3..r7) and
 * expects the first one RETURNED as the success signal (the reference saves them
 * and returns arg1).  Our earlier `return 0` made the framework treat init as
 * failed and never call gldGetRendererInfo.  Passthrough. */
/* Which displays this renderer drives.  GLEngine's gliInitializeLibrary(acceleratorPorts, flags, count, 0, 0) -- as WindowServer's compositor and CGL call it -- hands the same five words on to us:
 * an array of one accelerator service port per display, in the order of the display-mask bits (bit i of every mask the framework later passes to gldGetRendererInfo / expects in a pixel-format
 * node's display-mask word refers to element i), the matching flag bytes, and the count.  We pick out the entries that belong to our device.  Only IOKit property reads happen here: gldInitializeLibrary
 * runs inside WindowServer, where any CoreGraphics display call would message WindowServer from its own only service thread (deadlock).  0 = unknown (the arguments were not that array). */
uint32_t g_gld_display_mask = 0;
static int accel_is_ours(io_service_t s)
{
    int level, hit = 0; io_service_t cur = s;
    for (level = 0; level < 4 && cur && !hit; level++) {
        static const char *keys[] = { "IOGLBundleName", "IOAccelTypes" };
        int k;
        for (k = 0; k < 2 && !hit; k++) {
            CFStringRef key = CFStringCreateWithCString(kCFAllocatorDefault, keys[k], kCFStringEncodingASCII);
            CFTypeRef t = key ? IORegistryEntryCreateCFProperty(cur, key, kCFAllocatorDefault, 0) : NULL;
            if (t) { if (CFGetTypeID(t) == CFStringGetTypeID()) hit = CFStringFind((CFStringRef)t, CFSTR("ATIRagePro"), 0).location != kCFNotFound; CFRelease(t); }
            if (key) CFRelease(key);
        }
        if (!hit) {
            io_service_t parent = 0;
            int ok = IORegistryEntryGetParentEntry(cur, kIOServicePlane, &parent) == KERN_SUCCESS;
            if (cur != s) IOObjectRelease(cur);
            cur = ok ? parent : 0;
        }
    }
    if (cur && cur != s) IOObjectRelease(cur);
    return hit;
}
void *gldInitializeLibrary(void *iface, void *a2, void *a3, void *a4, void *a5)
{
    uintptr_t n = (uintptr_t)a3;
    g_gld_iface = iface;
    if (iface && n >= 1 && n <= 16) {            /* anything else is not the accelerator-port array (a count is small, a pointer is not) */
        const uint32_t *ports = (const uint32_t *)iface; uint32_t m = 0, i;
        for (i = 0; i < n; i++) if (ports[i] && accel_is_ours((io_service_t)ports[i])) m |= 1u << i;
        g_gld_display_mask = m;
    }
    (void)a2; (void)a4; (void)a5;
    return iface;   /* non-null = success, matching the reference */
}

void gldTerminateLibrary(void) { }
