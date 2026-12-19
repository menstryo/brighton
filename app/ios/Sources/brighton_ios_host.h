#ifndef BRIGHTON_IOS_HOST_H
#define BRIGHTON_IOS_HOST_H
/* the iPhone/iPad host of Brighton: one guest session on a thread of its own, its frames for the view and the
   touches and buttons from it. The same loop as tools/desktop/main.c, with the frames kept in memory instead of
   written to a pipe */
#include <stddef.h>
#include <stdint.h>

enum { BRIGHTON_HOST_IDLE = 0, BRIGHTON_HOST_RUNNING = 1, BRIGHTON_HOST_ENDED = 2, BRIGHTON_HOST_FAILED = 3 };

/* starts the guest in `directory` (kernel.macho, tree.bin, disk.hfs) with `memory_mib` of RAM. 0 when the thread
   is running, otherwise the reason is in error */
int brighton_host_start(const char *directory, uint32_t memory_mib, char *error, size_t capacity);
/* asks the guest to stop; the session flushes its disk and ends */
void brighton_host_stop(void);
/* BRIGHTON_HOST_*, the error once it failed */
int brighton_host_state(char *error, size_t capacity);
/* copies the newest frame as RGBA, top row first, when its serial differs from *serial. 1 copied, 0 nothing new,
   -1 the capacity is too small (width and height then say what is needed) */
int brighton_host_frame(uint8_t *pixels, size_t capacity, uint32_t *width, uint32_t *height, uint64_t *serial);
/* kinds as brighton_session_input: 0/1/2 touch begin/move/end in panel pixels, 3/4/5/6 home/power/volume
   up/down with pressed 1 then 0 */
void brighton_host_input(int kind, double x, double y, int pressed);
/* the panel's portrait size, 0 before the session exists */
void brighton_host_panel(uint32_t *width, uint32_t *height);
/* instructions per second over the last second, and whether translated code runs (1) or the interpreter (0) */
void brighton_host_speed(double *mips, int *jit);

#endif
