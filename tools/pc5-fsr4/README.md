# PC5 FSR4 INT8 compute backend

The PC5 provider in `../pc5-ffx` translates a supported FFX dispatch
into a `Pc5Fsr4Frame`. This directory contains the Vulkan recorder and
the offline build for its shader and model data. The recorder has no
queue, loader dependency, file access or device waits. All operations
use the function pointers supplied by the calling backend.

## Provenance

* The files in `prism/` are from `HSgod/Prism5` at
  `351b65e2e0db74e4a65bca87d8778eb46c070178`, GPL-3.0-or-later.
  Copyright (C) 2026 HSgod & Prism5 Contributors. The license text is
  identical to the PC5 root `LICENSE`. Files retain their upstream notices.
  Original paths are `src/gpu/fsr4i8_engine.{c,h}`,
  `src/gpu/shaders/opti_fsr4i8_*.comp`, `scripts/pack_fsr4_byo.py` and
  `third_party/shaders/opti_{exp,rcas}.comp`. The last two derive from
  windystrife/ps5-vicefx. RCAS includes AMD FidelityFX code under MIT.
* AMD model inputs come from `GPUOpen-LibrariesAndSDKs/FidelityFX-SDK`
  commit `01446e6a74888bf349652fcf2cbf5f642d30c2bf`. The original
  path begins with `Kits/FidelityFX/upscalers/fsr4/internal/shaders/`.
  The MIT notice from `docs/license.md` and RCAS attribution are in
  `AMD-LICENSE.md`. Include this file with the built provider.
* `models.json` pins each AMD input and each resulting Prism5 FSR4P501
  pack by SHA-256. Only the public HLSL and initializers are downloaded.
  The offline packer belongs to Prism5. No external DLL or device access
  is part of the build. Generated data belong in the build cache.

## Building and testing

The build uses Python 3, curl, glslangValidator, spirv-opt and spirv-val.
From the project root with the PC5 build cache in `$B`, run

```sh
python3 -B tools/pc5-fsr4/build.py --out "$B/pc5-fsr4/generated"
bash tools/pc5-fsr4/test.sh "$B/pc5-fsr4"
```

Add `--offline` to prohibit downloads. The default AMD input directory
is `$B/pc5-fsr4/amd`. An alternate `--models` directory may contain the
same six subdirectories and filenames listed in `models.json`. The test
always runs offline. It builds the model/plan test with ASan and UBSan
and runs a headless Vulkan dispatch and readback. It prefers lavapipe
where installed. Set `VK_ICD_FILENAMES` to select a different driver or
`PC5_FSR4_VULKAN_TEST=0` to run only the portable plan test.

Link `pc5_fsr4.c` and `prism/fsr4i8_engine.c` with the provider. Include
the generated directory and Vulkan headers. The build transforms the
Prism5 POST shader for a write-only FFX target. The RCAS variant uses
the full-resolution filter and decodes the current frame's history.
Auto exposure uses the continuous Prism5 estimator with read-only
constants and a 4×1 R32F state. Reset decisions stay with the recorder.
The base graph has 14 dispatches and three push descriptor updates.
Auto exposure and RCAS add one dispatch each when requested.

The PRE and POST kernels are locally adapted for the FFX raster jitter
convention. Both color sampling and the cooperative tile bounds add the
offset in render pixels. The depth search stays on its own grid. Motion
vectors retain the separate previous-minus-current jitter cancellation.
The Vulkan test follows crossing lines through opposite offsets, a camera
pan and a stationary hold. It checks the position in render pixels.

The automatic selector tolerates rounded-up Quality render extents when
both axes corroborate the 1.49 to 1.50 scale window. This extends the v07
dispatch rule at the lower edge using its creation threshold. A change
from 1706 to 1707 pixels at 2560×1440 with 960 input rows now stays in
Quality without resetting history. Explicit presets and DRS stay fixed.

## Lifetime and compatibility

Use Vulkan 1.1 or later with shaderFloat16 and VK_KHR_push_descriptor
enabled. A Vulkan 1.4 device that explicitly enabled pushDescriptor can
also use the core entry point. Both routes require ten push descriptors. Supply sampled
float-compatible 2D color, depth and motion views, optionally exposure,
and a storage output. The frame uses mip 0 and layer 0 of single-sample
optimal images. Supported output formats are RGBA16F, RGBA32F and RGBA8
UNORM. B10G11R11 UFLOAT and A2B10G10R10 UNORM additionally require
shaderStorageImageExtendedFormats. The output alpha is one.

Use one serialized stream per context and submit exactly once in record
order on the same queue. Input and output layouts are restored unless
the caller provides explicit final layouts. The recorder changes the
compute pipeline, descriptors and push constants. The caller must
restore its bindings for its own subsequent work.

The command stream updates the constants buffer before PRE. Compute
barriers serialize scratch reuse, history and recurrent data. PRE has
finished reading the previous history before POST overwrites it. The
context therefore uses one history image, one recurrent image and one
reprojection image, plus a single scratch buffer. Weights cost 252,960
bytes per selected model before allocator alignment and are immutable.

Borrowed image views must remain valid through GPU completion. A frame
that needs transient views uses one of 16 slots. Call `pc5_fsr4_retire`
only with a completed serial number. When all slots are occupied,
`VK_NOT_READY` leaves the command buffer untouched. A failed setup
does not advance history. Destroy the context only after the application
has finished using all recorded commands.

The implementation uses Prism5's INT8 weight expansion and packed
FP16 arithmetic. It has no frame-generation pass. Host validation
checks the graph and output. It does not establish visual equivalence
with AMD's signed libraries or performance on a console.

The PC5 pre-pass records current scene depth in the unused alpha
channel of the internal reprojection surface. The post-pass carries
it unblended into private history. At the next frame the central
bilinear sample returns both colour and depth. A depth discontinuity
with a colour mismatch reduces the contributions of both reprojected
colour and recurrent features. This adds no texture or dispatch and
leaves the application's output alpha unchanged. The orbit test covers
both depth conventions, valid and conflicting motion at the silhouette,
stationary texture contrast and residual error on the revealed wall.
