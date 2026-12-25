/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "OGBox by Press5elect" for the
 * schedule taken from OGBox's vk/draw.c (up_defined, up_stage_slot, hle_draw_texup_frame,
 * up_make); see NOTICE.
 *
 * TextureScheduler: when a texture's enhanced image is made, and which image a texture samples.
 *
 * The emulator's render thread drives it (one thread; nothing here is locked):
 *  - defined(id, key, desc) each time the emulator (re)defines an object's texels. Other texels
 *    than its image's unlink it at once (it samples its own) and its wait starts over; texels
 *    whose key the cache holds link it to that image at once.
 *  - touched(id, clamp) when a sampler that may read the enhanced image (the adapter's rule)
 *    reads it: it marks the object wanted and returns the cache entry to sample, or -1 (its own).
 *  - frameEnd(executor) once a frame, outside any render pass: the frame count moves on and the
 *    objects due (texels the same for stableFrames, sampled within recentFrames, no live image)
 *    get their images, within frameJobs images and framePx texels a frame. The executor makes
 *    each image on the GPU, recording into the emulator's command buffer: the emulator's later
 *    commands in the same submission see it, so nothing waits.
 *
 * Staleness: an object linked to (entry, generation) samples its own texture once that entry is
 * evicted (the generation moved), and a redefinition unlinks it; a job is made and linked within
 * one frameEnd, so no job outlives the state it was planned from.
 */
#ifndef RTE_SCHEDULER_H
#define RTE_SCHEDULER_H

#include "rte/cache.h"
#include "rte/config.h"
#include "rte/registry.h"
#include "rte/scaler.h"
#include "rte/stats.h"

#include <cstdint>
#include <vector>

namespace rte {

/* One image to make */
struct Job {
    std::uint32_t id = 0;       /* the adapter's object */
    Key key = 0;
    Plan plan;
    std::uint32_t entry = 0;    /* the cache entry it goes in (the adapter's image array index) */
    std::uint32_t wrap = 0;     /* bits 0, 1: the filter wraps on x, y (no sampler clamped it);
                                   xbrz: bits 8..15 a sheet's tile (rte_c.h RteJob) */
};

/* The adapter's GPU side, called from frameEnd */
class Executor {
public:
    virtual ~Executor() = default;
    /* Whether another image can be made now (OGBox: bindless slots left); false ends the frame's
     * making */
    virtual bool canMake() = 0;
    /* The image of entry went (the budget): free it once no submission samples it */
    virtual void evicted(std::uint32_t entry) = 0;
    /* Record job's image: true made, false not (the object is not tried again until redefined) */
    virtual bool make(const Job &job) = 0;
};

class TextureScheduler {
public:
    TextureScheduler(const Config &c, std::uint32_t objects);

    const Config &config() const { return cfg_; }
    std::uint64_t frame() const { return frame_; }

    void defined(std::uint32_t id, Key key, const TextureDesc &d);
    /* The object's description changed without new texels (OGBox: its sign or replacement state) */
    void describe(std::uint32_t id, const TextureDesc &d);
    void released(std::uint32_t id);
    int touched(std::uint32_t id, std::uint8_t clamp);

    /* The frame's end: true when an image was attempted (the adapter's recorded state, e.g. the
     * bound pipeline, is then lost) */
    bool frameEnd(Executor &x);

    const TextureState &state(std::uint32_t id) const { return reg_.at(id); }
    const TextureCache &cache() const { return cache_; }
    const Stats &stats() const { return st_; }
    void resetStats() { st_ = Stats{}; }

private:
    void link(TextureState &t, std::uint32_t e);

    Config cfg_;
    TextureRegistry reg_;
    TextureCache cache_;
    std::uint64_t frame_ = 0;
    Stats st_;
    std::vector<std::uint32_t> ev_;
};

} // namespace rte

#endif
