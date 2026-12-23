#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compile the actual Wine protection cache and demand-zero helpers on Linux."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    src = Path(sys.argv[1]) / "dlls"
    virtual = (src / "ntdll/unix/virtual.c").read_text()
    vulkan = (src / "win32u/vulkan.c").read_text()
    process = (src / "ntdll/unix/process.c").read_text()
    shutdown = process[process.index("NTSTATUS WINAPI NtTerminateProcess("):]
    assert shutdown.index("if (!handle) ps5_private_quiesce();") < shutdown.index("SERVER_START_REQ( terminate_process )")
    assert shutdown.index("SERVER_END_REQ;") < shutdown.index("ps5_private_stop();") < shutdown.index("process_exiting = TRUE;")
    assert "__wine_ps5_prepare_host_access( mapping, alloc_size )" in vulkan
    assert "__wine_ps5_prepare_host_access( pointer_info->pHostPointer" in vulkan
    assert "static unsigned int ps5_joiner;" not in virtual
    assert "ps5_recovery_join( bytes, start, &sigset, &joined )" in virtual
    assert "ps5_retry_begin( now, bytes," in virtual
    retry = vulkan[vulkan.index("if (!(ticket = __wine_ps5_gpu_recover( target )))"):]
    assert retry.index("device->p_vkAllocateMemory(") < retry.index("__wine_ps5_gpu_retry_done( ticket )")
    assert retry.index("__wine_ps5_gpu_retry_done( ticket )") < retry.index("if (res) host_device_memory")
    preference = virtual[virtual.index("static inline BOOL ps5_transfer_active"):virtual.index("static unsigned int ps5_new_ticket")]
    assert "__wine_ps5_gpu_retry_done" not in preference
    start = virtual.index("enum { HOST_PROT_LEAF_SHIFT")
    end = virtual.index("\n}", virtual.index("BOOL host_prot_matches(", start)) + 2
    cache = virtual[start:end].replace("sysconf( _SC_PAGESIZE )", "host_page_size")
    start = virtual.index("#define PS5_ZERO_PENDING")
    end = virtual.index("\n}", virtual.index("static void ps5_discard_pages(", start)) + 2
    helpers = virtual[start:end]
    with tempfile.TemporaryDirectory(prefix="pc5-zero-") as tmp:
        work = Path(tmp)
        (work / "zero.inc").write_text(cache + "\n" + helpers + "\n")
        flags = shlex.split(os.environ.get("CFLAGS", "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"))
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-pthread", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", tmp, str(Path(__file__).with_suffix(".c")),
                        "-o", str(work / "test")], check=True, timeout=20)
        subprocess.run([work / "test"], check=True, timeout=30)
        rescue = virtual[virtual.index("/* PC5_COMMIT_RECOVERY_BEGIN */"):virtual.index("/* PC5_COMMIT_RECOVERY_END */")]
        (work / "commit_reclaim.inc").write_text(rescue)
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-pthread", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", tmp, str(Path(__file__).with_name("test_wine_commit_rescue.c")),
                        "-o", str(work / "rescue")], check=True, timeout=30)
        subprocess.run([work / "rescue"], check=True, timeout=15)


if __name__ == "__main__":
    main()
