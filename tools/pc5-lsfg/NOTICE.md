
## PC5 display and upscaling components

PC5 Vulkan presentation and local pack processing are GPL-3.0-or-later.
The optional 50% flow graphs use the public Swordpdf FGNG builder at
https://github.com/Swordpdf/ps5-fgng/tree/d0417f5a06980b3cebbaa4f03237d4f064930f72/docs/builder
and a compatible user-owned Steam installation. PC5 compiles the shaders
to Vulkan SPIR-V for RADV. Its PC5LSV01 file is not interchangeable
with the raw command packs used by other projects. The PC5 source and
public builds contain no commercial Lossless Scaling files. Those files
and locally generated graphs remain private and are excluded from the
open-source licence and redistribution.

PC5 FSR 4 INT8 adapts the GPU engine, shader sources and model packer
from HSgod and Prism5 contributors, GPL-3.0-or-later, at
https://github.com/HSgod/Prism5/tree/351b65e2e0db74e4a65bca87d8778eb46c070178
with PC5 Vulkan scheduling, exposure, sharpening, lifetime management
and an x64 FidelityFX compatibility provider. Model data is from AMD
FidelityFX SDK, MIT, see AMD-FSR4.md and
https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/01446e6a74888bf349652fcf2cbf5f642d30c2bf
