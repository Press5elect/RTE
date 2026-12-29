# The Vulkan backend and the scheduler

How RTE records its work on an application's own device, how it spreads the trained filters over
frames, and what was measured on a console. The overview is in the [README](../README.md); the
filters themselves are in [`filters.md`](filters.md).

## The Vulkan backend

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
stays RTE's default (`Config::algo`).

FSRCNN ran on the console in OGBox test builds GP and IL (IL: 6x, 220 images, none fell back,
59.9 fps once loaded), and in half precision in IM: in the same start, frames over 33 ms while an
area loaded fell from 9 to 1 and the longest from 61.5 to 38.7 ms, so OGBox makes Half its default.
OGBox's test build IN spread FSRCNN's work over frames (an edge-filtered image first, FSRCNN's
later in its place, within a GPU-time budget learnt from `gpuStats()`): no refresh was skipped after
the game's first 2 s, against 33 with every image made at once. Real-ESRGAN can be spread over frames
too (below): OGBox's test build IO ran it on the console spread so (13 to 25 ns a layer and source
texel), and it is OGBox's default since. Crux2 uses the scheduler's own spreading for its FSRCNN and
Real-ESRGAN choices, and both have run on a console there.

### What it costs the CPU

Measured in December 2026 on a PC with lavapipe, in an emulator's adapter that uses `rte::vk`, as the
rendering thread's own CPU time in four games:

| What | Time |
| --- | --- |
| A frame that makes no image: the scheduler, `finishFrame` and the adapter's own look at the frame's polygons | 0.05 to 0.25 ms |
| Hashing uploads (XXH3), in the frame that loads the most | up to 2 ms |
| `Backend::create`: every pipeline | about 0.24 s, once |
| Unpacking Real-ESRGAN's weights | about 24 ms, once |

- **The weights.** They were unpacked by the first `make` or `netBegin` with `Esr`, in the middle of
  play: that frame took 22 to 30 ms. `Backend::prepare(Algo::Esr)` (`rte_vk_prepare`) does it while the
  application loads, and the same frame then took 6.5 to 7.5 ms.
- **The first image** takes about 6 ms more on lavapipe (seen with the edge filter), all of it in the driver's image
  view and descriptor calls. It has not been measured on a console.
- **The pipelines.** Pass `Host::pipelineCache` and save it. Lavapipe gained little from it (0.24 s to
  0.22 s in the same process); RADV has not been measured. Create the backend while loading, not when
  the first texture is due.

## Spreading the networks over frames (`Config::spread`)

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
