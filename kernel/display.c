/* Display/input/shared-memory syscalls (M7). See display.h. */
#include <stddef.h>
#include "display.h"
#include "kernel.h"
#include "hal.h"
#include "log.h"
#include "pit.h"
#include "ps2.h"
#include "tushi/syscall.h"
#include "cred.h"

#define PAGE 4096ULL
#define SHM_MAX_OBJECTS 32
#define SHM_MAX_PAGES 2048 /* 8 MiB per surface */

typedef struct {
    int64_t id;        /* 0 = free slot */
    int owner_pid;
    uint64_t pages;
    uint64_t *frames;  /* kmalloc'd array of physical frames */
    int refs;          /* live mappings across processes */
} shm_obj_t;

static shm_obj_t g_shm[SHM_MAX_OBJECTS];
static int64_t g_next_shm_id = 1;
static int g_fb_owner_pid; /* 0 = unclaimed */
static mutex_t g_display_mutex;

static void display_lock_init(void)
{
    static int done;
    if (!done) {
        mutex_init(&g_display_mutex);
        done = 1;
    }
}
void display_init(void) { display_lock_init(); }

static shm_obj_t *shm_find(int64_t id)
{
    for (int i = 0; i < SHM_MAX_OBJECTS; i++)
        if (g_shm[i].id == id && id != 0)
            return &g_shm[i];
    return NULL;
}

static void shm_maybe_free(shm_obj_t *o)
{
    if (o->refs > 0)
        return;
    for (uint64_t i = 0; i < o->pages; i++)
        frame_free(o->frames[i]);
    kfree(o->frames);
    memset(o, 0, sizeof(*o));
}

/* Record a mapping in the process table. Caller holds the mutex. */
static int proc_record_shm(process_t *p, int64_t id, uint64_t va,
                           uint64_t pages)
{
    for (int i = 0; i < PROCESS_MAX_SHM; i++) {
        if (!p->shm_maps[i].va) {
            p->shm_maps[i].id = id;
            p->shm_maps[i].va = va;
            p->shm_maps[i].pages = pages;
            return 0;
        }
    }
    return -1;
}

int64_t sys_fb_claim(uint64_t user_out)
{
    display_lock_init();
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    /* Only a process explicitly granted CAP_DISPLAY by init at
     * spawn may claim the display (M11, ADR-010). Identity is the
     * capability in the task credentials, never the process name:
     * a binary copied or spawned as "desktop" gets EPERM. */
    {
        cred_t c = {t->uid, t->gid, t->caps};
        if (!cred_has_cap(&c, TUSHI_CAP_DISPLAY))
            return -TUSHI_EPERM;
    }
    if (!g_fb_ok)
        return -TUSHI_EIO;
    if (!user_range_writable(user_out, sizeof(tushi_fb_info_t)))
        return -TUSHI_EFAULT;
    mutex_lock(&g_display_mutex);
    if (g_fb_owner_pid != 0 && g_fb_owner_pid != t->id) {
        mutex_unlock(&g_display_mutex);
        return -TUSHI_EACCES; /* already claimed by display server */
    }
    process_t *p = t->proc;
    if (p->fb_va) { /* re-claim by owner: report existing mapping */
        tushi_fb_info_t info;
        memset(&info, 0, sizeof(info));
        info.addr = p->fb_va + (g_fb_phys & (PAGE - 1));
        info.width = g_fb.width;
        info.height = g_fb.height;
        info.stride = g_fb.stride;
        info.format = g_fb.format;
        mutex_unlock(&g_display_mutex);
        return copy_to_user(user_out, &info, sizeof(info)) == 0
                   ? 0 : -TUSHI_EFAULT;
    }
    uint64_t base = g_fb_phys & ~(PAGE - 1);
    uint64_t off = g_fb_phys - base;
    uint64_t pages = (off + g_fb_size + PAGE - 1) / PAGE;
    if (pages > 8192) {
        mutex_unlock(&g_display_mutex);
        return -TUSHI_EIO;
    }
    /* Frame list on the heap: FB pages are device memory, not PMM. */
    uint64_t *frames = kmalloc(pages * sizeof(uint64_t));
    if (!frames) {
        mutex_unlock(&g_display_mutex);
        return -TUSHI_ENOMEM;
    }
    for (uint64_t i = 0; i < pages; i++)
        frames[i] = base + i * PAGE;
    int64_t va = process_map_frames(frames, pages, VMM_PAT_PTE);
    kfree(frames);
    if (va < 0) {
        mutex_unlock(&g_display_mutex);
        return va;
    }
    p->fb_va = (uint64_t)va;
    p->fb_pages = pages;
    g_fb_owner_pid = t->id;
    klog(LOG_INFO, "display", "framebuffer claimed by pid=%u %ux%u",
         (uint64_t)t->id, (uint64_t)g_fb.width, (uint64_t)g_fb.height);
    tushi_fb_info_t info;
    memset(&info, 0, sizeof(info));
    info.addr = (uint64_t)va + off;
    info.width = g_fb.width;
    info.height = g_fb.height;
    info.stride = g_fb.stride;
    info.format = g_fb.format;
    mutex_unlock(&g_display_mutex);
    return copy_to_user(user_out, &info, sizeof(info)) == 0
               ? 0 : -TUSHI_EFAULT;
}

int64_t sys_fb_owner(void)
{
    return g_fb_owner_pid;
}

int64_t sys_input_read(uint64_t user_out, uint64_t timeout_ticks)
{
    task_t *t = task_current();
    cred_t c = {t->uid, t->gid, t->caps};
    if (!t->is_user || g_fb_owner_pid != t->id ||
        !cred_has_cap(&c, TUSHI_CAP_DISPLAY))
        return -TUSHI_EACCES; /* input belongs to the display server */
    if (!user_range_writable(user_out, sizeof(tushi_input_event_t)))
        return -TUSHI_EFAULT;
    if (timeout_ticks > 10000)
        timeout_ticks = 10000;
    uint64_t deadline = pit_ticks() + timeout_ticks;
    for (;;) {
        tushi_input_event_t ev;
        uint64_t flags = hal_read_rflags();
        hal_cli();
        int got = ps2_poll_event(&ev);
        if (flags & (1ULL << 9))
            hal_sti();
        if (got)
            return copy_to_user(user_out, &ev, sizeof(ev)) == 0
                       ? 1 : -TUSHI_EFAULT;
        if (pit_ticks() >= deadline)
            return 0;
        task_sleep(1); /* 10 ms poll; IRQ fills the ring meanwhile */
    }
}

int64_t sys_shm_create(uint64_t len, uint64_t user_out)
{
    display_lock_init();
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    if (len == 0 || len > SHM_MAX_PAGES * PAGE)
        return -TUSHI_EINVAL;
    if (!user_range_writable(user_out, sizeof(tushi_shm_info_t)))
        return -TUSHI_EFAULT;
    uint64_t pages = (len + PAGE - 1) / PAGE;
    mutex_lock(&g_display_mutex);
    /* Per-owner quota: one process cannot exhaust all objects. */
    int owned = 0;
    for (int i = 0; i < SHM_MAX_OBJECTS; i++)
        if (g_shm[i].id != 0 && g_shm[i].owner_pid == t->id)
            owned++;
    if (owned >= 8) {
        mutex_unlock(&g_display_mutex);
        return -TUSHI_ENOSPC;
    }
    shm_obj_t *o = NULL;
    for (int i = 0; i < SHM_MAX_OBJECTS; i++)
        if (g_shm[i].id == 0) {
            o = &g_shm[i];
            break;
        }
    if (!o) {
        mutex_unlock(&g_display_mutex);
        return -TUSHI_ENOSPC;
    }
    uint64_t *frames = kmalloc(pages * sizeof(uint64_t));
    if (!frames) {
        mutex_unlock(&g_display_mutex);
        return -TUSHI_ENOMEM;
    }
    uint64_t got = 0;
    for (; got < pages; got++) {
        frames[got] = frame_alloc_zero();
        if (!frames[got])
            break;
    }
    if (got < pages) {
        for (uint64_t i = 0; i < got; i++)
            frame_free(frames[i]);
        kfree(frames);
        mutex_unlock(&g_display_mutex);
        return -TUSHI_ENOMEM;
    }
    int64_t va = process_map_frames(frames, pages, 0);
    if (va < 0) {
        for (uint64_t i = 0; i < pages; i++)
            frame_free(frames[i]);
        kfree(frames);
        mutex_unlock(&g_display_mutex);
        return va;
    }
    o->id = g_next_shm_id++;
    o->owner_pid = t->id;
    o->pages = pages;
    o->frames = frames;
    o->refs = 1;
    if (proc_record_shm(t->proc, o->id, (uint64_t)va, pages) != 0) {
        process_unmap_frames((uint64_t)va, pages);
        o->refs = 0;
        shm_maybe_free(o);
        mutex_unlock(&g_display_mutex);
        return -TUSHI_ENOSPC;
    }
    tushi_shm_info_t info;
    info.addr = (uint64_t)va;
    info.size = pages * PAGE;
    info.id = o->id;
    mutex_unlock(&g_display_mutex);
    if (copy_to_user(user_out, &info, sizeof(info)) != 0)
        return -TUSHI_EFAULT;
    return info.id;
}

int64_t sys_shm_map_for(uint64_t id, uint64_t expected_owner,
                        uint64_t user_out)
{
    display_lock_init();
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    if (!user_range_writable(user_out, sizeof(tushi_shm_info_t)))
        return -TUSHI_EFAULT;
    mutex_lock(&g_display_mutex);
    shm_obj_t *o = shm_find((int64_t)id);
    if (!o) {
        mutex_unlock(&g_display_mutex);
        return -TUSHI_ENOENT;
    }
    /* Creator maps its own surface (expected_owner == 0). The
     * display server maps a client's surface only naming the
     * client pid it got the message from, and the kernel checks
     * that pid really created the object: a client cannot make
     * the desktop map someone else's surface by guessing ids. */
    if (expected_owner == 0) {
        if (o->owner_pid != t->id) {
            mutex_unlock(&g_display_mutex);
            return -TUSHI_EACCES;
        }
    } else {
        cred_t c = {t->uid, t->gid, t->caps};
        if (g_fb_owner_pid != t->id ||
            !cred_has_cap(&c, TUSHI_CAP_DISPLAY) ||
            o->owner_pid != (int)expected_owner) {
            mutex_unlock(&g_display_mutex);
            return -TUSHI_EACCES;
        }
    }
    int64_t va = process_map_frames(o->frames, o->pages, 0);
    if (va < 0) {
        mutex_unlock(&g_display_mutex);
        return va;
    }
    if (proc_record_shm(t->proc, o->id, (uint64_t)va, o->pages) != 0) {
        process_unmap_frames((uint64_t)va, o->pages);
        mutex_unlock(&g_display_mutex);
        return -TUSHI_ENOSPC;
    }
    o->refs++;
    tushi_shm_info_t info;
    info.addr = (uint64_t)va;
    info.size = o->pages * PAGE;
    info.id = o->id;
    mutex_unlock(&g_display_mutex);
    return copy_to_user(user_out, &info, sizeof(info)) == 0
               ? 0 : -TUSHI_EFAULT;
}

int sys_shm_ref(int64_t id, uint64_t *size_out)
{
    display_lock_init();
    mutex_lock(&g_display_mutex);
    shm_obj_t *o = shm_find(id);
    if (!o) {
        mutex_unlock(&g_display_mutex);
        return -1;
    }
    o->refs++;
    if (size_out)
        *size_out = o->pages * PAGE;
    mutex_unlock(&g_display_mutex);
    return 0;
}
void sys_shm_unref(int64_t id)
{
    display_lock_init();
    mutex_lock(&g_display_mutex);
    shm_obj_t *o = shm_find(id);
    if (o) {
        o->refs--;
        shm_maybe_free(o);
    }
    mutex_unlock(&g_display_mutex);
}
int64_t sys_shm_map_granted(uint64_t id, uint64_t user_out)
{
    display_lock_init();
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    if (!user_range_writable(user_out, sizeof(tushi_shm_info_t)))
        return -TUSHI_EFAULT;
    mutex_lock(&g_display_mutex);
    shm_obj_t *o = shm_find((int64_t)id);
    if (!o) {
        mutex_unlock(&g_display_mutex);
        return -TUSHI_ENOENT;
    }
    int64_t va = process_map_frames(o->frames, o->pages, 0);
    if (va < 0) {
        mutex_unlock(&g_display_mutex);
        return va;
    }
    if (proc_record_shm(t->proc, o->id, (uint64_t)va, o->pages) != 0) {
        process_unmap_frames((uint64_t)va, o->pages);
        mutex_unlock(&g_display_mutex);
        return -TUSHI_ENOSPC;
    }
    o->refs++;
    tushi_shm_info_t info;
    info.addr = (uint64_t)va;
    info.size = o->pages * PAGE;
    info.id = o->id;
    mutex_unlock(&g_display_mutex);
    return copy_to_user(user_out, &info, sizeof(info)) == 0
               ? 0 : -TUSHI_EFAULT;
}

int64_t sys_shm_unmap(uint64_t addr)
{
    display_lock_init();
    task_t *t = task_current();
    if (!t->is_user)
        return -TUSHI_EPERM;
    process_t *p = t->proc;
    mutex_lock(&g_display_mutex);
    for (int i = 0; i < PROCESS_MAX_SHM; i++) {
        if (p->shm_maps[i].va == addr && addr != 0) {
            int64_t id = p->shm_maps[i].id;
            uint64_t pages = p->shm_maps[i].pages;
            p->shm_maps[i].va = 0;
            p->shm_maps[i].id = 0;
            p->shm_maps[i].pages = 0;
            process_unmap_frames(addr, pages);
            shm_obj_t *o = shm_find(id);
            if (o) {
                o->refs--;
                shm_maybe_free(o);
            }
            mutex_unlock(&g_display_mutex);
            return 0;
        }
    }
    mutex_unlock(&g_display_mutex);
    return -TUSHI_EINVAL;
}

void display_process_exit(process_t *p)
{
    display_lock_init();
    mutex_lock(&g_display_mutex);
    if (p->task && g_fb_owner_pid == p->task->id) {
        g_fb_owner_pid = 0;
        klog(LOG_INFO, "display", "framebuffer claim released");
    }
    for (int i = 0; i < PROCESS_MAX_SHM; i++) {
        if (!p->shm_maps[i].va)
            continue;
        shm_obj_t *o = shm_find(p->shm_maps[i].id);
        p->shm_maps[i].va = 0;
        if (o) {
            o->refs--;
            shm_maybe_free(o);
        }
    }
    mutex_unlock(&g_display_mutex);
}

int64_t sys_proc_list(uint64_t user_buf, uint64_t max)
{
    if (max == 0 || max > 64)
        return -TUSHI_EINVAL;
    if (!user_range_writable(user_buf,
                             max * sizeof(tushi_proc_info_t)))
        return -TUSHI_EFAULT;
    tushi_proc_info_t buf[32];
    int want = max > 32 ? 32 : (int)max;
    int n = sched_snapshot(buf, want);
    if (copy_to_user(user_buf, buf,
                     (uint64_t)n * sizeof(tushi_proc_info_t)) != 0)
        return -TUSHI_EFAULT;
    return n;
}

/* CMOS RTC (ports 0x70/0x71), BCD by default on PC/QEMU. */
static uint8_t rtc_read(uint8_t reg)
{
    hal_outb(0x70, reg);
    return hal_inb(0x71);
}
static uint32_t bcd(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }

void sys_time_kernel(tushi_time_t *out)
{
    tushi_time_t tm;
    memset(&tm, 0, sizeof(tm));
    /* Wait out an update-in-progress, bounded. */
    for (int i = 0; i < 100000; i++) {
        if (!(rtc_read(0x0A) & 0x80))
            break;
        hal_pause();
    }
    uint8_t status_b = rtc_read(0x0B);
    uint8_t sec, min, hour, day, mon, year;
    /* Double-read until stable: a second tick mid-read must not
     * produce an incoherent time (e.g. 23:59:60). */
    for (;;) {
        sec = rtc_read(0x00); min = rtc_read(0x02);
        hour = rtc_read(0x04); day = rtc_read(0x07);
        mon = rtc_read(0x08); year = rtc_read(0x09);
        if (sec == rtc_read(0x00) && min == rtc_read(0x02) &&
            hour == rtc_read(0x04))
            break;
    }
    int pm = (hour & 0x80) != 0;
    hour &= 0x7F;
    if (status_b & 0x04) { /* binary mode */
        tm.second = sec; tm.minute = min; tm.hour = hour;
        tm.day = day; tm.month = mon; tm.year = 2000 + year;
    } else {
        tm.second = bcd(sec); tm.minute = bcd(min);
        tm.hour = bcd(hour); tm.day = bcd(day);
        tm.month = bcd(mon); tm.year = 2000 + bcd(year);
    }
    if (!(status_b & 0x02)) { /* 12-hour mode */
        if (pm && tm.hour < 12)
            tm.hour += 12;
        if (!pm && tm.hour == 12)
            tm.hour = 0;
    }
    tm.ticks = pit_ticks();
    *out = tm;
}

int64_t sys_time(uint64_t user_out)
{
    if (!user_range_writable(user_out, sizeof(tushi_time_t)))
        return -TUSHI_EFAULT;
    tushi_time_t tm;
    sys_time_kernel(&tm);
    return copy_to_user(user_out, &tm, sizeof(tm)) == 0
               ? 0 : -TUSHI_EFAULT;
}

int64_t sys_sysinfo(uint64_t user_out)
{
    if (!user_range_writable(user_out, sizeof(tushi_sysinfo_t)))
        return -TUSHI_EFAULT;
    tushi_sysinfo_t si;
    memset(&si, 0, sizeof(si));
    si.ram_mib = g_ram_mib_pub;
    si.free_mib = frames_free_count() * PAGE / (1024 * 1024);
    si.ticks = pit_ticks();
    si.total_syscalls = sched_total_syscalls();
    si.fb_width = g_fb_ok ? g_fb.width : 0;
    si.fb_height = g_fb_ok ? g_fb.height : 0;
    si.task_count = (uint32_t)task_count_active();
    return copy_to_user(user_out, &si, sizeof(si)) == 0
               ? 0 : -TUSHI_EFAULT;
}
