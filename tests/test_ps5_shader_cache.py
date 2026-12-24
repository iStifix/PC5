#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise Mesa's actual database, locks, CRC, allocator and hash table on Linux.

    python3 tests/test_ps5_shader_cache.py .build/PS5_Vulkan/.deps/work/radv-src
"""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def check(mesa, telemetry):
    util = mesa / "src/util"
    sources = ["mesa_cache_db", "mesa_cache_db_multipart", "ralloc", "hash_table", "os_time", "crc32", "futex",
               "blob", "compress", "disk_cache_os", "disk_cache", "mesa-blake3", "rand_xor", "fossilize_db"]
    defines = ["_GNU_SOURCE", "HAVE_GNU_QSORT_R", "USE_GCC_ATOMIC_BUILTINS", "HAVE_STRUCT_TIMESPEC",
               "HAVE_PTHREAD", "HAVE_FUNC_ATTRIBUTE_PACKED", "HAVE_FUNC_ATTRIBUTE_UNUSED",
               "HAVE_FUNC_ATTRIBUTE_ALWAYS_INLINE", "HAVE_FUNC_ATTRIBUTE_FORMAT", "HAVE_ENDIAN_H",
               "HAVE_STATIC_ASSERT", "HAVE_LINUX_FUTEX_H", "HAVE_ZLIB", "HAVE_COMPRESSION",
               "RADV_PS5", "ENABLE_SHADER_CACHE"]
    with tempfile.TemporaryDirectory(prefix="pc5-shaders-") as work:
        binary = Path(work) / "test"
        # The staged tree has a generated mode prefix before the guard.
        # Test both modes with the actual header body and separate databases.
        header = (util / "pc5_telemetry.h").read_text()
        body = header[header.index("#ifndef PC5_TELEMETRY_H"):]
        include = Path(work) / "util"
        include.mkdir()
        (include / "pc5_telemetry.h").write_text(f"#define PC5_TELEMETRY {telemetry}\n" + body)
        flags = shlex.split(os.getenv("CFLAGS", "-O2"))
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Werror", "-Wno-unused-function",
                        *flags, "-UNDEBUG", "-ffunction-sections", "-Wl,--gc-sections", "-pthread",
                        "-Wl,--wrap=malloc", "-Wl,--wrap=stat", "-Wl,--wrap=fwrite", "-Wl,--wrap=fflush",
                        "-Wl,--wrap=fseek", "-Wl,--wrap=ftell",
                        "-Wl,--wrap=_mesa_hash_table_u64_search",
                        "-Wl,--wrap=util_compress_deflate",
                        *(f"-D{macro}" for macro in defines),
                        "-I", work, "-I", mesa / "include", "-I", mesa / "src", "-I", util,
                        *(util / f"{name}.c" for name in sources), mesa / "src/c11/impl/time.c",
                        Path(__file__).with_suffix(".c"), "-lz", "-lm", "-o", binary], check=True)
        run = subprocess.run([binary], cwd=work, timeout=40, stderr=subprocess.PIPE, text=True)
        if run.returncode:
            sys.stderr.write(run.stderr)
            run.check_returncode()
        reports = [s for s in run.stderr.splitlines() if s.startswith("radv/ps5: shader cache ")]
        expected = ["radv/ps5: shader cache hits=4 misses=1 writes=4 failed=1 duplicates=130"] if telemetry else []
        if reports != expected:
            raise RuntimeError(f"Unexpected shader cache reports with PC5_TELEMETRY={telemetry}: {reports!r}")
        if not telemetry and b"radv/ps5: shader cache " in binary.read_bytes():
            raise RuntimeError("Release retained the shader cache report")


def main():
    mesa = Path(sys.argv[1]).resolve()
    for telemetry in (0, 1):
        check(mesa, telemetry)


if __name__ == "__main__":
    main()
