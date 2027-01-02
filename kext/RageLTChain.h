/* GL batches are chained into one bus-master stream instead of being started one by one with an engine-idle point between them (which made the
 * CPU wait for each).  A held chain is started by whatever next needs the engine (dmaWait: uploads, fills, presents, frees all go through it), when
 * the command buffer is full, or by an unchained submit. */
#ifndef RAGE_LT_CHAIN_H
#define RAGE_LT_CHAIN_H
#include <stdint.h>
/* A descriptor holds at most 4092 bytes (12-bit count), so the last word of every 4 KB page of a command buffer is left unused: one table entry per page.
 * Streams are counted in dwords as if contiguous; these give the byte offset of dword n and the bytes of buffer that n dwords span. */
#define CMD_AT(n)    (4u * ((n) + (n) / 1023u))
extern uint32_t g_ch_dw, g_ch_allow, g_ch_starting;     /* dwords held in command buffer fDmaCur (no terminator); set while a GL client batch is being submitted */
#endif
