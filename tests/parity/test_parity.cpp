/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 *
 * Parity with OGBox's texture upscaling (its own tex/texup.h, built from RTE_HAKUX_DIR):
 *  - the filter: rte::edge_lanczos2 gives the same bytes as hle_texup_ref, on random images
 *    (random colours, random alpha, cut-outs, flat areas) of many sizes, at 2x and 4x, with each
 *    wrap mode;
 *  - the plan: rte::plan_size equals hle_texup_plan, and rte::size_ok hle_texup_size_ok, for
 *    every size from 1 to 2100 on a side (sampled) and every level count;
 *  - the cache: the same random sequence of rooms, puts and samplings on rte::TextureCache and
 *    HleTexupCache gives the same indices, evictions, bytes and generations at every step;
 *  - the block encoder: rte::bc_encode gives hle_texbc_block's words, and rte::bc_decode
 *    hle_texbc_decode's texels, for every kind, on random images (including sizes that are not
 *    a multiple of 4, whose edge blocks repeat the last row or column).
 */
#include "rte/cache.h"
#include "rte/classifier.h"
#include "rte/reference.h"
#include "rte/scaler.h"
#include "../rte_test.h"

#include <cstring>
#include <vector>

extern "C" {
void hk_ref(const uint8_t *src, uint32_t w, uint32_t h, unsigned f, unsigned wrap, uint8_t *dst);
bool hk_plan(uint32_t w, uint32_t h, uint32_t levels, unsigned f, uint32_t out[5], uint64_t *bytes);
bool hk_size_ok(uint32_t w, uint32_t h);
void hk_cache_reset(uint64_t budget);
int hk_cache_find(uint64_t key);
int hk_cache_room(uint64_t bytes, uint64_t now, unsigned *ev, unsigned max, unsigned *n);
void hk_cache_put(unsigned i, uint64_t key, uint64_t bytes, uint64_t now);
void hk_cache_touch(unsigned i, uint64_t now);
uint64_t hk_cache_bytes(void);
uint32_t hk_cache_gen(unsigned i);
unsigned hk_cache_entries(void);
void hk_bc_block(unsigned kind, const uint8_t px[16][4], uint32_t out[4]);
void hk_bc_decode(unsigned kind, const uint32_t w[4], uint8_t px[16][4]);
}

/* A random image of one of four kinds */
static std::vector<uint8_t> random_image(uint32_t w, uint32_t h, unsigned kind)
{
    std::vector<uint8_t> s((size_t)w * h * 4);
    const uint8_t base[4] = { (uint8_t)rt_rand(), (uint8_t)rt_rand(), (uint8_t)rt_rand(), (uint8_t)rt_rand() };
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint8_t *q = &s[4 * ((size_t)y * w + x)];
            const uint64_t r = rt_rand();
            switch (kind) {
            case 0:                     /* noise, alpha too */
                std::memcpy(q, &r, 4);
                break;
            case 1:                     /* opaque blocks of two colours with some noise */
                q[0] = ((x / 3) ^ (y / 5)) & 1 ? base[0] : (uint8_t)(r >> 8);
                q[1] = base[1];
                q[2] = (uint8_t)(x * 7 + y * 3);
                q[3] = 255;
                break;
            case 2: {                   /* a cut-out: opaque inside a disc, transparent outside */
                const float dx = (float)x - (float)w / 2, dy = (float)y - (float)h / 2;
                const bool in = dx * dx + dy * dy < (float)(w * h) / 8;
                q[0] = in ? base[0] : (uint8_t)r;
                q[1] = in ? base[1] : (uint8_t)(r >> 8);
                q[2] = in ? base[2] : (uint8_t)(r >> 16);
                q[3] = in ? 255 : (r >> 40) % 3 == 0 ? (uint8_t)(r >> 24) % 4 : 0;
                break;
            }
            default:                    /* flat with rare speckles */
                std::memcpy(q, base, 4);
                if (r % 97 == 0) {
                    q[(r >> 8) & 3] ^= 0xFF;
                }
                break;
            }
        }
    }
    return s;
}

static void test_filter()
{
    static const uint32_t sizes[][2] = { { 16, 16 }, { 17, 23 }, { 32, 16 }, { 16, 64 }, { 31, 31 }, { 64, 48 } };
    unsigned images = 0;
    uint64_t texels = 0, differ = 0;
    for (const auto &sz : sizes) {
        for (unsigned kind = 0; kind < 4; kind++) {
            for (unsigned f = 2; f <= 4; f += 2) {
                for (unsigned wrap = 0; wrap < 4; wrap++) {
                    const uint32_t w = sz[0], h = sz[1];
                    const std::vector<uint8_t> s = random_image(w, h, kind);
                    std::vector<uint8_t> a((size_t)w * f * h * f * 4), b(a.size());
                    hk_ref(s.data(), w, h, f, wrap, a.data());
                    rte::edge_lanczos2(s.data(), w, h, f, wrap, b.data());
                    for (size_t i = 0; i < a.size(); i++) {
                        differ += a[i] != b[i];
                    }
                    images++;
                    texels += a.size() / 4;
                }
            }
        }
    }
    printf("parity: filter: %u images, %llu texels, %llu bytes differ\n", images, (unsigned long long)texels,
           (unsigned long long)differ);
    RT_EQ(differ, 0);
}

static void test_plan()
{
    const rte::Config c;
    unsigned cases = 0, wrong = 0;
    for (uint32_t w = 1; w <= 2100; w += (w < 80 ? 1 : 37)) {
        for (uint32_t h = 1; h <= 2100; h += (h < 80 ? 3 : 53)) {
            wrong += rte::size_ok(w, h, c) != hk_size_ok(w, h);
            for (uint32_t levels = 0; levels <= 13; levels++) {
                for (unsigned f = 0; f <= 4; f++) {
                    uint32_t o[5] = { 0, 0, 0, 0, 0 };
                    uint64_t bytes = 0;
                    rte::Plan p;
                    const bool a = hk_plan(w, h, levels, f, o, &bytes);
                    const bool b = rte::plan_size(w, h, levels, f, c, &p);
                    cases++;
                    if (a != b) {
                        wrong++;
                    } else if (a && (o[0] != p.factor || o[1] != p.shift || o[2] != p.w || o[3] != p.h ||
                                     o[4] != p.levels || bytes != p.bytes)) {
                        wrong++;
                    }
                }
            }
        }
    }
    printf("parity: plan: %u cases, %u differ\n", cases, wrong);
    RT_EQ(wrong, 0);
}

static void test_cache()
{
    const uint64_t budget = 256ull << 20;
    hk_cache_reset(budget);
    rte::TextureCache c(hk_cache_entries(), budget);
    std::vector<uint64_t> keys;
    unsigned steps = 0, wrong = 0, evictions = 0;
    uint64_t now = 1;
    for (unsigned step = 0; step < 200000; step++) {
        const uint64_t r = rt_rand();
        if (r % 5 == 0) {
            now++;
        }
        if (r % 3 == 0 && !keys.empty()) {       /* a sampling of a held key */
            const uint64_t k = keys[(r >> 8) % keys.size()];
            const int a = hk_cache_find(k), b = c.find(k);
            wrong += a != b;
            if (a >= 0 && b >= 0) {
                hk_cache_touch((unsigned)a, now);
                c.touch((uint32_t)b, now);
            }
        } else {                                 /* an image made: room, then put */
            const uint64_t bytes = ((r >> 16) % 4096 + 1) << 12;
            unsigned ev[16], n = 0;
            std::vector<uint32_t> ev2;
            const int a = hk_cache_room(bytes, now - 1, ev, 16, &n);
            const int b = c.room(bytes, now - 1, ev2, 16);
            wrong += a != b || n != ev2.size();
            for (unsigned i = 0; i < n && i < ev2.size(); i++) {
                wrong += ev[i] != ev2[i];
                wrong += hk_cache_gen(ev[i]) != c.entry(ev2[i]).gen;
            }
            evictions += n;
            if (a >= 0 && a == b) {
                const uint64_t k = (r ^ (r << 17)) | 1;
                if (hk_cache_find(k) < 0) {
                    hk_cache_put((unsigned)a, k, bytes, now);
                    c.put((uint32_t)b, k, bytes, now);
                    keys.push_back(k);
                }
            }
        }
        wrong += hk_cache_bytes() != c.bytes();
        steps++;
    }
    printf("parity: cache: %u steps, %u evictions, %u differ\n", steps, evictions, wrong);
    RT_CHECK(evictions > 1000);                  /* (the sequence did press the budget) */
    RT_EQ(wrong, 0);
}

static void test_bc()
{
    static const uint32_t sizes[][2] = { { 4, 4 }, { 16, 16 }, { 17, 23 }, { 64, 8 }, { 2, 1 }, { 33, 30 } };
    unsigned blocks = 0;
    uint64_t differ = 0;
    for (const auto &sz : sizes) {
        for (unsigned kind = 0; kind < 4; kind++) {
            for (unsigned bc = 1; bc <= 3; bc++) {
                const uint32_t w = sz[0], h = sz[1], bw = (w + 3) / 4, bh = (h + 3) / 4, n = bc == 1 ? 2 : 4;
                const std::vector<uint8_t> s = random_image(w, h, kind);
                std::vector<uint32_t> words(rte::bc_words(bc, w, h));
                rte::bc_encode(bc, s.data(), w, h, words.data());
                std::vector<uint8_t> dec((size_t)w * h * 4);
                rte::bc_decode(bc, words.data(), w, h, dec.data());
                for (uint32_t by = 0; by < bh; by++) {
                    for (uint32_t bx = 0; bx < bw; bx++) {
                        uint8_t px[16][4];
                        for (unsigned i = 0; i < 16; i++) {
                            uint32_t x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                            x = x < w ? x : w - 1;
                            y = y < h ? y : h - 1;
                            std::memcpy(px[i], &s[4 * ((size_t)y * w + x)], 4);
                        }
                        uint32_t o[4] = { 0, 0, 0, 0 };
                        hk_bc_block(bc, px, o);
                        const uint32_t *mine = &words[((size_t)by * bw + bx) * n];
                        for (unsigned k = 0; k < n; k++) {
                            differ += o[k] != mine[k];
                        }
                        uint8_t back[16][4];
                        hk_bc_decode(bc, o, back);
                        for (unsigned i = 0; i < 16; i++) {
                            const uint32_t x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                            if (x < w && y < h) {
                                differ += std::memcmp(back[i], &dec[4 * ((size_t)y * w + x)], 4) != 0;
                            }
                        }
                        blocks++;
                    }
                }
            }
        }
    }
    printf("parity: bc: %u blocks, %llu words or texels differ\n", blocks, (unsigned long long)differ);
    RT_EQ(differ, 0);
}

int main()
{
    test_filter();
    test_bc();
    test_plan();
    test_cache();
    RT_DONE();
}
