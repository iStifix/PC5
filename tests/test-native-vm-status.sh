#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Compile real Wine return paths and the PE dispatch classifier.
set -eu
work=$(mktemp -d)
trap 'rm -f "$work/status.inc" "$work/test" && rmdir "$work"' EXIT
virt=$1/dlls/ntdll/unix/virtual.c
pe=$1/dlls/ntdll/exception.c
sed -n '/^\/\* PC5_VM_STATUS_BEGIN \*\//,/^\/\* PC5_VM_STATUS_END \*\//p' "$virt" > "$work/status.inc"
sed -n '/^\/\* PC5_VM_DISPATCH_BEGIN \*\//,/^\/\* PC5_VM_DISPATCH_END \*\//p' "$pe" >> "$work/status.inc"
# Mock only the decisions preceding the final lock handoff.
cat >> "$work/status.inc" <<'C'
static NTSTATUS allocation(NTSTATUS status, SIZE_T size, void **ret, SIZE_T *size_ptr)
{
    void *base = &virtual_mutex;
    int sigset = 0;
C
sed -n '/^static NTSTATUS allocate_virtual_memory( /,/^}/p' "$virt" |
    sed -n '/^    server_leave_uninterrupted_section( &virtual_mutex, &sigset );/,$p' >> "$work/status.inc"
cat >> "$work/status.inc" <<'C'
static NTSTATUS protection(unsigned int status, SIZE_T size, void **addr_ptr, SIZE_T *size_ptr, ULONG *old_prot)
{
    void *base = &virtual_mutex;
    int sigset = 0;
    ULONG old = 4;
    BOOL no_backing;
#ifdef __PROSPERO__
C
sed -n '/^NTSTATUS WINAPI NtProtectVirtualMemory( /,/^}/p' "$virt" |
    sed -n '/^    no_backing = (NTSTATUS)status == STATUS_ACCESS_DENIED /,$p' >> "$work/status.inc"
grep -Fq 'if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION && pc5_vm_exception( rec )) return;' "$pe"
case $(head -1 "$pe") in
    '#define PC5_TELEMETRY 0') grep -Fxq '    if (PC5_TELEMETRY) report_first_chance( rec );' "$pe" ;;
    '#define PC5_TELEMETRY 1') grep -Fxq '    report_first_chance( rec );' "$pe" ;;
    *) exit 1 ;;
esac
read -ra flags <<< "${CFLAGS:--O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all}"
for telemetry in 0 1; do
    "${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror "${flags[@]}" -UNDEBUG -pthread -I"$work" \
        -DPC5_TELEMETRY="$telemetry" "$(dirname "$0")/test-native-vm-status.c" -o "$work/test"
    timeout 10 "$work/test"
done
