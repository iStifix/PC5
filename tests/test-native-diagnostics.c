/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PC5_TEST_NATIVE_DIAGNOSTICS 1
#ifdef PC5_DIAGNOSTICS_INTEGRATION
#include "pw_diagnostics.c"

int sceKernelClockGettime(clockid_t id, struct timespec *ts)
{
    assert(id == CLOCK_MONOTONIC);
    return clock_gettime(id, ts);
}

ssize_t sceKernelWrite(int target, const void *data, size_t length)
{
    ssize_t n = write(target, data, length);
    return n >= 0 ? n : (int32_t)(UINT32_C(0x80020000) | errno);
}
#else
static struct timespec reading, retry;
static int clock_rc, retry_rc;
static unsigned reads, retries;
static int posix_time(clockid_t id, struct timespec *ts)
{
    assert(id == CLOCK_MONOTONIC);
    ++retries;
    *ts = retry;
    return retry_rc;
}
#define clock_gettime posix_time
#include "pw_diagnostics.c"
#undef clock_gettime

int sceKernelClockGettime(clockid_t id, struct timespec *ts)
{
    assert(id == CLOCK_MONOTONIC);
    ++reads;
    *ts = reading;
    return clock_rc;
}

static ssize_t script[160];
static unsigned calls, steps, copied;
static const char payload[] = "a shared log record";
ssize_t sceKernelWrite(int target, const void *data, size_t length)
{
    assert(target == 84 && data == payload + copied && length == sizeof(payload) - copied);
    assert(calls < steps);
    ssize_t n = script[calls++];
    if ((size_t)n <= length) copied += (unsigned)n;
    return n;
}

int ps5log_line(const char *level, const char *text) { (void)level; (void)text; assert(0); return -1; }
int ps5log_enabled(void) { assert(0); return 0; }
int ps5log_reconnect(void) { assert(0); return -1; }
int ps5log_raw(const void *p, size_t size) { (void)p; (void)size; assert(0); return -1; }
void ps5log_close(const char *reason) { (void)reason; assert(0); }

static void transfer(unsigned count, int error, unsigned saved)
{
    steps = count;
    calls = copied = 0;
    errno = 0;
    assert(put_all(84, payload, sizeof(payload)) == (error ? -1 : 0));
    assert(errno == error && copied == saved && calls == steps);
}

static void test_write(void)
{
    assert(!put_all(84, payload, 0) && !calls);
    const uint32_t intr = UINT32_C(0x80020000) | EINTR;
    for (unsigned i = 0; i < 130; ++i) script[i] = i & 1 ? (ssize_t)(int32_t)intr : (ssize_t)intr;
    transfer(65, EINTR, 0);
    script[64] = 3;
    script[129] = sizeof(payload) - 3;
    transfer(130, 0, sizeof(payload));
    script[0] = 8;
    script[1] = UINT32_C(0x80020000) | ENOSPC;
    transfer(2, ENOSPC, 8);
    script[1] = (int32_t)(UINT32_C(0x80020000) | EBADF);
    transfer(2, EBADF, 8);
    script[1] = 0;
    transfer(2, EIO, 8);
    script[1] = sizeof(payload);
    transfer(2, EIO, 8);
    script[1] = UINT64_C(0x100000000) | intr;
    transfer(2, EIO, 8);
}

static void test_records(void)
{
    char output[1200], expected[1200], msg[1024];
    memset(msg, 'x', sizeof(msg) - 1);
    msg[sizeof(msg) - 1] = 0;
    static const long ns[] = {0, 1, 100, 98765432, 999999999};
    for (unsigned i = 0; i < 5000; ++i) {
        reading = (struct timespec){i, ns[i % 5]};
        sequence = i % 2 ? UINT64_MAX - i : i;
        size_t length = i % sizeof(msg);
        int n = snprintf(expected, sizeof(expected), "REC seq=%llu t=%u.%09ld %.*s\n",
                         (unsigned long long)(sequence + 1), i, reading.tv_nsec, (int)length, msg);
        assert(n > 0 && (size_t)n < sizeof(expected));
        size_t cap = (size_t)n + (i % 3);
        memset(output, 0x5a, sizeof(output));
        assert(format_record(output, cap, msg, length) == (size_t)n);
        assert(output[cap] == 0x5a);
        if (cap > (size_t)n) assert(!memcmp(expected, output, n + 1));
        else assert(output[0] == 0x5a);
    }
    assert(!retries && reads == 5000);
    reading.tv_nsec = -1;
    retry = (struct timespec){10000, 123};
    sequence = 0;
    pw_diagnostics_log("hello%cignored", 0);
    assert(!strcmp(pending, "REC seq=1 t=10000.000000123 hello\n") && retries == 1);
    pw_diagnostics_log("hello");
    assert(sequence == 1 && repeats == 1 && retries == 1);
    retry_rc = clock_rc = -1;
    pw_diagnostics_log("lost clock");
    assert(strstr(pending, "REC seq=3 t=10000.000000123 lost clock\n"));
    assert(monotonic_ns() == 0);
    clock_rc = 0;
    reading = (struct timespec){1, 900};
    pw_diagnostics_log("backwards");
    assert(strstr(pending, "REC seq=4 t=10000.000000123 backwards\n"));
    reading = (struct timespec){INT64_MAX, 999999999};
    sequence = UINT64_MAX - 1;
    assert(format_record(output, sizeof(output), "t", 1) == strlen(
        "REC seq=18446744073709551615 t=9223372036854775807.999999999 t\n"));
    assert(!strcmp(output, "REC seq=18446744073709551615 t=9223372036854775807.999999999 t\n"));
}

int main(void)
{
    test_write();
    test_records();
    puts("Native diagnostics: exact records, clock failure, partial writes, EINTR and drop boundaries passed");
    return 0;
}
#endif
