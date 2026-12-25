/* Ring-3 test program (M3/M4), embedded in the kernel image and
 * loaded by the minimal ELF loader in kernel/process.c. One binary,
 * modes selected by the entry argument (see testprog.h). */
#include <stdint.h>
#include "libtushi.h"
#include "testprog.h"

static uint8_t g_data[8192]; /* .bss: same VA in every process */

static void put_u64(char *buf, uint64_t *pos, uint64_t v)
{
    char tmp[20];
    int i = 0;
    if (!v)
        tmp[i++] = '0';
    while (v) {
        tmp[i++] = (char)('0' + v % 10);
        v /= 10;
    }
    while (i)
        buf[(*pos)++] = tmp[--i];
    buf[*pos] = '\0';
}

static int mode_hello(void)
{
    char buf[64];
    uint64_t pos = 0;
    const char *s = "USER-HELLO pid=";
    while (*s)
        buf[pos++] = *s++;
    put_u64(buf, &pos, (uint64_t)u_getpid());
    buf[pos++] = '\n';
    buf[pos] = '\0';
    u_write(buf);
    return 42;
}

static int mode_ping(int64_t pong_pid)
{
    for (uint64_t i = 0; i < 100; i++) {
        uint64_t payload = i * 2654435761ULL + 7;
        if (u_ipc_send(pong_pid, &payload, sizeof(payload)) != 0)
            return 1;
        tushi_ipc_msg_t msg;
        int64_t sender = u_ipc_recv(&msg);
        if (sender != pong_pid || msg.len != sizeof(payload))
            return 2;
        uint64_t got;
        uint8_t *g = (uint8_t *)&got;
        for (int k = 0; k < 8; k++)
            g[k] = msg.data[k];
        if (got != (payload ^ 0xA5A5A5A5A5A5A5A5ULL))
            return 3;
    }
    u_write("IPC-PINGPONG-OK\n");
    return 0;
}

static int mode_pong(void)
{
    for (int i = 0; i < 100; i++) {
        tushi_ipc_msg_t msg;
        int64_t sender = u_ipc_recv(&msg);
        if (sender < 0 || msg.len != 8)
            return 1;
        uint64_t payload;
        uint8_t *g = (uint8_t *)&payload;
        for (int k = 0; k < 8; k++)
            g[k] = msg.data[k];
        payload ^= 0xA5A5A5A5A5A5A5A5ULL;
        if (u_ipc_send(sender, &payload, sizeof(payload)) != 0)
            return 2;
    }
    return 0;
}

static int mode_hostile(void)
{
    int bad = 0;
    /* Invalid syscall number. */
    if (sys3(999, 0, 0, 0) != -TUSHI_ENOSYS)
        bad++;
    /* Write from a kernel address. */
    if (sys3(TUSHI_SYS_WRITE, 1, 0xFFFFFFFF80000000ULL, 16) !=
        -TUSHI_EFAULT)
        bad++;
    /* Write from unmapped user VA. */
    if (sys3(TUSHI_SYS_WRITE, 1, 0x0000400000000000ULL, 16) !=
        -TUSHI_EFAULT)
        bad++;
    /* Range wrapping past the user limit. */
    if (sys3(TUSHI_SYS_WRITE, 1, 0x00007FFFFFFFFFF0ULL, 0x100) !=
        -TUSHI_EFAULT)
        bad++;
    /* Absurd length. */
    if (sys3(TUSHI_SYS_WRITE, 1, (uint64_t)(uintptr_t)g_data,
             0xFFFFFFFFULL) != -TUSHI_EINVAL)
        bad++;
    /* IPC to a nonexistent pid. */
    if (u_ipc_send(9999, g_data, 8) != -TUSHI_ESRCH)
        bad++;
    /* IPC recv into a kernel address: must error, not block. */
    if (sys3(TUSHI_SYS_IPC_RECV, 0xFFFFFFFF80000000ULL, 0, 0) !=
        -TUSHI_EFAULT)
        bad++;
    /* Write to a read-only page (own .text) via IPC recv target is
     * covered above; also try open with a kernel path pointer. */
    if (sys3(TUSHI_SYS_OPEN, 0xFFFFFFFF80000000ULL, 0, 0) >= 0)
        bad++;
    if (bad) {
        u_write("HOSTILE-FAIL\n");
        return bad;
    }
    u_write("HOSTILE-OK\n");
    return 0;
}

static int mode_data(uint64_t pattern)
{
    for (uint64_t i = 0; i < sizeof(g_data); i++)
        g_data[i] = (uint8_t)(pattern + i);
    u_sleep(25); /* let the twin process scribble its own copy */
    for (uint64_t i = 0; i < sizeof(g_data); i++)
        if (g_data[i] != (uint8_t)(pattern + i))
            return 1;
    char buf[32];
    uint64_t pos = 0;
    const char *s = "DATA-OK-";
    while (*s)
        buf[pos++] = *s++;
    put_u64(buf, &pos, pattern);
    buf[pos++] = '\n';
    buf[pos] = '\0';
    u_write(buf);
    return 0;
}

static int mode_file(void)
{
    /* M4: create/write/read/seek/close through the VFS syscalls. */
    const char *path = "/home/.tushi-selftest-user.txt";
    int64_t fd = sys3(TUSHI_SYS_OPEN, (uint64_t)(uintptr_t)path, 1, 0);
    if (fd < 0)
        return 1;
    const char *content = "hello from ring3 file\n";
    uint64_t len = ustrlen(content);
    if (sys3(TUSHI_SYS_WRITE, (uint64_t)fd,
             (uint64_t)(uintptr_t)content, len) != (int64_t)len)
        return 2;
    if (sys3(TUSHI_SYS_SEEK, (uint64_t)fd, 0, 0) != 0)
        return 3;
    char buf[64];
    int64_t n = sys3(TUSHI_SYS_READ, (uint64_t)fd,
                     (uint64_t)(uintptr_t)buf, sizeof(buf) - 1);
    if (n != (int64_t)len)
        return 4;
    for (uint64_t i = 0; i < len; i++)
        if (buf[i] != content[i])
            return 5;
    if (sys3(TUSHI_SYS_CLOSE, (uint64_t)fd, 0, 0) != 0)
        return 6;
    u_write("FILE-RING3-OK\n");
    return 0;
}

void _start(uint64_t arg)
{
    uint64_t mode = arg & 0xff;
    uint64_t param = arg >> 8;
    int code;
    switch (mode) {
    case TP_HELLO:
        code = mode_hello();
        break;
    case TP_IPC_PING:
        code = mode_ping((int64_t)param);
        break;
    case TP_IPC_PONG:
        code = mode_pong();
        break;
    case TP_FAULT_KERNEL: {
        volatile uint64_t *p = (volatile uint64_t *)0xFFFFFFFF80000000ULL;
        (void)*p;
        code = 99;
        break;
    }
    case TP_FAULT_UNMAPPED: {
        volatile uint64_t *p = (volatile uint64_t *)0x0000400000000000ULL;
        (void)*p;
        code = 99;
        break;
    }
    case TP_FAULT_DIV0:
        __asm__ volatile("xor %%edx, %%edx\n\t"
                         "mov $1, %%eax\n\t"
                         "xor %%ecx, %%ecx\n\t"
                         "div %%ecx\n\t" ::: "eax", "ecx", "edx");
        code = 99;
        break;
    case TP_FAULT_NX: {
        uint8_t code_bytes[1] = {0xc3}; /* ret, on the NX stack */
        ((void (*)(void))(uintptr_t)code_bytes)();
        code = 99;
        break;
    }
    case TP_HOSTILE:
        code = mode_hostile();
        break;
    case TP_DATA:
        code = mode_data(param);
        break;
    case TP_FPU: {
        uint64_t pattern = 0xA500000000000000ULL | param;
        code = 0;
        for (int i = 0; i < 20; i++) {
            __asm__ volatile("movq %0, %%xmm0" : : "r"(pattern));
            __asm__ volatile("movq %0, %%xmm1" : : "r"(~pattern));
            u_sleep(2);
            uint64_t a, b;
            __asm__ volatile("movq %%xmm0, %0" : "=r"(a));
            __asm__ volatile("movq %%xmm1, %0" : "=r"(b));
            if (a != pattern || b != ~pattern) {
                code = 90;
                break;
            }
        }
        if (code == 0) {
            char line[16];
            uint64_t pos = 0;
            const char *p = "FPU-OK-";
            while (*p)
                line[pos++] = *p++;
            put_u64(line, &pos, param);
            line[pos++] = '\n';
            line[pos] = '\0';
            u_write(line);
        }
        break;
    }
    case TP_SLEEP_EXIT:
        u_sleep(60);
        code = 7;
        break;
    case TP_IPC_FILL: {
        char data[8] = { 'f', 'i', 'l', 'l', 0, 0, 0, 0 };
        code = 92; /* never got ESRCH: hung or misdelivered */
        for (int i = 0; i < 20; i++) {
            int64_t rc = u_ipc_send((int64_t)param, data, 4);
            if (rc == -TUSHI_ESRCH) {
                u_write("IPC-FILL-OK\n");
                code = 0;
                break;
            }
            if (rc != 0) {
                code = 91;
                break;
            }
        }
        break;
    }
    case TP_FILE:
        code = mode_file();
        break;
    default:
        code = 98;
        break;
    }
    u_exit(code);
}
