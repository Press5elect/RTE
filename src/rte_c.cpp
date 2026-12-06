/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 */
#include "rte/rte_c.h"

#include "rte/config.h"
#include "rte/reference.h"
#include "rte/scheduler.h"


struct RteContext {
    rte::TextureScheduler s;
    RteContext(const rte::Config &c, uint32_t objects) : s(c, objects) {}
};

namespace {

rte::TextureDesc to_desc(const RteTextureDesc *d)
{
    rte::TextureDesc o;
    o.w = d->w;
    o.h = d->h;
    o.depth = d->depth;
    o.levels = d->levels;
    o.faces = d->faces;
    o.fmt = d->fmt <= RTE_FMT_BC3 ? static_cast<rte::Format>(d->fmt) : rte::Format::RGBA8;
    o.cls = d->cls <= RTE_CLS_PIXELART ? static_cast<rte::TexClass>(d->cls) : rte::TexClass::Data;
    o.replacement = d->replacement;
    o.nonColour = d->non_colour;
    o.ready = d->ready;
    return o;
}

class CExecutor final : public rte::Executor {
public:
    explicit CExecutor(const RteExecutor *x) : x_(x) {}
    bool canMake() override { return !x_->can_make || x_->can_make(x_->user); }
    void evicted(std::uint32_t e) override
    {
        if (x_->evicted) {
            x_->evicted(x_->user, e);
        }
    }
    bool make(const rte::Job &j) override
    {
        if (!x_->make) {
            return false;
        }
        RteJob c;
        c.id = j.id;
        c.entry = j.entry;
        c.wrap = j.wrap;
        c.key = j.key;
        c.plan.factor = j.plan.factor;
        c.plan.shift = j.plan.shift;
        c.plan.w = j.plan.w;
        c.plan.h = j.plan.h;
        c.plan.levels = j.plan.levels;
        c.plan.bytes = j.plan.bytes;
        c.plan.fmt = static_cast<uint8_t>(j.plan.fmt);
        c.plan.algo = static_cast<uint8_t>(j.plan.algo);
        return x_->make(x_->user, &c);
    }

private:
    const RteExecutor *x_;
};

} // namespace

extern "C" {

void rte_desc_init(RteTextureDesc *d)
{
    *d = RteTextureDesc{};
    d->depth = 1;
    d->levels = 1;
    d->faces = 1;
    d->ready = true;
}

RteContext *rte_create(uint32_t objects, const char *const *names, const char *const *values, unsigned n,
                       unsigned *bad)
{
    rte::Config cfg;
    for (unsigned i = 0; i < n; i++) {
        if (!rte::config_set(cfg, names[i], values[i])) {
            if (bad) {
                *bad = i;
            }
            return nullptr;
        }
    }
    try {
        return new RteContext(cfg, objects);
    } catch (...) {
        return nullptr;             /* (no exception crosses into C) */
    }
}

void rte_destroy(RteContext *c)
{
    delete c;
}

unsigned rte_factor(const RteContext *c)
{
    return c->s.config().factor;
}

float rte_sharpness_stops(const RteContext *c)
{
    return c->s.config().sharpnessStops;
}

uint32_t rte_entries(const RteContext *c)
{
    return c->s.config().entries;
}

uint64_t rte_frame(const RteContext *c)
{
    return c->s.frame();
}

void rte_defined(RteContext *c, uint32_t id, uint64_t key, const RteTextureDesc *d)
{
    c->s.defined(id, key, to_desc(d));
}

void rte_describe(RteContext *c, uint32_t id, const RteTextureDesc *d)
{
    c->s.describe(id, to_desc(d));
}

void rte_released(RteContext *c, uint32_t id)
{
    c->s.released(id);
}

int rte_touched(RteContext *c, uint32_t id, uint8_t clamp)
{
    return c->s.touched(id, clamp);
}

bool rte_frame_end(RteContext *c, const RteExecutor *x)
{
    CExecutor e(x);
    try {
        return c->s.frameEnd(e);
    } catch (...) {
        return true;                /* (out of memory in the key map: no exception crosses into C) */
    }
}

void rte_stats(RteContext *c, RteStats *out, bool reset)
{
    const rte::Stats &s = c->s.stats();
    out->made = s.made;
    out->made_block = s.madeBlock;
    out->made_px = s.madePx;
    out->reused = s.reused;
    out->evicted = s.evicted;
    out->reverted = s.reverted;
    out->failed = s.failed;
    out->deferred = s.deferred;
    out->images = c->s.cache().count();
    out->bytes = c->s.cache().bytes();
    out->budget = c->s.cache().budget();
    if (reset) {
        c->s.resetStats();
    }
}

unsigned rte_parse_factor(const char *s)
{
    return rte::parse_factor(s);
}

uint64_t rte_parse_budget_mib(const char *s, uint64_t fallback)
{
    return rte::parse_budget_mib(s, fallback);
}

int rte_parse_algo(const char *s)
{
    rte::Config c;
    return s && rte::config_set(c, "algo", s) ? static_cast<int>(c.algo) : -1;
}

float rte_parse_sharpness_stops(const char *s, float fallback)
{
    rte::Config c;
    return s && rte::config_set(c, "sharpness_stops", s) ? c.sharpnessStops : fallback;
}

void rte_edge_lanczos2(const uint8_t *src, uint32_t w, uint32_t h, unsigned f, unsigned wrap, uint8_t *dst)
{
    rte::edge_lanczos2(src, w, h, f, wrap, dst);
}

void rte_lanczos3(const uint8_t *src, uint32_t w, uint32_t h, unsigned f, unsigned wrap, uint8_t *dst)
{
    rte::lanczos3_scale(src, w, h, f, wrap, dst);
}

} // extern "C"
