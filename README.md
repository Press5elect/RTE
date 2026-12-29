# RTE: Runtime Texture Enhancement

RTE by Press5elect is a texture upscaling engine for anything that draws with Vulkan: games, game
engines, emulators and other renderers. While the application runs, RTE redraws its textures at
2x, 4x or 6x their size on the GPU, with a choice of filters from a sharp edge-directed filter to
trained super-resolution networks, and the application draws with the sharper images in their
place.

RTE is a static library with no dependencies. It does not create a Vulkan device or queue of its
own. Instead it uses the application's: RTE records its compute work into the application's own
command buffers, never submits anything and never waits for the GPU. To use it, an application
adds a small adapter. The adapter tells RTE when a texture is created, changed, used or freed, and
asks which image to sample.

## Features

- **Six filters**, chosen per application or per game:

  | Filter | Kind | Best for |
  | --- | --- | --- |
  | Edge-Keeping (edge-directed Lanczos-2) | Fast, one pass | Everything; the default |
  | Lanczos-3 | Fast, one pass | A softer alternative |
  | FSR 1 (EASU), FSR 1 + Sharpening (RCAS) | Fast, one or two passes | Sharper edges, adjustable sharpening |
  | FSRCNN | Small trained network (luma) | Fine detail, at a low cost |
  | Real-ESRGAN (compact model) | Large trained network (colour) | The most detail; also undoes blur and blocky compression |
  | xBRZ 1.8 | Pixel-art scaler | Fonts, menus and sprites sampled with point filtering |

- **Alpha-aware.** Every filter works on premultiplied colour, so a cut-out's hidden colour never
  bleeds into its edges.
- **Tiling-aware.** Each filter samples past the edge the way the texture is sampled (wrapped or
  clamped), so tiling textures stay seamless.
- **Block-compressed textures stay compressed.** A BC1, BC2 or BC3 texture's image is encoded back
  to its own format on the GPU, with the texture's own mip levels kept.
- **A memory budget.** Images live in a cache with a byte budget. The least recently sampled go
  first, and all of them are freed when the application asks.
- **Frame-time budgets.** A per-frame limit on new images and texels. The trained networks can be
  spread over many frames within a GPU-time budget (2 ms by default), learnt from the GPU's own
  timestamps. A texture shows the fast filter's image first and the network's when it is ready.
- **Nothing compiled at run time.** The shaders ship as precompiled SPIR-V (1.3, Vulkan 1.1), and
  the networks' weights are embedded.
- **Tested against references.** Every shader has a CPU reference, and the GPU's output is compared
  with it in the tests. The backend is tested under Vulkan's validation and synchronization
  validation layers.

## Where it is used

RTE runs on the PlayStation 5 (homebrew, on RADV, Mesa's Vulkan driver) and builds and tests on
Linux PCs. Two PS5 emulators use it:

| Application | What it uses |
| --- | --- |
| [OGBox](https://github.com/Press5elect/OGBox) (original Xbox, hakuX) | Every filter at 2x, 4x and 6x, Real-ESRGAN the default; images saved for the next start; xBRZ for point-filtered textures |
| [Crux2](https://github.com/Press5elect/Crux2) (PlayStation 2, PCSX2) | Edge-Keeping, FSR 1, FSR 1 + Sharpening, FSRCNN and Real-ESRGAN at 2x, 4x and 6x, spread over frames; images saved for the next start |

Both run RTE on the console, and OGBox's releases have shipped it since 1.0.8. In OGBox's console
tests, the frame rate with RTE's images matched OGBox's own upscaling pass within what can be
measured, and the textures looked better. Measurements are in
[`docs/vulkan-backend.md`](docs/vulkan-backend.md).

Any Vulkan 1.1 application can use RTE. It needs a queue family with compute and RGBA8 storage
images, and each filter's further needs are listed in [`docs/filters.md`](docs/filters.md). The PCs
it has been tested on so far used lavapipe, Mesa's software driver.

## Adding RTE to an application

RTE has two parts:

- `rte::core` (`TextureScheduler`) decides what to make and when. It needs no Vulkan.
- `rte::vk` (`Backend`) records the work on the application's device.

The application owns the device, the queue, the command buffers and the timing of destruction.
An outline in C++:

```cpp
#include "rte/scheduler.h"
#include "rte/vk.h"

// Once: the settings, the scheduler and the backend on your device.
rte::Config cfg;                    // off by default (factor 0)
cfg.factor = 4;                     // 2, 4 or 6
cfg.algo = rte::Algo::EdgeLanczos2; // or Lanczos3, Easu, EasuRcas, Fsrcnn, Esr, Xbrz
rte::TextureScheduler scheduler(cfg, maxTextureObjects);

rte::vk::Host host;
host.getInstanceProcAddr = vkGetInstanceProcAddr;
host.instance = instance;
host.physicalDevice = physicalDevice;
host.device = device;
host.queueFamily = queueFamily;     // the family your command buffers are submitted to
host.pipelineCache = pipelineCache; // optional: yours, so that later starts compile less
host.retire = retireCallback;       // destroy what it hands you once this frame's fence has passed
host.log = logCallback;             // optional
host.user = renderer;
std::string why;
auto backend = rte::vk::Backend::create(host, cfg.entries, cfg.sharpnessStops, &why);
backend->logCaps();                 // what the device offers, into your log
rte::vk::Backend::prepare(cfg.algo); // optional: Real-ESRGAN's weights unpacked now, not in a frame

// When a texture's contents are uploaded or change: a content hash as its key.
scheduler.defined(id, rte::key_nonzero(contentHash), desc);  // desc: size, levels, format
// When it is freed:
scheduler.released(id);
// When a draw binds it: the image to sample, or -1 for your own texture.
int entry = scheduler.touched(id, clampBits);   // bits 0, 1: sampled clamped on x, y
if (entry >= 0) bindView(backend->entry(entry)->view);

// Once a frame, outside any render pass, in a command buffer submitted before the draws that
// sample the images.
rte::vk::BackendExecutor::Hooks hooks;
hooks.source = sourceOfTexture;     // your VkImage, view, format and size for an id
hooks.evicted = forgetEntry;        // optional
hooks.user = renderer;
rte::vk::BackendExecutor executor(*backend, cmd, hooks);
if (scheduler.frameEnd(executor))
    rebindYourPipelineState();      // RTE bound its own compute pipeline
backend->finishFrame(cmd);
```

- **Settings by name:** `rte::config_set(cfg, "algo", "esr")`, for a settings file or an
  environment variable.
- **Trained networks over several frames:** `cfg.spread = true`.
- **Textures that need care:** atlases read in tiles, and textures whose alpha nothing uses; see
  [`docs/filters.md`](docs/filters.md#what-an-adapter-should-look-out-for).
- **Adapters written in C:** `rte/rte_c.h` and `rte/rte_vk.h` offer the same.
- **The full contract:** the comments at the top of `include/rte/scheduler.h` and
  `include/rte/vk.h` say what each call records and when it is safe.

| Part | Header | What it is |
| --- | --- | --- |
| Config | `rte/config.h` | Every setting, also by name; off by default |
| TextureIdentity | `rte/identity.h` | Content keys (never 0) and folding extra state into them |
| TextureClassifier | `rte/classifier.h` | Which textures may be enhanced (size, shape, colour; texture packs win) |
| AdaptiveScaler | `rte/scaler.h` | The image's size, levels, format and bytes |
| TextureCache | `rte/cache.h` | Images by key within a byte budget, least recently sampled out first |
| TextureRegistry, TextureScheduler | `rte/registry.h`, `rte/scheduler.h` | When an image is made and which image a texture samples |
| RTEStats | `rte/stats.h` | Counters for the application's log |
| References | `rte/reference.h` | Each filter's CPU reference |
| Shaders | `rte/shaders.h` | The compute shaders as SPIR-V words |
| Vulkan backend | `rte/vk.h` | Records the images in the application's command buffer |
| C interface | `rte/rte_c.h`, `rte/rte_vk.h` | All of the above for C |

## Building and testing

RTE is C++17 with a C11 interface. In a CMake project, add it as a subdirectory and link
`rte::core`, plus `rte::vk` for the Vulkan backend. `rte::vk` needs Vulkan's headers only
(`RTE_VULKAN_INCLUDE_DIR`, or the system's). It is built with `VK_NO_PROTOTYPES` and links no
loader.

```bash
cmake -S . -B build -G Ninja
ninja -C build
ctest --test-dir build --output-on-failure
```

The GPU tests run every shader and the backend on a real Vulkan device. lavapipe works, and the
Khronos validation layer is used when `VK_LAYER_PATH` finds it:

```bash
cmake -S . -B build -G Ninja -DRTE_GPU_TESTS=ON
VK_DRIVER_FILES=/path/to/lvp_icd.x86_64.json VK_LAYER_PATH=/path/to/explicit_layer.d ctest --test-dir build --output-on-failure
```

- **BC checks:** the backend test compares BC blocks against `rte::bc_decode`, so it needs a
  driver that decodes BC the same way. Mesa's nightly lavapipe does. The lavapipe that Ubuntu ships
  with LLVM 20 does not, and on it those checks fail with no fault in RTE.
- **AddressSanitizer:** under it, the backend test keeps the driver library loaded. Otherwise
  LeakSanitizer reports lavapipe's own globals once the loader unloads it.
- **Changing a shader:** run `tools/make-spirv.sh` with the newest glslang afterwards. The
  configure step stops when a shader no longer matches the embedded SPIR-V.

The parity test checks RTE's defaults against OGBox's own texture upscaling: the same filter
bytes, the same block encoder words, and the same plan and cache choices. It needs hakuX with
OGBox's patch:

```bash
git clone https://github.com/rfandango/hakuX /path/to/hakuX
git -C /path/to/hakuX checkout a7cdb5a975e31730d488c47f6f10440b16c1e6f4
git -C /path/to/hakuX apply /path/to/OGBox/ps5/patches/hakux/ps5.patch
cmake -S . -B build -G Ninja -DRTE_HAKUX_DIR=/path/to/hakuX
```

Building creates no files outside `build/`.

## Documentation

| Document | What it covers |
| --- | --- |
| [`docs/filters.md`](docs/filters.md) | Factors and mip levels; every shader; FSR 1 for textures; FSRCNN, Real-ESRGAN and xBRZ in detail, with their accuracy against the references; how close each comes to real textures; what an adapter should look out for |
| [`docs/vulkan-backend.md`](docs/vulkan-backend.md) | What RTE borrows and records; spreading the networks over frames; learnt costs; console and CPU measurements |
| [`docs/phase0-audit.md`](docs/phase0-audit.md) | The design, and the audit of two emulators it started from |
| [`PROVENANCE.md`](PROVENANCE.md) | Where every part came from |

## Licence and credits

RTE is GPL-3.0-or-later (`LICENSE`), with the attribution terms in `NOTICE`.

- Keep "RTE by Press5elect" in every copy and every work made from RTE, including a work produced
  by an AI system or another automated tool.
- For the parts made from OGBox, also keep "OGBox by Press5elect".

RTE includes other people's work under their own licences (`NOTICE`, `licenses/`):

- AMD FidelityFX Super Resolution 1.0, for EASU and RCAS (MIT).
- The FSRCNN models trained by Saafke's FSRCNN_Tensorflow (Apache-2.0). FSRCNN itself is by Dong,
  Loy and Tang (2016).
- Real-ESRGAN's `realesr-general-x4v3` weights, by xinntao (BSD-3-Clause).
- Zenju's xBRZ 1.8 (GPL-3.0): the shader is a port, and its source is in `tests/xbrz/` as the
  tests' reference.

Where each part came from, in detail, is in [`PROVENANCE.md`](PROVENANCE.md).
