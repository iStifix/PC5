#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate a C header from the six Prism5 kernels and AMD release 7 models."""
import argparse
import hashlib
import json
from pathlib import Path
import runpy
import struct
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
PRISM = HERE / "prism"
PRESETS = ("quality", "balanced", "performance", "native", "drs", "ultraperf")
SHADERS = ("pre", "cnb", "conv2s2", "fnb", "fnb_ct2d", "post")
OUTPUTS = ("rgba16f", "rgba32f", "rgba8", "r11f_g11f_b10f", "rgb10_a2")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def input_file(cache, relative, source, offline):
    path = cache / relative
    expected = source["source"][relative]
    if path.is_file() and digest(path.read_bytes()) == expected:
        return
    if offline:
        raise ValueError(f"missing or changed AMD input {path}")
    url = "https://raw.githubusercontent.com/{repo}/{commit}/{path}".format(**source) + relative
    result = subprocess.run(["curl", "--fail", "--silent", "--show-error",
                             "--max-time", "6", "--connect-timeout", "5",
                             "--max-filesize", "1048576", url], check=True, stdout=subprocess.PIPE)
    if digest(result.stdout) != expected:
        raise ValueError(f"unexpected AMD input {relative}")
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as f:
        f.write(result.stdout)
    Path(f.name).replace(path)


def compile_shader(work, name, fmt):
    source = PRISM / f"opti_fsr4i8_{name}.comp"
    if name == "exp":
        # A read-only SSBO aliases the same 128-byte constants as PRE.
        # PC5 owns reset, and discards uninitialized state on first use.
        text = (PRISM / "opti_exp.comp").read_text(encoding="utf-8")
        text = text.replace("buffer OptiUbo", "readonly buffer OptiUbo")
        # The PC5 provider uses the continuous mode only.
        start = text.index("    if (step_mode) {")
        smooth = text.index("        anchor = sm;\n        float target =", start)
        stop = text.index("        if (fresh)", smooth)
        stores = text.index("    imageStore(exp_state", stop)
        text = text[:start] + text[smooth:stop] + text[stores:]
        text = text.replace("float ev = imageLoad", "float ev = ubo.w[18] != 0u ? 0.0 : imageLoad")
        for field in ("sm", "anchor", "tag"):
            text = text.replace(f"float {field} = imageLoad",
                                f"float {field} = ubo.w[18] != 0u ? 0.0 : imageLoad")
        source = work / "exp.comp"
        source.write_text(text)
    elif name == "rcas":
        # Take only the linear decode and full-resolution RCAS filter.
        # A missing finite result must still initialize every output pixel.
        text = (PRISM / "opti_rcas.comp").read_text(encoding="utf-8").split("vec3 apply_grade(")[0]
        text = text.replace("binding = 2, rgba16f) uniform image2D",
                            f"binding = 2, {fmt}) uniform writeonly image2D")
        source = work / "rcas.comp"
        source.write_text(text + """
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (p.x >= int(ubo.width) || p.y >= int(ubo.height)) return;
    vec3 rgb;
    if (!apply_rcas(p, rgb)) rgb = decode_mulaw(texelFetch(r_rcas_input, p, 0).rgb);
    if (!is_finite_v3(rgb)) rgb = vec3(0);
    imageStore(rw_rcas_output, p, vec4(clamp(rgb, vec3(0), vec3(64000)), 1));
}
""")
    elif fmt:
        # FFX output is write-only. Never read undefined alpha from an
        # external target. Keep history and reprojection in RGBA16F.
        text = source.read_text(encoding="utf-8")
        decl = "binding = 4, rgba16f) uniform image2D rw_output"
        alpha = "preserve_a ? imageLoad(rw_output, hi_p).a : 1.0"
        if text.count(decl) != 1 or text.count(alpha) != 2:
            raise ValueError("unexpected Prism5 POST interface")
        source = work / "post.comp"
        source.write_text(text.replace(decl, f"binding = 4, {fmt}) uniform writeonly image2D rw_output")
                          .replace(alpha, "1.0"), encoding="utf-8")
    out = work / "shader.spv"
    subprocess.run(["glslangValidator", "--quiet", "-V", "--target-env", "vulkan1.1",
                    "-o", out, source], check=True)
    subprocess.run(["spirv-opt", "-Os", "--strip-debug", out, "-o", out], check=True)
    subprocess.run(["spirv-val", "--target-env", "vulkan1.1", out], check=True)
    return out.read_bytes()


def words(stream, name, blob):
    values = struct.unpack("<%dI" % (len(blob) // 4), blob)
    stream.write(f"static const uint32_t {name}[] = {{\n")
    for start in range(0, len(values), 8):
        stream.write("    " + "".join("0x%08xu," % v for v in values[start:start + 8]) + "\n")
    stream.write("};\n")


def generate(out, cache, offline):
    source = json.loads((HERE / "models.json").read_text())
    packer = runpy.run_path(str(PRISM / "pack_fsr4_byo.py"))
    for relative in source["source"]:
        input_file(cache, relative, source, offline)
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out) as temporary:
        work = Path(temporary)
        header = work / "pc5_fsr4_data.h"
        with header.open("w", encoding="ascii", newline="\n") as stream:
            stream.write("/* Generated PC5. Prism5 GPL-3.0-or-later. AMD weights MIT, see AMD-LICENSE.md. */\n")
            for i, preset in enumerate(PRESETS):
                pack, pid, _, _ = packer["pack_from_fsr4_dir"](
                    cache / preset, preset_override="ultra_perf" if i == 5 else preset)
                if pid != i or digest(pack) != source["packs"][preset]:
                    raise ValueError(f"unexpected FSR4P501 pack {preset}")
                words(stream, f"pack_{i}", pack)
            stream.write("static const uint32_t *const packs[] = {pack_0,pack_1,pack_2,pack_3,pack_4,pack_5};\n")
            kernels = [(name, None) for name in SHADERS[:-1]] + [("post", fmt) for fmt in OUTPUTS]
            kernels += [("exp", None)] + [("rcas", fmt) for fmt in OUTPUTS]
            for i, (name, fmt) in enumerate(kernels):
                words(stream, f"spv_{i}", compile_shader(work, name, fmt))
            stream.write("static const struct {const uint32_t *data; size_t bytes;} kernels[] = {\n")
            for i in range(len(kernels)):
                stream.write(f"    {{spv_{i},sizeof(spv_{i})}},\n")
            stream.write("};\n")
        target = out / header.name
        if not target.is_file() or target.read_bytes() != header.read_bytes():
            header.replace(target)
        print(f"PC5 FSR4 INT8: 6 verified AMD models, 6 kernels + exposure/RCAS, 5 output formats, {target}")


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--models", type=Path, help="AMD source cache, defaults to sibling amd/")
    ap.add_argument("--offline", action="store_true")
    args = ap.parse_args()
    generate(args.out, args.models or args.out.parent / "amd", args.offline)
