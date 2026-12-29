# RTE's filters

How each filter works, what it needs from the device, and how its GPU output was checked against
its CPU reference. The overview is in the [README](../README.md); the Vulkan backend that records
them is in [`vulkan-backend.md`](vulkan-backend.md).

## Factors and levels

Factors are 2x, 4x and 6x. 2x and 4x are OGBox's: the image's level 2 (4x) or 1 (2x) is the
game's level 0, and the game's own levels are copied below it. 6x is RTE's own, for an emulator
that renders at about six times the original resolution (a PS2 game at 4K): no level of a 6x image
is the game's size, so it is level 0 and two halvings (6x, 3x, 1.5x), always RGBA8. A texture
whose 6x image would be over 2048 texels a side gets 4x instead, then 2x.

With the defaults, the scheduler, cache, plan and edge-directed filter do what OGBox's texture
upscaling does now. The parity test checks this against OGBox's own `tex/texup.h` and
`tex/texbc.h`: the filter gives the same bytes, the block encoder the same words, and the plan and
the cache make the same choices.

## The shaders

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

## FSRCNN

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

## Real-ESRGAN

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

## How close each filter comes to real textures

Measured in December 2026 with the CPU references: 70 textures from seven Dreamcast games (128 x 128
to 256 x 256, up to 10 a game), each made smaller by averaging, upscaled back and compared with the
original as colour times alpha. Sharpness is the sum of the luma's steps between neighbours against
the original's (1 is as sharp); edge error is how far those steps are from the original's (lower is
better).

At 4x:

| Filter | PSNR | SSIM | Sharpness | Edge error |
| --- | --- | --- | --- | --- |
| Bilinear | 23.11 | 0.6413 | 0.33 | 0.887 |
| Bicubic | 23.49 | 0.6712 | 0.37 | 0.864 |
| xBRZ | 23.20 | 0.6671 | 0.38 | 0.895 |
| Lanczos-3 | **23.56** | 0.6750 | 0.40 | 0.859 |
| Edge-Keeping | 23.53 | **0.6794** | 0.39 | 0.854 |
| FSR 1 (EASU) | 23.49 | 0.6690 | 0.38 | 0.858 |
| FSR 1 + Sharpening | 23.49 | 0.6732 | 0.43 | 0.846 |
| FSRCNN | 23.49 | 0.6543 | 0.37 | 0.868 |
| Real-ESRGAN | 22.90 | 0.6667 | **0.51** | **0.804** |

At 2x, PSNR and SSIM: FSRCNN 27.51 and 0.8656, Edge-Keeping 27.20 and 0.8632, FSR 1 + Sharpening 27.11
and 0.8626, xBRZ 26.74 and 0.8514, bilinear 26.24 and 0.8222, Real-ESRGAN 26.10 and 0.8247.

Edge-Keeping is the closest at 4x by SSIM, and FSRCNN at 2x. Real-ESRGAN is the sharpest with the best
edges, and further from the original texel by texel, because it redraws detail. By eye it was the only
one that visibly did; FSRCNN looked like Edge-Keeping, and xBRZ left rings and stairs on photographic
textures. The textures are the games' and are not in this repository.

## What an adapter should look out for

Found in December 2026 in an emulator's adapter, on a PC. RTE sees one texture at a time and cannot know these; the adapter can.

- **Atlases read in tiles.** Games put 2D pictures together from tiles that are not neighbours in the
  texture as they are on the screen. Every filter mixes the texels on both sides of a tile's edge,
  which shows as thin bright or dark lines between tiles, most of all with point sampling. What
  worked: along each edge where the next texel is not the next one on the screen, copy the image's row
  or column at the centre of the tile's last texel over the half texel between there and the edge, in
  each level above the game's own.
- **Those tiles and Real-ESRGAN.** It looks much further than half a texel, so joined tiles no longer
  match in colour. What worked: return 0 from `Executor::netBegin` for such a texture, and false from
  `make` with a network for one found late. The scheduler then keeps the edge filter's image (and
  counts it in `Stats::upFailed`). Faint steps between tiles can still be seen up close.
- **Alpha that nothing uses.** The filters work on colour times alpha and divide by alpha at the end;
  where alpha is almost 0 that leaves the colour a few bits. Blended by source alpha it is not seen,
  but in a sprite that is added to the picture (`ONE`, `ONE`) it showed as brightly coloured specks.
  What worked: where no draw uses a texture's alpha (not in blending, not in an alpha test, not in the
  shader), give `Source::view` a view with alpha swizzled to `ONE`, and fold that choice into the key.
  If a later draw does use the alpha, define the texture again with the other key.
- **Point-sampled textures** are worth enhancing too: pre-rendered backgrounds are often drawn that way,
  and gained the most of all.

## xBRZ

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
