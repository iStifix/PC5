#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the VKD3D submission and drain predicates with real host waiters."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def extract(source):
    start = source.index("static void d3d12_command_queue_add_submission_locked(")
    end = source.index("\n}", source.index("static inline void d3d12_command_queue_complete_drain(", start)) + 2
    worker = source.index("static void *d3d12_command_queue_submission_worker_main(", end)
    first = source.index("        pthread_mutex_lock(&queue->queue_lock);", worker)
    last = source.index("        pthread_mutex_unlock(&queue->queue_lock);", first)
    last = source.index("\n", last)
    drain = source.index("case VKD3D_SUBMISSION_DRAIN:", last)
    arm = source[drain:source.index("break;", drain)]
    assert arm.index("d3d12_command_queue_flush_waiters(") < arm.index("d3d12_command_queue_complete_drain(")
    assert "pthread_cond_init(&queue->drain_cond, NULL)" in source
    assert "pthread_cond_destroy(&command_queue->drain_cond)" in source
    assert "pthread_cond_destroy(&queue->drain_cond)" in source
    return source[start:end] + """
static struct d3d12_command_queue_submission take(struct d3d12_command_queue *queue)
{
    struct d3d12_command_queue_submission submission;
""" + source[first:last] + """
    return submission;
}
"""


def main():
    root = Path(sys.argv[1]) / "libs"
    source = (root / "vkd3d/command.c").read_text()
    memory = (root / "vkd3d-common/memory.c").read_text()
    start = memory.index("bool vkd3d_array_reserve(")
    end = memory.index("\n}", start) + 2
    with tempfile.TemporaryDirectory(prefix="pc5-vkd3d-submission-") as tmp:
        work = Path(tmp)
        (work / "submission.inc").write_text(memory[start:end] + "\n" + extract(source))
        flags = shlex.split(os.environ.get("CFLAGS", "-O2"))
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-pthread", "-I", work, Path(__file__).with_suffix(".c"),
                        "-o", work / "test"], check=True, timeout=30)
        subprocess.run([work / "test"], check=True, timeout=15)


if __name__ == "__main__":
    main()
