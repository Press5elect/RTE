/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 *
 * xbrz.comp's reference: Zenju's xBRZ 1.8 as it is (tests/xbrz/, GPL-3.0), its ARGB scaler
 * (ColorDistanceARGB, ColorGradientARGB) with the edge texels repeated (OobReaderDuplicate, which
 * xBRZ uses for RGB). A wrapped axis is the texture tiled three times on it, the middle kept.
 * Compiled as C++20 (xBRZ's own standard), into the GPU tests only.
 */
#include "../xbrz/xbrz.cpp"
#include "xbrz_ref.h"
#include <vector>

void xbrz_ref(const uint8_t *rgba, uint32_t w, uint32_t h, unsigned f, unsigned wrap, uint8_t *out)
{
    const uint32_t tx = wrap & 1u ? 3 : 1, ty = wrap & 2u ? 3 : 1;
    const uint32_t W = w * tx, H = h * ty;
    std::vector<uint32_t> src((size_t)W * H), dst((size_t)W * f * H * f);
    for (uint32_t y = 0; y < H; y++) {
        for (uint32_t x = 0; x < W; x++) {
            const uint8_t *q = &rgba[4 * ((size_t)(y % h) * w + x % w)];
            src[(size_t)y * W + x] = (uint32_t)q[3] << 24 | (uint32_t)q[0] << 16 | (uint32_t)q[1] << 8 | q[2];
        }
    }
    const xbrz::ScalerCfg cfg;
    const int iw = (int)W, ih = (int)H;
    switch (f) {
    case 2: scaleImage<Scaler2x<ColorGradientARGB>, ColorDistanceARGB, OobReaderDuplicate>(src.data(), dst.data(), iw, ih, cfg, 0, ih); break;
    case 3: scaleImage<Scaler3x<ColorGradientARGB>, ColorDistanceARGB, OobReaderDuplicate>(src.data(), dst.data(), iw, ih, cfg, 0, ih); break;
    case 4: scaleImage<Scaler4x<ColorGradientARGB>, ColorDistanceARGB, OobReaderDuplicate>(src.data(), dst.data(), iw, ih, cfg, 0, ih); break;
    case 5: scaleImage<Scaler5x<ColorGradientARGB>, ColorDistanceARGB, OobReaderDuplicate>(src.data(), dst.data(), iw, ih, cfg, 0, ih); break;
    default: scaleImage<Scaler6x<ColorGradientARGB>, ColorDistanceARGB, OobReaderDuplicate>(src.data(), dst.data(), iw, ih, cfg, 0, ih); break;
    }
    const uint32_t ox = (tx / 2) * w * f, oy = (ty / 2) * h * f, ow = w * f, oh = h * f;
    for (uint32_t y = 0; y < oh; y++) {
        for (uint32_t x = 0; x < ow; x++) {
            const uint32_t v = dst[(size_t)(oy + y) * W * f + ox + x];
            uint8_t *q = &out[4 * ((size_t)y * ow + x)];
            q[0] = (uint8_t)(v >> 16);
            q[1] = (uint8_t)(v >> 8);
            q[2] = (uint8_t)v;
            q[3] = (uint8_t)(v >> 24);
        }
    }
}
