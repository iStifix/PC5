/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned int logged;
static const char *expected;
static void capture(const char *line)
{
    assert(!strcmp(expected, line));
    logged++;
}

#define PW_WINE64_DEBUG "err+all,+loaddll,+process"
#define PS5LOG_LOG(format, line) capture(line)
#include "wine_output_sink.inc"

static void check(const char *line, int keep)
{
    size_t len = strlen(line);
    unsigned long long before = quiet_count;
    expected = line;
    logged = 0;
    wine_output_sink(line, len / 2);
    wine_output_sink(line + len / 2, len - len / 2);
    wine_output_sink("\n", 1);
    assert(logged == (unsigned)keep && quiet_count == before + !keep);
}

#define SYSTEM_QUERY "0074:fixme:ntdll:NtQuerySystemInformation ("
#define PROCESS_QUERY "0234:fixme:process:NtQueryInformationProcess (ffffffffffffffff,info_class="
#define THREAD_QUERY "0234:fixme:thread:NtQueryInformationThread info class "
#define SAMPLE "1608.010:0020:016c:fixme:vkd3d-proton:vk_samples_from_dxgi_sample_desc: Unhandled sample count "

int main(void)
{
    char line[256];
    const char *unchanged[] = {
        SYSTEM_QUERY "0x00000100,10ecb3d708,0x000000a8,10ecb3e758) stub",
        SYSTEM_QUERY "0x000000ff,bad!,0x000000a8,10ecb3e758) stub",
        SYSTEM_QUERY "0x000000ff,10ecb3d708,0x000000a8,10ecb3e758) stub: failed",
        SYSTEM_QUERY "0x000000ff,10ecb3d708,0x000000a8,",
        PROCESS_QUERY "256,100,0x00000008,200) Unknown information class",
        PROCESS_QUERY "77,100,0x08,200) Unknown information class",
        PROCESS_QUERY "77,100,0x00000008,200) Failure",
        THREAD_QUERY "256 not supported yet",
        THREAD_QUERY "-1 not supported yet",
        THREAD_QUERY "0x10 not supported yet",
        THREAD_QUERY "01 not supported yet",
        THREAD_QUERY "7 not supported yet!",
        "0074:err:thread:NtQueryInformationThread info class 7 not supported yet",
        "0074:err:ntdll:" THREAD_QUERY "7 not supported yet",
        "0234:fixme:thread:NtQueryInformationThread ThreadIdealProcessorEx info class - stub",
        SAMPLE "1.", SAMPLE "0. extra", "err:" SAMPLE "0."
    };

    assert(!setenv("WINEDEBUG", "+all", 1));
    check(THREAD_QUERY "7 not supported yet", 1);
    check(THREAD_QUERY "7 not supported yet", 1);
    check(SAMPLE "0.", 1);
    check(SAMPLE "0.", 1);
    assert(!setenv("WINEDEBUG", PW_WINE64_DEBUG, 1));
    quiet_traces = -1;
    check("0074:trace:process:GetEnvironmentVariableW test", 0);
    for (unsigned i = 0; i <= 255; i++) {
        snprintf(line, sizeof(line), SYSTEM_QUERY "0x%08x,10ecb3d708,0x000000a8,10ecb3e758) stub", i);
        check(line, 1);
        snprintf(line, sizeof(line), SYSTEM_QUERY "0x%08x,10191fd9a8,0x00000030,10191fe758) stub", i);
        check(line, 0);
        snprintf(line, sizeof(line), PROCESS_QUERY "%u,100,0x00000008,200) Unknown information class", i);
        check(line, 1);
        check(line, 0);
        snprintf(line, sizeof(line), THREAD_QUERY "%u not supported yet", i);
        check(line, 1);
        check(line, 0);
    }
    check(SAMPLE "0.", 1);
    check("1646.992:0020:0170:fixme:vkd3d-proton:vk_samples_from_dxgi_sample_desc: Unhandled sample count 0.", 0);
    for (size_t i = 0; i < sizeof(unchanged) / sizeof(*unchanged); i++) {
        check(unchanged[i], 1);
        check(unchanged[i], 1);
    }
    assert(!unsetenv("WINEDEBUG"));
    quiet_traces = -1;
    check(THREAD_QUERY "7 not supported yet", 1);
    check(SAMPLE "0.", 1);
    puts("Wine sink keeps the first default probe per class and preserves custom logs");
    return 0;
}
