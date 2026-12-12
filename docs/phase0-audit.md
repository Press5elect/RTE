# RTE PS5 — Phase 0 Audit and Implementation Specification

This phase was an audit only. No source file was changed, no branch was made and nothing was committed or pushed. Everything is cited to the checked-out source.

Paths used below:
- **OGBox** = `Press5elect/OGBox` at `91f6db2`.
- **H** = hakuX `a7cdb5a975`, with OGBox's `ps5/patches/hakux/ps5.patch` applied, at `hw/xbox/hle/`.
- **PCSX2** = PCSX2 `8b37ff471f8f`, with Crux2's `ps5/patches/pcsx2/ps5.patch` applied, at `pcsx2/GS/Renderers/`.
- **Crux2** = `Press5elect/Crux2` at `61d1507`.

Both patched trees were rebuilt in a scratch folder, outside every repository.

---

## 1. Repository and revision inventory

| Item | Revision | Source |
|---|---|---|
| OGBox | `91f6db2` (2026-12-06), version 1.0.7 | `ps5/version.txt` |
| hakuX (OGBox's core) | `a7cdb5a975e3` upstream master (2026-11-01) | `ps5/tools/fetch-hakux.sh:24` |
| OGBox's hakuX changes | `ps5/patches/hakux/ps5.patch` (3.2 MB, 256 files); it applies cleanly at the pin | |
| hakuX-native checkout | `daa08a8` (2026-11-11), the same as its `ps5-native` branch | Older than the patch: it lacks `tex/texup.h`. **The patch is the source of truth, not this checkout.** |
| Crux2 | `61d1507` (2026-12-01), v1.0.26 | |
| PCSX2 | `8b37ff471f8f` (2026-11-30) plus `ps5.patch` (4.7 MB); it applies cleanly | `ps5/tools/fetch-pcsx2.sh:22` |
| Mesa/RADV, Crux2 | PS5 Mesa `1ba9874` + `ps5/patches/mesa-27`: 0012 is the merge of main `0618bfe0ffb` (held) | `docs/dev/building.md:67-75`, `ps5/patches/mesa-27/README.md` |
| Mesa/RADV, OGBox | Crux2's series + 0025: main `05eb1dc97c0` (2026-11-20) + 20 fixes, branch `ogbox-radv-main` `60b479e941f` | `OGBox/ps5/patches/mesa-27/README.md:70-90` |
| Vulkan headers | OGBox: `VK_HEADER_VERSION 355`; PCSX2: 1.4.362 | `OGBox/external/vulkan/vulkan_core.h:69`; PCSX2 3rdparty |
| Vulkan API asked for | hakuX HLE: 1.3 (`H/vk/vkdev.c:462-491`); PCSX2: 1.1 | |
| Allocator | OGBox HLE: none (one `vkAllocateMemory` per image, `H/vk/draw.c:461-518`). Crux2: VMA 3.5.0, `EXTERNALLY_SYNCHRONIZED` (`GSDeviceVK.cpp:954`) | |
| Shader compilers | OGBox HLE: runtime glslang 16.6.0 → SPIR-V 1.6 (`H/shader/glsl_compile.c:174-220`; `ps5/tools/build-glslang.sh:27`). Crux2: runtime shaderc, statically linked (`VKShaderCache.cpp:134-155`). Both embed precompiled compute SPIR-V (`ps5_compute_fx_spirv.inc`, made by Crux2's `make-compute-fx.sh`) | |
| ncnn | master `f8cd618ea92c` (2026-12-05), inspected only | |
| FidelityFX-FSR | `a21ffb8f` | |

The rule to check sources before building (Crux2's `CLAUDE.md` rule 1) applies at implementation time, not in Phase 0. `check-sources.sh` was not run, so no pin has been moved.

---

## 2. OGBox texture upscaling: source-level audit

**Summary.** The 2x/4x setting is a real, complete implementation in the HLE core: an original edge-directed Lanczos-2 filter, a key-addressed LRU image cache, a mip and LOD remap, and DXT re-encoding on the GPU. It is a **graphics (fragment) pass recorded synchronously in the frame's own command buffer**. It is not compute, not AI, not asynchronous and not persisted.

### 2.1 Answers to the twelve questions

1. **Where it lives.**
   - The pure parts are `H/tex/texup.h` (340 lines).
   - The GLSL is in `H/tex/texup_glsl.h`.
   - The DXT encoder is `H/tex/texbc.h`, in C and GLSL, bit-identical.
   - The GPU side is `H/vk/draw.c:1347-1830` (the `g_up` state, `up_*` functions and `hle_draw_texup_frame`).
   - The keying is at `H/pb/pbres.c:478-486, 617-622`.
   - The front end only sets environment words: `OGBox/ps5/src/ogbox_settings.cpp:257-268, 1140-1145` sets `NC_HLE_TEXUP=2|4` and `NC_HLE_TEXUP_BC=0`. The budget `NC_HLE_TEXUP_MIB` is left at the core's 1 GiB.
2. **What controls it.**
   - It is C, with no classes.
   - The pure parts are `hle_texup_parse/factor/budget/size_ok/plan/lod`, the cache (`HleTexupCache`, `hle_texup_find/drop/room/put`) and `hle_texup_ref`, the CPU reference filter.
   - The GPU parts are `up_on`, `up_pipeline`, `up_defined`, `up_make`, `up_make_bc`, `up_pass`, `up_stage_ok`, `up_stage_slot`, `up_tss` and `hle_draw_texup_frame`.
3. **Shader type.**
   - Conventional only, with no AI.
   - The filter is an edge-directed Lanczos-2 with de-ringing, written for OGBox (`texup.h:221-233`):
     - a structure tensor of luma gradients over a 4×4 neighbourhood;
     - the kernel stretched along the edge by 1+coherence;
     - premultiplied alpha;
     - output clamped to the range of the middle four texels;
     - fully transparent texels keep the colour of the nearest texel.
4. **When it runs.**
   - It does not run at upload.
   - At **frame end** (`hle_draw_texup_frame`, called from `H/vk/back.c:2157` outside any render pass), a texture is upscaled if:
     - its texels have been unchanged for `HLE_TEXUP_STABLE` = 60 frames;
     - an eligible stage sampled it in the last 2 frames.
   - Per frame the work is capped at `HLE_TEXUP_FRAME_N` = 16 images and `HLE_TEXUP_FRAME_PX` = 8 Mpx (`texup.h:42-48`).
5. **How textures are identified.**
   - By a 64-bit XXH3 of the texels, seeded with format, levels, width and height, with a separate palette hash for P8 (`hle_texpack_key`, `texpack.c:474-483`).
   - It is the same key the texture packs use, and it is computed on the push-buffer decoder thread only when texup is on (`pbres.c:483-486`).
   - With the Foliage coverage setting on, the key is perturbed (`pbres.c:617-622`).
   - So identity is **content-addressed**: a second object with the same texels reuses the image at once (`up_defined`, `draw.c:1495-1520`).
6. **Updates and destruction.**
   - A redefinition with a different key unlinks the texture at once (`up_defined`), and the 60-frame wait restarts.
   - Images are freed through the deferred retire list (`up_free` → `g_retire`, `draw.c:1481-1493`), stamped at submit and reaped by timeline value (`draw.c:1078-1162`).
   - Cache slots carry a `gen` counter, so stale links fail safely (`texup.h:150-177`; `up_stage_slot`, `draw.c:4058-4062`).
7. **GPU resources and synchronisation.**
   - Every image is its own `make_image` allocation (`draw.c:461-518`) with a bindless slot (`take_slot`, `write_tex_slot`).
   - A temporary view per level goes to the retire list (`up_pass`).
   - Barriers are sync2 (`up_barrier`).
   - Ordering is implicit: same command buffer, same queue.
   - There is no separate submit, fence or semaphore.
8. **Device.**
   - It uses the HLE's own `VkDevice` (`g_hvk.dev`), its descriptor layout and bindless set (`g_dr.layout`, `g_dr.set`) and its push constants.
   - It needs `caps.bindless` and true push constants (`draw.c:1452-1456`).
9. **Shaders, models and libraries.**
   - Runtime-compiled GLSL (`hle_glsl_compile`, glslang) for a fullscreen-triangle vertex shader plus three fragment pipelines (RGBA8, BC1 words, BC2/BC3 words) (`draw.c:1460-1463`).
   - XXH3 (inline).
   - No models and no third-party filter code.
10. **Performance limits.**
    - Work runs on the critical path of the render thread's frame command buffer; a burst of due textures adds up to 16 images or 8 Mpx of fragment work in one frame.
    - The scan over `HLE_MAX_TEX` and the linear `hle_texup_find` (1024 entries) run on the CPU per candidate.
    - Each image costs one allocation, with no sub-allocation and no `VK_EXT_memory_budget`; the fixed 1 GiB budget does not look at real VRAM.
    - The 4096 bindless slots are shared with game textures (`up_make` keeps 256 free).
    - 4x is capped at an image side of 2048 (`HLE_TEXUP_MAX_SIDE`).
    - Evidence recorded in `OGBox/docs/dev/open-work.md:40`:
      - test log FE: 4x RGBA8 ran about 8 fps under 2x, with 351 MiB of images against 80 MiB at 2x;
      - that is why the BC path (`nv-texbc`) was made;
      - the BC path's speed on the console is **not yet measured**.
    - Test build FI (`open-work.md:30`) held 119-120 fps with texup 4x and other heavy options in one game.
11. **Reusable parts** (all pure C, already covered by host tests `tests/hle/test_texup.c`, `test_texbc.c`, `tests/texbc/run.sh` on lavapipe):
    - the filter, with its CPU reference;
    - `hle_texup_plan`, the size and mip plan;
    - `hle_texup_lod`, the LOD-clamp shift (a generic idea);
    - the LRU cache with generation counters;
    - the BC1-3 GPU encoder.
12. **What stays OGBox-specific:**
    - `up_stage_ok`: NV2A eligibility from TSS, colour key, convolution, dependent reads and texrole;
    - the NV2A `TSS_MAXMIPLEVEL` packing inside `hle_texup_lod`;
    - the key's coverage perturbation;
    - the bindless slot plumbing;
    - `pbres.c`'s format eligibility (`texpack_kind`).

### 2.2 Related features audited

| Feature | Implementation | Notes for RTE |
|---|---|---|
| HD texture packs | `H/tex/texpack.c/.h`, key = XXH3 above, PNG ≤2048, DDS ≤8192, scale ≤8, GPU budget 1 GiB (`texpack.c:20-27`); replacement applied in `pbres.c:472-476` → `cmd_tex_repl` (`draw.c`) | Packs win: texup skips `t->rep`. RTE must keep this precedence. |
| Texture dump | Writer thread (`texpack.c:391`), queue ≤96 MiB, ≤60000 files | The only background-thread pattern in the texture path |
| Texture sharpness / aniso / texrole | `NC_HLE_LODBIAS`, `NC_HLE_ANISO`, `shader/texrole.h` | texrole's colour role gates texup (`up_stage_ok`) |
| Foliage coverage | `tex/alpha_cov.h` rescales alpha of levels ≥1 | Interacts with the key |
| CAS "Sharpening" | `NC_HLE_SHARPEN` (core screen pass) | Screen space, not texture |
| Presenter FSR1/RCAS, FXAA, SMAA, framegen, NIS | `OGBox/ps5/src/ogbox_main.cpp` (`buildCommandBuffer`, `ensureRcas`), `shaders/glsl/ogbox/*.frag` (precompiled), `ps5/src/framegen/ps5_compute_fx*` | These run on the **presenter's device**, not the HLE's (§5). Only their GLSL could be reused. EASU has no alpha path. |

---

## 3. OGBox graphics architecture (HLE NV2A → Vulkan)

- **Threads.**
  - `hle-pb` (`pbmode.c:1837`) decodes the push buffer, keeps the texture table, and unswizzles and converts textures **on the CPU** into a 32/64 MiB host-visible upload arena (`pbres.c:426-537`; `guest_ram.c:226-254`; `back.c:2921`). It records no Vulkan commands.
  - `hle.render` (`back.c:2949`) is the **only** HLE thread that records and submits.
  - `hle.timeline` (`timeline.c:337-371`) waits on the semaphore.
  - `hle.pipe` and `hle.prebuild` workers build pipelines only.
- **Texture cache.**
  - A decoder table keyed by `{offset, format, size, palette key, sign, pitch, coverage}`: 4096 slots, at most 2816 entries, LRU (`pbdraw.c:113-115, 4196-4205`).
  - Invalidation by page write protection plus dirty bits (`native/hle/dirty.c`), with XXH3 on the edge pages (`pbdraw.c:3795-3870`).
- **Upload.**
  - `hle_draw_cmd_tex` (`draw.c:1832+`) → `tex_upload` (`draw.c:1184-1229`): barrier from UNDEFINED to TRANSFER_DST, `vkCmdCopyBufferToImage`, then SHADER_READ_ONLY.
  - There is no layout tracking; guest textures always rest in SHADER_READ_ONLY.
  - No mip generation; the guest supplies its levels.
- **Command buffers and sync.**
  - `HLE_FRAMES` = 3, one pool and buffer per slot.
  - `cb_get` waits on the slot's timeline value (`back.c:584-610`).
  - `submit()` calls `vkQueueSubmit2` under `hle_vk_queue_lock`, signalling one timeline semaphore (`back.c:861-905`).
  - Full GPU waits: `vkQueueWaitIdle` (`back.c:941`, reset and exit only); `vkDeviceWaitIdle` at `surf.c:60` (retire table full), `surf.c:744`, `display.c:106/508` and `present_host.c:504`.
  - `retire_room` waits on the timeline when `g_retire[2048]` is full (`draw.c:1119-1136`). **RTE must not fill this table.**
- **Descriptors.**
  - One bindless set: bindings 0/2/3 are SAMPLED_IMAGE ×4096 and binding 1 is SAMPLER ×256.
  - The stage flags are **FRAGMENT only**, with update-after-bind (`draw.c:732-770`).
  - Push constants are VERTEX|FRAGMENT, 256 B (`draw.c:839`).
- **Compute.**
  - **None in the HLE core.** There are no compute pipelines, no `vkCmdDispatch` and no storage images.
  - No storage-image feature is enabled in `vkdev.c:905-1039`.
  - The generated `batch_wrap.h` (45 wrappers) holds back strip draws but does **not** wrap `vkCmdDispatch`, so a dispatch must follow a wrapped bind or barrier to flush them (`batch.c:83-87`).
  - Runtime glslang already supports `HLE_SHADER_COMPUTE` (`glsl_compile.h:19`).
- **RADV specifics.**
  - `quirks.c` has an AMD vertex-buffer alignment quirk only.
  - The Mesa series carries GFX10.1 hazard workarounds (0014), and since 0025 runs geometry shaders as compute (open-work: untested).

---

## 4. Crux2 texture pipeline: source-level audit

Abbreviations: TC = `HW/GSTextureCache.cpp`, TR = `HW/GSTextureReplacements.cpp`, HW = `HW/GSRendererHW.cpp`, DVK = `Vulkan/GSDeviceVK.cpp`, TVK = `Vulkan/GSTextureVK.cpp`, P5 = `Vulkan/GSDeviceVK_PS5.cpp` (Crux2's own file). I verified the four load-bearing claims myself: `InjectHashCacheTexture` (TC:9093-9122), the call at HW:152, VMA externally synchronised (DVK:954) and `DoNIS` (P5:426).

- **Identity: `HashCacheKey`** (TC:9606-9638).
  - XXH3 over all levels, plus the CLUT hash, TEX0 format and size, TEXA and region.
  - The address is not part of the key, so the cache is content-addressed like OGBox's.
  - Hash-cache entries need `texture_preloading=Full` (Crux2's default) and a size of at most 1024² (`GSExtra.h:75-79`).
- **Lifetime.**
  - Any page write kills the Source, but the hash entry survives and is found again by hash (TC:4989-4991).
  - Unreferenced hash entries die after 30 frames, and more than 800 entries purges the oldest (TC:7513-7561).
  - **An enhanced texture therefore needs an RTE-side cache that outlives the entry**, as the replacement LRU (TR:168-273) does.
- **The replacement path, which is RTE's template:**
  1. `LookupHashCache` (TC:7400) → `LookupReplacementTexture` (TR:685).
  2. The asynchronous loader thread (TR:1122-1205) picks it up. Meanwhile the native texture is forced into the hash cache as RGBA, without GPU palette conversion (TC:7417-7433).
  3. `GSRendererHW::VSync` → `ProcessAsyncLoadedTextures` (HW:151-152 → TR:1019-1052) → `CreateReplacementTexture` → `InjectHashCacheTexture` → `m_src.SwapTexture(old,new)` + `Recycle`.
  - The Source keeps `m_scale=1` and its logical size, and UVs are normalised (HW:8476-8482). **A larger texture is therefore transparent to GS semantics.**
- **Limitation: the shader-emulated sampler.**
  - It is used for palettes, region clamp/repeat, depth and target regions (HW:8244), and does manual bilinear at native texel spacing (`tfx.glsl:1284-1288`, `HalfTexel` HW:8511).
  - Manual LOD reads `textureSize()` (`tfx.glsl:746`).
  - On those draws an enhanced texture shows little gain and can shift the mip level chosen.
  - This needs measuring per game.
- **Exclusions:**
  - render-target sources and depth;
  - `ReplaceSourceTexture` (TC:6206);
  - palette-index (UNorm8) entries;
  - paraLLEl-GS mode, which has no texture cache.
- **Vulkan.**
  - One graphics queue, plus an optional low-priority compute "spin" queue used only for readback timing (DVK:550-800). P5:145 states the console has one GPU queue.
  - Three frames in flight, each with an **init** and a **draw** command buffer and one fence (`GSDeviceVK.h:33, 228-243`). The init buffer is submitted first in the same submit (DVK:1514-1515).
  - Uploads go through a 64 MiB stream buffer or a staging buffer (TVK:461-534).
  - Destruction is deferred to the frame fence, and textures are pooled through `GSDevice::Recycle`.
  - Push descriptors are used.
  - Storage-capable textures: `ShaderWriteTexture` / `CreateShaderWriteTarget` (`GSTexture.h:48-49`, TVK:224-227).
- **Existing compute: `DoNIS`** (P5:426-465) is the pattern to copy: end the pass, transition, dispatch into the current command buffer, `InvalidateCachedState`. FSR3 optical-flow framegen and MihawkGen are also compute.
- **FSR1:**
  - Crux2-only, a whole-frame post-process (DVK:5128-5217); CAS is upstream's (DVK:5360).
  - The default `CASMode=5` is FSR1 from 4x (`ps5_host.cpp:371`).
  - **RTE must not touch it.**
- **Threading.**
  - The GS Thread Split (`PS5GSSplit`, default 2) puts all texture-cache and Vulkan work on the "GS draw" thread (`GSSplit.cpp:341/611`).
  - The Threaded Graphics Driver (`RADV_THREADED_RECORDING=1`, `ps5_host.cpp:2422`; Mesa 0002) moves recording to a driver thread.
  - Because VMA is externally synchronised, **every RTE allocation and every recorded command must happen on the GS draw thread**. Only CPU work may go to workers.
- **Settings.**
  - Crux2 defaults `LoadTextureReplacements`, `PrecacheTextureReplacements` and `LoadTextureReplacementsAsync` on, and `paltex` off (`ps5_host.cpp:377-379`).
  - Because `paltex` is off, hash-cache entries are mostly expanded RGBA, which suits RTE.

---

## 5. Comparison: what the two emulators actually share

| | OGBox (HLE core) | Crux2 (GS) |
|---|---|---|
| Language | C | C++ |
| Devices | **Two by default**: the HLE's own and the presenter's. One-device mode is opt-in, labelled "for testing", never run on a console (`ogbox_settings.cpp:386-389`; `open-work.md:27`) | One |
| Queue | One (family with GRAPHICS+COMPUTE, `vkdev.c:519-529, 1050-1053`) | One graphics, plus the optional spin queue |
| Sync | Timeline semaphore, three frame slots | Fences with counters, three frames |
| Allocator | Raw `vkAllocateMemory` per image | VMA, not thread-safe |
| Descriptors | One bindless set, fragment-only | Push descriptors |
| Compute in renderer | None | Yes (NIS, framegen) |
| Storage images | Not enabled | Supported (`ShaderWriteTexture`) |
| Texture identity | XXH3 of texels+palette, seeded with format/size/levels | XXH3 `HashCacheKey` (texels, CLUT, TEX0, TEXA, region) |
| Texture swap mechanism | Per-stage slot indirection (`up_stage_slot`) and LOD shift | Hash-cache texture swap (`InjectHashCacheTexture`) |
| Existing texture upscaler | Yes (§2) | None (packs only) |
| Shader build | Runtime glslang plus embedded SPIR-V `.inc` | Runtime shaderc plus embedded SPIR-V `.inc` |
| Licence | GPL-3.0-or-later plus 7(b) "OGBox by Press5elect" | GPL-3.0-or-later |

Two conclusions follow:
- **Nothing at the level of Vulkan objects can be shared.** Each RTE instance has to borrow its emulator's own device, queue, command buffer and destruction mechanism.
- **What can be shared:** policy, identity abstraction, caches, scheduling, the shaders (as SPIR-V) and the recording of dispatches through a thin adapter interface.

---

## 6. Shared RTE architecture

```
          ┌──────────────────────────── RTE Core (C++17, no Vulkan) ─────────────────────────────┐
          │ RTEConfig  TextureIdentity  TextureClassifier  AdaptiveScaler  TextureScheduler       │
          │ TextureRegistry (key→state, generation)  TextureCache (GPU LRU + RAM tier)           │
          │ ModelRegistry (embedded weights)  RTEStats                                           │
          └────────────▲──────────────────────────────────────────────────────▲─────────────────┘
                       │ C++ API                                               │ C ABI (rte_c.h)
          ┌────────────┴──────── RTE Vulkan Backend (C++, borrowed handles) ───┴─────────────────┐
          │ RteVkContext (device, dispatch table, cmd-buffer + retire + lock callbacks)          │
          │ RteVkPipelines (embedded SPIR-V: lanczos, edge-lanczos2, easu_a, rcas_a, xbrz,       │
          │   fsrcnn_fused, bc_encode)  RteVkMemory (sub-allocator on borrowed device)            │
          │ RteVkTimestamps  RteVkInference (FSRCNN fused, later tiled CNN)                       │
          └──────▲──────────────────────────────────────────────────────────▲──────────────────────┘
                 │                                                           │
   ┌─────────────┴─────────── OGBox adapter (C, in hakuX) ─┐   ┌──────────────┴── Crux2 adapter (C++, in PCSX2 patch) ─┐
   │ OGBoxTextureBridge   = vk/draw.c hle_draw_texup_frame │   │ Crux2TextureBridge   = GSTextureCache hash-cache hook  │
   │ OGBoxTextureIdentity = pbres.c ukey (hle_texpack_key)│   │ Crux2TextureIdentity = HashCacheKey                    │
   │ OGBoxRendererIntegration = up_stage_slot/up_tss      │   │ Crux2RendererIntegration = InjectHashCacheTexture path │
   └───────────────────────────────────────────────────────┘   └────────────────────────────────────────────────────────┘
```

Two constraints shape it:
- **A C ABI is required.** hakuX's renderer is C (`draw.c`), so RTE's core and backend export `rte_c.h`. OGBox's adapter stays C inside hakuX-native, and Crux2's adapter calls the C++ API directly.
- **Emulator semantics stay out of the core.** Eligibility (NV2A TSS rules, GS TEX0/CLUT/region rules) is decided by the adapter. The core sees only `RteTextureDesc` and a 64-bit content key the adapter supplies.

---

## 7. Exact integration points

### OGBox (all in hakuX-native, exported to `ps5/patches/hakux/ps5.patch`)

| Role | Real symbol | Change |
|---|---|---|
| Identity | `H/pb/pbres.c:478-486` `up_key` from `hle_texpack_key` | None: pass `ukey` through as `RteKey` |
| Registration/redefinition | `H/vk/draw.c` `up_defined` (called from `hle_draw_cmd_tex`) | Also calls `rte_texture_defined(key, desc)` / `rte_texture_released` |
| Eligibility + use tracking | `up_stage_ok`, `up_stage_slot` (`draw.c:4006-4063`) | Stay OGBox's; `up_stage_slot` additionally calls `rte_touch(key, frame)` |
| GPU work point | `hle_draw_texup_frame` (`draw.c:1769`), called at `back.c:2157` outside any pass | Becomes `rte_frame(ctx, cb)`: RTE records its budgeted dispatches here. The existing `up_make` path stays as the fallback and as the A/B baseline |
| Sampling an enhanced image | `g_up.img[]` slot plus `g_up.slot_shift` → `up_tss` / `hle_texup_lod` | Kept: RTE hands back a VkImage and view, and the adapter writes the bindless slot (`write_tex_slot`) and the shift |
| Deferred destruction | `g_retire` / `retire_room` (`draw.c:1078-1162`) | RTE frees through an adapter callback that uses this list; it must never fill it (`retire_room` waits) |
| Device prerequisites | `vkdev.c:905-1039` feature chain | Enable `shaderStorageImageWriteWithoutFormat` or check `R8G8B8A8_UNORM` STORAGE_IMAGE support. A **separate compute descriptor layout** is needed, since the bindless set is fragment-only, plus a wrapped `vkCmdDispatch` in `batch_wrap.h` (generated by hakux-native's `gen_vkwrap.py`, not yet verified to exist) |

### Crux2 (in vendor PCSX2, exported to `ps5/patches/pcsx2/ps5.patch`)

| Role | Real symbol | Change |
|---|---|---|
| Identity | `GSTextureCache::HashCacheKey` (TC:9606-9638) | `Crux2TextureIdentity` folds it to a 64-bit `RteKey`, keeping the full key for checks |
| Enqueue | `LookupHashCache` native-entry creation (TC:7491-7498); a hit (TC:7389-7396) raises priority | `Crux2TextureBridge::OnHashEntry(key, tex, desc)` |
| Exclusions | Render-target and depth sources, UNorm8 (palette-index) entries, `ReplaceSourceTexture`, paraLLEl-GS mode, entries `is_replacement` | In the adapter |
| GPU work point | `GSRendererHW::VSync`, next to `ProcessAsyncLoadedTextures` (HW:151-152), on the GS draw thread | `rte_frame` records into `GetCurrentInitCommandBuffer()` (DVK:1219), which runs before the frame's draws in the same submit and breaks no render pass. Pattern: `DoNIS` (P5:426-465) |
| Output textures | `CreateShaderWriteTarget` / `ShaderWriteTexture` (`GSTexture.h:48-49`) | Storage-capable targets |
| Swap | `InjectHashCacheTexture` (TC:9093) | Add an `is_enhanced` flag and an RTE memory counter. A real replacement must win over an enhancement, and a key already `is_replacement` is skipped. Clamp alpha to the entry's `alpha_minmax` |
| Destruction | `GSDevice::Recycle` / frame-fence deferral | Via the adapter |

---

## 8. Proposed C++ interfaces (abridged, implementation-ready)

```cpp
namespace rte {
using Key = uint64_t;                         // adapter-supplied content key (never 0)

enum class Fmt : uint8_t { RGBA8, BC1, BC2, BC3 };
enum class Cls : uint8_t { Unknown, Colour, ColourAlphaTest, UI_Text, PixelArt, Data };
enum class Algo : uint8_t { None, EdgeLanczos2, Lanczos3, EasuRcas, XBRZ, FSRCNN, FSRCNN_S };

struct TextureDesc { uint32_t w, h, levels; Fmt fmt; bool wrapU, wrapV; Cls cls; };

struct Config {                               // RTEConfig: all off by default (accurate output)
    bool enabled = false; uint8_t maxFactor = 2; Algo conventional = Algo::EdgeLanczos2;
    Algo ai = Algo::None; uint32_t stableFrames = 60; uint64_t gpuBudget = 1ull << 30;
    uint64_t ramBudget = 256ull << 20; uint32_t framePx = 8u << 20, frameJobs = 16;
    float gpuMsPerFrame = 1.0f; bool persist = false;   // see §11: off, NVMe wear
};

struct Plan { uint32_t factor, shift, w, h, levels; Algo algo; Fmt out; uint64_t bytes; };

class AdaptiveScaler {                       // pure; host-tested
public: Plan choose(const TextureDesc&, const Config&, const struct Pressure&) const; };

struct Job { Key key; uint32_t gen; Plan plan; uint32_t prio; uint64_t enqueuedFrame; };

class TextureScheduler {                      // single-threaded per frame; CPU workers optional
public:
    void defined(Key, const TextureDesc&, uint64_t frame);  // (re)definition: gen++
    void released(Key);
    void touched(Key, uint64_t frame);                      // sampled this frame
    void collectDue(uint64_t frame, std::vector<Job>& out, const Budget&);
    void cancelStale();                                     // gen mismatch -> dropped
};

class TextureCache {                          // GPU tier LRU (as hle_texup_room) + optional RAM tier
public:
    struct Entry { Key key; uint32_t gen; void* gpuImage; uint64_t bytes, lastUse; Plan plan; };
    const Entry* find(Key) const; int room(uint64_t bytes, uint64_t now, std::vector<Key>& evicted);
    void put(const Entry&); void drop(Key);
};

struct Stats { uint64_t made, reused, evicted, cancelled, dropped; double gpuMs, cpuMs; uint64_t gpuBytes; };
}  // namespace rte

// Backend: borrowed handles only; RTE never creates a VkInstance/VkDevice/VkQueue.
namespace rte::vk {
struct HostCallbacks {
    PFN_vkGetDeviceProcAddr gdpa; VkDevice device; VkPhysicalDevice phys;
    uint32_t memTypeDeviceLocal;
    void (*retire)(void* user, VkImage, VkImageView, VkDeviceMemory);  // emulator's deferral
    uint32_t (*bindSampled)(void* user, VkImageView);                  // OGBox: bindless slot
    void* user;
};
class Context {
public:
    explicit Context(const HostCallbacks&);       // builds pipelines from embedded SPIR-V
    // Records this frame's jobs into cb (outside any render pass); returns finished results,
    // which become visible to the emulator's later commands in the same submit.
    void record(VkCommandBuffer cb, std::span<const Job>, std::vector<Result>& done);
};
}
```

The C ABI (`rte_c.h`) mirrors this with opaque handles: `rte_create`, `rte_texture_defined/released/touched`, `rte_frame`, `rte_result_image` and `rte_stats`.

---

## 9. Vulkan ownership and synchronisation design

- **Ownership.**
  - The emulator owns the instance, physical device, device, queue, command buffers and the destruction timeline.
  - RTE owns only its pipelines, descriptor pool and layout, its output images and their memory, and a timestamp query pool, all created on the borrowed device and destroyed through the emulator's retire mechanism.
  - In OGBox that is the **HLE device**, where the textures are. The presenter's device is never touched.
- **Queue.** On both emulators: the graphics queue, recorded into the emulator's own command buffer.
  - There is no extra submit, fence or `vkQueueWaitIdle`/`vkDeviceWaitIdle`, and RTE takes no queue lock because it never submits.
  - The driver reports one queue in the family (OGBox: `ogbox_main.cpp:903-907`; Crux2: P5:145). A dedicated compute queue is therefore **not recommended**, and is unavailable without verification (§15).
- **"Asynchronous" in practice:**
  1. CPU work (classification, plan, LRU and, if ever needed, CPU xBRZ) runs off the render thread.
  2. GPU work is **amortised** under a per-frame budget (`frameJobs`, `framePx`, `gpuMsPerFrame`, adapted from GPU timestamps of the previous frames).
  3. Rendering **never waits**: a texture samples its original until the enhanced image's frame has been submitted. Because the work is recorded before the frame's draws in the same command stream, completion is guaranteed in submission order, so no extra sync is needed.
- **Barriers** (sync2):
  - source: SHADER_READ_ONLY (fragment read) → compute read, with no layout change;
  - output: UNDEFINED → GENERAL (compute write), then compute write → SHADER_READ_ONLY (fragment sampled read).
  - Intermediate CNN tensors are storage buffers or images that stay GENERAL, with compute→compute barriers only. **There is no CPU readback anywhere.**
- **Generation tracking.**
  - Each key has a `gen`, and each job captures it. A result whose gen is stale is retired instead of linked. This is the scheme OGBox already uses in `HleTexupEntry::gen`.
  - Cancellation is free before recording; after recording, the result is simply dropped and retired.
- **Memory pressure.**
  - GPU-tier LRU (`hle_texup_room` semantics: entries sampled this frame are never evicted).
  - Neither emulator enables `VK_EXT_memory_budget`. RTE uses its configured budget, and in Phase 1 queries `VK_EXT_memory_budget` support on the console (§15) to adapt it.
  - In OGBox, RTE sub-allocates its images from large blocks to avoid one allocation per image.
  - In Crux2, RTE allocates through `CreateShaderWriteTarget` so VMA stays on the GS draw thread.

---

## 10. AI model compatibility

Cost is in multiply-accumulates (MACs) per output pixel; 1 MAC = 2 FLOPs.

| Model | Architecture | MACs per output px | Weights / licence | Verdict |
|---|---|---|---|---|
| **FSRCNN(56,12,4) ×2** | 5×5 conv 1→56, 1×1 56→12, 4× 3×3 12→12, 1×1 12→56, PReLU, 9×9 stride-2 deconvolution; luma only | 3,116 | 12,464 parameters. Saafke/OpenCV `.pb` is Apache-2.0 but is the **pixel-shuffle variant**, not the paper's deconvolution. The original CUHK release's licence was not checked | **First target.** One fused compute dispatch per 16×16 tile (about 27 KB fp16 in shared memory) |
| FSRCNN-s ×2 | 32/5/1 | ≈984 | 3,937 parameters | Fallback for budget pressure |
| waifu2x upconv_7 ×2 | 6 convs to 256 channels + 4×4 deconvolution, RGB | ≈138k | 1.1 MB fp16; code and models MIT | Phase 3 |
| waifu2x cunet | 2 U-Nets + squeeze-excitation | ≈193k | 2.78 MB; MIT | Tile-dependent (squeeze-excitation pooling); not recommended |
| Real-ESRGAN x4plus | RRDB with 23 blocks | ≈1.12M | Code BSD-3; **weight licence unclear** | Too heavy for run-time textures |
| Real-ESRGAN anime_6B | RRDB with 6 blocks | ≈357k | Same uncertainty | Background only, if at all |
| realesr-animevideov3 ×4 | SRVGGNetCompact, 16 convs, 64 channels | ≈38.7k | Same uncertainty | Best of the heavier models for budget; licence must be cleared first |
| FSRCNNX (igv) | 8-0-4-1 residual | — | **GPL-3.0** since 2021 (not MIT) | Compatible with both GPL-3 projects, but a different network |

Two further notes:
- FSRCNN works on luma only: Y goes through FSRCNN and CbCr and alpha through the edge-Lanczos filter, the same way OpenCV and Saafke do chroma.
- For scale: a 4 Mpx output costs about 12.5 GMAC with FSRCNN. That is a few milliseconds of an RDNA2 GPU's FP32 rate; this is arithmetic only, **not a measurement**.

**ncnn against custom compute: decision, custom compute.** I verified these points in ncnn `f8cd618`:
- There is no API that takes an external VkInstance or VkDevice (`gpu.h:21, 454`; `vkCreateDevice` at `gpu.cpp:4260-4417`).
- It takes whole queues under its own lock (`gpu.cpp:5392-5470`).
- `submit_and_wait` blocks on a fence (`command.cpp:2803ff`).
- It `dlopen`s `libvulkan` by default (`simplevk.cpp:284-339`).
- It needs runtime glslang.
- Its layers consume only its packed buffers, so conversion passes in and out would be needed.

Using ncnn would mean forking its core files and accepting a fence wait per submit, which contradicts §9, for a model of about 13k weights. ncnn stays useful **on the PC**, to produce reference outputs for the conformance tests.

**FSR1 EASU/RCAS:**
- MIT (AMD).
- RGB only and meant for anti-aliased frames, gamma-like rather than linear. EASU has no alpha path, and only RCAS has `FSR_RCAS_PASSTHROUGH_ALPHA`.
- For textures it needs an alpha-aware wrapper: RGB through EASU on premultiplied colour, alpha through the edge-Lanczos filter.

**xBRZ:** GPL-3.0 (Zenju); the libretro GLSL ports quote Zenju's GPL-3 notice. It is compatible with both projects (both GPL-3.0-or-later), and only for textures classified as PixelArt.

---

## 11. Adaptive scaling policy

`AdaptiveScaler::choose` is pure and deterministic, so it can be host-tested.

1. **Ineligible** (the adapter's rules, the class Data, UI_Text or a palette-index texture, below 16 px on a side, or a pack replacement): the **original** texture.
2. **Factor.** The largest of {4, 2} such that:
   - the output side is at most 2048 (OGBox's limit, kept);
   - `bytes(plan)` is no more than 1/64 of the free GPU budget;
   - the class is not PixelArt at 4x, where xBRZ is used instead;
   - the texture is in the top half of use frequency for 4x.
   Otherwise 2.
3. **Algorithm.** AI (FSRCNN) if:
   - the AI option is on;
   - the class is Colour;
   - the recent GPU time is under `gpuMsPerFrame`;
   - the queue backlog is under N.
   Otherwise conventional (EdgeLanczos2 by default; EASU+RCAS optional; xBRZ for PixelArt). Otherwise the original.
4. **Output format.** If the source is BC1-3, the output is re-encoded with OGBox's `texbc` GLSL (it is reusable as is), as long as that setting stays on.
5. **Upgrade path.** A texture first served by the conventional filter may be redone by AI later at low priority. The same key gets a new gen, and it is swapped at a frame boundary.

**Persistent storage cache: conflict with the owner's standing rules.** The brief asks for a persistent cache, but the owner's rules ask to avoid unnecessary writes to the console's internal NVMe.

Recommendation:
- Phase 1 ships **GPU + RAM tiers only**.
- Persistence comes later, as a default-off option, writing only AI results, to the data folder (USB if that is where it is). It would reuse the texture-pack format (`tex_<16-hex key>.dds`), so it doubles as a pack the existing loaders read without new code.

---

## 12. CMake and shader compilation strategy

- RTE builds as a **static library** (`rte_core`, `rte_vk`) with no runtime-loaded `.so` and no `dlopen`.
  - OGBox links it into `hakux_core` through `ps5/cmake/hakux.cmake`.
  - Crux2 links it into the PCSX2 target through `ps5/cmake`.
- Shaders:
  - GLSL in `rte/shaders/*.comp`, compiled at **build time** by `glslangValidator --target-env vulkan1.3` (OGBox's `compile-shaders.sh` already does this) into SPIR-V embedded as `const uint32_t[]`, the pattern of `make-compute-fx.sh` / `ps5_compute_fx_spirv.inc` that both emulators already link.
  - There is no run-time shader compilation, and SPIR-V 1.3 is targeted where possible (Crux2 asks for Vulkan 1.1).
- Weights:
  - FSRCNN's weights (12k fp32 values) are embedded as a generated header, with a checksum test.
  - Larger models are optional data files from the title folder, never from NVMe writes.
- Reproducibility: the RTE revision is pinned in each emulator's fetch script, and `check-sources.sh` reports it.

---

## 13. Repository organisation recommendation

**Recommended: A/C hybrid.** A dedicated RTE repository (private, owned by Press5elect), **pinned by commit** in each emulator through a fetch script, as both already do for PCSX2 and hakuX. No git submodules.
- The emulator-side adapters live where each emulator's renderer changes already live:
  - OGBox: in hakuX-native, then `ps5.patch`;
  - Crux2: in vendor PCSX2, then `ps5.patch`.
- Each emulator moves its pin independently, so releases stay independent.
- Option B (copies in both repositories) is rejected: the two copies would drift.
- Creating the repository needs the owner's go-ahead.

---

## 14. Licensing and attribution

| Component | Licence | Compatible with GPL-3.0+ | Action |
|---|---|---|---|
| RTE's own code | GPL-3.0-or-later, © Press5elect, with credit to Press5elect required | — | Headers say "RTE by Press5elect". OGBox's 7(b) "OGBox by Press5elect" notice stays in every OGBox file touched |
| OGBox texup filter / texbc encoder (moved into RTE) | Press5elect's own (`texup.h:222`, `texbc.h:12`: "no third-party code"), GPL-3.0+ | Yes | Keep provenance comments |
| FidelityFX FSR1 | MIT, © 2021 AMD | Yes | Add to `stage-notices` in both |
| xBRZ / libretro port | GPL-3.0 (Zenju) | Yes | Notice |
| FSRCNN weights | Saafke: Apache-2.0 (a variant network); CUHK original: **unchecked** | Apache-2.0 is GPL-3 compatible | Either train our own weights on cleanly licensed data or use Saafke's; check the training-data licences (T91/General100: **not checked**) |
| waifu2x | MIT (code and models) | Yes | Phase 3 |
| Real-ESRGAN weights | **Unclear** | — | Do not ship until cleared |
| ncnn | BSD-3, with glslang's mixed licences | (not used at run time) | PC tests only |

---

## 15. Missing information and how to verify it

| Unknown | How to verify (a console run, read through the boot log, not klog) |
|---|---|
| Queue families and counts that PS5 RADV exposes | Already logged by OGBox `vkdev.c:530-532, 1076-1090`; read one console boot log |
| STORAGE_IMAGE support for RGBA8 / R32G32(B32A32)_UINT, `shaderFloat16`, `shaderInt8`, subgroup size | A one-time `vkGetPhysicalDeviceFormatProperties` / features dump into both boot logs (Phase 1 commit 3) |
| `VK_EXT_memory_budget` support | The same dump |
| Real GPU cost of the existing OGBox texup at 2x/4x, RGBA8 against BC | Its 10 s `texture upscaling` line plus `hakuX-hle-gpu` (open-work:40 says it has not been read) |
| Gain from the Crux2 shader-emulated sampler | A per-game count of enhanced-texture draws through the emulated sampler (a log counter) |
| CUHK FSRCNN, Real-ESRGAN and training-data licences | Read the release pages by hand; they were blocked from this environment |
| Whether two devices can share images (OGBox) | Not needed: the design never crosses devices |

---

## 16. Benchmark matrix

None of these benchmarks has been run; no result is quoted anywhere in this document.

**A. Host (CI, lavapipe):**
- Per filter, compare CPU reference against GPU output: max and mean error. The existing `test_texup.c` / `tests/texbc` method is extended to EASU-alpha, Lanczos3, xBRZ and FSRCNN.
- FSRCNN against ncnn/OpenCV `dnn_superres` output: PSNR ≥ 50 dB to the reference, fp32 then fp16.
- Scheduler, cache and generation unit tests: stale cancellation, eviction never of in-use entries, budget never exceeded.

**B. Standalone console Vulkan test** (a test title on RADV): for each kernel × {256², 512², 1024²} × {2x, 4x} × {RGBA8, BC}, measure:
- GPU timestamps;
- the memory used;
- 30 minutes of soak at a fixed job rate.

**C. Emulator integration.** The same scene and the same settings (save state, camera fixed), 60 s each.

| OGBox | Crux2 |
|---|---|
| texup Off | RTE Off |
| texup 2x / 4x (existing; RGBA8 and BC) | — |
| RTE EdgeLanczos2 (must equal existing texup's pixels) | RTE EdgeLanczos2 |
| RTE EASU+RCAS | RTE EASU+RCAS |
| RTE FSRCNN | RTE FSRCNN |
| RTE adaptive | RTE adaptive |

Metrics for each run:
- average fps and 1%-low frame time (presenter's 10 s lines);
- GPU frame time (timestamps);
- CPU time on the render or draw thread;
- RTE ms per frame;
- jobs made, reused, evicted, cancelled and dropped;
- cache hit rate;
- RTE bytes and the image count;
- frames from first use to enhanced;
- allocations per second.

---

## 17. Risk assessment

| Risk | Likelihood | Impact | Mitigation |
|---|---|---|---|
| Frame-time spikes when many textures become due at once | High | Visible hitches | Per-frame budget adapted from GPU timestamps; never more than `gpuMsPerFrame` |
| OGBox `g_retire` table full → `retire_room` timeline wait / `surf.c:60` device wait | Medium | Stall | Sub-allocated images, one view per image, a retire-rate cap |
| OGBox bindless slots exhausted (4096 shared) | Medium | Game textures sampled as white | Keep the existing 256-slot reserve; evict RTE images first |
| Crux2 VMA used off the draw thread | Low with the design | Memory corruption | All allocation stays on the GS draw thread (asserted) |
| Crux2 emulated sampler and manual LOD | Medium | Little gain, or a shifted mip level on some draws | Per-draw counters; exclude region-clamp textures if needed |
| Palette-index entries swapped with RGBA | Low | Garbage colours | Hard exclusion of UNorm8 entries |
| Alpha halos / overshoot (EASU, Lanczos3) | Medium | Fringes in cut-outs | Premultiplied colour, clamp to `alpha_minmax`, the edge-Lanczos de-ringing |
| Storage-image formats unsupported on PS5 RADV | Low (RDNA2) | Compute writes impossible | Verify in the boot log; fall back to OGBox's fragment pass (exists) |
| Model licences | Medium | Cannot ship | FSRCNN first, on cleanly licensed or self-trained weights |
| NVMe wear from a persistent cache | — | Against the owner's rule | Persistence off by default, data folder only |
| Breaking working features (packs, texup, FSR1, framegen) | Medium | Regression | Packs keep precedence; existing texup kept as fallback and A/B; Crux2 FSR1 untouched; RTE default-off until shown on a console |

---

## 18. Commit-by-commit roadmap

Each step is behind default-off settings, host-tested, and **not pushed** until the owner says so.

1. **RTE repo: core skeleton.**
   - `RTEConfig`, `TextureIdentity`, `TextureRegistry`/`TextureScheduler` with generations, `TextureCache` (the generalised `hle_texup_room` LRU) and `AdaptiveScaler`, plus `rte_c.h`.
   - Host unit tests.
   - The CPU reference filters: `hle_texup_ref` ported verbatim (bit-exact against hakuX's test vectors), plus Lanczos3.
2. **RTE repo: shaders and embedding.**
   - Compute GLSL for EdgeLanczos2 (the arithmetic of `texup_glsl.h` `up()`), Lanczos3, alpha-aware EASU+RCAS (AMD headers, MIT) and the `texbc` encoder as compute.
   - The build-time SPIR-V embedder (`make-compute-fx.sh` pattern).
   - lavapipe conformance tests against the CPU references.
3. **RTE repo: Vulkan backend on borrowed handles.**
   - `rte::vk::Context` (pipelines, descriptor pool, sub-allocator, timestamp pool, retire callback) and the budgeted `record()`.
   - A capability dump (storage formats, fp16, memory budget) for the boot log.
   - A host test on lavapipe with a fake emulator command loop: no device wait, no extra submit.
4. **OGBox (hakuX-native, then `ps5.patch`): adapter behind `NC_HLE_RTE=1`, default off.**
   - Enable the storage-image feature if supported, add a compute descriptor layout, wrap `vkCmdDispatch` in the batch wrapper.
   - `rte_frame` called from `hle_draw_texup_frame`, with the existing `up_*` as fallback.
   - Acceptance: RTE EdgeLanczos2 output equals the existing texup's on the host, then a console A/B of the existing texup against RTE (§16 C).
5. **RTE repo: FSRCNN fused compute.**
   - fp32 reference, then fp16 if the console reports `shaderFloat16`.
   - Y through FSRCNN, CbCr and alpha through EdgeLanczos2.
   - Embedded weights from the licence-cleared source.
   - Conformance against the OpenCV/ncnn reference (PSNR ≥ 50 dB).
   - Then wired into OGBox as `Algo::FSRCNN`.

After these five commits: the Crux2 adapter (`InjectHashCacheTexture` path with the `is_enhanced` flag, the init command buffer at `VSync`), then xBRZ, then the adaptive AI upgrade, then waifu2x or a licence-cleared compact model.

Progress (2026-12-11): steps 1 to 4 done, OGBox 1.0.8. The Crux2 adapter done ahead of step 5, on
Crux2's work branch (Crux2 `66fff0f`: the hash-cache hook in `GSTextureCache_RTE.cpp`, Settings >
Picture > Graphics > Texture Upscaling), shown on a console at 4x and 6x; 6x itself added for it
(`e3bcec4`). Step 5, FSRCNN, done in RTE (`cbd1970`, its fp32 path) and in OGBox's test builds GP
and IL, both seen working on a console (IL at 6x). The fp16 path (`fsrcnn16`) is in RTE as the
application's choice; on a console (OGBox IM) it cut the loading hitches clearly (frames over
33 ms 9 to 1), and OGBox makes it its default. Next, §11's upgrade path: the edge filter first,
FSRCNN later within a GPU-time budget (`gpuStats()`'s learnt cost a texel).

---

## 19. Final recommendation

- **OGBox components to reuse:**
  - the edge-directed Lanczos-2 filter and its CPU reference;
  - `hle_texup_plan` and the LOD-shift idea;
  - the generation-checked LRU cache;
  - the BC1-3 GPU encoder;
  - the content key (`hle_texpack_key`);
  - the frame-end hook, the bindless slot indirection and the retire list.
  The existing texup stays as the fallback and the baseline.
- **Crux2 components to reuse:**
  - `HashCacheKey` identity;
  - the replacement path's `InjectHashCacheTexture` / `SwapTexture` / `Recycle` swap at `VSync`;
  - the init command buffer;
  - the `DoNIS` compute-recording pattern;
  - `ShaderWriteTexture` targets;
  - the embedded-SPIR-V tooling.
- **What belongs in the RTE Core:** config, policy, identity abstraction, registry and scheduler with generations, cache tiers, the model registry, statistics, all shaders and weights, and the Vulkan backend working on borrowed handles.
- **What stays emulator-specific:**
  - eligibility (NV2A TSS/combiner rules; GS TEX0/CLUT/region/target rules);
  - key derivation;
  - how an enhanced image is bound (OGBox: slot plus LOD shift; Crux2: hash-cache swap);
  - the device-feature changes;
  - the threading constraints.
- **Vulkan infrastructure genuinely shared:** none at object level, since there are different devices and allocators even within OGBox. What is shared is the backend code, run separately on each emulator's borrowed device and queue, recording into its command buffer.
- **FSRCNN: custom compute shaders.** ncnn cannot adopt an external device or queue without forking, blocks on fences, `dlopen`s the loader and needs glslang at run time.
- **First production integration: OGBox**, as the brief fixes it, with one consequence:
  - OGBox has a working upscaler to compare against, so RTE can first be proven *equal* (same filter) and then *better* (FSRCNN) on the same console scene;
  - but OGBox needs device changes (storage images, a compute layout, dispatch wrapping) that Crux2 already has.
  If the owner prefers the lower-risk path, Crux2 first is technically simpler.
- **First five commits:** §18.

Nothing will be implemented until this audit is reviewed and approved.
