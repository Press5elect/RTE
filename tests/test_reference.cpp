/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "OGBox by Press5elect" for the
 * cases taken from OGBox's tests/hle/test_texup.c; see NOTICE.
 *
 * The filters' references: OGBox's properties of the edge-directed filter (solid colours stay
 * solid, cut-outs without a halo or a leak of the hidden colour, a checkerboard of its own
 * polarity, a hard edge's ramp no wider than bilinear's), and for Lanczos-3 what holds for it
 * (solid colours, no leak, alpha in range, the kernel's values).
 */
#include "rte/reference.h"
#include "rte_test.h"

#include <cmath>
#include <cstring>
#include <vector>

using Img = std::vector<uint8_t>;
using Filter = void (*)(const uint8_t *, uint32_t, uint32_t, unsigned, unsigned, uint8_t *);

static Img img(uint32_t w, uint32_t h)
{
    return Img((size_t)w * h * 4, 0);
}

static void put(Img &p, uint32_t w, uint32_t x, uint32_t y, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    uint8_t *q = p.data() + 4 * ((size_t)y * w + x);
    q[0] = r;
    q[1] = g;
    q[2] = b;
    q[3] = a;
}

static void solid(Filter fn)
{
    static const uint8_t cols[3][4] = { { 200, 100, 50, 255 }, { 10, 20, 30, 128 }, { 255, 255, 255, 1 } };
    for (unsigned c = 0; c < 3; c++) {
        for (unsigned f = 2; f <= 4; f += 2) {
            Img s = img(16, 16), d = img(16 * f, 16 * f);
            for (uint32_t i = 0; i < 16 * 16; i++) {
                std::memcpy(&s[4 * i], cols[c], 4);
            }
            fn(s.data(), 16, 16, f, c & 1 ? 3 : 0, d.data());
            unsigned bad = 0;
            for (uint32_t i = 0; i < 16 * f * 16 * f; i++) {
                bad += std::memcmp(&d[4 * i], cols[c], 4) != 0;
            }
            RT_EQ(bad, 0);
        }
    }
}

/* An opaque red shape on transparent green: no green in any texel with alpha; alpha 255 / 0
 * deep inside / outside, the transparent texels keeping their source's colour */
static void cutout(Filter fn, bool circle, unsigned f, bool smooth)
{
    const uint32_t w = 32, h = 32;
    Img s = img(w, h), d = img(w * f, h * f);
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            const float dx = (float)x - 15.5f, dy = (float)y - 15.5f;
            const bool in = circle ? dx * dx + dy * dy < 100.0f : x < 16;
            put(s, w, x, y, in ? 255 : 0, in ? 0 : 255, 0, in ? 255 : 0);
        }
    }
    fn(s.data(), w, h, f, 0, d.data());
    unsigned leak = 0, partial = 0;
    for (uint32_t i = 0; i < w * f * h * f; i++) {
        const uint8_t *q = &d[4 * i];
        if (q[3] && (q[0] != 255 || q[1] != 0 || q[2] != 0)) {
            leak++;
        }
        partial += q[3] && q[3] != 255;
    }
    RT_EQ(leak, 0);
    if (smooth) {
        RT_CHECK(partial > 0);
    }
    const uint8_t *in = &d[4 * ((size_t)(h * f / 2) * w * f + (circle ? w * f / 2 : 2))];
    const uint8_t *out = &d[4 * ((size_t)2 * w * f + w * f - 3)];
    RT_EQ(in[3], 255);
    RT_EQ(out[3], 0);
    RT_EQ(out[1], 255);
}

static void checkerboard()
{
    const uint32_t w = 16, h = 16;
    for (unsigned f = 2; f <= 4; f += 2) {
        Img s = img(w, h), d = img(w * f, h * f);
        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < w; x++) {
                const uint8_t v = (x ^ y) & 1 ? 255 : 0;
                put(s, w, x, y, v, v, v, 255);
            }
        }
        rte::edge_lanczos2(s.data(), w, h, f, 3, d.data());
        unsigned wrong = 0, alpha = 0;
        for (uint32_t oy = 0; oy < h * f; oy++) {
            for (uint32_t ox = 0; ox < w * f; ox++) {
                const uint8_t *q = &d[4 * ((size_t)oy * w * f + ox)];
                const bool white = ((ox / f) ^ (oy / f)) & 1;
                wrong += white ? q[0] < 128 : q[0] > 127;
                alpha += q[3] != 255;
            }
        }
        RT_EQ(wrong, 0);
        RT_EQ(alpha, 0);
    }
}

static void hard_edge()
{
    const uint32_t w = 16, h = 16, f = 4;
    Img s = img(w, h), d = img(w * f, h * f);
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t v = x < 8 ? 0 : 255;
            put(s, w, x, y, v, v, v, 255);
        }
    }
    rte::edge_lanczos2(s.data(), w, h, f, 0, d.data());
    const uint8_t *row = &d[4 * ((size_t)(h * f / 2) * w * f)];
    unsigned ramp = 0, down = 0;
    for (uint32_t x = 0; x < w * f; x++) {
        ramp += row[4 * x] != 0 && row[4 * x] != 255;
        down += x && row[4 * x] < row[4 * (x - 1)];
    }
    RT_CHECK(ramp > 0 && ramp <= f);
    RT_EQ(down, 0);
}

static void kernels()
{
    RT_CHECK(rte::lanczos2(0.0f) == 1.0f);
    RT_CHECK(rte::lanczos2(2.0f) == 0.0f);
    RT_CHECK(std::fabs(rte::lanczos2(1.0f)) < 1.0e-6f);
    RT_CHECK(rte::lanczos3(0.0f) == 1.0f);
    RT_CHECK(rte::lanczos3(3.0f) == 0.0f && rte::lanczos3(-3.5f) == 0.0f);
    RT_CHECK(std::fabs(rte::lanczos3(1.0f)) < 1.0e-6f && std::fabs(rte::lanczos3(-2.0f)) < 1.0e-6f);
    RT_CHECK(rte::lanczos3(0.5f) == rte::lanczos3(-0.5f));
    RT_CHECK(rte::lanczos3(1.5f) < 0.0f);       /* its negative lobe */
}

/* Lanczos-3 on a smooth horizontal ramp: monotonic away from the image's edges (it rings only
 * at hard edges) */
static void lanczos3_ramp()
{
    const uint32_t w = 32, h = 8, f = 4;
    Img s = img(w, h), d = img(w * f, h * f);
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t v = (uint8_t)(x * 8);
            put(s, w, x, y, v, v, v, 255);
        }
    }
    rte::lanczos3_scale(s.data(), w, h, f, 0, d.data());
    const uint8_t *row = &d[4 * ((size_t)(h * f / 2) * w * f)];
    unsigned down = 0;
    for (uint32_t x = 4 * f; x < (w - 4) * f; x++) {
        down += row[4 * x] < row[4 * (x - 1)];
    }
    RT_EQ(down, 0);
}

int main()
{
    solid(rte::edge_lanczos2);
    solid(rte::lanczos3_scale);
    for (unsigned f = 2; f <= 4; f += 2) {
        cutout(rte::edge_lanczos2, false, f, true);
        cutout(rte::edge_lanczos2, true, f, true);
        cutout(rte::lanczos3_scale, false, f, true);
        cutout(rte::lanczos3_scale, true, f, true);
    }
    checkerboard();
    hard_edge();
    kernels();
    lanczos3_ramp();
    RT_DONE();
}
