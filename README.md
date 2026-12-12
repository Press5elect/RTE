# RTE: Runtime Texture Enhancement

RTE by Press5elect: a texture enhancement engine for apps that use Vulkan: games, emulators, or
anything else that draws with it, on the PS5 or a PC. The app links it statically and keeps its own
Vulkan device; RTE borrows that device and records its work into the app's own command buffers. It
never creates a device or a queue, never submits on its own and never waits for the GPU. What ties
it to an app is a small adapter in that app: where its textures are made, RTE is asked for the
enhanced image.

Where it is used so far:

| App | Adapter |
| --- | --- |
| OGBox (original Xbox, hakuX) | Done: in OGBox 1.0.8 |
| Crux2 (PlayStation 2, PCSX2) | Done: 2x, 4x and 6x run on a console; FSRCNN and Real-ESRGAN added (not yet run on a console there) |
| PSFlycast (Dreamcast, Flycast) | Possible: it draws with Vulkan and upscales textures with xBRZ on the CPU, which RTE could do on the GPU |
| PSSwanStation (PlayStation, SwanStation) | Possible: SwanStation has a Vulkan renderer; its textures are read from the console's video memory as it draws, so the adapter has to find where to hook in |

The design, and the audit of OGBox and Crux2 it started from, is in
[`docs/phase0-audit.md`](docs/phase0-audit.md).

## Status

Done: the core, the shaders as precompiled compute SPIR-V, the Vulkan backend that records them on
borrowed handles, OGBox's adapter, and FSRCNN (all five steps of the design document's plan;
FSRCNN is not yet in an OGBox release), and after them Crux2's adapter (below). **In OGBox
1.0.8** (released 2026-12-07): with texture upscaling on, Settings > Graphics > Textures >
**Texture upscaling filter** chooses RTE's Edge-keeping (the default), Lanczos-3, FSR 1 or FSR 1 +
sharpening, or Built-in (OGBox's own pass, without RTE); **Texture upscaling sharpening** sets
FSR 1 + sharpening's strength. Texture upscaling itself stays off by default. The adapter is in
hakux-native's `vk/draw.c` (`tiers11`), and RTE is compiled into the title from OGBox's
`ps5/tools/fetch-rte.sh` at `13fefc06f3`.

**In Crux2** (its work branch, not yet in a release; Crux2 `66fff0f`, `5db23eb`, `0635a74`): Settings >
Picture > Graphics > **Texture Upscaling** (Off, the default; 2x, 4x, 6x), **Texture Upscaling
Filter** (Edge-Keeping, FSR 1, FSR 1 + Sharpening) and **Texture Upscaling Sharpening**. The adapter
is in Crux2's PCSX2 patch (`GS/Renderers/HW/GSTextureCache_RTE.cpp`) on PCSX2's hash cache: a
texture the hash cache keeps by its contents (its `HashCacheKey` folded to RTE's key) is made by
RTE once it has stayed the same for a second, and drawn in its place as a texture pack's is. The
budget is 1 GB (2 GB at 6x), let go when a game closes; textures from 4 texels a side are upscaled;
packs, mipmapped textures and palette textures converted on the GPU are left as they are. RTE is
compiled into the title from Crux2's `ps5/tools/fetch-rte.sh` at `e3bcec4`. On a console: 4x with
two games and all three filters, then 6x with five games, visibly sharper than 4x; RTE's
GPU work 0.01-2.17 ms in a 10 s report, up to 2047 MiB held, every image let go at a game's close.
6x (`e3bcec4`) was made for Crux2, which renders at about six times the PS2's resolution.

| Part | Header | What it is |
| --- | --- | --- |
| RTEConfig | `rte/config.h` | Every setting. The defaults are OGBox's texture upscaling's (tex/texup.h); off by default |
| TextureIdentity | `rte/identity.h` | Content keys: never 0; extra state folded in the way OGBox folds alpha coverage |
| TextureClassifier | `rte/classifier.h` | Which textures may be enhanced (size, shape, colour, texture packs win) |
| AdaptiveScaler | `rte/scaler.h` | The image's size, levels, format and bytes (OGBox's plan, exactly); one optional memory rule |
| TextureCache | `rte/cache.h` | Images by key within a byte budget, least recently sampled out first, with generations |
| TextureRegistry, TextureScheduler | `rte/registry.h`, `rte/scheduler.h` | When an image is made and which image a texture samples |
| RTEStats | `rte/stats.h` | The counters for the emulator's log line |
| References | `rte/reference.h` | Each shader's CPU reference: OGBox's edge-directed Lanczos-2, Lanczos-3, EASU, EASU + RCAS, FSRCNN, Real-ESRGAN's compact network, OGBox's BC1/BC2/BC3 encoder (xBRZ's is xBRZ itself, in the GPU tests) |
| Shaders | `rte/shaders.h` | The compute shaders as SPIR-V words, their bindings and push constants |
| Vulkan backend | `rte/vk.h` | Makes the images in the emulator's command buffer, on its device (`rte_vk`, below) |
| C interface | `rte/rte_c.h`, `rte/rte_vk.h` | All of the above for adapters written in C (OGBox's renderer) |

Factors are 2x, 4x and 6x. 2x and 4x are OGBox's: the image's level 2 (4x) or 1 (2x) is the
game's level 0, and the game's own levels are copied below it. 6x is RTE's own, for an emulator
that renders at about six times the original resolution (a PS2 game at 4K): no level of a 6x image
is the game's size, so it is level 0 and two halvings (6x, 3x, 1.5x), always RGBA8. A texture
whose 6x image would be over 2048 texels a side gets 4x instead, then 2x.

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
| `fsrcnn` | The FSRCNN network on a texture's luma, one fused pass (below) |
| `fsrcnn_merge` | The edge-directed filter's colour and alpha with FSRCNN's luma |
| `esr_first`, `esr`, `esr_last` | Real-ESRGAN's compact network, one layer a dispatch (below) |
| `esr_merge` | Its colour at the factor, with the edge-directed filter's alpha |
| `bc_encode` | OGBox's BC1/BC2/BC3 encoder, so an upscaled DXT texture stays DXT |
| `copy_level` | Copies one of the game's own levels through the emulator's view (its swizzle kept) |
| `xbrz` | Zenju's xBRZ 1.8 with alpha, 2x to 6x, for pixel art, fonts and menus (below) |

Where RTE departs from AMD's FSR1 for textures, and why (each shader's header has the detail):

- EASU and RCAS work on premultiplied RGBA, so a cut-out's hidden colour never bleeds in.
- RCAS sharpens all four premultiplied components with one lobe, alpha in the limiter. AMD's alpha
  pass-through sharpened a cut-out's colour but not its alpha, which darkened its rim (red 255
  fell to 234 at alpha 96 in the reference test).
- RCAS divides exactly where AMD uses an approximate reciprocal: on a texture, which is filtered
  once and kept, that approximation darkened every flat area by a byte.
- EASU rounds its half-float temporary itself: drivers may round that store toward zero
  (lavapipe does), which moved up to 6% of RCAS's bytes by up to 6.

### FSRCNN

`Algo::Fsrcnn` (`fsrcnn` by name) is a small trained super-resolution network: FSRCNN (Dong, Loy
and Tang, 2016) with the x2, x3 and x4 models trained by Saafke's FSRCNN_Tensorflow (Apache-2.0;
`NOTICE`). The weights are embedded (`src/fsrcnn_weights.inc`, 106 KB, made by
`tools/make-fsrcnn-weights.py` from the repository's files at a fixed revision, each checked by its
SHA-256). The network runs on luma only, as it was trained:

- the input is the texture's premultiplied luma, so a cut-out's hidden colour never reaches it;
- `fsrcnn` is one compute pass: an 8 x 8 workgroup takes an 8 x 8 tile of the input and keeps every
  layer of it in shared memory (23 KB), so no layer is written out between passes; 2x and 4x use
  their own model, 6x runs x2 and then x3 on its result;
- `fsrcnn_merge` takes the edge-directed filter's premultiplied colour and alpha at the same factor
  and moves R, G and B alike by the difference between FSRCNN's luma and its own, each kept within
  [0, alpha]: colour and alpha stay the edge filter's, the detail is FSRCNN's;
- RTE's own level correction: the trained models do not return a flat area at its level (x3 and x4
  are up to 3 levels in 255 off in the darks and at the top). Every layer of a flat input is flat,
  so the error is computed exactly for 257 levels and each sub-texel, and subtracted. A flat colour
  then stays within 1 of itself at every factor.

The CPU reference (`rte::fsrcnn_luma` without the correction) gives OpenCV 4.14's `dnn_superres`
output with the same models exactly, at x2, x3 and x4 (`tests/fsrcnn_vectors.h`, made by
`tools/make-fsrcnn-vectors.py`). The device needs `R32_SFLOAT` as a storage image and 23 KB of
compute shared memory; `logCaps()` says whether it can run (`FSRCNN yes`), and where it cannot
`canMake` refuses, so the emulator's own pass makes the image.

FSRCNN runs in fp32 unless the application asks for half precision (`Host::float16`, `float16` in
`RteVkHost`) on a device that enabled `shaderFloat16`; then `fsrcnn16` takes its place
(`logCaps()`: `FSRCNN yes, in half precision`). It keeps the weights as packed f16 pairs and the
layers in shared memory as f16 channel pairs (12 KB instead of 23 KB), and reads each input value
once for all the outputs it feeds; the last layer and the level correction stay fp32. Against the
fp32 reference, colour times alpha is at most 3 in 255 off (mean 0.14, 14% of the bytes differ, on
lavapipe). The stored colour can differ more where alpha is near 0, because dividing by a tiny
alpha magnifies the luma's last bits: the test isolated that to the f16 weights alone, so it is in
the method, not a fault. BC blocks made from it are 0.6% further from the texels than the
reference's. Whether it is faster on a console has not been measured, so it is the application's
choice and off by default.

The GPU test (`-DRTE_GPU_TESTS=ON`) runs every shader on a Vulkan device and compares the results
with the CPU references. On lavapipe (Mesa main), the float filters' largest difference is 1 in
255, in at most 0.01% of the bytes (FSRCNN: 0.002%); the block encoder gives the same words bit for bit.

### Real-ESRGAN

`Algo::Esr` (`esr` by name) is a larger trained network: Real-ESRGAN's compact model
(SRVGGNetCompact) with its released weights `realesr-general-x4v3` (xinntao/Real-ESRGAN,
BSD-3-Clause; `NOTICE`). It works on colour, not only luma, and was trained to undo blur, noise and
JPEG compression as well as low resolution (its paper's degradation model). It is 34 layers of 3 x 3 convolutions, 64 channels wide,
and costs about 1.2 million multiply-adds a source texel, about 100 times FSRCNN's. The weights
are embedded as half-precision pairs (`src/esr_weights.inc`, 2.4 MB of words, made by
`tools/make-esr-weights.py` from the release file, checked by its SHA-256).

- The input is the texture's premultiplied RGB. Each layer pads the way the texture samples
  (wrapped on an axis that wraps, the edge repeated on one that clamps), where the original pads
  with zeros: a tiling texture stays seamless.
- `esr_first`, 32 `esr` layers and `esr_last` run once at 4x, one dispatch a layer with a barrier
  between them. The activations are half-precision pairs in a buffer (256 bytes a source texel);
  the arithmetic is fp32, so `shaderFloat16` is not needed. An 8 x 8 workgroup keeps its tile and
  border (10 x 10 texels, 12.8 KB) in shared memory and each invocation computes all 64 outputs of
  its texel, so every weight is read by all 64 at once.
- `esr_last` applies the pixel shuffle and adds the input, into an rgba16f image at 4x.
- `esr_merge` resamples that to the factor (4x as it is, 2x by a 2 x 2 average, 6x by Catmull-Rom),
  keeps each colour within [0, alpha] of the edge-directed filter's result, and takes its alpha.

The CPU reference (`rte::esr`) matches a NumPy implementation within 4e-6 (`tests/esr_vectors.h`,
made by `tools/make-esr-vectors.py`), which in turn matched PyTorch's run of the same network
within 2e-6 when it was made. On lavapipe, the GPU's result, compared as colour times alpha, is at
most 1 in 255 off the reference at 2x, 4x and 6x, in 2% of the bytes; BC blocks made from it are
within 0.02% as close to the texels as the reference's. Like the original model, a flat colour
comes back up to 4 in 255 off. The device needs `R16G16B16A16_SFLOAT` storage images and 12.8 KB of
shared memory (`Caps::esr`). In one recording, sources over 512 x 512 texels are refused (their
activations would take 64 MiB); a network in steps takes sources up to 1024 x 1024 (256 MiB, one
network at a time) where the device has `vkCmdDispatchBase` (`Caps::esrBands`, below).

The network is too heavy for one frame, so it can be spread over several: `netBegin`
(`rte_vk_net_begin`) records its first layer and keeps its activations, `netStep` records up to a
given number of its 32 body layers in a frame and says how many are left, and once none are,
`make` with the network (`rte_vk_make_net`) records the last layer and the image; `netCancel`
lets a network go. The texture may change between frames, so the application checks it is the
same before the last call or cancels. `gpuStats()` learns one layer's GPU time per source texel
(`nsPerNetUnit`) from the frames that only stepped networks, so the application can choose how
many layers fit its budget. The backend test makes an image in 7 frames of 5 layers and gets the
same bytes as in one recording.

`netWork` does the same in row bands of 8 texels where the device has `vkCmdDispatchBase` (Vulkan
1.1; `Caps::esrBands`, logged): it records about as many layer texels as it is given, at least one
band, so a 1024 x 1024 texture's layer (about 15 ms on the console by its first measurements) is
split over frames instead of taking one alone. It also records the last layer, into the network's
own colour image, when given the source (the last layer reads the texture again), so `make` then
records only the image's passes. `netOpen` begins a network without recording anything, and
`netWork` then records the first layer in bands too, from the source, like the last (a console log,
2026-12-12: a frame of 54 ms of RTE's GPU time when the first 1024 x 1024 networks began, their
first layers recorded whole). The backend test runs a network in 34 layers of bands and gets the
same bytes as in one recording.

The costs (`nsPerPx` by filter, `nsPerNetUnit`) are learnt from sums: the GPU time and texels of
the frames that used one filter alone, or only stepped networks, added up until they hold
`Backend::kLearnPx` or `kLearnUnits` (1 Mi texels each), then a quarter of the way from the old
cost to theirs. A frame's timestamps take in more than RTE's work, which swamps a small step
(console logs, 2026-12-12: an Esr layer read 13 to 20 ns a texel in steps of millions of texels
and up to 1900 in steps of a few thousand; the edge filter read 0.2 to 38 ns frame by frame), and
with every layer in bands no single frame was large enough to learn from (the layer's cost stayed
unlearnt, at the 25 ns guess, for a whole run). The backend test learns both from sums of small
frames.

### Spreading the networks over frames (`Config::spread`)

`TextureScheduler` can do this itself, as OGBox's core does with its own cache: with
`Config::spread` (`spread=1` by name) and `Fsrcnn` or `Esr`, each new image is made by the
edge-directed filter at once, and in frames that make no new image the scheduler redoes the
textures sampled lately with the network, within `Config::spreadMs` of GPU time a frame (2 ms by
default, 0.5 to 8) by the executor's learnt costs (`nsPerPx`, `nsPerNetUnit`; 4 ns a texel and 25
ns a layer and source texel until learnt), one job over that budget at most every 4 frames.
FSRCNN's image is made in one go; Esr runs one network at a time, its first layer, then its body
layers as many as fit (in bands where the executor can: `Executor::netWork`, `netBands`), then its
last layer and the image. The new image goes in a new cache entry, the edge filter's entry is then
dropped through `Executor::evicted`, and every object with those texels samples the new one. A
network belongs to its edge-filter image, not to the object it began from: an emulator's object
may go and come back with the same texels (PCSX2's hash cache lets an unused texture go after 30
frames, which let go every network after the first minutes of a game in a console log) while the
network goes on; the last layer and the image wait for an object of those texels, and the network
is let go when its edge-filter image goes or no such object is live for `kNetWaitFrames` (600). A first image whose
cost is over the frame's budget (by the learnt cost of the edge filter, 4 ns a texel until learnt)
is made in row bands too where the executor can (`Executor::partBands`, `partOpen`, `partWork`;
`Backend::partOpen`, `partWork`, then `make` with the part for the other levels): about
`spreadMs` of level 0 a frame, one image at a time, the game's own texture shown until it is done
(a console log, 2026-12-12: a 1024 x 1024 texture's 4096 x 4096 edge-filter image was made in one
frame with others, 54 ms of RTE's GPU time). It waits for an object of its texels like a network,
is let go after `kNetWaitFrames` without one or when its texels get an image another way, and is
counted in `Stats::partBegun`, `partCancelled`. The one-pass filters only (EdgeLanczos2, Lanczos3,
Easu, Xbrz) into RGBA8; the backend test makes each in bands and gets every level the same bytes as
in one recording. `BackendExecutor` provides the costs and the network calls from the backend;
`Executor::canMake` is asked before each image and each network step, so an adapter can end its
own render pass there. The scheduler test checks the order, the budget and the cancelling with a
recording executor; the backend test runs FSRCNN and Real-ESRGAN spread at 4x on the GPU and
compares the final images with the references, as the unspread ones are. The C interface's
executor has no network calls: there `Esr` with `spread` keeps the edge filter's images.

### xBRZ

`Algo::Xbrz` (`xbrz` by name) is Zenju's xBRZ 1.8 (GPL-3.0, `tests/xbrz/`), the scaler made for
pixel art: it finds the edges between flat colours and redraws them as lines at their own angle,
so a font, a menu or a sprite keeps hard edges instead of the blur any smooth filter gives it. It
is meant for textures a game samples with point (nearest) filtering. The shader is a port of its
ARGB variant (colour distance and gradients that take alpha into account) at 2x to 6x, one output
texel an invocation from the source texel's 5 x 5 neighbourhood. Its blend tables
(`shaders/xbrz_tables.glsl`) are made from xBRZ's own Scaler2x..Scaler6x by
`tools/xbrz-tables.cpp`, which runs each routine on a recording colour. Two changes: past the
edge the texels repeat or wrap as the texture samples (xBRZ's ARGB scaler reads transparent
there), and the arithmetic is 32-bit float where xBRZ's is double.

Its reference is xBRZ itself, built into the GPU tests only (`tests/gpu/xbrz_ref.cpp`; a wrapped
axis is the texture tiled three times and the middle kept). On lavapipe the GPU's result is the
same bit for bit on the pixel-art images at every factor and edge mode; on noise and smooth
gradients 0.006% of the texels differ, where a near tie in double went the other way in float.
The backend test's images, BC blocks included, came out byte for byte the same. It has not been
run on a console.

### The Vulkan backend

`rte_vk` is a separate static library, built when Vulkan headers are found
(`RTE_VULKAN_INCLUDE_DIR`, or the system's). It is built with `VK_NO_PROTOTYPES` and links no
loader: the emulator hands it `vkGetInstanceProcAddr`, its instance, physical and logical device,
the queue family it records for, its pipeline cache, a function that looks up device functions and
a `retire` callback. RTE never looks up a function that submits, waits, makes a fence, a queue, a
command pool or a command buffer, or presents; the test checks every name it asks for.

- `Backend::create` checks what the device can do and makes the pipelines, one descriptor pool at
  a time (128 sets; a full pool is retired and another made) and a timestamp pool.
  `logCaps()` writes the capabilities to the emulator's log: the device and driver, the queue
  family, timestamp bits, subgroup size, storage and blit support for each format RTE uses,
  `shaderFloat16`, `shaderInt8`, `VK_EXT_memory_budget`, `VK_KHR_push_descriptor`.
- `make()` records one image into the emulator's command buffer, the way OGBox's texture
  upscaling makes it: level 0 by the chosen filter; the levels the factor adds by halving level 0;
  the game's levels copied. A DXT texture is encoded back to BC1/BC2/BC3 by `bc_encode`, and its
  game levels are copied block for block. Everything is made before anything is recorded: if a
  creation fails, nothing is recorded and the texture keeps sampling the game's own.
- Temporary images, buffers and descriptor pools go to the emulator's `retire` callback, which
  frees them once its fence for that frame has passed. RTE never waits for the GPU.
- Barriers are Vulkan 1.1 `vkCmdPipelineBarrier` (Crux2's device is 1.1). A finished image is in
  `SHADER_READ_ONLY_OPTIMAL`, visible to vertex, fragment and compute shaders.
- `gpuMs()` is the GPU time of RTE's work in one frame, read 8 frames later from its timestamps
  and without waiting (a frame the GPU has not finished by then is skipped). `gpuStats()`
  (`rte_vk_gpu_stats`) sums the measured frames since its last reset (their GPU time, the longest,
  their images and level-0 texels) and learns each filter's GPU time per output texel from the
  frames that used that filter alone, so an application can budget the next frame's images.
- `BackendExecutor` connects `TextureScheduler` to the backend, so the scheduler's per-frame limits
  and the cache's byte budget decide what is made and what is dropped.
- Each image has its own memory allocation, as OGBox's `make_image` does now. A sub-allocator is
  left until a console shows that allocations cost something.

The backend test is a small emulator: its own instance, device and queue, two frames in flight
with fences, a retire list per frame. It runs every filter at 2x, 4x and 6x over RGBA8 and BC1/BC3
textures with levels, then checks:

- the filter output against the CPU references;
- the halved levels against a 2x2 average (where the level above has even sides: 6x halves 99
  texels to 49 by a linear blit);
- the game levels and the BC blocks bit for bit;
- eviction under the byte budget;
- that every object RTE made is destroyed in the end.

It enables the Khronos validation layer when it can find it, with synchronization validation and
its shader-access analysis on. On lavapipe (Mesa main) with the layer (main), every check passes
with no validation message. The test was also run with each barrier between two of RTE's passes
taken out, and the layer reported the hazard each time. The GPU times it prints are lavapipe's
(software) and say nothing about a console.

On a PS5 (OGBox's test builds GJ and GK, a game at 4x texture upscaling): RTE made every image
(374 in one run, none fell back to OGBox's pass), on RADV with BC1-BC3 and push descriptors, its
GPU work 0.04-2.3 ms in a frame that made images, no Vulkan error. Against the same spots with
OGBox's own pass the frame rate was the same within what can be measured, and the textures looked
better. Lanczos-3 and FSR 1 + sharpening ran clean too; no filter was clearly best, so Edge-keeping
stays the default.

FSRCNN ran on the console in OGBox test builds GP and IL (IL: 6x, 220 images, none fell back,
59.9 fps once loaded), and in half precision in IM: in the same start, frames over 33 ms while an
area loaded fell from 9 to 1 and the longest from 61.5 to 38.7 ms, so OGBox makes Half its default.
OGBox's test build IN spread FSRCNN's work over frames (an edge-filtered image first, FSRCNN's
later in its place, within a GPU-time budget learnt from `gpuStats()`): no refresh was skipped after
the game's first 2 s, against 33 with every image made at once. Real-ESRGAN can be spread over frames
too (above): OGBox's test build IO ran it on the console spread so (13 to 25 ns a layer and source
texel), and it is OGBox's default since. Crux2 uses the scheduler's own spreading (above) for its
FSRCNN and Real-ESRGAN choices; not yet run on a console there.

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

The GPU tests (the shaders and the backend) need Vulkan headers, a loader and a device (lavapipe
will do). The Khronos validation layer is used when `VK_LAYER_PATH` finds it:

```bash
cmake -S . -B build -G Ninja -DRTE_GPU_TESTS=ON
VK_DRIVER_FILES=/path/to/lvp_icd.x86_64.json VK_LAYER_PATH=/path/to/explicit_layer.d ctest --test-dir build --output-on-failure
```

The backend test compares the blocks it encodes from a BC1 or BC3 game texture with
`rte::bc_encode` of the reference's texels, so it needs a driver that decodes BC as
`rte::bc_decode` does. Mesa's nightly lavapipe does (at most 1 off). The lavapipe that Ubuntu ships
with LLVM 20 does not: BC1 is up to 255 off (its punch-through alpha) and BC3 up to 6. On that
driver the test fails its BC checks, without any fault in RTE.

Under AddressSanitizer the backend test keeps the driver library loaded (`dlclose` does nothing in
that build). Otherwise LeakSanitizer reports lavapipe's own globals once the loader unloads it.

After changing a shader, run `tools/make-spirv.sh` with the newest glslang (it uses spirv-val
too, when it finds it). The configure step stops when a shader no longer matches the embedded
SPIR-V.

The library is C++17 with a C11 interface and has no dependencies; `rte_vk` needs the Vulkan
headers only, and only the GPU tests need a loader. Building it creates no files outside `build/`.

## Licence

GPL-3.0-or-later (`LICENSE`), with the attribution terms in `NOTICE`. Keep "RTE by Press5elect",
and "OGBox by Press5elect" for the parts made from OGBox, in every copy and every work made from
it, including a work produced by an AI system or another automated tool. Where each part came from
(RTE's own work, what it takes from OGBox, AMD's FSR 1) is in [`PROVENANCE.md`](PROVENANCE.md).
