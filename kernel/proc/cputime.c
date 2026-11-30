/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 The OpalineOS authors */
/*
 * CPU time (stage E7.5): getrusage(), the CPU time wait4/waitid report, and the
 * CPU-time clocks of clock_gettime/clock_getres, with Linux semantics.
 *
 * Two counts are kept. The precise one is in TSC cycles: the scheduler charges
 * each slice a thread ran, at the switch that ends it, to the thread and to its
 * process (sched_thread_cycles/sched_process_cycles add the running slice).
 * The sampled one is in timer ticks: every tick counts for the running thread
 * (and its process) as user or kernel time. As in Linux, getrusage splits the
 * precise time into user and system time in the ratio of the ticks, never
 * giving less than it gave before; the clocks CPUCLOCK_SCHED give the precise
 * time (1 ns resolution), CPUCLOCK_PROF and CPUCLOCK_VIRT the ticks (1 ms).
 */
#include <opaline/arch/apic.h>
#include <opaline/errno.h>
#include <opaline/mm.h>
#include <opaline/proc.h>
#include <opaline/sched.h>
#include <opaline/spinlock.h>
#include <opaline/string.h>
#include <opaline/time.h>
#include <opaline/uvm.h>

#define RUSAGE_SIZE 144   /* struct rusage of Linux x86-64: two timevals and 14 longs */
#define NS_PER_TICK (NS_PER_SEC / TIMER_HZ)

static u64 cycles_to_ns(u64 c) {
    u64 hz = tsc_hz ? tsc_hz : NS_PER_SEC;
    return c / hz * NS_PER_SEC + c % hz * NS_PER_SEC / hz;
}

/* Linux's cputime_adjust: total split in the ratio of the ticks, neither part below *prev's. */
static struct cputime_split split(u64 total, u64 uticks, u64 sticks, struct cputime_split *prev) {
    struct cputime_split s;
    if (prev->user + prev->sys >= total) return *prev;
    u64 t = uticks + sticks;
    s.sys = !sticks ? 0 : !uticks ? total : total / t * sticks + total % t * sticks / t;
    if (s.sys < prev->sys) s.sys = prev->sys;
    s.user = total - s.sys;
    if (s.user < prev->user) {
        s.user = prev->user;
        s.sys = total - s.user;
    }
    *prev = s;
    return s;
}

static void fill(i64 *ru, struct cputime_split s, u64 maxrss_kb) {
    memset(ru, 0, RUSAGE_SIZE);
    ru[0] = (i64)(s.user / NS_PER_SEC);   /* ru_utime */
    ru[1] = (i64)(s.user % NS_PER_SEC / 1000);
    ru[2] = (i64)(s.sys / NS_PER_SEC);    /* ru_stime */
    ru[3] = (i64)(s.sys % NS_PER_SEC / 1000);
    ru[4] = (i64)maxrss_kb;               /* ru_maxrss; the page fault and switch counts stay 0 */
}

/* ru: user memory already checked for writing */
void cputime_rusage(void *ru, const struct cpu_usage *u) {
    struct cputime_split prev = {0, 0};
    i64 buf[RUSAGE_SIZE / 8];
    fill(buf, split(cycles_to_ns(u->cycles), u->uticks, u->sticks, &prev), 0);
    memcpy(ru, buf, RUSAGE_SIZE);
}

/* getrusage: RUSAGE_SELF 0, RUSAGE_CHILDREN -1 (those collected with wait), RUSAGE_THREAD 1.
   ru_maxrss: the most resident memory seen so far (sampled here; 0 for the children). */
i64 sys_getrusage(i64 who, u64 addr) {
    if (who != 0 && who != -1 && who != 1) return -EINVAL;
    struct thread *t = thread_current();
    struct process *p = t->process;
    u64 rss = who == -1 ? 0 : mm_pages(p->mm) * (PAGE_SIZE / 1024);
    u64 f = irq_save();
    struct cputime_split s;
    if (who == 0) s = split(cycles_to_ns(sched_process_cycles(p)), p->utime, p->stime, &p->split_self);
    else if (who == -1) s = split(cycles_to_ns(p->ccpu_cycles), p->cutime, p->cstime, &p->split_children);
    else s = split(cycles_to_ns(sched_thread_cycles(t)), t->uticks, t->sticks, &t->split);
    if (rss > p->maxrss_kb) p->maxrss_kb = rss;
    u64 maxrss = who == -1 ? 0 : p->maxrss_kb;
    irq_restore(f);
    i64 buf[RUSAGE_SIZE / 8];
    fill(buf, s, maxrss);
    if (!mm_user_access(p->mm, addr, RUSAGE_SIZE, true)) return -EFAULT;
    memcpy((void *)addr, buf, RUSAGE_SIZE);
    return 0;
}

/*
 * A CPU-time clock: CLOCK_PROCESS_CPUTIME_ID 2 and CLOCK_THREAD_CPUTIME_ID 3 (the caller's, precise),
 * or Linux's encoding (clock_getcpuclockid, pthread_getcpuclockid): (~pid << 3) | type, with bit 2
 * for a thread and type CPUCLOCK_PROF 0 (user + system ticks), CPUCLOCK_VIRT 1 (user ticks),
 * CPUCLOCK_SCHED 2 (precise); pid 0 is the caller. A process clock takes any live process, a thread
 * clock a thread of the caller's process; -EINVAL otherwise (musl turns it into ESRCH).
 * res: *ns becomes the resolution instead of the time.
 */
int cputime_clock(i32 clock, u64 *ns, bool res) {
    int type = 2;
    bool thread = clock == 3;
    u64 id = 0;
    if (clock < 0) {
        type = clock & 3;
        thread = clock & 4;
        id = (u32)~(clock >> 3);
        if (type == 3) return -EINVAL;
    }
    struct thread *me = thread_current();
    u64 cycles = 0, ut = 0, st = 0;
    int err = 0;
    u64 f = irq_save();   /* nothing it finds can end meanwhile */
    if (thread) {
        struct thread *t = id == 0 ? me : thread_by_tid(id);
        if (!t || t->process != me->process) err = -EINVAL;
        else cycles = sched_thread_cycles(t), ut = t->uticks, st = t->sticks;
    } else {
        struct process *p = id == 0 ? me->process : process_by_pid(id);
        if (!p) err = -EINVAL;
        else cycles = sched_process_cycles(p), ut = p->utime, st = p->stime;
        if (p && id) process_put(p);
    }
    irq_restore(f);
    if (err) return err;
    if (res) *ns = type == 2 ? 1 : NS_PER_TICK;
    else *ns = type == 2 ? cycles_to_ns(cycles) : (type == 1 ? ut : ut + st) * NS_PER_TICK;
    return 0;
}
