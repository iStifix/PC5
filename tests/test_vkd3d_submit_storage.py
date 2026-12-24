#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Drive both VKD3D execute producers, queue admission and retirement with allocator faults."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def extract(src, memory, header):
    def block(code, name, last=False):
        start = code.rindex(name) if last else code.index(name)
        return code[start:code.index("\n}", start) + 2]

    assert src.count("sub.type = VKD3D_SUBMISSION_EXECUTE;") == 2
    assert src.count("vkd3d_pc5_publish_execute(") == 4
    assert "vkd3d_free(submission.execute.cmd_cost)" not in src
    assert "vkd3d_free(submission.execute.breadcrumb_indices)" not in src
    assert "vkd3d_free(exec->retained_resources)" not in src
    assert "vkd3d_free(info->retained_resources)" not in src
    start = src.index("case VKD3D_SUBMISSION_EXECUTE:")
    start = src.index("            vkd3d_free(submission.execute.transitions);", start)
    end = src.index("            VKD3D_REGION_END(queue_execute);", start)
    cleanup = src[start:end]
    assert cleanup.index("submission.execute.breadcrumb_indices[i]") < cleanup.index("vkd3d_free(submission.execute.cmd)")
    abort = src.index("        vkd3d_pc5_release_execute_refs(exec->command_allocators")
    refs = src.index("        submission_info->command_allocators = exec->command_allocators;")
    callback = src[refs:src.index("        if (FAILED(hr = vkd3d_enqueue_timeline_semaphore", refs)]
    worker = block(src, "static void *vkd3d_fence_worker_main(")
    assert "!worker->enqueued_fence_count && !worker->execute_head" in worker
    take = worker.index("execute = worker->execute_head;")
    detach = worker.index("worker->execute_head = worker->execute_tail = NULL;", take)
    assert detach < worker.index("pthread_mutex_unlock", detach) < worker.index("vkd3d_pc5_drain_fences(")
    return "\n".join((
        block(memory, "bool vkd3d_array_reserve("),
        block(header, "struct d3d12_command_queue_submission_execute\n{") + ";",
        "struct d3d12_command_queue_submission { int type; struct d3d12_command_queue_submission_execute execute; };",
        block(header, "struct vkd3d_fence_wait_info\n{") + ";",
        block(header, "struct vkd3d_waiting_fence\n{") + ";",
        block(src, "struct vkd3d_pc5_execute_fence\n{") + ";",
        block(src, "struct vkd3d_waiting_fence_submission_info\n{") + ";",
        block(src, "static void vkd3d_pc5_release_execute_refs("),
        block(src, "static void vkd3d_waiting_fence_release_submission("),
        block(src, "static bool vkd3d_pc5_confirm_submit("),
        block(src, "static void vkd3d_waiting_fence_release("),
        block(src, "HRESULT vkd3d_enqueue_timeline_semaphore("),
        block(src, "static void vkd3d_waiting_fence_complete_submissions("),
        block(src, "static void vkd3d_pc5_drain_fences("),
        block(src, "static void d3d12_command_queue_add_submission_locked(", True),
        block(src, "static bool vkd3d_pc5_publish_execute(", True),
        block(src, "static bool vkd3d_submission_has_query_reset_hazard("),
        block(src, "static bool vkd3d_pc5_allocate_execute("),
        block(src, "static void STDMETHODCALLTYPE d3d12_command_queue_ExecuteCommandLists("),
        block(src, "void vkd3d_enqueue_initial_transition("),
        "static void abort_before_submit(struct d3d12_command_queue_submission_execute *exec) {",
        src[abort:src.index(";", abort) + 1], "}",
        "static void transfer_refs(struct d3d12_command_queue_submission_execute *exec,",
        "        struct vkd3d_waiting_fence_submission_info *submission_info) {", callback, "}",
        "static void worker_free(struct d3d12_command_queue_submission submission) {",
        "    unsigned i = 0; (void)i;", cleanup, "}",
    ))


def main():
    src = Path(sys.argv[1]) / "libs"
    code = extract((src / "vkd3d/command.c").read_text(), (src / "vkd3d-common/memory.c").read_text(),
                   (src / "vkd3d/vkd3d_private.h").read_text())
    with tempfile.TemporaryDirectory(prefix="pc5-submit-storage-") as tmp:
        work = Path(tmp)
        (work / "storage.inc").write_text(code + "\n")
        flags = shlex.split(os.environ.get("CFLAGS", "-O2"))
        for defs in ([], ["-DVKD3D_ENABLE_BREADCRUMBS"]):
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-Wno-unused-parameter", *flags, *defs, "-UNDEBUG", "-I", work,
                            Path(__file__).with_suffix(".c"), "-o", work / "test"], check=True, timeout=30)
            subprocess.run([work / "test"], check=True, timeout=15)


if __name__ == "__main__":
    main()
