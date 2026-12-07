/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "OGBox by Press5elect" for the
 * cases taken from OGBox's tests/hle/test_texup.c; see NOTICE.
 *
 * TextureClassifier and AdaptiveScaler: which textures are enhanced, the images' sizes, levels
 * and bytes (OGBox's test_texup.c test_plan cases), the block formats' bytes, the adaptive rule.
 */
#include "rte/classifier.h"
#include "rte/scaler.h"
#include "rte_test.h"

#include <initializer_list>

static rte::TextureDesc tex(uint32_t w, uint32_t h, uint32_t levels, rte::Format f = rte::Format::RGBA8)
{
    rte::TextureDesc d;
    d.w = w;
    d.h = h;
    d.levels = levels;
    d.fmt = f;
    return d;
}

static void test_classify()
{
    rte::Config c;
    RT_CHECK(rte::classify(tex(64, 64, 1), c) == rte::Verdict::Off);
    c.factor = 2;
    RT_CHECK(rte::classify(tex(64, 64, 1), c) == rte::Verdict::Eligible);
    rte::TextureDesc d = tex(64, 64, 1);
    d.ready = false;
    RT_CHECK(rte::classify(d, c) == rte::Verdict::NotReady);
    d = tex(64, 64, 1);
    d.replacement = true;
    RT_CHECK(rte::classify(d, c) == rte::Verdict::Replacement);
    d = tex(64, 64, 1);
    d.depth = 4;
    RT_CHECK(rte::classify(d, c) == rte::Verdict::Shape);
    d = tex(64, 64, 1);
    d.faces = 6;
    RT_CHECK(rte::classify(d, c) == rte::Verdict::Shape);
    d = tex(64, 64, 1);
    d.nonColour = true;
    RT_CHECK(rte::classify(d, c) == rte::Verdict::NonColour);
    for (rte::TexClass k : { rte::TexClass::Data, rte::TexClass::Text, rte::TexClass::PixelArt }) {
        d = tex(64, 64, 1);
        d.cls = k;
        RT_CHECK(rte::classify(d, c) == rte::Verdict::Class);
    }
    d.cls = rte::TexClass::Colour;
    RT_CHECK(rte::classify(d, c) == rte::Verdict::Eligible);
    /* hle_texup_size_ok's cases */
    RT_CHECK(rte::size_ok(16, 16, c) && rte::size_ok(1024, 1024, c));
    RT_CHECK(!rte::size_ok(15, 64, c) && !rte::size_ok(64, 2048, c));
    RT_CHECK(rte::classify(tex(15, 64, 1), c) == rte::Verdict::Size);
    RT_CHECK(rte::classify(tex(64, 64, 0), c) == rte::Verdict::Size);
}

/* test_texup.c test_plan's cases */
static void test_plan()
{
    rte::Config c;
    rte::Plan p;
    RT_CHECK(rte::plan_size(256, 256, 9, 4, c, &p));
    RT_EQ(p.factor, 4);
    RT_EQ(p.shift, 2);
    RT_EQ(p.w, 1024);
    RT_EQ(p.h, 1024);
    RT_EQ(p.levels, 11);
    uint64_t b = 0;
    for (uint32_t s = 1024; s; s >>= 1) {
        b += (uint64_t)s * s * 4;
    }
    RT_EQ(p.bytes, b);
    RT_CHECK(rte::plan_size(128, 32, 3, 2, c, &p));
    RT_EQ(p.w, 256);
    RT_EQ(p.h, 64);
    RT_EQ(p.levels, 4);
    RT_CHECK(rte::plan_size(64, 16, 5, 4, c, &p));
    RT_EQ(p.levels, 7);
    RT_CHECK(rte::plan_size(1024, 512, 1, 4, c, &p));
    RT_EQ(p.factor, 2);
    RT_CHECK(!rte::plan_size(2048, 2048, 1, 4, c, &p));
    RT_CHECK(!rte::plan_size(8, 64, 1, 4, c, &p));
    RT_CHECK(!rte::plan_size(64, 64, 1, 0, c, &p));
    RT_CHECK(!rte::plan_size(64, 64, 0, 2, c, &p));
}

/* 6x: level 0 and two halvings, none of the game's levels; 4x when 6x does not fit */
static void test_plan6()
{
    rte::Config c;
    rte::Plan p;
    RT_CHECK(rte::plan_size(256, 128, 9, 6, c, &p));
    RT_EQ(p.factor, 6);
    RT_CHECK(!rte::plan_exact(p));
    RT_EQ(p.shift, 2);
    RT_EQ(p.w, 1536);
    RT_EQ(p.h, 768);
    RT_EQ(p.levels, 3);                         /* 1536, 768, 384: none the game's 256 */
    RT_EQ(p.bytes, 1536ull * 768 * 4 + 768ull * 384 * 4 + 384ull * 192 * 4);
    RT_CHECK(rte::plan_size(512, 64, 1, 6, c, &p));
    RT_EQ(p.factor, 4);                         /* 3072 over maxSide: 4x, exact again */
    RT_CHECK(rte::plan_exact(p));
    RT_EQ(p.w, 2048);
    RT_EQ(p.levels, 3);
    RT_CHECK(rte::plan_size(1024, 64, 1, 6, c, &p));
    RT_EQ(p.factor, 2);
    RT_CHECK(rte::plan_size(1, 1, 1, 6, rte::Config{ 6, true, 1024ull << 20, 1 }, &p));
    RT_EQ(p.levels, 3);                         /* 6 x 6, 3 x 3, 1 x 1 */
    /* a BC source at 6x is planned RGBA8 */
    c.factor = 6;
    RT_CHECK(rte::choose(tex(64, 64, 7, rte::Format::BC1), c, rte::Pressure{ c.budget, 0 }, &p));
    RT_CHECK(p.fmt == rte::Format::RGBA8);
    RT_EQ(p.factor, 6);
    /* the adaptive rule: 6x tries 4x, then 2x */
    c.adaptive = true;
    const rte::TextureDesc d = tex(256, 256, 9);
    RT_CHECK(rte::choose(d, c, rte::Pressure{ c.budget, c.budget - (8u << 20) }, &p));
    RT_EQ(p.factor, 4);                         /* 6x (~12 MiB) doesn't fit, 4x (~5.3 MiB) does */
    RT_CHECK(rte::choose(d, c, rte::Pressure{ c.budget, c.budget - (1u << 20) }, &p));
    RT_EQ(p.factor, 2);
}

static void test_blocks()
{
    RT_EQ(rte::block_bytes(rte::Format::RGBA8), 0);
    RT_EQ(rte::block_bytes(rte::Format::BC1), 8);
    RT_EQ(rte::block_bytes(rte::Format::BC2), 16);
    RT_EQ(rte::block_bytes(rte::Format::BC3), 16);
    RT_EQ(rte::level_bytes(rte::Format::BC1, 4, 4), 8);
    RT_EQ(rte::level_bytes(rte::Format::BC1, 5, 1), 16);    /* partial blocks count whole */
    RT_EQ(rte::level_bytes(rte::Format::BC3, 1, 1), 16);
    RT_EQ(rte::level_bytes(rte::Format::RGBA8, 3, 5), 60);

    rte::Config c;
    c.factor = 4;
    rte::Plan p;
    /* a 64 x 64 BC1 texture of 7 levels at 4x: 256 .. 1, its bytes in BC1 blocks */
    RT_CHECK(rte::choose(tex(64, 64, 7, rte::Format::BC1), c, rte::Pressure{ c.budget, 0 }, &p));
    RT_CHECK(p.fmt == rte::Format::BC1);
    RT_EQ(p.levels, 9);
    uint64_t b = 0;
    for (uint32_t s = 256; s; s >>= 1) {
        b += rte::level_bytes(rte::Format::BC1, s, s);
    }
    RT_EQ(p.bytes, b);
    /* keepBlockFormat off: RGBA8, as plan_size says */
    c.keepBlockFormat = false;
    RT_CHECK(rte::choose(tex(64, 64, 7, rte::Format::BC1), c, rte::Pressure{ c.budget, 0 }, &p));
    RT_CHECK(p.fmt == rte::Format::RGBA8);
    rte::Plan q;
    RT_CHECK(rte::plan_size(64, 64, 7, 4, c, &q));
    RT_EQ(p.bytes, q.bytes);
}

static void test_adaptive()
{
    rte::Config c;
    c.factor = 4;
    rte::Plan p;
    const rte::TextureDesc d = tex(512, 512, 10);
    /* off: 4x whatever the pressure (the cache evicts for it), as OGBox does */
    RT_CHECK(rte::choose(d, c, rte::Pressure{ c.budget, c.budget }, &p));
    RT_EQ(p.factor, 4);
    c.adaptive = true;
    RT_CHECK(rte::choose(d, c, rte::Pressure{ c.budget, 0 }, &p));
    RT_EQ(p.factor, 4);                         /* room: 4x */
    RT_CHECK(rte::choose(d, c, rte::Pressure{ c.budget, c.budget - (4u << 20) }, &p));
    RT_EQ(p.factor, 2);                         /* 4x (~21 MiB) doesn't fit, 2x does not matter */
    c.factor = 2;
    RT_CHECK(rte::choose(d, c, rte::Pressure{ c.budget, c.budget }, &p));
    RT_EQ(p.factor, 2);                         /* the rule only ever lowers 4x */
}

int main()
{
    test_classify();
    test_plan();
    test_plan6();
    test_blocks();
    test_adaptive();
    RT_DONE();
}
