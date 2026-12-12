/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 *
 * TextureScheduler with a recording executor: when images are made (stable for 60 frames and
 * sampled within 2, as OGBox's vk/draw.c), sharing by content key, redefinition, eviction and the
 * links it breaks, the frame's limits, failures and the executor's refusals; spread: the edge
 * filter's image first, the configured filter's in its place within the GPU budget, Esr's network
 * over frames and let go when its texture changes.
 */
#include "rte/scheduler.h"
#include "rte_test.h"

#include <vector>

namespace {

struct Rec final : rte::Executor {
    bool slots = true, ok = true;
    std::vector<rte::Job> made;
    std::vector<uint32_t> evictedEntries;
    /* spread */
    double ns = -1.0, nsNet = -1.0;
    uint32_t nextNet = 7, begun = 0, steps = 0, cancelled = 0, beginOk = 1;
    uint32_t netLeft[64] = {};
    /* bands: netWork records about `texels` (whole rows of 8), the first and last layers only with
     * an object */
    bool bands = false;
    uint32_t netW = 0, netH = 0, row = 0, bandCalls = 0, lastId = rte::kNoObject, firstId = rte::kNoObject;
    bool netBands() override { return bands; }
    uint32_t netWork(const rte::Job &j, uint32_t layers, uint64_t texels) override
    {
        if (!bands) {
            return netStep(j.net, layers ? layers : 1);
        }
        bandCalls++;
        uint32_t &left = netLeft[j.net];
        const uint32_t rowsAll = (netH + 7) / 8;
        uint64_t budget = texels;
        bool any = false;
        while (left) {
            if ((left == 1 || left == rte::kNetBodyLayers + 2) && j.id == rte::kNoObject) {
                break;                  /* the first and last layers read the texture */
            }
            uint64_t fit = budget / (8ull * netW);
            if (!fit && any) {
                break;
            }
            fit = fit ? fit : 1;
            const uint32_t rows = static_cast<uint32_t>(fit < rowsAll - row ? fit : rowsAll - row);
            if (left == rte::kNetBodyLayers + 2) {
                firstId = j.id;
            }
            if (left == 1) {
                lastId = j.id;
            }
            row += rows;
            budget = budget > rows * 8ull * netW ? budget - rows * 8ull * netW : 0;
            any = true;
            if (row == rowsAll) {
                row = 0;
                left--;
            }
        }
        return left;
    }
    double nsPerPx(rte::Algo) override { return ns; }
    double nsPerNetUnit() override { return nsNet; }
    uint32_t netBegin(const rte::Job &) override
    {
        if (!beginOk) {
            return 0;
        }
        begun++;
        netLeft[nextNet] = rte::kNetBodyLayers + (bands ? 2u : 0u);
        row = 0;
        return nextNet++;
    }
    uint32_t netStep(uint32_t net, uint32_t layers) override
    {
        steps++;
        netLeft[net] -= layers < netLeft[net] ? layers : netLeft[net];
        return netLeft[net];
    }
    void netCancel(uint32_t) override { cancelled++; }
    /* parts: level 0 in bands of 8 rows, about `texels` a frame */
    bool parts = false;
    uint32_t partNext = 100, partRows[256] = {}, partW[256] = {}, partWorks = 0, partCancels = 0, partFrom = 0;
    bool partBands() override { return parts; }
    uint32_t partOpen(const rte::Job &j) override
    {
        partRows[partNext] = (j.plan.h + 7) / 8;
        partW[partNext] = j.plan.w;
        return partNext++;
    }
    uint32_t partWork(const rte::Job &j, uint64_t texels) override
    {
        partWorks++;
        partFrom = j.id;
        uint64_t rows = texels / (8ull * partW[j.part]);
        rows = rows ? rows : 1;
        partRows[j.part] -= rows < partRows[j.part] ? static_cast<uint32_t>(rows) : partRows[j.part];
        return partRows[j.part];
    }
    void partCancel(uint32_t) override { partCancels++; }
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

static rte::Config spreadCfg(rte::Algo a, bool spread = true)
{
    rte::Config c = cfg(2);
    c.algo = a;
    c.spread = spread;
    return c;
}

static void test_spread_fsrcnn()
{
    rte::TextureScheduler s(spreadCfg(rte::Algo::Fsrcnn), 8);
    Rec x;
    s.defined(0, 0xB1, tex(64, 64));
    s.defined(1, 0xB1, tex(64, 64));            /* the same texels: one image for both */
    frames(s, x, 60, { 0, 1 });
    RT_EQ(x.made.size(), 1);
    RT_EQ((int)x.made[0].plan.algo, (int)rte::Algo::EdgeLanczos2);  /* the edge filter's first */
    RT_EQ(s.touched(0, 0), 0);
    frames(s, x, 1, { 0, 1 });                  /* a frame with no new image: FSRCNN's in its place */
    RT_EQ(x.made.size(), 2);
    RT_EQ((int)x.made[1].plan.algo, (int)rte::Algo::Fsrcnn);
    RT_EQ(x.made[1].entry, 1);
    RT_EQ(x.evictedEntries.size(), 1);          /* the edge filter's image went */
    RT_EQ(x.evictedEntries[0], 0);
    RT_EQ(s.touched(0, 0), 1);                  /* both objects sample the new one */
    RT_EQ(s.touched(1, 0), 1);
    RT_EQ(s.stats().upgraded, 1);
    RT_EQ(s.cache().count(), 1);
    frames(s, x, 20, { 0, 1 });
    RT_EQ(x.made.size(), 2);                    /* upgraded once */
    /* off (spread false): FSRCNN's image at once */
    rte::TextureScheduler n(spreadCfg(rte::Algo::Fsrcnn, false), 4);
    Rec y;
    n.defined(0, 0xB2, tex(64, 64));
    frames(n, y, 70, { 0 });
    RT_EQ(y.made.size(), 1);
    RT_EQ((int)y.made[0].plan.algo, (int)rte::Algo::Fsrcnn);
    /* not sampled lately: not upgraded */
    rte::TextureScheduler q(spreadCfg(rte::Algo::Fsrcnn), 4);
    Rec z;
    q.defined(0, 0xB3, tex(64, 64));
    frames(q, z, 60, { 0 });
    z.slots = false;                            /* (no room for the upgrade while it is recent) */
    frames(q, z, 5, {});
    z.slots = true;
    frames(q, z, 10, {});
    RT_EQ(z.made.size(), 1);
    frames(q, z, 1, { 0 });
    RT_EQ(z.made.size(), 2);
}

static void test_spread_budget()
{
    rte::TextureScheduler s(spreadCfg(rte::Algo::Fsrcnn), 8);
    Rec x;
    x.ns = 100.0;                               /* 2 ms: 20000 output texels a frame */
    s.defined(0, 0xC1, tex(32, 32));            /* 64 x 64 = 4096 texels: 0.41 ms */
    s.defined(1, 0xC2, tex(32, 32));
    s.defined(2, 0xC3, tex(256, 256));          /* 512 x 512: 26 ms, over the budget */
    frames(s, x, 60, { 0, 1, 2 });
    RT_EQ(x.made.size(), 3);
    frames(s, x, 1, { 0, 1, 2 });               /* the two small ones; the big one waits */
    RT_EQ(x.made.size(), 5);
    RT_EQ(x.made[3].id, 0);
    RT_EQ(x.made[4].id, 1);
    frames(s, x, 1, { 0, 1, 2 });               /* the big one alone (4 frames since none) */
    RT_EQ(x.made.size(), 6);
    RT_EQ(x.made[5].id, 2);
    RT_EQ(s.stats().upgraded, 3);
    /* an upgrade the executor cannot make: the edge filter's image stays, not tried again */
    rte::TextureScheduler f(spreadCfg(rte::Algo::Fsrcnn), 4);
    Rec y;
    f.defined(0, 0xC4, tex(64, 64));
    frames(f, y, 60, { 0 });
    y.ok = false;
    frames(f, y, 5, { 0 });
    RT_EQ(f.stats().upFailed, 1);
    RT_EQ(f.touched(0, 0), 0);
    y.ok = true;
    frames(f, y, 5, { 0 });
    RT_EQ(y.made.size(), 1);
}

static void test_spread_esr()
{
    rte::TextureScheduler s(spreadCfg(rte::Algo::Esr), 8);
    Rec x;
    x.nsNet = 100.0;                            /* 64 x 64 a layer: 0.41 ms, 4 layers a frame */
    s.defined(0, 0xD1, tex(64, 64));
    frames(s, x, 60, { 0 });
    RT_EQ(x.made.size(), 1);
    RT_EQ((int)x.made[0].plan.algo, (int)rte::Algo::EdgeLanczos2);
    frames(s, x, 1, { 0 });
    RT_EQ(x.begun, 1);                          /* the network's first layer */
    frames(s, x, 8, { 0 });                     /* 32 layers, 4 a frame */
    RT_EQ(x.steps, 8);
    RT_EQ(x.made.size(), 1);
    frames(s, x, 1, { 0 });                     /* the last layer and the image */
    RT_EQ(x.made.size(), 2);
    RT_EQ((int)x.made[1].plan.algo, (int)rte::Algo::Esr);
    RT_EQ(x.made[1].net, 7);
    RT_EQ(s.touched(0, 0), 1);
    RT_EQ(s.stats().upgraded, 1);
    RT_EQ(s.stats().netBegun, 1);
    RT_EQ(s.stats().netTexels, 34u * 64 * 64);
    frames(s, x, 10, { 0 });
    RT_EQ(x.begun, 1);                          /* nothing more to do */
    /* the object changes while its network runs: the network goes on (it belongs to the edge
     * filter's image of 0xD2, still in the cache), then waits for an object of those texels, and is
     * let go after kNetWaitFrames without one */
    s.defined(1, 0xD2, tex(64, 64));
    frames(s, x, 60, { 1 });
    frames(s, x, 2, { 1 });
    RT_EQ(x.begun, 2);
    s.defined(1, 0xD3, tex(64, 64));
    frames(s, x, 1, { 1 });
    RT_EQ(x.cancelled, 0);
    const size_t madeD3 = x.made.size();
    frames(s, x, static_cast<unsigned>(rte::kNetWaitFrames) - 1, { 1 });
    RT_EQ(x.cancelled, 0);
    RT_EQ(s.stats().upgraded, 1);
    frames(s, x, 2, { 1 });
    RT_EQ(x.cancelled, 1);
    RT_EQ(s.stats().netCancelled, 1);
    RT_CHECK(x.made.size() > madeD3);           /* (0xD3's edge filter's image, meanwhile) */
    /* over kNetMaxTexels: the edge filter's image stays, no network */
    const size_t before = x.made.size();
    const uint32_t begun = x.begun;
    s.defined(2, 0xD4, tex(2048, 1024));
    frames(s, x, 70, { 2 });
    RT_EQ(x.made.size(), before + 1);           /* the edge filter's */
    RT_EQ(x.begun, begun);
    /* netBegin refused: counted, the edge filter's image stays */
    rte::TextureScheduler r(spreadCfg(rte::Algo::Esr), 4);
    Rec y;
    y.beginOk = 0;
    r.defined(0, 0xD5, tex(64, 64));
    frames(r, y, 62, { 0 });
    RT_EQ(r.stats().upFailed, 1);
    RT_EQ(r.touched(0, 0), 0);
}

/* A network outlives its object: PCSX2's hash cache lets an unused texture go and makes it again
 * (another object, the same texels); in row bands, the last layer waits for an object */
static void test_spread_esr_object_gone()
{
    rte::TextureScheduler s(spreadCfg(rte::Algo::Esr), 8);
    Rec x;
    x.bands = true;
    x.netW = 64;
    x.netH = 64;
    x.nsNet = 1000.0;                           /* 2 ms: 2000 layer texels a frame, 3 bands of 8 rows */
    s.defined(0, 0xE1, tex(64, 64));
    frames(s, x, 61, { 0 });
    RT_EQ(x.begun, 1);
    frames(s, x, 10, { 0 });
    RT_EQ(x.bandCalls, 10u);
    RT_EQ(x.netLeft[7], 34u - 3u);              /* 30 bands of 8: 3 layers (the first among them) and 6 bands */
    RT_EQ(x.firstId, 0);                        /* the first layer from the object's texture */
    s.released(0);                              /* the object goes, its texels' image stays */
    frames(s, x, 200, {});
    RT_EQ(x.cancelled, 0);
    RT_EQ(x.lastId, rte::kNoObject);            /* the last layer not begun without an object */
    RT_EQ(s.stats().upgraded, 0);
    s.defined(3, 0xE1, tex(64, 64));            /* the same texels again: the edge image at once */
    RT_EQ(s.touched(3, 0), 0);
    frames(s, x, 4, { 3 });
    RT_EQ(x.lastId, 3);
    RT_EQ(s.stats().upgraded, 1);
    RT_EQ(x.made.size(), 2);
    RT_EQ((int)x.made[1].plan.algo, (int)rte::Algo::Esr);
    RT_EQ(x.made[1].id, 3);
    RT_EQ(s.touched(3, 0), 1);
    RT_EQ(x.cancelled, 0);
}

/* Spread: a first image over the frame's budget made in bands (level 0, then make with it); the
 * game's texture shown till then; one at a time, waiting for an object of its texels */
static void test_spread_parts()
{
    rte::Config c = spreadCfg(rte::Algo::Esr);
    c.factor = 4;
    rte::TextureScheduler s(c, 8);
    Rec x;
    x.parts = true;
    const auto madeOf = [&x](uint32_t id) {
        int n = 0;
        for (const rte::Job &j : x.made) {
            n += j.id == id && (int)j.plan.algo == (int)rte::Algo::EdgeLanczos2;
        }
        return n;
    };
    s.defined(0, 0xC1, tex(512, 512));          /* 2048 x 2048 at 4 ns: 16.8 ms, over 2 */
    s.defined(1, 0xC2, tex(512, 256));          /* the same: the next one, after */
    s.defined(2, 0xC3, tex(32, 32));            /* small: whole, as before */
    frames(s, x, 60, { 0, 1, 2 });
    RT_EQ(s.stats().partBegun, 1);
    RT_EQ(x.made.size(), 1);
    RT_EQ(x.made[0].id, 2);
    RT_EQ(x.made[0].part, 0);
    RT_EQ(s.touched(0, 0), -1);                 /* the game's texture till it is made */
    /* 2 ms / 4 ns = 500000 texels a frame: 30 rows of 8 x 2048, 256 rows in 9 frames */
    frames(s, x, 8, { 0, 1 });
    RT_EQ(x.partWorks, 8);
    RT_EQ(madeOf(0), 0);
    RT_EQ(s.touched(0, 0), -1);
    frames(s, x, 1, { 0, 1 });
    RT_EQ(madeOf(0), 1);
    RT_EQ(x.made.back().part, 100);
    RT_CHECK(s.touched(0, 0) >= 0);
    frames(s, x, 1, { 1 });
    RT_EQ(s.stats().partBegun, 2);              /* the next one begun */
    s.released(1);                              /* its object goes: it waits */
    const uint32_t works = x.partWorks;
    frames(s, x, 50, {});
    RT_EQ(x.partWorks, works);
    RT_EQ(x.partCancels, 0);
    s.defined(4, 0xC2, tex(512, 256));          /* back (another object): it goes on from that one */
    frames(s, x, 1, { 4 });
    RT_EQ(x.partWorks, works + 1);
    RT_EQ(x.partFrom, 4);
    s.released(4);
    frames(s, x, (unsigned)rte::kNetWaitFrames + 2, {});
    RT_EQ(x.partCancels, 1);                    /* not drawn for kNetWaitFrames: let go */
    RT_EQ(s.stats().partCancelled, 1);
    RT_EQ(madeOf(1) + madeOf(4), 0);
}

int main()
{
    test_stable_then_made();
    test_not_sampled();
    test_shared_and_redefined();
    test_eviction();
    test_frame_limits();
    test_failures();
    test_spread_fsrcnn();
    test_spread_budget();
    test_spread_esr();
    test_spread_esr_object_gone();
    test_spread_parts();
    RT_DONE();
}
