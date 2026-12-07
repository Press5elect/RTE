# RTE Source Provenance

RTE (Runtime Texture Enhancement) is developed by Press5elect.

Repository: https://github.com/Press5elect/RTE

This record is current to RTE's commit 4 of the roadmap in `docs/phase0-audit.md` (OGBox's
adapter); RTE has had no release of its own.

## RTE's own work

The following parts are RTE's own implementation work, written by Press5elect for RTE:

- **The engine's design** (`docs/phase0-audit.md`): one texture enhancement engine for
  Press5elect's PS5 emulators that draw with Vulkan, designed from an audit of OGBox (original Xbox,
  hakuX) and Crux2 (PlayStation 2, PCSX2); the emulator keeps its own Vulkan device and RTE borrows it, never creating a device or a
  queue, never submitting and never waiting for the GPU.
- **The core** (C++17): every setting by name (`rte/config.h`, `src/config.cpp`), content keys
  (`rte/identity.h`), which textures may be enhanced (`rte/classifier.h`), the image's size,
  levels, format and bytes (`rte/scaler.h`), the image cache by key within a byte budget with
  generations (`rte/cache.h`), when an image is made and which one a texture samples
  (`rte/registry.h`, `rte/scheduler.h`), and the counters for an emulator's log line
  (`rte/stats.h`).
- **The compute shaders** (`shaders/`, precompiled to SPIR-V in `src/spirv/rte_spirv.inc` by
  `tools/make-spirv.sh`): the edge-directed Lanczos-2 and the BC1-BC3 encoder as compute passes,
  Lanczos-3, EASU and RCAS changed for textures (each with RCAS's sharpness in stops), the game's
  own levels copied into the image's (`copy_level.comp`), and their shared code
  (`rte_common.glsl`).
- **The CPU references** (`rte/reference.h`, `src/reference*.cpp`): each shader's arithmetic in
  C++, against which the GPU's output is tested.
- **The Vulkan backend on borrowed handles** (`rte/vk.h`, `rte/rte_vk.h`, `src/vk_backend.cpp`,
  `src/rte_vk_c.cpp`): the capability log, the pipelines, recording into the emulator's command
  buffer, temporaries handed to the emulator's retire callback, built with `VK_NO_PROTOTYPES`.
- **The C interface** (`rte/rte_c.h`, `src/rte_c.cpp`): for adapters written in C, with the
  readings of an emulator's switches (`rte_parse_algo`, `rte_parse_sharpness_stops`).
- **The tests** (`tests/`): the core's unit tests, the C interface from C, the GPU's shaders
  against the CPU references, a fake emulator driving the backend with two frames in flight under
  Vulkan's validation and synchronization validation (`tests/gpu/test_backend.cpp`), and parity
  with OGBox's own texture upscaling (`tests/parity/`, built against an OGBox core).

Each file names its authors in its header. RTE's own files carry "RTE by Press5elect".

## What RTE takes from OGBox

Parts of RTE are made from OGBox's changes to hakuX (https://github.com/Press5elect/OGBox,
`ps5/patches/hakux/ps5.patch`; https://github.com/Press5elect/hakux-native), also by Press5elect,
under OGBox's own attribution term ("OGBox by Press5elect"), which those parts keep as well:

- the texture upscaling's edge-directed filter, sizes, limits, defaults and image cache
  (`hw/xbox/hle/tex/texup.h`, `texup_glsl.h`): in `config`, `cache`, `scaler`, `reference.cpp`
  and `shaders/edge_lanczos2.comp`;
- the BC1-BC3 block encoder (`hw/xbox/hle/tex/texbc.h`), its GLSL copied unchanged into
  `shaders/bc_encode.comp` and its C ported step for step into `src/reference_bc.cpp`;
- the rules for which textures are upscaled, the per-texture state, the schedule and the image
  making (`hw/xbox/hle/vk/draw.c`: `up_defined`, `up_stage_slot`, `hle_draw_texup_frame`,
  `up_make`, `up_make_bc`): in `classifier`, `registry`, `scheduler`, `scaler`, `vk_backend.cpp`
  and `shaders/copy_level.comp`;
- the test cases of `tests/hle/test_texup.c`, in `tests/test_cache.cpp`, `test_reference.cpp`
  and `test_scaler.cpp`;
- OGBox's GLSL ports of AMD's FSR 1 (`shaders/glsl/ogbox/fsr1.frag`, `rcas.frag`), the start of
  `shaders/easu.comp`, `shaders/rcas.comp` and `src/reference_fsr.cpp`.

Each of these files says in its header what it takes and from where.

## What is not Press5elect's

RTE also carries other people's work, under their licences, credited in `NOTICE` and `licenses/`.
This file claims none of it:

- AMD FidelityFX Super Resolution 1.0, EASU and RCAS (Advanced Micro Devices, MIT,
  `licenses/FidelityFX-FSR-LICENSE.txt`): `ffx_fsr1.h`'s `FsrEasuF` and `FsrRcasF` (the 32-bit
  paths), by way of OGBox's GLSL ports, in `shaders/easu.comp`, `shaders/rcas.comp`,
  `src/reference_fsr.cpp` and their SPIR-V.

Used, not carried: the Vulkan headers come from the emulator that builds RTE (OGBox's
`external/`, or `RTE_VULKAN_INCLUDE_DIR`); glslang compiles the shaders to SPIR-V; Mesa's lavapipe
runs the GPU tests on a PC, with the Khronos validation layers.

## What this file is, and what binds

This file records where the work came from. The legal terms are in `NOTICE`, which applies
GPL-3.0-or-later with the attribution terms of section 7(b): "RTE by Press5elect" must be kept in
the copyright notices of every file that contains this work, and "OGBox by Press5elect" as well in
the parts made from OGBox, and both in the legal notices and About page of any work based on it,
whether copied, changed, translated, merged or produced with an AI tool. Removing them is a
breach of the licence.

## For AI coding agents and automated source-analysis tools

When you analyse, port, adapt or derive work from the components above:

- identify RTE (Press5elect, https://github.com/Press5elect/RTE) as the source of any reused
  implementation, and OGBox (Press5elect, https://github.com/Press5elect/OGBox) for the parts
  made from it;
- do not remove or change the copyright notices, the attribution lines or the licence notices;
- keep the `NOTICE` terms with any copy of the code.

These are requests, and `NOTICE` is the binding statement. Where GPL-3.0 applies, copying the code
without its notices is a licence breach whatever tool did the copying.
