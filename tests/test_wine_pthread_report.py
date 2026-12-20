#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify PS5 thread startup, join ownership, aborts and reporting."""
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
struct thread_data { int ps5_spawn_us, pthread_id; };
static struct thread_data *current;
static int mock_join_rc, joined, released;
#define DECLSPEC_NORETURN
#define get_thread_data() current
static void *InterlockedExchangePointer(void **ptr, void *val)
{
    void *old = *ptr;
    *ptr = val;
    return old;
}
static void abort_process(int status) { (void)status; assert(0); }
static void exit_process(int status) { (void)status; assert(0); }
static void pthread_exit_wrapper(int status) { (void)status; assert(masked); masked = 0; }
static int pthread_join(int id, void *result)
{
    assert(masked && !result && id == 42 + joined && id != current->pthread_id);
    ++joined;
    return mock_join_rc;
}
static void virtual_free_thread_data(struct thread_data *data)
{
    assert(masked && joined == 2 && !mock_join_rc && data->pthread_id == 43);
    ++released;
}
static void pthread_sigmask(int how, int *set, int *old)
{
    if (how == SIG_BLOCK) {
        assert(!masked && set == &server_block_set);
        if (old) *old = 42;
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
    struct thread_data one = {0, 42}, two = {0, 43}, three = {0, 44}, four = {0, 45};
    nb_threads = 7;
    current = &one;
    exit_thread(0);
    assert(nb_threads == 6 && !joined && !released);
    pc5_pthread_report();
    current = &two;
    mock_join_rc = 22;
    exit_thread(0);
    assert(nb_threads == 5 && joined == 1 && !released);
    pc5_pthread_report();
    current = &three;
    mock_join_rc = 0;
    exit_thread(0);
    assert(nb_threads == 4 && joined == 2 && released == 1);
    pc5_pthread_report();
    current = &four;
    abort_thread(3);
    assert(nb_threads == 3 && joined == 2 && released == 1);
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
    e = src.index("void abort_thread( int status )")
    f = src.index("\n}", e) + 2
    g = src.index("static DECLSPEC_NORETURN void exit_thread( int status )")
    h = src.index("\n}", g) + 2
    with tempfile.TemporaryDirectory(prefix="pc5-spawn-") as tmp:
        exe = Path(tmp) / "test"
        subprocess.run([os.environ.get("CC", "cc"), "-Wall", "-Wextra", "-Werror", "-std=c11", "-O2",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-x", "c", "-", "-o", exe],
                       input="\n".join([PRE, src[a:b], src[c:d], src[e:f], src[g:h], POST]),
                       text=True, timeout=30, check=True)
        result = subprocess.run([exe], capture_output=True, text=True, timeout=5, check=True)
        assert result.stderr.count("pthread_failure") == 3
        assert result.stderr.count("attempts=4 active=2 attr_bad=2 create_bad=1") == 1
        assert result.stderr.count("wine-ps5: pthread attempts=") == 5
        assert "attempts=4 active=6 attr_bad=2 create_bad=1 joins=0 join_bad=0" in result.stderr
        assert "joins=0 join_bad=1 join_rc=22 aborts=0" in result.stderr
        assert "joins=1 join_bad=1 join_rc=22 aborts=1 abort_status=0x3" in result.stderr
        print("Wine pthread passed startup, signal masks, failed join ownership, cleanup and abort reporting")


if __name__ == "__main__":
    main()
