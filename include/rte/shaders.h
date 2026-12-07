/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 *
 * The compute shaders, precompiled (tools/make-spirv.sh -> src/spirv/rte_spirv.inc): SPIR-V 1.3
 * for Vulkan 1.1, one entry point "main", local size 8 x 8 x 1, one descriptor set (0), one push
 * constant block (ShaderPush, 32 bytes). Nothing is compiled or loaded at run time.
 *
 * Bindings (set 0), as each shader's ShaderInfo::bindings says it uses them:
 *   0  combined image sampler  the source (unnormalised reads, texelFetch: any sampler will do)
 *   1  storage image           the result, ShaderInfo::dstFormat (rgba8, or rgba16f for easu_premul)
 *   2  combined image sampler  rcas: the original source (for a transparent texel's colour)
 *   3  storage buffer          bc_encode: the blocks' 32-bit words
 * Dispatch: ceil(dstW / 8) x ceil(dstH / 8) x 1 (for bc_encode dstW x dstH are the blocks).
 *
 * The filters (rte/reference.h holds the CPU reference each must match):
 *   edge_lanczos2  OGBox's filter                       src -> dst (w f x h f), rgba8
 *   lanczos3       separable Lanczos-3                  src -> dst, rgba8
 *   easu           FSR1 EASU, alpha-aware               src -> dst, rgba8
 *   easu_premul    the same, premultiplied              src -> tmp, rgba16f (for rcas)
 *   rcas           FSR1 RCAS on premultiplied RGBA      tmp (+ src) -> dst, rgba8; con = exp2(-stops)
 *   bc_encode      OGBox's BC1/BC2/BC3 encoder          image (srcW x srcH) -> words; mode = 1..3
 *   copy_level     the source's level mode, as it is    src level -> dst (dstW x dstH), rgba8
 */
#ifndef RTE_SHADERS_H
#define RTE_SHADERS_H

#include <cstddef>
#include <cstdint>

namespace rte {

enum class ShaderId : unsigned {
    EdgeLanczos2,
    Lanczos3,
    Easu,
    EasuPremul,
    Rcas,
    BcEncode,
    CopyLevel,
    Count
};

/* the shaders' push constants (rte_common.glsl RtePush), std430 */
struct ShaderPush {
    std::uint32_t srcW, srcH;   /* the source's texels (bc_encode: the image's) */
    std::uint32_t f;            /* the factor (2, 4 or 6) */
    std::uint32_t wrap;         /* bit 0 wraps on x, bit 1 on y; else the edge repeats */
    std::uint32_t dstW, dstH;   /* the result's texels (bc_encode: blocks) */
    std::uint32_t mode;         /* bc_encode: 1..3 (BC1..BC3) */
    float con;                  /* rcas: the sharpness, exp2(-stops) */
};
static_assert(sizeof(ShaderPush) == 32, "ShaderPush is the shaders' 32-byte block");

enum class StorageFormat : unsigned { None, Rgba8, Rgba16f };

enum : std::uint32_t {
    kBindSource = 1u << 0,
    kBindResult = 1u << 1,
    kBindOriginal = 1u << 2,
    kBindWords = 1u << 3
};

struct ShaderInfo {
    const char *name;
    const std::uint32_t *code;  /* SPIR-V words */
    std::size_t words;
    std::uint32_t bindings;     /* kBind* */
    StorageFormat dstFormat;    /* binding 1's format */
};

constexpr std::uint32_t kShaderLocalSize = 8;

const ShaderInfo &shader_info(ShaderId id);

/* the glslang that compiled them (rte_spirv.inc's record) */
const char *shader_compiler();

} // namespace rte

#endif
