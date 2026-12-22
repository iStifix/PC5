#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the actual mapping probe against a private host RAM file."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile


def main():
    root = Path(sys.argv[1]).resolve() / "wine/ps5"
    flags = shlex.split(os.environ.get("CFLAGS", "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"))
    with tempfile.TemporaryDirectory(prefix="pc5-batch-map-") as tmp:
        exe = Path(tmp) / "probe"
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                        *flags, "-UNDEBUG", "-I", root, Path(__file__).with_suffix(".c"), "-o", exe],
                       check=True, timeout=25)
        for case, stage, held, cleanup in (
            ("ok", 0, 0, 0), ("reserve", 3, 0, 0), ("allocate", 4, 0, 0),
            ("bad_offset", 4, 128, 0), ("map", 5, 0, 0), ("moved", 5, 128, 0),
            ("scalar_prot", 6, 0, 0), ("scalar_unmap", 7, 128, 1),
            ("partial", 8, 0, 0), ("batch_refused", 8, 0, 0), ("changed", 8, 128, 0),
            ("read_denied", 9, 0, 0), ("short_range", 9, 0, 0), ("query", 9, 0, 0),
            ("corrupt", 10, 0, 0), ("unmap", 0, 128, 2), ("release", 0, 128, 4),
            ("clock", 8, 0, 0), ("disabled", 1, 0, 0),
        ):
            run = subprocess.run([exe, case], check=True, timeout=5, text=True, stderr=subprocess.PIPE)
            assert run.stderr.count("wine-ps5: batch_map ") == 1, run.stderr
            row = dict(pair.split("=", 1) for pair in run.stderr.strip().split()[2:])
            assert int(row["ok"]) == (case == "ok"), (case, row)
            assert (int(row["stage"]), int(row["held_kib"]), int(row["cleanup"])) == (stage, held, cleanup), (case, row)
            assert int(row["count"]) == 2 and int(row["size"]) == 65536
            if case == "ok":
                assert int(row["processed"]) == 2 and int(row["rc"]) == 0
                assert int(row["scalar_ns"]) == 200 and int(row["batch_ns"]) == 130
        print("Wine BatchMap: 19 cases including real byte round trip, denied access, partial map and quarantine passed")


if __name__ == "__main__":
    main()
