/* Tushi OS NEXT native syscall ABI (ADR-007).
 *
 * Entry: SYSCALL instruction. rax = number, args in rdi, rsi, rdx,
 * r10, r8, r9 (Linux-like register assignment so the future Linux
 * compat layer is a thin translation). Return in rax: >= 0 success,
 * negative TUSHI_E* error. rcx (return RIP) and r11 (RFLAGS) are
 * clobbered by the CPU; every other register is preserved.
 *
 * Pointers are user virtual addresses, validated and copied by the
 * kernel (copy_from_user/copy_to_user); a bad pointer is an error,
 * never a kernel fault. Maximum single transfer: 64 KiB.
 */
#ifndef TUSHI_SYSCALL_H
#define TUSHI_SYSCALL_H

#include <stdint.h>

#define TUSHI_SYS_WRITE   0 /* (fd, buf, len) -> bytes written */
#define TUSHI_SYS_EXIT    1 /* (code) -> noreturn */
#define TUSHI_SYS_GETPID  2 /* () -> pid */
#define TUSHI_SYS_YIELD   3 /* () -> 0 */
#define TUSHI_SYS_SLEEP   4 /* (ticks) -> 0; 100 ticks = 1 s */
#define TUSHI_SYS_IPC_SEND 5 /* (pid, buf, len<=56) -> 0, blocks if full */
#define TUSHI_SYS_IPC_RECV 6 /* (buf64) -> sender pid, blocks if empty */
#define TUSHI_SYS_OPEN    7 /* (path, flags) -> fd (M4) */
#define TUSHI_SYS_READ    8 /* (fd, buf, len) -> bytes read (M4) */
#define TUSHI_SYS_CLOSE   9 /* (fd) -> 0 (M4) */
#define TUSHI_SYS_SEEK    10 /* (fd, offset, whence) -> new offset (M4) */
#define TUSHI_SYS_STAT    11 /* (path, buf) -> 0 (M4) */
#define TUSHI_SYS_LISTDIR 12 /* (path, buf, len) -> bytes (M4) */
#define TUSHI_SYS_SPAWN   13 /* (path, argv_blob, blob_len) -> pid (M5) */
#define TUSHI_SYS_WAIT    14 /* (pid, status_ptr) -> 0 (M5) */
#define TUSHI_SYS_MMAP    15 /* (len, prot) -> addr, anon (M5) */
#define TUSHI_SYS_MUNMAP  16 /* (addr, len) -> 0 (M5) */
#define TUSHI_SYS_TICKS   17 /* () -> PIT ticks since boot (M5) */
#define TUSHI_SYS_CHMOD   18 /* (path, perms) -> 0 (M5) */
#define TUSHI_SYS_MKDIR   19 /* (path) -> 0 (M5) */
#define TUSHI_SYS_UNLINK  20 /* (path) -> 0 (M5) */
#define TUSHI_SYS_GETUID  21 /* () -> uid (M5) */
#define TUSHI_SYS_SETUID  22 /* (uid) -> 0, root only (M5) */
#define TUSHI_SYS_FB_CLAIM 23 /* (out tushi_fb_info_t) -> 0 (M7) */
#define TUSHI_SYS_FB_OWNER 24 /* () -> display server pid or 0 (M7) */
#define TUSHI_SYS_INPUT_READ 25 /* (out event, timeout_ticks) -> 1/0 (M7) */
#define TUSHI_SYS_SHM_CREATE 26 /* (len, out tushi_shm_info_t) -> id (M7) */
#define TUSHI_SYS_SHM_MAP   27 /* (id, out tushi_shm_info_t) -> 0 (M7) */
#define TUSHI_SYS_SHM_UNMAP 28 /* (addr) -> 0 (M7) */
#define TUSHI_SYS_PROC_LIST 29 /* (buf, max) -> count (M7) */
#define TUSHI_SYS_TIME      30 /* (out tushi_time_t) -> 0, RTC (M7) */
#define TUSHI_SYS_IPC_RECV_TMO 31 /* (buf64, timeout) -> sender/0 (M7) */
#define TUSHI_SYS_WAIT_NOHANG 32 /* (pid, status) -> 1 reaped/0 (M7) */
#define TUSHI_SYS_SYSINFO   33 /* (out tushi_sysinfo_t) -> 0 (M7) */
#define TUSHI_SYS_IPC_TRYSEND 34 /* (pid, buf, len) -> 0/-EAGAIN (M7) */
#define TUSHI_SYS_SHM_MAP_FOR 35 /* (id, expected_owner_pid, out) -> 0:
                                    display server maps a client's
                                    surface only if that client really
                                    created it (M7 review fix) */
#define TUSHI_SYS_NET_INFO  36 /* (out tushi_net_info_t) -> 0 (M9) */
#define TUSHI_SYS_NET_PING  37 /* (ipv4 host-order) -> 0/-EIO (M9) */
#define TUSHI_SYS_DISK_INFO 38 /* (index, out tushi_disk_info_t) (M10) */
#define TUSHI_SYS_DISK_READ 39 /* (index, lba, buf, sectors) root (M10) */
#define TUSHI_SYS_DISK_WRITE 40 /* (index, lba, buf, sectors) root (M10) */
#define TUSHI_SYS_GETGID  41 /* () -> gid (M11) */
#define TUSHI_SYS_SETGID  42 /* (gid) -> 0, root only (M11) */
#define TUSHI_SYS_SPAWN_EX 43 /* (path, argv_blob, blob_len,
                                 tushi_spawn_cred_t*) -> pid (M11):
                                 explicit child uid/gid/caps; only a
                                 root parent may differ from itself
                                 or grant capabilities */
#define TUSHI_SYS_GETCAPS 44 /* () -> capability mask (M11) */
#define TUSHI_SYS_HWINFO  45 /* (out tushi_hwinfo_t) -> 0 (M11 fase 4):
                                CPU/RAM/ACPI/PCI hardware report */

/* Windows compat runtime services (M11 fase 5): implemented by the
 * kernel loader registry, called only by our kernel32.dll.
 * WIN_LOAD_LIBRARY(name_ptr, out tushi_win_module_info_t) -> base
 * WIN_FREE_LIBRARY(base, phase, out) phase 0=prepare 1=commit
 * WIN_GET_MODULE(name_ptr_or_0, out) -> base
 * WIN_GET_PROC(base, name_ptr_or_ordinal, out_addr) -> 0
 * WIN_CREATE_THREAD(start, param, out_tid) -> handle(tid)
 * WIN_WAIT_THREAD(tid, timeout_ticks, out_code) -> 1 done/0 timeout
 * WIN_EXIT_THREAD(code) noreturn; WIN_GET_TID() -> tid */
#define TUSHI_SYS_WIN_LOAD_LIBRARY 46
#define TUSHI_SYS_WIN_FREE_LIBRARY 47
#define TUSHI_SYS_WIN_GET_MODULE   48
#define TUSHI_SYS_WIN_GET_PROC     49
#define TUSHI_SYS_WIN_CREATE_THREAD 50
#define TUSHI_SYS_WIN_WAIT_THREAD  51
#define TUSHI_SYS_WIN_EXIT_THREAD  52
#define TUSHI_SYS_WIN_GET_TID      53
typedef struct {
    uint64_t base;
    uint64_t entry;       /* DllMain VA, 0 if none */
    uint64_t tls_callbacks; /* VA of callback array, 0 if none */
    uint32_t newly_loaded;
    uint32_t refcount;
} tushi_win_module_info_t;

/* Capabilities (M11, ADR-010): granted explicitly at spawn by
 * init/root only, never inherited by ordinary spawn, never
 * delegable by a non-root parent. uid 0 implicitly holds all. */
#define TUSHI_CAP_DISPLAY (1u << 0) /* fb_claim + input_read + shm_map_for */
#define TUSHI_CAP_DISK    (1u << 1) /* raw disk info/read/write */
#define TUSHI_CAP_NET_RAW (1u << 2) /* ICMP ping (raw network) */
#define TUSHI_CAP_ALL     (TUSHI_CAP_DISPLAY | TUSHI_CAP_DISK | \
                           TUSHI_CAP_NET_RAW)

typedef struct {
    uint32_t uid;
    uint32_t gid;
    uint32_t caps;
    uint32_t reserved;
} tushi_spawn_cred_t;

#define TUSHI_EINVAL 1
#define TUSHI_EFAULT 2
#define TUSHI_ENOSYS 3
#define TUSHI_ESRCH  4
#define TUSHI_ENOENT 5
#define TUSHI_EEXIST 6
#define TUSHI_ENOSPC 7
#define TUSHI_EBADF  8
#define TUSHI_EISDIR 9
#define TUSHI_ENOTDIR 10
#define TUSHI_EIO    11
#define TUSHI_ENOMEM 12
#define TUSHI_ENOTEMPTY 13
#define TUSHI_EROFS  14
#define TUSHI_EACCES 15
#define TUSHI_ENOEXEC 16
#define TUSHI_EPERM  17
#define TUSHI_ENOTTY 18
#define TUSHI_EAGAIN 19
#define TUSHI_EPIPE 20
#define TUSHI_EINTR 21
#define TUSHI_ESPIPE 22
#define TUSHI_EMFILE 23 /* fd table / RLIMIT_NOFILE full (M13) */
#define TUSHI_ELOOP  24 /* symlink loop (M14) */
#define TUSHI_ENODEV 25 /* not a mappable device/file (M16) */

#define TUSHI_IPC_DATA_MAX 56
#define TUSHI_IPC_MSG_SIZE 64
/* IPC message as copied to user by IPC_RECV. */
typedef struct {
    int64_t sender;
    uint64_t len;
    uint8_t data[TUSHI_IPC_DATA_MAX];
} tushi_ipc_msg_t;

#define TUSHI_OPEN_CREATE 1
#define TUSHI_OPEN_TRUNC  2
/* Access mode (M5): default (neither bit) is read+write for M4
 * compatibility; WRITE_ONLY needs only the write permission bit,
 * READ_ONLY only the read bit. Both bits together is EINVAL. */
#define TUSHI_OPEN_WRITE_ONLY 4
#define TUSHI_OPEN_READ_ONLY  8
#define TUSHI_OPEN_APPEND     16 /* seek-to-end on every write */
#define TUSHI_OPEN_NOFOLLOW   32 /* final symlink: ELOOP (M14) */

/* mmap protection bits (M5). W+X together is refused (W^X). */
#define TUSHI_PROT_READ  1
#define TUSHI_PROT_WRITE 2
#define TUSHI_PROT_EXEC  4

/* Spawn argv blob (M5): NUL-separated strings, argv[0] first,
 * terminated by an empty string. Bounded so the kernel copies it
 * into a fixed buffer. Environment is inherited as a fixed minimal
 * set by the kernel in M5 (PATH=/bin, TERM=serial, HOME=/). */
#define TUSHI_SPAWN_BLOB_MAX 512
#define TUSHI_SPAWN_ARGC_MAX 8
#define TUSHI_SEEK_SET 0
#define TUSHI_SEEK_CUR 1
#define TUSHI_SEEK_END 2

/* File types (M14): regular/dir/symlink/char device. */
#define TUSHI_TYPE_REG  1u
#define TUSHI_TYPE_DIR  2u
#define TUSHI_TYPE_LINK 3u
#define TUSHI_TYPE_CHAR 4u
typedef struct {
    uint64_t size;
    uint64_t inode;
    uint32_t is_dir;
    uint32_t perms; /* low 12 bits incl. sticky (M14) */
    uint32_t owner_uid;
    uint32_t owner_gid;
    uint32_t type;  /* TUSHI_TYPE_* (M14) */
    uint32_t rdev;  /* makedev(major,minor) for char devs, else 0 */
    /* Real timestamps (epoch on pre-timestamp TushiFS images;
     * virtual /proc//dev report the current realtime). */
    int64_t atime_sec;
    uint32_t atime_nsec;
    int64_t mtime_sec;
    uint32_t mtime_nsec;
    int64_t ctime_sec;
    uint32_t ctime_nsec;
} tushi_stat_t;

/* ---- M7 display / input / shared memory ---- */
/* Framebuffer handed to the single display-server process that
 * claims it (FB_CLAIM is exclusive; released on process exit).
 * addr is a user VA mapping of the GOP framebuffer, write-combining,
 * NX. Pixels are 32-bit; format is TUSHI_PIXEL_* from boot_info.h. */
typedef struct {
    uint64_t addr;
    uint32_t width, height, stride, format;
    uint32_t reserved;
} tushi_fb_info_t;

#define TUSHI_EV_KEY_DOWN 1
#define TUSHI_EV_KEY_UP   2
#define TUSHI_EV_MOUSE_MOVE 3
#define TUSHI_EV_MOUSE_BUTTON 4
/* Key codes: printable ASCII for text keys; specials below. */
#define TUSHI_KEY_ESC 27
#define TUSHI_KEY_BACKSPACE 8
#define TUSHI_KEY_TAB 9
#define TUSHI_KEY_ENTER 13
#define TUSHI_KEY_UP 1001
#define TUSHI_KEY_DOWN 1002
#define TUSHI_KEY_LEFT 1003
#define TUSHI_KEY_RIGHT 1004
#define TUSHI_KEY_HOME 1005
#define TUSHI_KEY_END 1006
#define TUSHI_KEY_DELETE 1007
#define TUSHI_KEY_F1 1011 /* F1..F12 = 1011..1022 */
#define TUSHI_MOD_SHIFT 1
#define TUSHI_MOD_CTRL 2
#define TUSHI_MOD_ALT 4
#define TUSHI_MOD_CAPS 8
typedef struct {
    uint32_t type;    /* TUSHI_EV_* */
    int32_t code;     /* key code, or button index 0=left 1=right 2=mid */
    int32_t x, y;     /* mouse position (clamped to framebuffer) */
    uint32_t buttons; /* bit0 left, bit1 right, bit2 middle */
    uint32_t mods;    /* TUSHI_MOD_* */
    uint64_t tick;    /* PIT tick when the event was queued */
} tushi_input_event_t;

typedef struct {
    uint64_t addr; /* user VA of the mapping */
    uint64_t size; /* bytes (page-rounded by the kernel) */
    int64_t id;    /* shared-memory object id */
} tushi_shm_info_t;

#define TUSHI_PROC_FLAG_SESSION_LEADER 1u /* spawned directly by init */
#define TUSHI_PROC_FLAG_ORPHANED 2u /* reparented to init after parent death */
typedef struct {
    int32_t pid, parent_pid;
    uint32_t state; /* 1 runnable 2 running 3 sleeping 4 blocked 5 zombie */
    uint32_t is_user, personality, uid, gid, caps;
    uint32_t flags; /* TUSHI_PROC_FLAG_* */
    uint64_t cpu_ticks, syscall_count;
    char name[16];
} tushi_proc_info_t;

typedef struct {
    uint32_t year, month, day, hour, minute, second;
    uint64_t ticks; /* PIT ticks since boot */
} tushi_time_t;

typedef struct {
    uint64_t ram_mib, free_mib, ticks, total_syscalls;
    uint32_t fb_width, fb_height, task_count, reserved;
} tushi_sysinfo_t;

/* M9 network state. IPv4 fields are host byte order
 * (10.0.2.15 == 0x0A00020F); ip == 0 means no lease/link. */
typedef struct {
    uint8_t mac[6];
    uint16_t link_up;
    uint32_t ip, gateway, dns, netmask;
    uint64_t rx_packets, tx_packets;
} tushi_net_info_t;

/* M10 raw disk access (installer/updater: uid 0 or CAP_DISK).
 * index counts registered disks (virtio-blk + AHCI); is_root marks
 * the mounted root. */
typedef struct {
    uint64_t sectors;
    uint32_t index;
    uint32_t is_root;
    uint64_t esp_lba;     /* ESP partition on this disk, 0 if none */
    uint64_t esp_sectors;
} tushi_disk_info_t;
#define TUSHI_DISK_MAX_SECTORS 128u /* per syscall, 64 KiB cap */

/* Hardware report (M11 fase 4). driver is the kernel driver that
 * binds the device, or "none"/"*-planned" honestly. */
#define TUSHI_HWINFO_PCI_MAX 24
typedef struct {
    uint16_t vendor, device;
    uint8_t bus, dev, fn, class_code, subclass, prog_if, irq_line;
    uint8_t reserved;
    char driver[16];
} tushi_hw_pci_t;
typedef struct {
    char cpu_vendor[16];
    char cpu_brand[64];
    uint32_t cpu_family, cpu_model, cpu_stepping;
    uint32_t cpus_present, cpus_online;
    uint32_t apic_mode; /* 1 = LAPIC+IOAPIC, 0 = PIC+PIT fallback */
    uint32_t ioapic_count, acpi_tables;
    uint64_t ram_mib, free_mib;
    uint32_t fb_width, fb_height;
    uint32_t pci_count; /* entries valid in pci[] */
    uint32_t pci_total; /* devices found (may exceed pci_count) */
    tushi_hw_pci_t pci[TUSHI_HWINFO_PCI_MAX];
} tushi_hwinfo_t;

#define TUSHI_USER_LIMIT 0x0000800000000000ULL
#define TUSHI_SYSCALL_MAX_TRANSFER 65536ULL

/* Pure range check (host-testable): [addr, addr+len) must lie fully
 * in canonical user space without wrapping. len 0 is always valid. */
static inline int tushi_user_range_ok(uint64_t addr, uint64_t len)
{
    if (len == 0)
        return 1;
    if (addr >= TUSHI_USER_LIMIT)
        return 0;
    if (len > TUSHI_USER_LIMIT - addr)
        return 0;
    return 1;
}

#endif /* TUSHI_SYSCALL_H */
