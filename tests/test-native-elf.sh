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
    AioPollRequests AioDeleteRequests AioWaitRequests Open Unlink Close Stat Fstat AioSubmitWriteCommandsMultiple \
    Fsync Mmap Usleep
check_imports "$radv" Usleep Mmap ClockGettime Open Read Fstat Close
check_imports "$title" GetTscFrequency ReadTsc GetProcessTimeCounter GetProcessTimeCounterFrequency Usleep \
    ClockGettime Nanosleep Pread Read Write Fsync Open Close Stat Fstat Unlink Pwrite Mmap Munmap
driver_symbols=$(nm --defined-only "$radv")
grep -Eq ' [tT] pw_lsfg_resolve$' <<< "$driver_symbols"
if grep -Eq ' [tT] pw_(mihawkgen|framegen)_resolve$|pw_mihawkgen_network' <<< "$driver_symbols"; then
    echo "Unexpected legacy generator linked" >&2
    exit 1
fi
grep -aq 'aio_health limit=' "$ntdll"
grep -aq 'pc5FfxBind' "$pw/.deps/wine-ps5/pe/x86_64-windows/ntdll.dll"
grep -aq '__wine_pc5_fsr4_features' "$pw/.deps/wine-ps5/pe/x86_64-windows/winevulkan.dll"
if nm --defined-only "$title" | grep -E ' [tT] pc5_fd_(read|pread|write|sync)$' >/dev/null; then
    echo "Unexpected transfer call frame on the title path" >&2
    exit 1
fi
if nm --defined-only "$ntdll" | grep -E ' [tT] pc5_pager_p(read|write)$' >/dev/null; then
    echo "Unexpected transfer call frame on the page path" >&2
    exit 1
fi
check_calls() {
    local file=$1 fn=$2 asm name
    shift 2
    asm=$(objdump -d -M intel --disassemble="$fn" "$file")
    for name in "$@"; do
        grep -Eq "call.*<sceKernel${name}(@plt)?>" <<< "$asm" ||
            { echo "Missing sceKernel$name in $fn" >&2; exit 1; }
    done
    if [[ $fn == read_end || $fn == read_ends ]] && grep -Eq 'call.*<(_?lseek|sceKernelLseek)(@plt)?>' <<< "$asm"; then
        echo "Unexpected file position update in $fn" >&2
        exit 1
    fi
}
check_calls "$ntdll" __wine_ps5_fault_read Pread
check_calls "$ntdll" pc5_multi_probe AioSubmitWriteCommandsMultiple
check_calls "$ntdll" pc5_queue_make_room AioSubmitWriteCommandsMultiple
check_calls "$radv" radv_ps5_flex_tail Mmap Mprotect Munmap
check_calls "$title" pc5_read_file Open Fstat Read Close
check_calls "$title" pc5_write_file Open Write Fsync Close
check_calls "$title" read_end Pread
check_calls "$title" read_ends Pread
snapshot=$(objdump -d -M intel --disassemble=__wine_ps5_memory_snapshot "$ntdll")
grep -F '<__wine_ps5_memory_snapshot>:' <<< "$snapshot" >/dev/null
if grep -E 'call.*<pthread_mutex_' <<< "$snapshot" >/dev/null; then
    echo "Physical memory reporting locks readers" >&2
    exit 1
fi
echo "PS5 release ELF imports, direct fault, queue, map and file calls, memory snapshot passed"
