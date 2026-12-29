/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* Observe the Wayland server's actual successful sends, and identify
 * wl_keyboard events at the libwayland-server dispatch boundary.
 * Does not modify socket traffic or compositor memory.
 */
#include "wire-observer.h"
#include "wire-noise.h"
#include <linux/bpf.h>

#define TD_AF_UNIX          1
#define TD_DISPLAY_PATH_MAX 108
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include <bpf/bpf_core_read.h>

/* PT_REGS_PARM* needs the register layout selected by libbpf. The minimal
 * layouts below match the register prefix of the kernel's struct pt_regs.
 * libbpf uses the userspace struct tag for ARM64. The x86_64
 * layout is the default so editors and clangd (which do not pass the target
 * define) still parse this file; Meson sets __TARGET_ARCH_*.
 */
#if defined(__TARGET_ARCH_arm64)
typedef struct user_pt_regs {
    unsigned long regs[31];
    unsigned long sp, pc, pstate;
} td_pt_regs;
#elif defined(__TARGET_ARCH_riscv)
struct pt_regs {
    unsigned long epc, ra, sp, gp, tp, t0, t1, t2, s0, s1;
    unsigned long a0, a1, a2, a3, a4, a5, a6, a7;
    unsigned long s2, s3, s4, s5, s6, s7, s8, s9, s10, s11;
    unsigned long t3, t4, t5, t6;
};
#else
struct pt_regs {
    unsigned long r15, r14, r13, r12, rbp, rbx, r11, r10, r9, r8;
    unsigned long rax, rcx, rdx, rsi, rdi;
    unsigned long orig_rax, rip, cs, eflags, rsp, ss;
};
#endif
#if !defined(__TARGET_ARCH_arm64)
typedef struct pt_regs td_pt_regs;
#endif

/* Processes whose sends are observed: the Wayland compositor (learned from
 * the libwayland-server uprobe) and the X11 server (registered by the
 * observer). The socket inode is resolved from the fd in the kernel, so the
 * observer never has to read the server's /proc/<pid>/fd, which is
 * unreadable when the server is non-dumpable (kwin_wayland carries
 * cap_sys_nice). */
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 64);
    __type(key, __u32);
    __type(value, __u8);
} watched_tgids SEC(".maps");

/* Minimal CO-RE view of the task's fd table, used to map an fd to the socket
 * inode without reading /proc. Field names are resolved against the kernel
 * BTF at load time. */
struct task_struct {
    struct files_struct* files;
} __attribute__((preserve_access_index));

struct files_struct {
    struct fdtable* fdt;
} __attribute__((preserve_access_index));

struct fdtable {
    struct file** fd;
} __attribute__((preserve_access_index));

struct file {
    struct inode* f_inode;
} __attribute__((preserve_access_index));

struct inode {
    unsigned long i_ino;
} __attribute__((preserve_access_index));

static __always_inline __u64 fd_inode(__s32 fd) {
    if (fd < 0)
        return 0;
    struct task_struct* task = (struct task_struct*)bpf_get_current_task();
    if (!task)
        return 0;
    struct files_struct* files = BPF_CORE_READ(task, files);
    if (!files)
        return 0;
    struct fdtable* fdt = BPF_CORE_READ(files, fdt);
    if (!fdt)
        return 0;
    struct file** fds = BPF_CORE_READ(fdt, fd);
    if (!fds)
        return 0;
    struct file* file = NULL;
    if (bpf_core_read(&file, sizeof(file), &fds[fd]))
        return 0;
    if (!file)
        return 0;
    struct inode* inode = BPF_CORE_READ(file, f_inode);
    if (!inode)
        return 0;
    return BPF_CORE_READ(inode, i_ino);
}

struct inflight_send {
    __u64 user_msg;
    __u64 user_iov_len;
    __u64 stream_start;
    __u32 kind;
    __u64 inode;
    __u32 tgid;
    __s32 fd;
};
struct {
    __uint(type, BPF_MAP_TYPE_LRU_HASH);
    __uint(max_entries, 8192);
    __type(key, __u64);
    __type(value, struct inflight_send);
} inflight SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_LRU_HASH);
    __uint(max_entries, 8192);
    __type(key, __u64);
    __type(value, struct inflight_send);
} inflight_client SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_RINGBUF);
    __uint(max_entries, TD_WIRE_RING_BYTES);
} observations SEC(".maps");

/* Only registered client targets get a cookie-bearing close record. Server
 * close records are hints to recheck the peer inventory, not authority. */
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 8192);
    __type(key, __u64);
    __type(value, __u64);
} close_watches SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 1);
    __uint(map_flags, BPF_F_MMAPABLE);
    __type(key, __u32);
    __type(value, __u64);
} close_losses SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_RINGBUF);
    __uint(max_entries, 4096);
} control_wakes SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 1);
    __type(key, __u64);
    __type(value, __u64);
} drain_watch SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 1);
    __type(key, __u32);
    __type(value, __u32);
} accept_watch SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_LRU_HASH);
    __uint(max_entries, 64);
    __type(key, __u64);
    __type(value, __u32);
} pending_accept SEC(".maps");


static __always_inline void control_wake(__u32 kind, __u64 inode) {
    struct td_wire_close_event *event = bpf_ringbuf_reserve(&control_wakes, sizeof(*event), 0);
    if (!event)
        return; // With a full control ring, an earlier forced wake is pending.
    *event = (struct td_wire_close_event){.kind = kind, .inode = inode};
    bpf_ringbuf_submit(event, BPF_RB_FORCE_WAKEUP);
}



struct {
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 1);
    __uint(map_flags, BPF_F_MMAPABLE);
    __type(key, __u32);
    __type(value, __u64);
} lost_events SEC(".maps");

/* Reserve failures cannot publish to the ring they failed to reserve on, so
 * they are counted per inode here and drained by user space each poll. */
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 8192);
    __type(key, __u64);
    __type(value, __u32);
} lost_reasons SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 8192);
    __type(key, __u64);
    __type(value, __u64);
} lost_by_inode SEC(".maps");

/* Kernel-side byte accounting used to replace FD-dependent FIONREAD drain
 * checks.  server_sent_bytes is keyed by the compositor/X11 server-side
 * socket inode; client_read_bytes is keyed by the application-side socket
 * inode.  tracked_client_inodes is populated by the daemon when a socket is
 * registered in SOCKHASH. */
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 8192);
    __type(key, __u64);
    __type(value, __u64);
} tracked_client_inodes SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 8192);
    __type(key, __u64);
    __type(value, __u64);
} client_request_inodes SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 8192);
    __type(key, __u64);
    __type(value, __u64);
} tracked_server_inodes SEC(".maps");

SEC("fexit/sock_close")
int BPF_PROG(td_socket_close, struct inode *inode) {
    if (!inode)
        return 0;
    __u64 number = BPF_CORE_READ(inode, i_ino);
    if (!number)
        return 0;
    const __u64 *watch = bpf_map_lookup_elem(&close_watches, &number);
    __u64 cookie = watch ? *watch : 0;
    if (!cookie && !bpf_map_lookup_elem(&tracked_server_inodes, &number) &&
        !bpf_map_lookup_elem(&tracked_client_inodes, &number))
        return 0;
    struct td_wire_close_event *event = bpf_ringbuf_reserve(&observations, sizeof(*event), 0);
    if (!event) {
        __u32 zero = 0;
        __u64 *loss = bpf_map_lookup_elem(&close_losses, &zero);
        if (loss)
            __sync_fetch_and_add(loss, 1);
        control_wake(TD_WIRE_CONTROL_WAKE, 0);
        return 0;
    }
    *event = (struct td_wire_close_event){
        .kind = TD_WIRE_SOCKET_CLOSE, .inode = number, .cookie = cookie,
    };
    bpf_ringbuf_submit(event, BPF_RB_FORCE_WAKEUP);
    return 0;
}


struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 8192);
    __type(key, __u32);
    __type(value, __u64);
} tracked_client_tgids SEC(".maps");

/* Observer-only optimization: writers that change threads are never
 * eligible. This table uses the same inode lifetime as server_sent_bytes. */
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 8192);
    __type(key, __u64);
    __type(value, __u32);
} wire_writer_tid SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 8192);
    __type(key, __u64);
    __type(value, struct td_wire_boundary);
} wire_boundaries SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 2);
    __type(key, __u32);
    __type(value, __u64);
} wire_filtered SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 8192);
    __type(key, __u64);
    __type(value, __u64);
} server_sent_bytes SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 8192);
    __type(key, __u64);
    __type(value, __u64);
} client_read_bytes SEC(".maps");

/* Display socket paths the daemon wants to observe: index 0 = Wayland,
 * index 1 = X11.  A client's connect() to one of these paths is the earliest
 * point at which its socket inode is known, so the observer can capture
 * wl_seat.get_keyboard even when the fd source reports the connection only
 * after the client already sent its first requests. */
struct display_path {
    __u32 len;
    char  path[TD_DISPLAY_PATH_MAX];
};
struct {
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 2);
    __type(key, __u32);
    __type(value, struct display_path);
} display_paths SEC(".maps");

struct inflight_connect {
    __s32 fd;
    __u32 tgid;
    __u32 is_x11;
};
struct {
    __uint(type, BPF_MAP_TYPE_LRU_HASH);
    __uint(max_entries, 1024);
    __type(key, __u64);
    __type(value, struct inflight_connect);
} inflight_connect SEC(".maps");

struct inflight_read {
    __u64 inode;
};
struct {
    __uint(type, BPF_MAP_TYPE_LRU_HASH);
    __uint(max_entries, 8192);
    __type(key, __u64);
    __type(value, struct inflight_read);
} inflight_reads SEC(".maps");

/* A loss is reported as a ringbuf event carrying the affected inode, so the
 * observer can drop cached state for exactly that connection instead of
 * invalidating every client on any unrelated loss. */
static __always_inline void lost(__u64 inode, __u32 reason) {
    bpf_map_delete_elem(&wire_boundaries, &inode);
    __u64* n = bpf_map_lookup_elem(&lost_by_inode, &inode);
    if (n)
        __sync_fetch_and_add(n, 1);
    else
        bpf_map_update_elem(&lost_by_inode, &inode, (__u64[]){1}, BPF_ANY);
    __u32* r = bpf_map_lookup_elem(&lost_reasons, &inode);
    if (r) {
        __u32 cur = *r;
        *r = cur | (1U << reason);
    }
    else {
        __u32 value = 1U << reason;
        bpf_map_update_elem(&lost_reasons, &inode, &value, BPF_ANY);
    }
    /* Publish the loss only after both per-inode maps are updated, so user
     * space that observes a new generation is guaranteed to find the entry. */
    __u32 zero = 0;
    __u64* generation = bpf_map_lookup_elem(&lost_events, &zero);
    if (generation)
        __sync_fetch_and_add(generation, 1);
    control_wake(TD_WIRE_CONTROL_WAKE, 0);
}

/* Raw tracepoints (raw_tp/sys_enter, raw_tp/sys_exit) avoid tracefs, which
 * is root-only: libbpf cannot read the tracepoint ids there without
 * CAP_DAC_READ_SEARCH. The raw tracepoint context carries the pt_regs pointer
 * and the syscall number (enter) or return value (exit). */
#if defined(__TARGET_ARCH_x86)
#define TD_NR_READ     0
#define TD_NR_WRITE    1
#define TD_NR_READV    19
#define TD_NR_WRITEV   20
#define TD_NR_ACCEPT   43
#define TD_NR_ACCEPT4  288
#define TD_NR_CONNECT  42
#define TD_NR_SENDTO   44
#define TD_NR_RECVFROM 45
#define TD_NR_SENDMSG  46
#define TD_NR_RECVMSG  47
#elif defined(__TARGET_ARCH_arm64) || defined(__TARGET_ARCH_riscv)
#define TD_NR_READ     63
#define TD_NR_WRITE    64
#define TD_NR_READV    65
#define TD_NR_WRITEV   66
#define TD_NR_ACCEPT   202
#define TD_NR_ACCEPT4  242
#define TD_NR_CONNECT  203
#define TD_NR_SENDTO   206
#define TD_NR_RECVFROM 207
#define TD_NR_SENDMSG  211
#define TD_NR_RECVMSG  212
#else
#error "unsupported architecture"
#endif


struct user_iov {
    void* base;
    __u64 len;
};
struct user_msghdr {
    void*            name;
    __u32            name_len;
    __u32            _pad;
    struct user_iov* iov;
    __u64            iov_len;
    void*            control;
    __u64            control_len;
    __u32            flags;
    __u32            _pad2;
};

/* Capture the successful byte count from the syscall's exit tracepoint.
 * Wayland usually uses sendmsg; Xorg commonly uses writev. Some servers
 * use write/sendto. All four paths feed the same per-connection observer. */
enum {
    TD_MSGHDR = 1,
    TD_IOVEC  = 2,
    TD_DIRECT = 3
};

static __always_inline int record_enter(td_pt_regs* regs, __u32 kind) {
    __u64 task = bpf_get_current_pid_tgid();
    __u32 tgid = (__u32)(task >> 32);
    if (!bpf_map_lookup_elem(&watched_tgids, &tgid) && !bpf_map_lookup_elem(&tracked_client_tgids, &tgid))
        return 0;
    __s32 fd    = (__s32)PT_REGS_PARM1(regs);
    __u64 inode = fd_inode(fd);
    if (!inode || !bpf_map_lookup_elem(&tracked_server_inodes, &inode))
        return 0;
    const __u32 tid = (__u32)task;
    const __u32 *writer = bpf_map_lookup_elem(&wire_writer_tid, &inode);
    if (!writer) {
        bpf_map_update_elem(&wire_writer_tid, &inode, &tid, BPF_NOEXIST);
        writer = bpf_map_lookup_elem(&wire_writer_tid, &inode);
    }
    if (writer && *writer != 0 && *writer != tid) {
        const __u32 mixed = 0;
        bpf_map_update_elem(&wire_writer_tid, &inode, &mixed, BPF_EXIST);
        bpf_map_delete_elem(&wire_boundaries, &inode);
    }
    struct inflight_send item = {
        .user_msg     = (__u64)PT_REGS_PARM2(regs),
        .user_iov_len = (__u64)PT_REGS_PARM3(regs),
        .kind         = kind,
        .inode        = inode,
        .tgid         = tgid,
        .fd           = fd,
    };
    bpf_map_update_elem(&inflight, &task, &item, BPF_ANY);
    return 0;
}

static __always_inline int emit_chunks(const struct inflight_send* item, __u64 address, __u64 length,
                                        __u64 start, __u32 event_kind) {
    __u64 remaining = length;
    for (int chunk = 0; chunk < TD_WIRE_MAX_CHUNKS; ++chunk) {
        if (!remaining)
            break;
        __u32                    size  = remaining > TD_WIRE_CHUNK ? TD_WIRE_CHUNK : (__u32)remaining;
        struct td_wire_event* event = bpf_ringbuf_reserve(&observations, sizeof(*event), 0);
        if (!event) {
            lost(item->inode, 1);
            return -1;
        }
        __builtin_memset(event, 0, __builtin_offsetof(struct td_wire_event, data));
        event->kind         = event_kind;
        event->tgid         = item->tgid;
        event->fd           = item->fd;
        event->inode        = item->inode;
        event->timestamp_ns = bpf_ktime_get_ns();
        event->length       = size;
        event->stream_end   = start + length - remaining + size;
        event->source_tid   = (__u32)bpf_get_current_pid_tgid();
        if (bpf_probe_read_user(event->data, size, (const void*)(address + length - remaining))) {
            bpf_ringbuf_discard(event, 0);
            lost(item->inode, 2);
            return -1;
        }
        bpf_ringbuf_submit(event, 0);
        remaining -= size;
    }
    /* A send longer than the chunk budget is truncated: the head chunks are
     * still usable for prefix matching, but the connection's reassembly
     * buffer must be reset so the next send starts on a message boundary. */
    if (remaining)
        lost(item->inode, 3);
    return 0;
}

static __always_inline int emit_client_chunks(const struct inflight_send* item, __u64 address, __u64 length) {
    __u64 remaining = length;
    for (int chunk = 0; chunk < 8; ++chunk) {
        if (!remaining)
            break;
        __u32                    size  = remaining > TD_WIRE_CHUNK ? TD_WIRE_CHUNK : (__u32)remaining;
        struct td_wire_event* event = bpf_ringbuf_reserve(&observations, sizeof(*event), 0);
        if (!event) {
            lost(item->inode, TD_WIRE_CLIENT_REQUEST_LOSS);
            return -1;
        }
        __builtin_memset(event, 0, __builtin_offsetof(struct td_wire_event, data));
        event->kind         = TD_WIRE_CLIENT_BYTES;
        event->tgid         = item->tgid;
        event->inode        = item->inode;
        event->length       = size;
        event->timestamp_ns = bpf_ktime_get_ns();
        if (bpf_probe_read_user(event->data, size, (const void*)(address + length - remaining))) {
            bpf_ringbuf_discard(event, 0);
            lost(item->inode, TD_WIRE_CLIENT_REQUEST_LOSS);
            return -1;
        }
        bpf_ringbuf_submit(event, 0);
        remaining -= size;
    }
    if (remaining) {
        lost(item->inode, TD_WIRE_CLIENT_REQUEST_LOSS);
        return -1;
    }
    return 0;
}

static __always_inline __u32 observer_noise_prefix(const struct inflight_send* item, __u64 address, __u64 length) {
    if (length < 12U)
        return 0;
    const __u32 tid = (__u32)bpf_get_current_pid_tgid();
    const __u32* writer = bpf_map_lookup_elem(&wire_writer_tid, &item->inode);
    if (!writer || *writer != tid)
        return 0;
    struct td_wire_boundary* ready = bpf_map_lookup_elem(&wire_boundaries, &item->inode);
    if (!ready || ready->offset != item->stream_start || ready->tid != tid)
        return 0;
    __u32 words[6] = {};
    __u32 noise = 0;
    if (length >= 24U) {
        if (bpf_probe_read_user(words, 24U, (const void*)address))
            return 0;
        if (td_wire_noise(words, 24U, ready->keyboard))
            noise = 24U;
    } else if (bpf_probe_read_user(words, 12U, (const void*)address)) {
        return 0;
    }
    if (noise == 0U && td_wire_noise(words, 12U, ready->keyboard))
        noise = 12U;
    // Do not alter byte accounting: only the observer's copy skips the
    // complete messages. Any suffix is forwarded from its real offset.
    if (noise != 0U)
        ready->offset = item->stream_start + noise;
    return noise;
}

static __always_inline void count_observer_filter(__u64 skipped, __u64 total) {
    const __u32 slot = skipped == total ? 0U : 1U;
    __u64* count = bpf_map_lookup_elem(&wire_filtered, &slot);
    if (count)
        __sync_fetch_and_add(count, 1);
}

/* Keep the fast path separate from the original bounded multi-chunk
 * copier. If this isn't one small contiguous write, don't change it. */
__attribute__((noinline)) int emit_small_filtered(const struct inflight_send* item, __u64 length) {
    if (!item || length < 12U || length > 256U)
        return 0;
    __u64 address = item->user_msg;
    if (item->kind != TD_DIRECT) {
        struct user_iov* iov_ptr = (struct user_iov*)item->user_msg;
        __u64 iov_count = item->user_iov_len;
        if (item->kind == TD_MSGHDR) {
            struct user_msghdr msg = {};
            if (bpf_probe_read_user(&msg, sizeof(msg), (const void*)item->user_msg))
                return 0;
            iov_ptr = msg.iov;
            iov_count = msg.iov_len;
        }
        if (!iov_ptr || !iov_count)
            return 0;
        struct user_iov iov = {};
        if (bpf_probe_read_user(&iov, sizeof(iov), iov_ptr) || iov.len < length)
            return 0;
        address = (__u64)iov.base;
    }
    const __u32 skip = observer_noise_prefix(item, address, length);
    if (skip == 0U || skip > length)
        return 0;
    count_observer_filter(skip, length);
    const __u32 size = (__u32)length - skip;
    if (size == 0U)
        return 1;
    if (size > 256U)
        return 0;
    struct td_wire_event* event = bpf_ringbuf_reserve(&observations, sizeof(*event), 0);
    if (!event) {
        lost(item->inode, 1);
        return 1;
    }
    __builtin_memset(event, 0, __builtin_offsetof(struct td_wire_event, data));
    event->kind = TD_WIRE_BYTES;
    event->tgid = item->tgid;
    event->fd = item->fd;
    event->inode = item->inode;
    event->timestamp_ns = bpf_ktime_get_ns();
    event->length = size;
    event->stream_end = item->stream_start + length;
    event->source_tid = (__u32)bpf_get_current_pid_tgid();
    if (bpf_probe_read_user(event->data, size, (const void*)(address + skip))) {
        bpf_ringbuf_discard(event, 0);
        lost(item->inode, 2);
        return 1;
    }
    bpf_ringbuf_submit(event, 0);
    return 1;
}

static __always_inline int emit_inflight(const struct inflight_send* item, __u64 ret, __u32 event_kind) {
    __u64 remaining = ret;
    if (item->kind == TD_DIRECT)
        return emit_chunks(item, item->user_msg, remaining, item->stream_start, event_kind);

    struct user_iov* iov_ptr   = (struct user_iov*)item->user_msg;
    __u64            iov_count = item->user_iov_len;
    if (item->kind == TD_MSGHDR) {
        struct user_msghdr msg = {};
        if (bpf_probe_read_user(&msg, sizeof(msg), (const void*)item->user_msg)) {
            lost(item->inode, 4);
            return 0;
        }
        iov_ptr   = msg.iov;
        iov_count = msg.iov_len;
    }
    if (!iov_ptr || !iov_count)
        return 0;
    if (iov_count > 256) {
        lost(item->inode, 5);
        return 0;
    }
    /* Bounded capture: never silently report a truncated send as complete. */
#pragma clang loop unroll(disable)
    for (int i = 0; i < 2; ++i) {
        if ((__u64)i >= iov_count || !remaining)
            break;
        struct user_iov iov = {};
        if (bpf_probe_read_user(&iov, sizeof(iov), iov_ptr + i)) {
            lost(item->inode, 6);
            return 0;
        }
        __u64 bytes = iov.len < remaining ? iov.len : remaining;
        if (emit_chunks(item, (__u64)iov.base, bytes, item->stream_start + ret - remaining, event_kind) < 0)
            return 0;
        remaining -= bytes;
    }
    if (remaining)
        lost(item->inode, 7);
    return 0;
}

static __always_inline int record_exit(long ret) {
    __u64                 task   = bpf_get_current_pid_tgid();
    struct inflight_send* active = bpf_map_lookup_elem(&inflight, &task);
    if (!active)
        return 0;
    struct inflight_send item = *active;
    bpf_map_delete_elem(&inflight, &task);
    if (ret <= 0)
        return 0;
    __u64* sent = bpf_map_lookup_elem(&server_sent_bytes, &item.inode);
    if (sent) {
        item.stream_start = *sent;
        __sync_fetch_and_add(sent, (__u64)ret);
    } else {
        __u64 initial = (__u64)ret;
        if (bpf_map_update_elem(&server_sent_bytes, &item.inode, &initial, BPF_ANY) != 0)
            lost(item.inode, 8);
    }
    if (emit_small_filtered(&item, (__u64)ret))
        return 0;
    return emit_inflight(&item, (__u64)ret, TD_WIRE_BYTES);
}

static __always_inline int record_read_enter(td_pt_regs* regs) {
    __u64 task = bpf_get_current_pid_tgid();
    __u32 tgid = (__u32)(task >> 32);
    if (!bpf_map_lookup_elem(&tracked_client_tgids, &tgid))
        return 0;
    __s32 fd    = (__s32)PT_REGS_PARM1(regs);
    __u64 inode = fd_inode(fd);
    if (!inode || !bpf_map_lookup_elem(&tracked_client_inodes, &inode))
        return 0;
    struct inflight_read item = {.inode = inode};
    bpf_map_update_elem(&inflight_reads, &task, &item, BPF_ANY);
    return 0;
}

static __always_inline int record_read_exit(long ret) {
    __u64                 task = bpf_get_current_pid_tgid();
    struct inflight_read* item = bpf_map_lookup_elem(&inflight_reads, &task);
    if (!item)
        return 0;
    __u64 inode = item->inode;
    bpf_map_delete_elem(&inflight_reads, &task);
    if (ret <= 0)
        return 0;
    __u64* read = bpf_map_lookup_elem(&client_read_bytes, &inode);
    if (read) {
        __sync_fetch_and_add(read, (__u64)ret);
    } else {
        __u64 initial = (__u64)ret;
        if (bpf_map_update_elem(&client_read_bytes, &inode, &initial, BPF_ANY) != 0)
            lost(inode, 9);
    }
    if (bpf_map_lookup_elem(&drain_watch, &inode))
        control_wake(TD_WIRE_DRAIN_WAKE, inode);
    return 0;
}

/* Compare a normalized sun_path with a configured display path.  Both
 * buffers are zero padded (norm by the memset below, dp->path by the
 * zero-initialized map value), so comparing all bytes gives an exact match:
 * a prefix match would let "wayland-01" pass for "wayland-0".  The loop is
 * unrolled and branchless so the verifier does not explode. */
static __always_inline int path_matches(const char* norm, const struct display_path* dp) {
    if (dp->len == 0U || dp->len >= TD_DISPLAY_PATH_MAX)
        return 0;
    __u32 diff = 0;
#pragma unroll
    for (int i = 0; i < TD_DISPLAY_PATH_MAX; ++i)
        diff |= (__u32)(norm[i] != dp->path[i]);
    return diff == 0;
}

/* Record connect() to the display socket.  The socket inode is only known
 * after the syscall succeeds, so the fd is remembered here and resolved on
 * exit. */
static __always_inline int record_connect_enter(td_pt_regs* regs) {
    const __s32 fd      = (__s32)PT_REGS_PARM1(regs);
    const void* addr    = (const void*)PT_REGS_PARM2(regs);
    const __u32 addrlen = (__u32)PT_REGS_PARM3(regs);
    if (fd < 0 || !addr || addrlen < 3U)
        return 0;
    __u16 family = 0;
    if (bpf_probe_read_user(&family, sizeof(family), addr))
        return 0;
    if (family != TD_AF_UNIX)
        return 0;
    char first = 0;
    if (bpf_probe_read_user(&first, 1, (const char*)addr + 2))
        return 0;
    const int   is_abstract = first == '\0';
    const __u32 skip        = is_abstract ? 3U : 2U;
    if (addrlen <= skip)
        return 0;
    __u32 copy = addrlen - skip;
    if (copy > TD_DISPLAY_PATH_MAX)
        copy = TD_DISPLAY_PATH_MAX;
    char norm[TD_DISPLAY_PATH_MAX];
    __builtin_memset(norm, 0, sizeof(norm));
    if (bpf_probe_read_user(norm, copy, (const char*)addr + skip))
        return 0;
    __u32                key = 0;
    __u32                is_x11 = 0;
    struct display_path* dp = bpf_map_lookup_elem(&display_paths, &key);
    if (!dp || !path_matches(norm, dp)) {
        key    = 1;
        dp     = bpf_map_lookup_elem(&display_paths, &key);
        if (!dp || !path_matches(norm, dp))
            return 0;
        is_x11 = 1;
    }
    const __u64              task = bpf_get_current_pid_tgid();
    struct inflight_connect  item = {
        .fd     = fd,
        .tgid   = (__u32)(task >> 32),
        .is_x11 = is_x11,
    };
    bpf_map_update_elem(&inflight_connect, &task, &item, BPF_ANY);
    return 0;
}

static __always_inline int record_connect_exit(long ret) {
    const __u64              task   = bpf_get_current_pid_tgid();
    struct inflight_connect* active = bpf_map_lookup_elem(&inflight_connect, &task);
    if (!active)
        return 0;
    struct inflight_connect item = *active;
    bpf_map_delete_elem(&inflight_connect, &task);
    if (ret != 0)
        return 0;
    const __u64 inode = fd_inode(item.fd);
    if (!inode)
        return 0;
    // Reserve the notification first: if the ring is full the observer never
    // learns about this connection, so leaving the inode in the maps would
    // only leak an entry that userspace cannot clean up.
    struct td_wire_event* event = bpf_ringbuf_reserve(&observations, __builtin_offsetof(struct td_wire_event, data), 0);
    if (!event)
        return 0;
    __builtin_memset(event, 0, __builtin_offsetof(struct td_wire_event, data));
    event->kind         = TD_WIRE_CLIENT_CONNECT;
    event->tgid         = item.tgid;
    event->fd           = item.fd;
    event->inode        = inode;
    event->state        = item.is_x11;
    event->timestamp_ns = bpf_ktime_get_ns();
    // Track the inode in the kernel before the client's next syscall: the
    // first request (wl_seat.get_keyboard) must already be captured.
    const __u64 one = 1;
    bpf_map_update_elem(&tracked_client_inodes, &inode, &one, BPF_ANY);
    bpf_map_update_elem(&client_request_inodes, &inode, &one, BPF_ANY);
    const __u32 tgid = item.tgid;
    bpf_map_update_elem(&tracked_client_tgids, &tgid, &one, BPF_ANY);
    bpf_ringbuf_submit(event, 0);
    return 0;
}

SEC("raw_tp/sys_enter")
int td_sys_enter(struct bpf_raw_tracepoint_args* ctx) {
    td_pt_regs regs;
    if (bpf_probe_read_kernel(&regs, sizeof(regs), (const void*)ctx->args[0]))
        return 0;
    const long syscall_nr = (long)ctx->args[1];
    if (syscall_nr == TD_NR_SENDMSG)
        return record_enter(&regs, TD_MSGHDR);
    if (syscall_nr == TD_NR_WRITEV)
        return record_enter(&regs, TD_IOVEC);
    if (syscall_nr == TD_NR_WRITE || syscall_nr == TD_NR_SENDTO)
        return record_enter(&regs, TD_DIRECT);
    if (syscall_nr == TD_NR_READ || syscall_nr == TD_NR_READV || syscall_nr == TD_NR_RECVFROM || syscall_nr == TD_NR_RECVMSG)
        return record_read_enter(&regs);
    if (syscall_nr == TD_NR_ACCEPT || syscall_nr == TD_NR_ACCEPT4) {
        const __u32 zero = 0;
        const __u64 task = bpf_get_current_pid_tgid();
        const __u32 *watch = bpf_map_lookup_elem(&accept_watch, &zero);
        if (watch && *watch == task >> 32)
            bpf_map_update_elem(&pending_accept, &task, watch, BPF_ANY);
        return 0;
    }
    if (syscall_nr == TD_NR_CONNECT)
        return record_connect_enter(&regs);
    return 0;
}
SEC("raw_tp/sys_exit")
int td_sys_exit(struct bpf_raw_tracepoint_args* ctx) {
    const long ret = (long)ctx->args[1];
    const __u32 zero = 0;
    const __u32 *watch = bpf_map_lookup_elem(&accept_watch, &zero);
    if (watch && *watch != 0) {
        const __u64 task = bpf_get_current_pid_tgid();
        if (*watch == task >> 32 && bpf_map_lookup_elem(&pending_accept, &task)) {
            bpf_map_delete_elem(&pending_accept, &task);
            if (ret >= 0)
                control_wake(TD_WIRE_ACCEPT_WAKE, task >> 32);
        }
    }
    record_exit(ret);
    record_read_exit(ret);
    record_connect_exit(ret);
    return 0;
}

SEC("raw_tp/sys_enter")
int td_client_write_enter(struct bpf_raw_tracepoint_args* ctx) {
    td_pt_regs regs;
    if (bpf_probe_read_kernel(&regs, sizeof(regs), (const void*)ctx->args[0]))
        return 0;
    const long syscall_nr = (long)ctx->args[1];
    __u32      kind       = 0;
    if (syscall_nr == TD_NR_SENDMSG)
        kind = TD_MSGHDR;
    else if (syscall_nr == TD_NR_WRITEV)
        kind = TD_IOVEC;
    else if (syscall_nr == TD_NR_WRITE || syscall_nr == TD_NR_SENDTO)
        kind = TD_DIRECT;
    else
        return 0;
    const __u64 task = bpf_get_current_pid_tgid();
    const __u32 tgid = (__u32)(task >> 32);
    if (!bpf_map_lookup_elem(&tracked_client_tgids, &tgid))
        return 0;
    const __s32 fd    = (__s32)PT_REGS_PARM1(&regs);
    const __u64 inode = fd_inode(fd);
    if (!inode || !bpf_map_lookup_elem(&tracked_client_inodes, &inode))
        return 0;
    if (!bpf_map_lookup_elem(&client_request_inodes, &inode))
        return 0;
    struct inflight_send item = {
        .user_msg     = (__u64)PT_REGS_PARM2(&regs),
        .user_iov_len = (__u64)PT_REGS_PARM3(&regs),
        .kind         = kind,
        .inode        = inode,
        .tgid         = tgid,
        .fd           = fd,
    };
    bpf_map_update_elem(&inflight_client, &task, &item, BPF_ANY);
    return 0;
}

SEC("raw_tp/sys_exit")
int td_client_write_exit(struct bpf_raw_tracepoint_args* ctx) {
    const long            ret    = (long)ctx->args[1];
    const __u64           task   = bpf_get_current_pid_tgid();
    struct inflight_send* active = bpf_map_lookup_elem(&inflight_client, &task);
    if (!active)
        return 0;
    struct inflight_send item = *active;
    bpf_map_delete_elem(&inflight_client, &task);
    if (ret <= 0)
        return 0;
    __u64 remaining = (__u64)ret;
    if (item.kind == TD_DIRECT) {
        emit_client_chunks(&item, item.user_msg, remaining);
        return 0;
    }
    struct user_iov* iov_ptr   = (struct user_iov*)item.user_msg;
    __u64            iov_count = item.user_iov_len;
    if (item.kind == TD_MSGHDR) {
        struct user_msghdr msg = {};
        if (bpf_probe_read_user(&msg, sizeof(msg), (const void*)item.user_msg)) {
            lost(item.inode, TD_WIRE_CLIENT_REQUEST_LOSS);
            return 0;
        }
        iov_ptr   = msg.iov;
        iov_count = msg.iov_len;
    }
    if (!iov_ptr || !iov_count) {
        lost(item.inode, TD_WIRE_CLIENT_REQUEST_LOSS);
        return 0;
    }
    for (int i = 0; i < 2 && iov_count; ++i) {
        if ((__u64)i >= iov_count || !remaining)
            break;
        struct user_iov iov = {};
        if (bpf_probe_read_user(&iov, sizeof(iov), iov_ptr + i)) {
            lost(item.inode, TD_WIRE_CLIENT_REQUEST_LOSS);
            return 0;
        }
        __u64 bytes = iov.len < remaining ? iov.len : remaining;
        if (emit_client_chunks(&item, (__u64)iov.base, bytes) < 0)
            return 0;
        remaining -= bytes;
    }
    if (remaining)
        lost(item.inode, TD_WIRE_CLIENT_REQUEST_LOSS);
    return 0;
}

char LICENSE[] SEC("license") = "GPL";
