/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 *
 * The embedded SPIR-V (rte/shaders.h). The words are tools/make-spirv.sh's; easu, easu_premul and
 * rcas are AMD's FSR1 (MIT, licenses/FidelityFX-FSR-LICENSE.txt) as changed by OGBox and RTE.
 */
#include "rte/shaders.h"

namespace rte {

namespace {

#include "spirv/rte_spirv.inc"

#define RTE_SPV(n) rte_spv_##n, sizeof(rte_spv_##n) / sizeof(rte_spv_##n[0])

const ShaderInfo k_shaders[] = {
    { "edge_lanczos2", RTE_SPV(edge_lanczos2), kBindSource | kBindResult, StorageFormat::Rgba8 },
    { "lanczos3", RTE_SPV(lanczos3), kBindSource | kBindResult, StorageFormat::Rgba8 },
    { "easu", RTE_SPV(easu), kBindSource | kBindResult, StorageFormat::Rgba8 },
    { "easu_premul", RTE_SPV(easu_premul), kBindSource | kBindResult, StorageFormat::Rgba16f },
    { "rcas", RTE_SPV(rcas), kBindSource | kBindResult | kBindOriginal, StorageFormat::Rgba8 },
    { "bc_encode", RTE_SPV(bc_encode), kBindSource | kBindWords, StorageFormat::None },
    { "copy_level", RTE_SPV(copy_level), kBindSource | kBindResult, StorageFormat::Rgba8 },
};
static_assert(sizeof(k_shaders) / sizeof(k_shaders[0]) == (unsigned)ShaderId::Count, "a ShaderInfo a shader");

} // namespace

const ShaderInfo &shader_info(ShaderId id)
{
    return k_shaders[(unsigned)id < (unsigned)ShaderId::Count ? (unsigned)id : 0u];
}

const char *shader_compiler()
{
    return RTE_SPIRV_COMPILER;
}

} // namespace rte
