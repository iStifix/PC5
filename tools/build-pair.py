#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build PC5 variants sequentially in one compiler cache. Publish only verified pairs."""
import argparse
import hashlib
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
import tempfile
import zipfile

TITLE = "PPSA11018"
MODES = ("Release", "Debug")
MANIFEST = "pc5/manifest.txt"
DRIVER = "win/wine/lib/wine/x86_64-unix/libvulkan.prx"
STEPS = "title radv tools hostwine wineps5 dxvk vkd3d zink package app".split()
MARKERS = {
    "eboot.bin": (b"WINE_PS5_TRACE_STARTUP", b"PC5 file cache views=", b"PW_WINE64 alive tick=",
                  b"PC5 pager open_us=", b"PW_REPORT/1", b"session-%u.start.log"),
    DRIVER: (b"radv/ps5: checkpoints enabled", b"backing_us=", b"radv/ps5: phases deps_us=",
             b"pc5_lsfg: real=", b"pw_pc5_hud: second fps=", b"PC5 acquire extent=",
             b"pc5_lsfg: cpu samples=", b"PC5 scanout submitted=", b"pc5_lsfg: resolve transfer="),
    "pc5/pc5_fsr4.dll": (b"PC5 FFX FSR4 model=",),
    "win/wine/lib/wine/x86_64-unix/ntdll.prx": (b"wine-ps5: residency ", b"wine-ps5: swap_aio enabled="),
    "pc5/prefix/drive_c/windows/system32/d3d12core.dll": (b"PC5 vk_live ",),
}


def digest(stream):
    result = hashlib.sha256()
    while chunk := stream.read(1 << 20):
        result.update(chunk)
    return result.hexdigest()


def verify(path, mode):
    if mode not in MODES:
        raise ValueError(mode)
    prefix = TITLE + "/"
    with zipfile.ZipFile(path) as archive:
        names = archive.namelist()
        expected = {}
        for line in archive.read(prefix + MANIFEST).decode("utf-8").splitlines():
            if line.startswith("#"):
                continue
            name, size, checksum = line.split("\t")
            if not name or name in expected or PurePosixPath(name).is_absolute() or ".." in name.split("/") or "\\" in name:
                raise ValueError(f"Invalid manifest path {name!r}")
            expected[name] = (int(size), checksum)
        if len(names) != len(expected) + 1 or set(names) != {prefix + n for n in (*expected, MANIFEST)}:
            raise ValueError("Archive and manifest lists differ")
        if not MARKERS.keys() <= expected.keys():
            raise ValueError("Missing executable or driver")
        for name, (size, checksum) in expected.items():
            info = archive.getinfo(prefix + name)
            if (name == "eboot.bin" or name.endswith(".prx")) and not (info.external_attr >> 16) & 0o111:
                raise ValueError(f"Missing executable mode for {name}")
            with archive.open(info) as stream:
                if info.file_size != size or digest(stream) != checksum:
                    raise ValueError(f"Bad digest or size for {name}")
            if name in MARKERS:
                data = archive.read(info)
                if name == DRIVER and b"pw_pc5_hud_tick" not in data:
                    raise ValueError(f"{mode} is missing the optional FPS overlay")
                if mode == "Release" and name == "eboot.bin" and b"/v1/ping" in data:
                    raise ValueError("Release includes session heartbeat")
                for marker in MARKERS[name]:
                    if (marker in data) != (mode == "Debug"):
                        raise ValueError(f"{mode} trace mismatch in {name}: {marker!r}")
    with path.open("rb") as stream:
        return digest(stream)


def publish(output, stage):
    names = []
    for mode in MODES:
        name = f"{TITLE}-{mode}.zip"
        sha = verify(stage / name, mode)
        (stage / (name + ".sha256")).write_text(f"{sha}  {name}\n", encoding="ascii")
        print(f"Verified {name} {sha}", flush=True)
        names.extend((name, name + ".sha256"))
    old = stage / "previous"
    old.mkdir()
    for name in names:
        path = output / name
        if path.is_symlink() or (path.exists() and not path.is_file()):
            raise ValueError(f"Invalid destination {path}")
        if path.exists():
            try:
                os.link(path, old / name)
            except OSError:
                shutil.copy2(path, old / name)
    replaced = []
    try:
        for name in names:
            (stage / name).replace(output / name)
            replaced.append(name)
    except BaseException:
        for name in reversed(replaced):
            if (old / name).exists():
                (old / name).replace(output / name)
            else:
                (output / name).unlink()
        raise
    # Retire only legacy PC5 archive names in this output directory.
    for path in output.iterdir():
        if re.fullmatch(r"PPSA11018(?:-r[0-9]+)?\.zip(?:\.sha256)?", path.name) and path.is_file() and not path.is_symlink():
            path.unlink()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("cache", type=Path)
    args = parser.parse_args()
    args.output.mkdir(exist_ok=True, parents=True)
    args.cache.mkdir(exist_ok=True, parents=True)
    script = Path(__file__).resolve().with_name("build.sh")
    with tempfile.TemporaryDirectory(prefix=".pc5-pair-", dir=args.output) as staging:
        stage = Path(staging)
        for mode in MODES:
            with tempfile.TemporaryDirectory(prefix="pair-", dir=args.cache) as work:
                env = dict(os.environ, PC5_TRACE=str(int(mode == "Debug")), PC5_RELEASE=work,
                           PC5_BUILD_DIR=str(args.cache.resolve()))
                print(f"Building {mode}", flush=True)
                subprocess.run(["bash", script, *STEPS], env=env, check=True)
                shutil.move(Path(work) / (TITLE + ".zip"), stage / f"{TITLE}-{mode}.zip")
        publish(args.output, stage)


if __name__ == "__main__":
    main()
