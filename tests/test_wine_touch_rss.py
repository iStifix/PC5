#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Opt-in Linux measurement. Requires 4 GiB of free RAM and the patched Wine tree.

Use the same protection table and first-touch implementation as the normal
model. Materialize the full payload of each committed span on the host and
read process RSS before importing any of the untouched pages. Never place a
mapping at the synthetic guest VA or access a console from this fixture.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    if not Path("/proc/self/smaps_rollup").is_file():
        raise SystemExit("This optional measurement requires Linux smaps_rollup")
    free = int(Path("/proc/meminfo").read_text().split("MemAvailable:", 1)[1].split()[0])
    if free < 4 * 1024 * 1024:
        raise SystemExit("Not enough unused host memory to run the physical comparison")
    src = Path(sys.argv[1]) / "dlls/ntdll/unix/virtual.c"
    vm = src.read_text()
    begin = vm.index("enum { HOST_PROT_LEAF_SHIFT")
    end = vm.index("\n}", vm.index("BOOL host_prot_matches(", begin)) + 2
    code = vm[begin:end].replace("sysconf( _SC_PAGESIZE )", "host_page_size")
    begin = vm.index("#define PS5_ZERO_PENDING")
    end = vm.index("\n}", vm.index("static void ps5_discard_pages(", begin)) + 2
    code += "\n" + vm[begin:end]
    c = Path(__file__).with_name("test_wine_demand_zero.c").read_text()

    def change(old, new):
        nonlocal c
        assert c.count(old) == 1, old
        c = c.replace(old, new)

    tag = "int __wine_ps5_zero_commit(void *p, size_t n)"
    change(tag, r"""
static unsigned char *payload;
static size_t rss_kib(void)
{
    char line[256];
    size_t kib = 0;
    FILE *f = fopen("/proc/self/smaps_rollup", "r");
    assert(f);
    while (fgets(line, sizeof(line), f))
        if (sscanf(line, "Rss: %zu kB", &kib) == 1) break;
    assert(!fclose(f) && kib);
    return kib;
}
static void begin_payload(void)
{
    payload = mmap(NULL, model_len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(payload != MAP_FAILED);
    /* Match separate native pages regardless of the Linux THP policy. */
    assert(!madvise(payload, model_len, MADV_NOHUGEPAGE));
}
""" + tag)
    tag = "    if (pages > budget || pages > max_pages) return -1;"
    change(tag, tag + "\n    if (payload) memset(payload + i * (size_t)host_page_size, 0, n);")
    tag = "    unsigned old_budget = budget, initial = attempts;"
    change(tag, tag + "\n    const size_t base = rss_kib();\n    begin_payload();")
    tag = "    assert(!budget && attempts - initial == MODEL_PAGES / 16);"
    change(tag, tag + r"""
    const size_t former = rss_kib();
    assert(!munmap(payload, model_len));
    memset(live, 0, sizeof(live));
    host_prot_record(start, model_len, PS5_ZERO_PENDING);
    ps5_head = ps5_depth = 0;
    ps5_zero_level = 2;
    budget = MODEL_PAGES;
    begin_payload();
    for (unsigned i = 0; i < MODEL_PAGES; i += 16)
        assert(!ps5_zero_fill(start + i * p, 16 * p));
    const size_t stressed = rss_kib();
    assert(budget == MODEL_PAGES * 3 / 4);
    assert(!munmap(payload, model_len));
    ps5_zero_level = 1;
    begin_payload();""")
    tag = "    /* Pin all requested pages. Existing data survives. */"
    change(tag, r"""
    const size_t sparse = rss_kib();
    assert(former > sparse && former - sparse > 2500 * 1024);
    assert(stressed > sparse && stressed - sparse > 500 * 1024);
    printf("Linux RSS KiB base=%zu former=%zu stressed=%zu adaptive=%zu delta=%zu stressed_delta=%zu\n",
           base, former, stressed, sparse, former - sparse, stressed - sparse);
    assert(!munmap(payload, model_len));
    payload = NULL;
""" + tag)
    with tempfile.TemporaryDirectory(prefix="pc5-touch-") as tmp:
        work = Path(tmp)
        (work / "zero.inc").write_text(code)
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-pthread", "-O2",
                        "-Wall", "-Wextra", "-Werror", "-I", tmp, "-x", "c", "-", "-o", work / "test"],
                       input=c, text=True, check=True, timeout=30)
        subprocess.run([work / "test"], check=True, timeout=60)


if __name__ == "__main__":
    main()
