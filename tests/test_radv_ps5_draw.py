#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the PS5 queue's draw snapshots with the submission fixture."""
import tempfile
from test_radv_ps5_submit import run_fixtures


def main():
    with tempfile.TemporaryFile(mode="w+") as report:
        run_fixtures(("draw",), report)
        report.seek(0)
        log = report.read()
    reports = [line for line in log.splitlines() if line.startswith("radv/ps5: draw ")]
    assert reports == [
        "radv/ps5: draw seq=11 index=3 draws=2 packet=7 op=39 elements=12"
        " known=1ff target=0 shader=f z=1 color=4 eqaa=2 cb=3 db=5 onchip=6 ge=7"
    ], reports
    assert "deadcafe" not in log and "baadf00d" not in log
    print("PS5 draw snapshots, predicates, register bounds, holes and retirement passed")


if __name__ == "__main__":
    main()
