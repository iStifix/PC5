#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Check the PS5 link products after a release build. A source-only host
# test cannot tell whether size optimization outlined the fault transfers.
set -eu
pw=${1:?pass the built prospero-win directory}
prx="$pw/.deps/wine-ps5/prx"
ntdll="$prx/ntdll.shared.elf"
radv="$prx/libvulkan.shared.elf"
title="$pw/build/native/llvm-pie.elf"
for file in "$ntdll" "$radv" "$title"; do
    test -s "$file" || { echo "Missing PS5 link product $file" >&2; exit 1; }
done
check_imports() {
    local file=$1 symbols name
    shift
    symbols=$(nm -Du "$file")
    for name in "$@"; do
        grep -Eq "[[:space:]]U sceKernel${name}$" <<< "$symbols" ||
            { echo "$file lacks sceKernel$name" >&2; exit 1; }
    done
}
check_imports "$ntdll" Pread Pwrite MapFlexibleMemory ReleaseFlexibleMemory ClockGettime \
    AioPollRequests AioDeleteRequests AioWaitRequests Open Unlink Close
check_imports "$radv" Usleep
check_imports "$title" GetTscFrequency ReadTsc GetProcessTimeCounter GetProcessTimeCounterFrequency Usleep \
    ClockGettime Nanosleep
if nm --defined-only "$ntdll" | grep -E ' [tT] pc5_pager_p(read|write)$' >/dev/null; then
    echo "Unexpected transfer call frame on the page path" >&2
    exit 1
fi
fault=$(objdump -d -M intel --disassemble=__wine_ps5_fault_read "$ntdll")
grep -E 'call.*<sceKernelPread(@plt)?>' <<< "$fault" >/dev/null ||
    { echo "No direct SCE read in the page fault path" >&2; exit 1; }
snapshot=$(objdump -d -M intel --disassemble=__wine_ps5_memory_snapshot "$ntdll")
grep -F '<__wine_ps5_memory_snapshot>:' <<< "$snapshot" >/dev/null
if grep -E 'call.*<pthread_mutex_' <<< "$snapshot" >/dev/null; then
    echo "Physical memory reporting locks readers" >&2
    exit 1
fi
echo "PS5 release ELF imports, direct fault transfers and memory snapshot passed"
