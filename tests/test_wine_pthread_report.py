#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify PS5 thread attributes, startup errors and signal-mask restoration."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile


PRE = r"""
#include <assert.h>
#include <stdio.h>
#define __PROSPERO__ 1
typedef int pthread_t, pthread_attr_t, sigset_t, LONG, NTSTATUS;
enum { STATUS_SUCCESS, STATUS_NO_MEMORY, SIG_BLOCK, SIG_SETMASK, PTHREAD_SCOPE_SYSTEM };
static int server_block_set, masked, fail, attrs, starts;
struct thread_data { int ps5_spawn_us; };
static void pthread_sigmask(int how, int *set, int *old)
{
    if (how == SIG_BLOCK) {
        assert(!masked && set == &server_block_set);
        *old = 42;
        masked = 1;
    } else {
        assert(masked && how == SIG_SETMASK && *set == 42 && !old);
        masked = 0;
    }
}
static int pthread_attr_init(int *a)
{
    assert(!attrs && masked);
    if (fail == 1) return 12;
    *a = 1;
    return ++attrs - 1;
}
static int pthread_attr_setstack(int *a, void *stack, int size)
{
    assert(masked && attrs && *a == 1 && stack && size == 16384);
    *a = 2;
    return fail == 2 ? 22 : 0;
}
static void pthread_attr_setguardsize(int *a, int size) { assert(*a == 2 && !size); }
static void pthread_attr_setscope(int *a, int scope) { assert(*a == 2 && scope == PTHREAD_SCOPE_SYSTEM); }
static void pthread_attr_destroy(int *a) { assert(masked && *a == 2 && attrs == 1); attrs = 0; }
static void *server_init_thread(void *data) { return data; }
static int pthread_create(int *id, int *attr, void *(*start)(void *), void *data)
{
    assert(id && attrs && *attr == 2 && masked && start == server_init_thread && data);
    ++starts;
    return fail == 3 ? 11 : 0;
}
#define InterlockedIncrement(p) (++*(p))
#define InterlockedDecrement(p) (--*(p))
#define get_kernel_stack(d) (d)
#define kernel_stack_size 16384
#define ps5_slow_log() 0
#define ps5_now_us() 1
"""

POST = r"""
int main(void)
{
    struct thread_data data;
    for (fail = 1; fail <= 3; ++fail) {
        assert(spawn_thread(&data) == STATUS_NO_MEMORY);
        assert(!masked && !attrs && nb_threads == 1);
    }
    fail = 0;
    assert(spawn_thread(&data) == STATUS_SUCCESS);
    assert(nb_threads == 2 && !masked && !attrs && starts == 2);
    pc5_pthread_report();
    pc5_pthread_report();
}
"""


def main():
    src = (Path(sys.argv[1]) / "dlls/ntdll/unix/thread.c").read_text()
    a = src.index("static LONG nb_threads")
    b = src.index("static inline int get_unix_exit_code", a)
    c = src.index("static NTSTATUS spawn_thread(")
    d = src.index("\n}", c) + 2
    with tempfile.TemporaryDirectory(prefix="pc5-spawn-") as tmp:
        exe = Path(tmp) / "test"
        subprocess.run([os.environ.get("CC", "cc"), "-Wall", "-Wextra", "-Werror", "-std=c11", "-O2",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-x", "c", "-", "-o", exe],
                       input=PRE + src[a:b] + src[c:d] + POST, text=True, timeout=30, check=True)
        result = subprocess.run([exe], capture_output=True, text=True, timeout=5, check=True)
        assert result.stderr.count("pthread_failure") == 3
        assert result.stderr.count("attempts=4 active=2 attr_bad=2 create_bad=1") == 1
        print("Wine pthread startup passed attribute, stack, spawn failure, counters and signal masks")


if __name__ == "__main__":
    main()
