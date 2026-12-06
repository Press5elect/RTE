/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "OGBox by Press5elect" for the
 * edge-directed filter taken from OGBox's tex/texup.h; see NOTICE.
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
 */
#ifndef RTE_REFERENCE_H
#define RTE_REFERENCE_H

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

} // namespace rte

#endif
