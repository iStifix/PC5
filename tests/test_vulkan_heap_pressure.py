#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare R109 and the generated Vulkan-only allocator on the SDK host kernel."""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    here = Path(__file__).resolve()
    pw, sdk = (Path(arg).resolve() for arg in sys.argv[1:3])
    platform = sdk / "platform"
    source = (pw / "wine/ps5/pw_vulkan_radv.c").read_text()
    start = source.index("extern int mspace_mallopt(")
    end = source.index("\n}", source.index("static void pc5_vulkan_heap_init(", start)) + 2
    constructor = source[start:end]
    assert "constructor(102)" in constructor and "4 << 20" in constructor
    compiler = os.environ.get("CC", "cc")
    flags = shlex.split(os.environ.get("CFLAGS", "-O2 -fsanitize=undefined -fno-sanitize-recover=all"))
    with tempfile.TemporaryDirectory(prefix="pc5-heap-pressure-") as tmp:
        work = Path(tmp)
        local = work / "local"
        (work / "init.inc").write_text(constructor + "\n")
        common = [compiler, "-std=gnu11", *flags, "-UNDEBUG", "-pthread", "-I", platform / "include",
                  "-I", platform / "src", "-I", platform / "tests", "-I", work]
        warnings = ["-Wall", "-Wextra", "-Werror"]
        for baseline in (True, False):
            if baseline:
                heap, mspace = platform / "src/heap.c", platform / "src/dlmalloc/mspace.c"
            else:
                script = here.parents[1] / "tools/build-vulkan-heap.sh"
                subprocess.run(["bash", script, sdk, local], check=True, timeout=30)
                heap, mspace = local / "heap.c", local / "mspace.c"
                # Expose the true owning mspace to this host test only.
                # Never wrap allocation/free or reproduce the footer layout.
                with mspace.open("a") as out:
                    out.write("""
#if !FOOTERS
#error Owner footers are required
#endif
const void *test_heap_owner(const void *mem)
{
    mchunkptr p = mem2chunk(mem);
    mstate owner = get_mstate_for(p);
    return ok_magic(owner) && is_inuse(p) ? owner : NULL;
}
int test_heap_hold(const void *owner)
{
    mstate ms = (mstate)owner;
    return use_lock(ms) && TRY_LOCK(&ms->mutex);
}
void test_heap_release(const void *owner)
{
    mstate ms = (mstate)owner;
    POSTACTION(ms);
}
""")
            objects = []
            for part in (mspace, heap, platform / "src/placement.c", platform / "tests/host_kernel.c"):
                obj = work / (part.stem + ".o")
                options = ["-w"] if part == mspace else warnings
                subprocess.run([*common, *options, "-c", part, "-o", obj], check=True, timeout=30)
                objects.append(obj)
            exe = work / ("r109" if baseline else "generated")
            options = ["-DBASELINE"] if baseline else []
            if not baseline:
                # Call the SDK wrappers explicitly. The host kernel and
                # sanitizer runtime must keep their own libc allocators.
                wrapper = work / "heap_wrap.o"
                real = [f"-D__real_{fn}={fn}" for fn in ("malloc", "free", "calloc", "realloc", "posix_memalign")]
                subprocess.run([*common, *warnings, *real, "-c", platform / "src/heap_wrap.c", "-o", wrapper],
                               check=True, timeout=30)
                objects.append(wrapper)
                options.extend(["-Wl,--wrap=sceKernelMunmap", "-Wl,--wrap=sceKernelReleaseDirectMemory",
                                "-Wl,--wrap=sceKernelMapDirectMemory", "-Wl,--wrap=sceKernelQueryMemoryProtection"])
            subprocess.run([*common, *warnings, *options, here.with_suffix(".c"), *objects,
                            "-Wl,--wrap=sceKernelAllocateDirectMemory", "-o", exe], check=True, timeout=30)
            ambiguous = ("partial", "bad_count", "no_count", "moved", "changed", "access", "extra",
                         "query", "stalled", "false_refusal")
            cases = ("peer", "split") if baseline else (
                "peer", "split", "allocate", "map", "unmap", "reserve", "release", "stress",
                "early_peer", "early_busy", "early_split", "wrapper", "sizes", "scalar", "refuse", *ambiguous)
            for case in cases:
                # The external deadline also catches an allocator lock cycle.
                run = subprocess.run([exe, case], stderr=subprocess.PIPE, timeout=30 if case in ("stress", "early_busy") else 10)
                if run.returncode:
                    sys.stderr.buffer.write(run.stderr)
                    run.check_returncode()
                if case == "early_peer":
                    assert b" early=3" in run.stderr and b" peer=0 " in run.stderr, run.stderr
                if case in ("sizes", "refuse", *ambiguous):
                    lines = [line for line in run.stderr.splitlines() if line.startswith(b"radv/ps5: heap_relief ")]
                    assert len(lines) == 1, run.stderr
                    values = dict(item.split(b"=") for item in lines[0].split()[2:])
                    counters = tuple(int(values[b"batch_" + key]) for key in
                                     (b"calls", b"ok", b"parts", b"refused", b"quarantine"))
                    expected = {"sizes": (16, 16, 152, 0, 0), "refuse": (1, 0, 0, 1, 0)}
                    assert counters == expected.get(case, (1, 0, 0, 0, 2)), (case, counters)


if __name__ == "__main__":
    main()
