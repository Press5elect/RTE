/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 *
 * TextureScheduler with a recording executor: when images are made (stable for 60 frames and
 * sampled within 2, as OGBox's vk/draw.c), sharing by content key, redefinition, eviction and the
 * links it breaks, the frame's limits, failures and the executor's refusals.
 */
#include "rte/scheduler.h"
#include "rte_test.h"

#include <vector>

namespace {

struct Rec final : rte::Executor {
    bool slots = true, ok = true;
    std::vector<rte::Job> made;
    std::vector<uint32_t> evictedEntries;
    bool canMake() override { return slots; }
    void evicted(uint32_t e) override { evictedEntries.push_back(e); }
    bool make(const rte::Job &j) override
    {
        if (ok) {
            made.push_back(j);
        }
        return ok;
    }
};

rte::TextureDesc tex(uint32_t w, uint32_t h, uint32_t levels = 1)
{
    rte::TextureDesc d;
    d.w = w;
    d.h = h;
    d.levels = levels;
    return d;
}

rte::Config cfg(unsigned f = 2)
{
    rte::Config c;
    c.factor = f;
    return c;
}

/* n frames: the listed objects sampled in each, then the frame's end */
void frames(rte::TextureScheduler &s, Rec &x, unsigned n, std::initializer_list<uint32_t> ids, uint8_t clamp = 0)
{
    for (unsigned k = 0; k < n; k++) {
        for (uint32_t id : ids) {
            s.touched(id, clamp);
        }
        s.frameEnd(x);
    }
}

} // namespace

static void test_stable_then_made()
{
    rte::TextureScheduler s(cfg(), 8);
    Rec x;
    s.defined(3, 0xA1, tex(64, 32, 7));
    frames(s, x, 59, { 3 });
    RT_EQ(x.made.size(), 0);                    /* the same for 59 frames: not yet */
    RT_EQ(s.touched(3, 0), -1);
    frames(s, x, 1, {});
    RT_EQ(x.made.size(), 1);                    /* 60: made */
    const rte::Job &j = x.made[0];
    RT_EQ(j.id, 3);
    RT_EQ(j.key, 0xA1);
    RT_EQ(j.entry, 0);
    RT_EQ(j.plan.w, 128);
    RT_EQ(j.plan.h, 64);
    RT_EQ(j.plan.levels, 8);
    RT_EQ(j.wrap, 3);                           /* no sampler clamped it */
    RT_EQ(s.touched(3, 0), 0);                  /* it samples entry 0 now */
    RT_EQ(s.stats().made, 1);
    RT_EQ(s.cache().bytes(), j.plan.bytes);
    frames(s, x, 10, { 3 });
    RT_EQ(x.made.size(), 1);                    /* made once */
}

static void test_not_sampled()
{
    rte::TextureScheduler s(cfg(), 4);
    Rec x;
    s.defined(0, 0xB1, tex(64, 64));
    frames(s, x, 100, {});
    RT_EQ(x.made.size(), 0);                    /* never sampled: never made */
    s.touched(0, 1);
    frames(s, x, 1, {});
    RT_EQ(x.made.size(), 1);                    /* sampled last frame, stable long since */
    RT_EQ(x.made[0].wrap, 2);                   /* clamped on x */
    s.defined(1, 0xB2, tex(64, 64));
    frames(s, x, 60, { 1 });
    s.defined(2, 0xB3, tex(64, 64));
    frames(s, x, 57, { 2 });
    frames(s, x, 3, {});                        /* last sampled 3 frames before its due frame */
    RT_EQ(x.made.size(), 2);
}

static void test_shared_and_redefined()
{
    rte::TextureScheduler s(cfg(4), 8);
    Rec x;
    s.defined(0, 0xC1, tex(64, 64, 7));
    frames(s, x, 60, { 0 });
    RT_EQ(x.made.size(), 1);
    /* another object with the same texels: that image at once */
    s.defined(5, 0xC1, tex(64, 64, 7));
    RT_EQ(s.touched(5, 0), 0);
    RT_EQ(s.stats().reused, 1);
    /* the same texels again: the image stays */
    s.defined(0, 0xC1, tex(64, 64, 7));
    RT_EQ(s.touched(0, 0), 0);
    /* other texels: its own texture at once, the wait over again */
    s.defined(0, 0xC2, tex(64, 64, 7));
    RT_EQ(s.touched(0, 0), -1);
    RT_EQ(s.stats().reverted, 1);
    frames(s, x, 59, { 0, 5 });
    RT_EQ(x.made.size(), 1);
    frames(s, x, 1, { 0, 5 });
    RT_EQ(x.made.size(), 2);
    RT_EQ(x.made[1].entry, 1);
    RT_EQ(s.touched(0, 0), 1);
    RT_EQ(s.touched(5, 0), 0);                  /* C1's image still there for object 5 */
    /* released: forgotten; defined again it waits from the start */
    s.released(0);
    RT_EQ(s.touched(0, 0), -1);
}

static void test_eviction()
{
    rte::Config c = cfg(2);
    c.budget = 64ull << 20;
    c.framePx = 64u << 20;                      /* (the frame's texel limit: test_frame_limits) */
    rte::TextureScheduler s(c, 8);
    Rec x;
    /* 1024 x 1024 at 2x: 2048 x 2048 with levels, about 21.3 MiB: three fit, a fourth evicts */
    for (uint32_t id = 0; id < 3; id++) {
        s.defined(id, 0xD0 + id, tex(1024, 1024, 11));
    }
    frames(s, x, 60, { 0, 1, 2 });
    RT_EQ(x.made.size(), 3);
    RT_EQ(s.touched(0, 0), 0);
    frames(s, x, 5, { 1, 2 });                  /* 0 not sampled since */
    s.defined(3, 0xD3, tex(1024, 1024, 11));
    frames(s, x, 60, { 1, 2, 3 });
    RT_EQ(x.made.size(), 4);
    RT_EQ(x.evictedEntries.size(), 1);
    RT_EQ(x.evictedEntries[0], 0);              /* the least recently sampled */
    RT_EQ(x.made[3].entry, 0);                  /* its entry reused */
    RT_EQ(s.touched(0, 0), -1);                 /* object 0's link failed: its own texture */
    /* sampled again it waits for room: everything held was sampled in the last frame */
    frames(s, x, 3, { 0, 1, 2, 3 });
    RT_EQ(x.made.size(), 4);
    RT_CHECK(s.stats().deferred > 0);
}

static void test_frame_limits()
{
    rte::TextureScheduler s(cfg(2), 64);
    Rec x;
    for (uint32_t id = 0; id < 40; id++) {
        s.defined(id, 0xE00 + id, tex(32, 32));
    }
    std::initializer_list<uint32_t> all = { 0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13,
                                            14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27,
                                            28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39 };
    frames(s, x, 60, all);
    RT_EQ(x.made.size(), 16);                   /* 16 images a frame */
    RT_EQ(x.made[0].id, 0);                     /* in the objects' order */
    RT_EQ(x.made[15].id, 15);
    frames(s, x, 2, all);
    RT_EQ(x.made.size(), 40);
    /* the texels' limit: 8 Mpx a frame, 1024 x 1024 at 2x is 4 Mpx */
    rte::TextureScheduler t(cfg(2), 8);
    Rec y;
    for (uint32_t id = 0; id < 4; id++) {
        t.defined(id, 0xF00 + id, tex(1024, 1024));
    }
    frames(t, y, 60, { 0, 1, 2, 3 });
    RT_EQ(y.made.size(), 2);
}

static void test_failures()
{
    rte::TextureScheduler s(cfg(2), 8);
    Rec x;
    rte::TextureDesc pack = tex(64, 64);
    pack.replacement = true;
    s.defined(0, 0x11, pack);
    frames(s, x, 70, { 0 });
    RT_EQ(x.made.size(), 0);                    /* a texture pack's: never */
    RT_EQ(s.stats().failed, 1);                 /* tried once, then left */
    /* the executor could not make it: not tried again until redefined */
    x.ok = false;
    s.defined(1, 0x12, tex(64, 64));
    frames(s, x, 70, { 1 });
    RT_EQ(s.stats().failed, 2);
    RT_EQ(s.cache().count(), 0);
    x.ok = true;
    frames(s, x, 10, { 1 });
    RT_EQ(x.made.size(), 0);
    s.defined(1, 0x13, tex(64, 64));
    frames(s, x, 60, { 1 });
    RT_EQ(x.made.size(), 1);
    /* no slots: the frame's making ends, nothing marked failed */
    x.slots = false;
    s.defined(2, 0x14, tex(64, 64));
    frames(s, x, 60, { 2 });
    RT_EQ(x.made.size(), 1);
    x.slots = true;
    frames(s, x, 1, { 2 });
    RT_EQ(x.made.size(), 2);
    /* off: nothing */
    rte::TextureScheduler off(cfg(0), 2);
    off.defined(0, 0x15, tex(64, 64));
    Rec z;
    frames(off, z, 100, { 0 });
    RT_EQ(z.made.size(), 0);
}

int main()
{
    test_stable_then_made();
    test_not_sampled();
    test_shared_and_redefined();
    test_eviction();
    test_frame_limits();
    test_failures();
    RT_DONE();
}
