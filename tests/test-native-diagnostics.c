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
    assert(id == CLOCK_MONOTONIC || id == CLOCK_REALTIME);
#ifdef PC5_TEST_BAD_REALTIME
    if (id == CLOCK_REALTIME) return -1;
#endif
    return clock_gettime(id, ts);
}

static int status(int rc) { return rc >= 0 ? rc : (int32_t)(UINT32_C(0x80020000) | errno); }
int sceKernelOpen(const char *path, int flags, uint16_t mode) { return status(open(path, flags, mode)); }
int sceKernelClose(int target) { return status(close(target)); }
int sceKernelUnlink(const char *path) { return status(unlink(path)); }
int sceKernelFsync(int target) { return status(fsync(target)); }
int sceKernelNanosleep(const struct timespec *request, struct timespec *left)
{
    return status(nanosleep(request, left));
}
ssize_t sceKernelRead(int target, void *data, size_t length)
{
    return status((int)read(target, data, length > 1 ? 1 : length));
}

ssize_t sceKernelWrite(int target, const void *data, size_t length)
{
    ssize_t n = write(target, data, length);
    return n >= 0 ? n : (int32_t)(UINT32_C(0x80020000) | errno);
}
#else
static struct timespec reading;
static int clock_rc;
static unsigned reads;
#define clock_gettime unexpected_posix_time
#define nanosleep unexpected_posix_sleep
#define fsync unexpected_posix_sync
#define read unexpected_posix_read
#include "pw_diagnostics.c"
#undef clock_gettime
#undef nanosleep
#undef fsync
#undef read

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
int sceKernelOpen(const char *path, int flags, uint16_t mode)
{
    assert(!strcmp(path, "next.txt") && flags == O_RDONLY && !mode);
    return (int32_t)(UINT32_C(0x80020000) | EACCES);
}
int sceKernelClose(int target) { assert(target == 71); ++calls; return -1; }
int sceKernelUnlink(const char *path) { (void)path; assert(0); return -1; }
int sceKernelFsync(int target) { assert(target == 71 && calls < steps); return (int)script[calls++]; }
int sceKernelNanosleep(const struct timespec *request, struct timespec *left)
{
    assert(request && left && request != left && calls < steps);
    assert(request->tv_nsec == (calls ? 8 : 16));
    *left = (struct timespec){0, 8};
    return (int)script[calls++];
}
ssize_t sceKernelRead(int target, void *data, size_t length)
{
    assert(target == 71 && calls < steps && length);
    ssize_t n = script[calls++];
    if (n == 1) *(char *)data = copied++ ? '\n' : '7';
    return n;
}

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
    assert(reads == 5000);
    reading.tv_nsec = -1;
    assert(!monotonic_ns());
    reading = (struct timespec){10000, 123};
    sequence = 0;
    pw_diagnostics_log("hello%cignored", 0);
    assert(!strcmp(pending, "REC seq=1 t=10000.000000123 hello\n") && reads == 5002);
    pw_diagnostics_log("hello");
    assert(sequence == 1 && repeats == 1 && reads == 5002);
    clock_rc = -1;
    pw_diagnostics_log("lost clock");
    assert(strstr(pending, "REC seq=3 t=10000.000000123 lost clock\n"));
    assert(monotonic_ns() == 0);
    clock_rc = 0;
    reading = (struct timespec){1, 900};
    pw_diagnostics_log("backwards");
    assert(strstr(pending, "REC seq=4 t=10000.000000123 backwards\n"));
    reading = (struct timespec){INT64_MAX, 999999999};
    assert(!monotonic_ns());
    sequence = UINT64_MAX - 1;
    assert(format_record(output, sizeof(output), "t", 1) == strlen(
        "REC seq=18446744073709551615 t=9223372036854775807.999999999 t\n"));
    assert(!strcmp(output, "REC seq=18446744073709551615 t=9223372036854775807.999999999 t\n"));
}

static void test_file_and_delay(void)
{
    const int intr = (int32_t)(UINT32_C(0x80020000) | EINTR);
    char index[32];
    assert(diagnostic_open("next.txt", O_RDONLY, 0) == -1 && errno == EACCES);
    calls = 0;
    assert(diagnostic_close(71) == -1 && calls == 1 && errno == EIO);
    calls = copied = 0;
    steps = 3;
    script[0] = 1; script[1] = intr; script[2] = 1;
    assert(read_index(71, index, sizeof(index)) == 2 && calls == 3 && !memcmp(index, "7\n", 2));
    calls = 0;
    script[0] = 33;
    assert(read_index(71, index, sizeof(index)) == -1 && errno == EIO && calls == 1);
    calls = 0;
    steps = 2;
    script[0] = intr; script[1] = 0;
    assert(!diagnostic_sync(71) && calls == 2);
    calls = 0;
    assert(!sleep_ns(16) && calls == 2);
    calls = 0;
    script[0] = (int32_t)(UINT32_C(0x80020000) | ENOSPC);
    assert(diagnostic_sync(71) == -1 && calls == 1 && errno == ENOSPC);
    calls = 0;
    assert(sleep_ns(16) == -1 && calls == 1);
    steps = 65;
    for (unsigned i = 0; i < steps; ++i) script[i] = intr;
    calls = 0;
    assert(diagnostic_sync(71) == -1 && calls == 65 && errno == EINTR);
    calls = 0;
    assert(read_index(71, index, sizeof(index)) == -1 && calls == 65 && errno == EINTR);
    calls = 0;
    assert(sleep_ns(16) == -1 && calls == 65);
}

int main(void)
{
    test_write();
    test_records();
    test_file_and_delay();
    puts("Native diagnostics: exact records, clock failure, partial writes, EINTR and drop boundaries passed");
    return 0;
}
#endif
