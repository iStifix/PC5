/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pc5_game.h"

typedef int lwpid_t;
enum { CTL_KERN = 1, KERN_PROC = 2, KERN_PROC_PID = 4, KERN_PROC_INC_THREAD = 8 };
struct kinfo_proc {
    int size;
    lwpid_t ki_tid;
    uint64_t ki_runtime;
    char ki_tdname[16];
    int ki_lastcpu;
};
static int cpu_rc, thread_rc;
static unsigned ticks, threads, pids, usage, sensors, memory_calls;

static int sysctlbyname(const char *name, void *data, size_t *len, void *in, size_t size)
{
    assert(!strcmp(name, "kern.cp_times") && !in && !size);
    ++ticks;
    if (cpu_rc) { errno = cpu_rc; return -1; }
    const long times[] = {30 * ticks, 0, 10 * ticks, 0, 60 * ticks};
    assert(*len >= sizeof(times));
    memcpy(data, times, sizeof(times));
    *len = sizeof(times);
    return 0;
}

#define getpid() (++pids, 17)
static int sysctl(const int *mib, unsigned n, void *data, size_t *len, void *in, size_t size)
{
    assert(n == 4 && mib[0] == CTL_KERN && mib[1] == KERN_PROC && !in && !size);
    assert(mib[2] == (KERN_PROC_PID | KERN_PROC_INC_THREAD) && mib[3] == 17);
    ++threads;
    struct kinfo_proc t = {sizeof(t), 120, 500000 * threads, "worker", 7};
    assert(*len >= sizeof(t));
    memcpy(data, &t, sizeof(t));
    *len = sizeof(t);
    if (thread_rc) { errno = thread_rc; return -1; }
    return 0;
}

static uint64_t process_time(void) { return ++usage * UINT64_C(1000000); }
static unsigned cpus(void) { return 4; }
static int sensor(int soc, int *out) { ++sensors; *out = 60 + soc; return 0; }
static int memory(uint64_t *used, uint64_t *total) { ++memory_calls; *used = 4; *total = 12; return 0; }
static void say(Pc5GameSession *game, const char *format, ...) { (void)game; (void)format; }

#include "hud_cpu.inc"

int main(int argc, char **argv)
{
    assert(argc == 2);
    const int cpu_first = !strcmp(argv[1], "cpu");
    Pc5GameSession g = {0};
    PwPc5HudStats s;
    g.ops = (Pc5GameOps){.thread_times = thread_times, .cpu_ticks = cpu_ticks,
                         .cpu_time_us = process_time, .cpu_count = cpus, .temperature = sensor, .memory = memory};
    assert(!pc5_game_overlay_sample(&g, 1000, &s));
    g.settings.cpu_temperature = g.settings.soc_temperature = g.settings.memory = g.settings.gpu_usage = 1;
    assert(pc5_game_overlay_sample(&g, 2000, &s));
    assert(!pc5_game_overlay_sample(&g, 2500, &s));
    assert(s.cpu_celsius == 60 && s.soc_celsius == 61 && s.memory_used == 4 && s.memory_total == 12);
    assert((s.lines & PW_PC5_HUD_GPU) && s.gpu_percent == -1 && s.cpu_percent == -1);
    assert(ticks == PC5_TRACE && threads == PC5_TRACE && pids == threads && !usage);

    /* A short thread buffer may still hold usable records. Retry both transient errors. */
    g.settings.cpu_usage = 1;
    cpu_rc = EINTR;
    thread_rc = ENOMEM;
    assert(pc5_game_overlay_sample(&g, 3000, &s) && s.cpu_percent == -1);
    assert(g.stats_thread_count == 1 && g.stats_threads[0].tid == 120);
    cpu_rc = ENOMEM;
    thread_rc = EINTR;
    assert(pc5_game_overlay_sample(&g, 4000, &s) && s.cpu_percent == 25 && !g.stats_thread_count);
    cpu_rc = thread_rc = 0;
    assert(pc5_game_overlay_sample(&g, 5000, &s) && s.cpu_percent == -1);
    assert(pc5_game_overlay_sample(&g, 6000, &s) && s.cpu_percent == 40 && s.cpu_top_percent == 40);
    assert(g.stats_thread_count == 1 && ticks == 4 + PC5_TRACE && threads == ticks);

    /* Each provider sees both denial codes in separate processes. One refusal
     * must leave the other provider and the process-time fallback independent. */
    if (cpu_first) cpu_rc = EPERM;
    else thread_rc = EPERM;
    assert(pc5_game_overlay_sample(&g, 7000, &s));
    cpu_rc = thread_rc = 0;
    assert(pc5_game_overlay_sample(&g, 8000, &s));
    assert(ticks == 6u + PC5_TRACE - cpu_first && threads == 5u + PC5_TRACE + cpu_first);
    assert(g.stats_thread_count == (unsigned)cpu_first && s.cpu_percent == (cpu_first ? 25 : 40));
    cpu_rc = thread_rc = EACCES;
    assert(pc5_game_overlay_sample(&g, 9000, &s));
    cpu_rc = thread_rc = 0;
    for (unsigned i = 10; i <= 109; ++i) {
        assert(pc5_game_overlay_sample(&g, i * 1000, &s));
        assert(s.cpu_percent == 25 && s.cpu_top_percent == -1 && !g.stats_thread_count);
    }
    assert(ticks + threads == 12 + 2 * PC5_TRACE && pids == threads);
    assert(memory_calls == 108 && sensors == 216);
    g.settings.cpu_usage = 0;
    unsigned prev = usage;
    assert(pc5_game_overlay_sample(&g, 110000, &s) && s.cpu_percent == -1 && usage == prev);
    g.settings.cpu_usage = 1;
    assert(pc5_game_overlay_sample(&g, 111000, &s) && s.cpu_percent == -1);
    assert(pc5_game_overlay_sample(&g, 112000, &s) && s.cpu_percent == 25);
    printf("PC5 HUD trace=%d %s first: CPU denial, partial records, independent counters and fallback passed\n",
           PC5_TRACE, argv[1]);
}
