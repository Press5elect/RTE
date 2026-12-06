/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "OGBox by Press5elect" for the
 * edge-directed filter taken from OGBox's tex/texup.h and the block encoder from its tex/texbc.h;
 * see NOTICE. EASU and RCAS: AMD's FSR1 (MIT), see licenses/FidelityFX-FSR-LICENSE.txt.
 *
 * The filters' CPU references: what each GPU shader must give (the shaders' host tests compare
 * against these). RGBA8 in and out, bytes R, G, B, A; w x h -> (w f) x (h f); wrap: bit 0 wraps
 * on x, bit 1 on y, else the edge texel repeats. An output texel's source position is
 * (o + 0.5) / f - 0.5, as in OGBox.
 *
 * edge_lanczos2: OGBox's filter (tex/texup.h hle_texup_ref), arithmetic for arithmetic, so it
 * gives the same bytes (the parity test checks this against hakuX's own header). Edge-directed
 * Lanczos-2 on premultiplied colour, de-ringed to the middle four texels' range; a texel that
 * comes out transparent keeps its nearest source texel's colour.
 *
 * lanczos3: separable Lanczos-3 (6 x 6 taps) on premultiplied colour, weights normalised, each
 * component clamped to [0, 1], unpremultiplied the same way. Not de-ringed: it overshoots at
 * hard edges, as Lanczos-3 does; it is the plain filter the adaptive choices are compared with.
 *
 * easu: AMD's FSR1 EASU (FsrEasuF, MIT; licenses/FidelityFX-FSR-LICENSE.txt) as RTE runs it on a
 * texture: the twelve taps premultiplied RGBA, direction and lobes from the premultiplied luma,
 * all four components clamped to the four nearest taps' range, then unpremultiplied as above.
 * easu_rcas: the same EASU kept premultiplied and rounded to half floats (the GPU's rgba16f
 * temporary), then RCAS (FsrRcasF, OGBox's guarded limiters) on premultiplied RGBA, one lobe for
 * all four components (the most limiting of the four; not AMD's alpha pass-through, which darkens
 * a cut-out's edge), sharpness con = exp2(-stops), the resolve an exact division
 * (not AMD's approximate reciprocal, which darkens flat areas by a byte), then unpremultiplied. These two
 * follow the shaders' arithmetic; a GPU's rounding (fused multiply-adds, its sin, its rcp) moves
 * a byte by a little, and the GPU test allows a measured tolerance.
 *
 * bc_encode / bc_decode: OGBox's block encoder and decoder (tex/texbc.h, integer arithmetic, so
 * the GPU's words equal these bit for bit): kind 1..3 (BC1..BC3), w x h RGBA8 -> blocks row by
 * row, 2 words a BC1 block, 4 a BC2 or BC3 block; a block reaching past the image repeats its last
 * row or column. bc_decode gives a w x h image back.
 */
#ifndef RTE_REFERENCE_H
#define RTE_REFERENCE_H

#include <cstddef>
#include <cstdint>

namespace rte {

/* OGBox's Lanczos-2 kernel (hle_texup_lanczos2) */
float lanczos2(float r);

/* Lanczos-3 kernel */
float lanczos3(float x);

void edge_lanczos2(const std::uint8_t *src, std::uint32_t w, std::uint32_t h, unsigned f, unsigned wrap,
                   std::uint8_t *dst);

void lanczos3_scale(const std::uint8_t *src, std::uint32_t w, std::uint32_t h, unsigned f, unsigned wrap,
                    std::uint8_t *dst);

void easu(const std::uint8_t *src, std::uint32_t w, std::uint32_t h, unsigned f, unsigned wrap,
          std::uint8_t *dst);

void easu_rcas(const std::uint8_t *src, std::uint32_t w, std::uint32_t h, unsigned f, unsigned wrap, float con,
               std::uint8_t *dst);

/* IEEE half precision, round to nearest even, and back */
std::uint16_t half_from_float(float v);
float half_to_float(std::uint16_t h);

/* the number of 32-bit words of a w x h image's blocks of kind (1..3) */
std::size_t bc_words(unsigned kind, std::uint32_t w, std::uint32_t h);

void bc_encode(unsigned kind, const std::uint8_t *src, std::uint32_t w, std::uint32_t h, std::uint32_t *words);

void bc_decode(unsigned kind, const std::uint32_t *words, std::uint32_t w, std::uint32_t h, std::uint8_t *dst);

} // namespace rte

#endif
