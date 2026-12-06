/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "OGBox by Press5elect" for the
 * schedule taken from OGBox's vk/draw.c (up_defined, up_stage_slot, hle_draw_texup_frame,
 * up_make); see NOTICE.
 */
#include "rte/scheduler.h"

namespace rte {

namespace {

constexpr unsigned kEvictMax = 16;  /* entries one image may evict (up_make's ev[16]) */

} // namespace

TextureScheduler::TextureScheduler(const Config &c, std::uint32_t objects)
    : cfg_(c), reg_(objects), cache_(c.entries, c.budget)
{
    ev_.reserve(kEvictMax);
}

void TextureScheduler::link(TextureState &t, std::uint32_t e)
{
    t.link = e + 1;
    t.linkGen = cache_.entry(e).gen;
    cache_.touch(e, frame_);
}

void TextureScheduler::defined(std::uint32_t id, Key key, const TextureDesc &d)
{
    if (!reg_.valid(id)) {
        return;
    }
    TextureState &t = reg_.at(id);
    t.live = true;
    t.desc = d;
    if (key == t.key && key) {
        return;                         /* the same texels again: the image stays */
    }
    st_.reverted += t.link != 0;
    t.key = key;
    t.defined = frame_;
    t.link = 0;
    t.failed = false;
    t.clamp = 0;
    const int e = key ? cache_.find(key) : -1;
    if (e >= 0) {
        link(t, static_cast<std::uint32_t>(e));
        st_.reused++;
    }
}

void TextureScheduler::describe(std::uint32_t id, const TextureDesc &d)
{
    if (reg_.valid(id) && reg_.at(id).live) {
        reg_.at(id).desc = d;
    }
}

void TextureScheduler::released(std::uint32_t id)
{
    if (reg_.valid(id)) {
        reg_.release(id);
    }
}

int TextureScheduler::touched(std::uint32_t id, std::uint8_t clamp)
{
    if (!reg_.valid(id)) {
        return -1;
    }
    TextureState &t = reg_.at(id);
    if (!t.live || !t.key) {
        return -1;
    }
    t.used = frame_;
    t.clamp |= clamp & 3u;
    if (!t.link) {
        return -1;
    }
    const std::uint32_t e = t.link - 1;
    const CacheEntry &c = cache_.entry(e);
    if (c.gen != t.linkGen || !c.key) {
        t.link = 0;                     /* its image went (the budget) */
        return -1;
    }
    cache_.touch(e, frame_);
    return static_cast<int>(e);
}

bool TextureScheduler::frameEnd(Executor &x)
{
    frame_++;
    if (cfg_.factor < 2) {
        return false;
    }
    unsigned made = 0;
    std::uint64_t px = 0;
    bool any = false;
    for (std::uint32_t id = 0; id < reg_.capacity() && made < cfg_.frameJobs && px < cfg_.framePx; id++) {
        TextureState &t = reg_.at(id);
        if (!t.live || !t.key || t.failed || t.used + cfg_.recentFrames < frame_ ||
            frame_ - t.defined < cfg_.stableFrames ||
            (t.link && cache_.entry(t.link - 1).gen == t.linkGen)) {
            continue;
        }
        t.link = 0;
        const int found = cache_.find(t.key);
        if (found >= 0) {
            link(t, static_cast<std::uint32_t>(found));
            st_.reused++;
            continue;
        }
        Job job;
        const Pressure pr{ cache_.budget(), cache_.bytes() };
        if (!choose(t.desc, cfg_, pr, &job.plan)) {
            t.failed = true;
            st_.failed++;
            continue;
        }
        any = true;
        if (!x.canMake()) {
            st_.deferred++;
            break;                      /* no slot this frame */
        }
        ev_.clear();
        const int e = cache_.room(job.plan.bytes, frame_ - 1, ev_, kEvictMax);
        for (std::uint32_t i : ev_) {
            x.evicted(i);
        }
        st_.evicted += static_cast<std::uint32_t>(ev_.size());
        if (e < 0) {
            st_.deferred++;
            break;                      /* no room this frame */
        }
        job.id = id;
        job.key = t.key;
        job.entry = static_cast<std::uint32_t>(e);
        job.wrap = ~static_cast<std::uint32_t>(t.clamp) & 3u;
        if (!x.make(job)) {
            t.failed = true;
            st_.failed++;
            continue;
        }
        cache_.put(job.entry, t.key, job.plan.bytes, frame_);
        link(t, job.entry);
        made++;
        px += static_cast<std::uint64_t>(job.plan.w) * job.plan.h;
        st_.made++;
        st_.madeBlock += job.plan.fmt != Format::RGBA8;
        st_.madePx += static_cast<std::uint64_t>(job.plan.w) * job.plan.h;
    }
    return any;
}

} // namespace rte
