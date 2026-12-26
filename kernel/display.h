/* Display/input/shared-memory syscalls (M7).
 *
 * The framebuffer is claimed exclusively by one ring-3 display
 * server; input events are readable only by that process. Shared
 * memory objects back window surfaces: the creator and the display
 * server may map them, nobody else. All state is released when a
 * process is reaped (display_process_exit). */
#ifndef TUSHI_KERNEL_DISPLAY_H
#define TUSHI_KERNEL_DISPLAY_H

#include <stdint.h>
#include "process.h"

void display_init(void);
int64_t sys_fb_claim(uint64_t user_out);
int64_t sys_fb_owner(void);
int64_t sys_input_read(uint64_t user_out, uint64_t timeout_ticks);
int64_t sys_shm_create(uint64_t len, uint64_t user_out);
int64_t sys_shm_map_for(uint64_t id, uint64_t expected_owner,
                        uint64_t user_out);
int64_t sys_shm_unmap(uint64_t addr);
/* Kernel-internal grant path for the Wayland bridge
 * (WAYLAND2): the display server hands a shm object to a
 * client as an SCM_RIGHTS memfd (keymap). sys_shm_ref takes a
 * reference and reports the object size; sys_shm_map_granted
 * maps it in the current task without the owner check. These
 * are NOT syscall-dispatched: the only caller is the memfd
 * mmap path for a slot the bridge marked granted after a
 * fragment from the framebuffer owner. */
int sys_shm_ref(int64_t id, uint64_t *size_out);
void sys_shm_unref(int64_t id);
int64_t sys_shm_map_granted(uint64_t id, uint64_t user_out);
int64_t sys_proc_list(uint64_t user_buf, uint64_t max);
int64_t sys_time(uint64_t user_out);
void sys_time_kernel(tushi_time_t *out); /* RTC into kernel buffer */
int64_t sys_sysinfo(uint64_t user_out);

/* Called from process_reap: release FB claim + shm references. */
void display_process_exit(process_t *p);

#endif /* TUSHI_KERNEL_DISPLAY_H */
