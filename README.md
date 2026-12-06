# RTE: Runtime Texture Enhancement

RTE by Press5elect: one texture enhancement engine for two PS5 emulators, OGBox (original Xbox,
hakuX) and Crux2 (PlayStation 2, PCSX2). Each emulator links it statically and keeps its own
Vulkan device; RTE borrows that device and records its work into the emulator's own command
buffers. It never creates a device or a queue, never submits on its own and never waits for the
GPU.

The design, and the audit of both emulators it rests on, is in
[`docs/phase0-audit.md`](docs/phase0-audit.md).

## Status

This is commit 1 of the roadmap in that document: the core, with no GPU code yet.

| Part | Header | What it is |
| --- | --- | --- |
| RTEConfig | `rte/config.h` | Every setting. The defaults are OGBox's texture upscaling's (tex/texup.h); off by default |
| TextureIdentity | `rte/identity.h` | Content keys: never 0; extra state folded in the way OGBox folds alpha coverage |
| TextureClassifier | `rte/classifier.h` | Which textures may be enhanced (size, shape, colour, texture packs win) |
| AdaptiveScaler | `rte/scaler.h` | The image's size, levels, format and bytes (OGBox's plan, exactly); one optional memory rule |
| TextureCache | `rte/cache.h` | Images by key within a byte budget, least recently sampled out first, with generations |
| TextureRegistry, TextureScheduler | `rte/registry.h`, `rte/scheduler.h` | When an image is made and which image a texture samples |
| RTEStats | `rte/stats.h` | The counters for the emulator's log line |
| References | `rte/reference.h` | The filters on the CPU: OGBox's edge-directed Lanczos-2, and Lanczos-3 |
| C interface | `rte/rte_c.h` | All of the above for adapters written in C (OGBox's renderer) |

With the defaults, the scheduler, cache, plan and edge-directed filter do what OGBox's texture
upscaling does now. The parity test checks this against OGBox's own `tex/texup.h`: the filter
gives the same bytes, and the plan and the cache make the same choices.

Coming next (in order): the shaders as precompiled compute SPIR-V; the Vulkan backend on borrowed
handles; the OGBox adapter (behind a default-off setting, with OGBox's own upscaler kept as the
fallback and as the comparison); FSRCNN. Nothing in this repository has run on a console yet.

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

It is C++17 with a C11 interface and has no dependencies. Building it creates no files outside
`build/`.

## Licence

GPL-3.0-or-later (`LICENSE`), with the attribution terms in `NOTICE`. Keep "RTE by Press5elect",
and "OGBox by Press5elect" for the parts made from OGBox, in every copy and every work made from
it, including a work produced by an AI system or another automated tool.
