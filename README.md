# RTE: Runtime Texture Enhancement

RTE by Press5elect: one texture enhancement engine for two PS5 emulators, OGBox (original Xbox,
hakuX) and Crux2 (PlayStation 2, PCSX2). Each emulator links it statically and keeps its own
Vulkan device; RTE borrows that device and records its work into the emulator's own command
buffers. It never creates a device or a queue, never submits on its own and never waits for the
GPU.

The design, and the audit of both emulators it rests on, is in
[`docs/phase0-audit.md`](docs/phase0-audit.md).

## Status

Commits 1 and 2 of the roadmap in that document: the core, and the shaders as precompiled compute
SPIR-V. There is no Vulkan backend yet: nothing records or runs these shaders in an emulator.

| Part | Header | What it is |
| --- | --- | --- |
| RTEConfig | `rte/config.h` | Every setting. The defaults are OGBox's texture upscaling's (tex/texup.h); off by default |
| TextureIdentity | `rte/identity.h` | Content keys: never 0; extra state folded in the way OGBox folds alpha coverage |
| TextureClassifier | `rte/classifier.h` | Which textures may be enhanced (size, shape, colour, texture packs win) |
| AdaptiveScaler | `rte/scaler.h` | The image's size, levels, format and bytes (OGBox's plan, exactly); one optional memory rule |
| TextureCache | `rte/cache.h` | Images by key within a byte budget, least recently sampled out first, with generations |
| TextureRegistry, TextureScheduler | `rte/registry.h`, `rte/scheduler.h` | When an image is made and which image a texture samples |
| RTEStats | `rte/stats.h` | The counters for the emulator's log line |
| References | `rte/reference.h` | Each shader's CPU reference: OGBox's edge-directed Lanczos-2, Lanczos-3, EASU, EASU + RCAS, OGBox's BC1/BC2/BC3 encoder |
| Shaders | `rte/shaders.h` | The compute shaders as SPIR-V words, their bindings and push constants |
| C interface | `rte/rte_c.h` | All of the above for adapters written in C (OGBox's renderer) |

With the defaults, the scheduler, cache, plan and edge-directed filter do what OGBox's texture
upscaling does now. The parity test checks this against OGBox's own `tex/texup.h` and
`tex/texbc.h`: the filter gives the same bytes, the block encoder the same words, and the plan and
the cache make the same choices.

### The shaders

`shaders/` holds the GLSL, `src/spirv/rte_spirv.inc` the SPIR-V the library embeds (SPIR-V 1.3,
Vulkan 1.1; nothing is compiled or loaded at run time). Every shader is a compute shader, one
output texel (or one 4x4 block) an invocation, so it can be recorded into an emulator's command
buffer between its own passes.

| Shader | What it does |
| --- | --- |
| `edge_lanczos2` | OGBox's edge-directed Lanczos-2 (its texture upscaling's filter), unchanged |
| `lanczos3` | Separable Lanczos-3, premultiplied alpha |
| `easu` | AMD FSR1 EASU for textures: premultiplied alpha, wrap or clamp as the texture does |
| `easu_premul` + `rcas` | EASU, then AMD FSR1 RCAS on premultiplied RGBA |
| `bc_encode` | OGBox's BC1/BC2/BC3 encoder, so an upscaled DXT texture stays DXT |

Where RTE departs from AMD's FSR1 for textures, and why (each shader's header has the detail):

- EASU and RCAS work on premultiplied RGBA, so a cut-out's hidden colour never bleeds in.
- RCAS sharpens all four premultiplied components with one lobe, alpha in the limiter. AMD's alpha
  pass-through sharpened a cut-out's colour but not its alpha, which darkened its rim (red 255
  fell to 234 at alpha 96 in the reference test).
- RCAS divides exactly where AMD uses an approximate reciprocal: on a texture, which is filtered
  once and kept, that approximation darkened every flat area by a byte.
- EASU rounds its half-float temporary itself: drivers may round that store toward zero
  (lavapipe does), which moved up to 6% of RCAS's bytes by up to 6.

The GPU test (`-DRTE_GPU_TESTS=ON`) runs every shader on a Vulkan device and compares the results
with the CPU references. On lavapipe (Mesa main), the float filters' largest difference is 1 in
255, in at most 0.01% of the bytes; the block encoder gives the same words bit for bit.

Coming next (in order): the Vulkan backend on borrowed handles; the OGBox adapter (behind a
default-off setting, with OGBox's own upscaler kept as the fallback and as the comparison); FSRCNN. Nothing in this repository has run on a console yet.

## Building and testing

```bash
cmake -S . -B build -G Ninja
ninja -C build
ctest --test-dir build --output-on-failure
```

The parity test needs hakuX with OGBox's patch applied:

```bash
git clone https://github.com/rfandango/hakuX /path/to/hakuX
git -C /path/to/hakuX checkout a7cdb5a975e31730d488c47f6f10440b16c1e6f4
git -C /path/to/hakuX apply /path/to/OGBox/ps5/patches/hakux/ps5.patch
cmake -S . -B build -G Ninja -DRTE_HAKUX_DIR=/path/to/hakuX
```

The GPU test needs Vulkan headers, a loader and a device (lavapipe will do):

```bash
cmake -S . -B build -G Ninja -DRTE_GPU_TESTS=ON
VK_DRIVER_FILES=/path/to/lvp_icd.x86_64.json ctest --test-dir build --output-on-failure
```

After changing a shader, run `tools/make-spirv.sh` with the newest glslang (it uses spirv-val
too, when it finds it). The configure step stops when a shader no longer matches the embedded
SPIR-V.

The library is C++17 with a C11 interface and has no dependencies; only the GPU test needs
Vulkan. Building it creates no files outside `build/`.

## Licence

GPL-3.0-or-later (`LICENSE`), with the attribution terms in `NOTICE`. Keep "RTE by Press5elect",
and "OGBox by Press5elect" for the parts made from OGBox, in every copy and every work made from
it, including a work produced by an AI system or another automated tool.
