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
 * (solid colours, no leak, alpha in range, the kernel's values); the same of alpha-aware EASU
 * and EASU + RCAS; half floats; the block encoder's round trips (solid blocks exact, BC1's
 * transparency, BC2's and BC3's alpha within their steps, colours within the 5:6:5 box). FSRCNN:
 * the network against OpenCV's run of the same models (tests/fsrcnn_vectors.h, within a byte),
 * and the filter's properties (solid colours within a byte, no hidden colour in a cut-out).
 */
#include "rte/reference.h"
#include "rte_test.h"
#include "fsrcnn_vectors.h"
#include "esr_vectors.h"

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

static void easu_rcas_sharp(const uint8_t *s, uint32_t w, uint32_t h, unsigned f, unsigned wrap, uint8_t *d)
{
    rte::easu_rcas(s, w, h, f, wrap, 1.0f, d);
}

static void easu_rcas_soft(const uint8_t *s, uint32_t w, uint32_t h, unsigned f, unsigned wrap, uint8_t *d)
{
    rte::easu_rcas(s, w, h, f, wrap, std::exp2(-1.0f), d);
}

static void halves()
{
    unsigned bad = 0;
    for (uint32_t i = 0; i < 0x7C00u; i++) {     /* every finite positive half, there and back */
        bad += rte::half_from_float(rte::half_to_float((uint16_t)i)) != i;
    }
    RT_EQ(bad, 0);
    RT_EQ(rte::half_from_float(1.0f), 0x3C00);
    RT_EQ(rte::half_from_float(65520.0f), 0x7C00);              /* rounds up to infinity */
    RT_EQ(rte::half_from_float(1.0f + 1.0f / 2048.0f), 0x3C00); /* a tie, to even */
    RT_EQ(rte::half_from_float(1.0f + 3.0f / 2048.0f), 0x3C02);
    RT_EQ(rte::half_from_float(5.96046448e-8f), 1);             /* the least subnormal */
    RT_EQ(rte::half_from_float(2.98023224e-8f), 0);             /* half of it: a tie, to even (0) */
    RT_EQ(rte::half_from_float(-2.0f), 0xC000);
}

static void bc_round_trips()
{
    for (unsigned kind = 1; kind <= 3; kind++) {
        /* a solid colour whose components are 5:6:5 exactly comes back as it was */
        Img s = img(8, 8), d = img(8, 8);
        for (uint32_t i = 0; i < 64; i++) {
            put(s, 8, i % 8, i / 8, 255, 130, 66, 255);
        }
        std::vector<uint32_t> wd(rte::bc_words(kind, 8, 8));
        RT_EQ(wd.size(), kind == 1 ? 8u : 16u);
        rte::bc_encode(kind, s.data(), 8, 8, wd.data());
        rte::bc_decode(kind, wd.data(), 8, 8, d.data());
        RT_CHECK(s == d);
        /* a random image: every decoded colour inside its block's box (give or take the 5:6:5
         * rounding), every alpha within BC2's step or BC3's eighth of the block's range */
        const uint32_t w = 21, h = 13;
        Img r = img(w, h), back = img(w, h);
        for (auto &b : r) {
            b = (uint8_t)rt_rand();
        }
        std::vector<uint32_t> rw(rte::bc_words(kind, w, h));
        rte::bc_encode(kind, r.data(), w, h, rw.data());
        rte::bc_decode(kind, rw.data(), w, h, back.data());
        unsigned outside = 0, alpha = 0;
        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < w; x++) {
                const uint8_t *q = &back[4 * ((size_t)y * w + x)], *o = &r[4 * ((size_t)y * w + x)];
                int mn[4] = { 255, 255, 255, 255 }, mx[4] = { 0, 0, 0, 0 };
                for (uint32_t j = y / 4 * 4; j < y / 4 * 4 + 4 && j < h; j++) {
                    for (uint32_t i = x / 4 * 4; i < x / 4 * 4 + 4 && i < w; i++) {
                        const uint8_t *t = &r[4 * ((size_t)j * w + i)];
                        for (int k = 0; k < 4; k++) {
                            mn[k] = t[k] < mn[k] ? t[k] : mn[k];
                            mx[k] = t[k] > mx[k] ? t[k] : mx[k];
                        }
                    }
                }
                if (kind == 1 && o[3] < 128) {
                    alpha += q[3] != 0;
                    continue;
                }
                for (int k = 0; k < 3; k++) {
                    outside += q[k] + 8 < mn[k] || q[k] > mx[k] + 8;
                }
                if (kind == 1) {
                    alpha += q[3] != 255;
                } else if (kind == 2) {
                    alpha += std::abs(q[3] - o[3]) > 8;
                } else {
                    alpha += std::abs(q[3] - o[3]) > (mx[3] - mn[3]) / 14 + 1;
                }
            }
        }
        RT_EQ(outside, 0);
        RT_EQ(alpha, 0);
    }
}

/* The network against OpenCV's dnn_superres with the same models: within a byte of its rounded
 * output wherever the network's input lies inside the image */
static void fsrcnn_opencv()
{
    const unsigned N = kVecN, R = kVecR;
    std::vector<float> y(N * N);
    for (unsigned i = 0; i < N * N; i++) {
        y[i] = kVecIn[i] / 255.0f;
    }
    const unsigned char *want[5] = { nullptr, nullptr, kVecOut2, kVecOut3, kVecOut4 };
    for (unsigned s = 2; s <= 4; s++) {
        std::vector<float> o(N * N * s * s);
        rte::fsrcnn_luma(y.data(), N, N, s, 0, o.data(), false);
        const unsigned n = (N - 2 * R) * s;
        int worst = 0;
        for (unsigned j = 0; j < n; j++) {
            for (unsigned i = 0; i < n; i++) {
                float v = o[(size_t)(R * s + j) * N * s + R * s + i];
                v = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
                const int d = std::abs((int)std::lrint(v * 255.0f) - (int)want[s][j * n + i]);
                worst = d > worst ? d : worst;
            }
        }
        printf("fsrcnn x%u against OpenCV: largest difference %d\n", s, worst);
        RT_CHECK(worst <= 1);
    }
    size_t count = 0;
    rte::fsrcnn_weights(&count);
    RT_EQ(count, rte::fsrcnn_offset(4) + rte::fsrcnn_floats(4));
}

/* Solid colours within a byte (the network is not exactly the identity on a flat field), and in a
 * red cut-out on transparent green no green beyond what blue gets: the luma's change is added to
 * the three channels alike, so a texel with green but not as much blue would be the hidden colour */
static void fsrcnn_properties()
{
    static const uint8_t cols[3][4] = { { 200, 100, 50, 255 }, { 10, 20, 30, 128 }, { 128, 128, 128, 255 } };
    const unsigned fs[4] = { 2, 3, 4, 6 };
    for (unsigned c = 0; c < 3; c++) {
        for (unsigned f : fs) {
            Img s = img(12, 12), d = img(12 * f, 12 * f);
            for (uint32_t i = 0; i < 12 * 12; i++) {
                std::memcpy(&s[4 * i], cols[c], 4);
            }
            rte::fsrcnn(s.data(), 12, 12, f, c & 1 ? 3 : 0, d.data());
            int worst = 0;
            for (uint32_t i = 0; i < 4 * 12 * f * 12 * f; i++) {
                const int e = std::abs((int)d[i] - (int)cols[c][i & 3]);
                worst = e > worst ? e : worst;
            }
            if (worst > 1) {
                printf("fsrcnn solid colour %u at %ux: largest difference %d\n", c, f, worst);
            }
            RT_CHECK(worst <= 1);
        }
    }
    for (unsigned f : fs) {
        const uint32_t w = 24, h = 24;
        Img s = img(w, h), d = img(w * f, h * f);
        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < w; x++) {
                const float dx = (float)x - 11.5f, dy = (float)y - 11.5f;
                const bool in = dx * dx + dy * dy < 49.0f;
                put(s, w, x, y, in ? 255 : 0, in ? 0 : 255, 0, in ? 255 : 0);
            }
        }
        rte::fsrcnn(s.data(), w, h, f, 0, d.data());
        unsigned leak = 0, partial = 0;
        for (uint32_t i = 0; i < w * f * h * f; i++) {
            const uint8_t *q = &d[4 * i];
            leak += q[3] && q[1] != q[2];
            partial += q[3] && q[3] != 255;
        }
        RT_EQ(leak, 0);
        RT_CHECK(partial > 0);
    }
}

/* Real-ESRGAN's network against numpy's run of it (tests/esr_vectors.h, the same half weights,
 * computed in doubles: tools/make-esr-vectors.py); a flat colour through the whole filter */
static void esr_numpy()
{
    RT_EQ(rte::esr_words().size(), (size_t)rte::kEsrWords);
    const uint32_t w = kEsrVecW, h = kEsrVecH;
    std::vector<float> rgb(w * h * 3), o(w * h * 16 * 3);
    rte::esr_premul_rgb(kEsrVecTexture, w, h, rgb.data());
    rte::esr_net(rgb.data(), w, h, kEsrVecWrap, o.data());
    double worst = 0.0;
    for (size_t i = 0; i < o.size(); i++) {
        worst = std::max(worst, (double)std::fabs(o[i] - kEsrVecOut[i]));
    }
    printf("esr against numpy: largest difference %.2e\n", worst);
    RT_CHECK(worst < 1.0e-3);
    static const uint8_t cols[3][4] = { { 200, 100, 50, 255 }, { 10, 20, 30, 128 }, { 128, 128, 128, 255 } };
    for (unsigned c = 0; c < 3; c++) {
        for (unsigned f = 2; f <= 6; f += 2) {
            Img s = img(8, 8), d = img(8 * f, 8 * f);
            for (uint32_t i = 0; i < 8 * 8; i++) {
                std::memcpy(&s[4 * i], cols[c], 4);
            }
            rte::esr(s.data(), 8, 8, f, c & 1 ? 3 : 0, d.data());
            int worst8 = 0;
            for (uint32_t i = 0; i < 4 * 8 * f * 8 * f; i++) {
                worst8 = std::max(worst8, std::abs((int)d[i] - (int)cols[c][i & 3]));
            }
            printf("esr solid colour %u at %ux: largest difference %d\n", c, f, worst8);
            RT_CHECK(worst8 <= 4);   /* the model shifts a flat colour by up to 4 (measured) */
        }
    }
}

int main()
{
    solid(rte::easu);
    solid(easu_rcas_sharp);
    solid(easu_rcas_soft);
    for (unsigned f = 2; f <= 4; f += 2) {
        cutout(rte::easu, false, f, true);
        cutout(rte::easu, true, f, true);
        cutout(easu_rcas_sharp, false, f, true);
        cutout(easu_rcas_sharp, true, f, true);
    }
    halves();
    bc_round_trips();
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
    fsrcnn_opencv();
    fsrcnn_properties();
    esr_numpy();
    RT_DONE();
}
