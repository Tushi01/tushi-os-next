/* Fixed-size IPC mailbox ring buffer. Pure logic, host-testable;
 * blocking/wakeup lives in the scheduler layer. */
#ifndef TUSHI_KERNEL_IPC_RING_H
#define TUSHI_KERNEL_IPC_RING_H

#include <stdint.h>
#include "tushi/syscall.h"

#define IPC_RING_CAP 8

typedef struct {
    tushi_ipc_msg_t msgs[IPC_RING_CAP];
    uint32_t head; /* next pop */
    uint32_t tail; /* next push */
    uint32_t count;
} ipc_ring_t;

static inline void ipc_ring_init(ipc_ring_t *r)
{
    r->head = r->tail = r->count = 0;
}

/* 0 ok, -1 full. */
static inline int ipc_ring_push(ipc_ring_t *r, const tushi_ipc_msg_t *m)
{
    if (r->count >= IPC_RING_CAP)
        return -1;
    r->msgs[r->tail] = *m;
    r->tail = (r->tail + 1) % IPC_RING_CAP;
    r->count++;
    return 0;
}

/* 0 ok, -1 empty. */
static inline int ipc_ring_pop(ipc_ring_t *r, tushi_ipc_msg_t *out)
{
    if (r->count == 0)
        return -1;
    *out = r->msgs[r->head];
    r->head = (r->head + 1) % IPC_RING_CAP;
    r->count--;
    return 0;
}

#endif
