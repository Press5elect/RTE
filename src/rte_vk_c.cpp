/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 *
 * rte_vk.h over rte::vk::Backend. Nothing throws out of it.
 */
#include "rte/rte_vk.h"

#include "rte/vk.h"

#include <cstdio>
#include <new>
#include <string>

struct RteVk {
    std::unique_ptr<rte::vk::Backend> b;
    RteVkHost host;
};

namespace {

/* the C host's callbacks, through the C++ host's user pointer (the RteVk) */
void c_retire(void *user, const rte::vk::Retired *r)
{
    const RteVk *v = static_cast<const RteVk *>(user);
    const RteVkRetired c = { r->view, r->image, r->buffer, r->memory, r->pool };
    v->host.retire(v->host.user, &c);
}

void c_log(void *user, const char *line)
{
    const RteVk *v = static_cast<const RteVk *>(user);
    if (v->host.log) {
        v->host.log(v->host.user, line);
    }
}

PFN_vkVoidFunction c_proc(void *user, const char *name)
{
    const RteVk *v = static_cast<const RteVk *>(user);
    return v->host.device_proc(v->host.user, name);
}

rte::vk::Source to_source(const RteVkSource *s)
{
    rte::vk::Source src;
    src.image = s->image;
    src.view = s->view;
    src.format = s->format;
    src.w = s->w;
    src.h = s->h;
    src.levels = s->levels;
    src.layout = s->layout;
    return src;
}

bool make(RteVk *v, VkCommandBuffer cb, const RteJob *j, const RteVkSource *s, uint32_t net)
{
    if (!v || !j || !s || j->plan.fmt > RTE_FMT_BC3 || j->plan.algo > RTE_ALGO_XBRZ) {
        return false;
    }
    rte::Job job;
    job.id = j->id;
    job.key = j->key;
    job.entry = j->entry;
    job.wrap = j->wrap;
    job.plan.factor = j->plan.factor;
    job.plan.shift = j->plan.shift;
    job.plan.w = j->plan.w;
    job.plan.h = j->plan.h;
    job.plan.levels = j->plan.levels;
    job.plan.bytes = j->plan.bytes;
    job.plan.fmt = static_cast<rte::Format>(j->plan.fmt);
    job.plan.algo = static_cast<rte::Algo>(j->plan.algo);
    try {
        return v->b->make(cb, job, to_source(s), net);
    } catch (...) {
        return false;
    }
}


} // namespace

extern "C" {

RteVk *rte_vk_create(const RteVkHost *h, uint32_t entries, float sharpness_stops, char *why, size_t why_len)
{
    std::string reason;
    RteVk *v = nullptr;
    try {
        if (!h || !h->retire) {
            reason = "no host, or no retire";
        } else {
            v = new RteVk();
            v->host = *h;
            rte::vk::Host x;
            x.getInstanceProcAddr = h->get_instance_proc_addr;
            x.instance = h->instance;
            x.physicalDevice = h->physical_device;
            x.device = h->device;
            x.queueFamily = h->queue_family;
            x.deviceProc = h->device_proc ? c_proc : nullptr;
            x.pipelineCache = h->pipeline_cache;
            x.float16 = h->float16 != 0;
            x.retire = c_retire;
            x.log = c_log;
            x.user = v;
            v->b = rte::vk::Backend::create(x, entries, sharpness_stops, &reason);
            if (!v->b) {
                delete v;
                v = nullptr;
            }
        }
    } catch (...) {
        delete v;
        v = nullptr;
        reason = "out of memory";
    }
    if (!v && why && why_len) {
        std::snprintf(why, why_len, "%s", reason.c_str());
    }
    return v;
}

void rte_vk_destroy(RteVk *v)
{
    delete v;
}

void rte_vk_log_caps(const RteVk *v)
{
    v->b->logCaps();
}

void rte_vk_prepare(uint32_t algo)
{
    rte::vk::Backend::prepare(static_cast<rte::Algo>(algo));
}


bool rte_vk_make(RteVk *v, VkCommandBuffer cb, const RteJob *j, const RteVkSource *s)
{
    return make(v, cb, j, s, 0);
}

bool rte_vk_make_net(RteVk *v, VkCommandBuffer cb, const RteJob *j, const RteVkSource *s, uint32_t net)
{
    return net && make(v, cb, j, s, net);
}

uint32_t rte_vk_net_begin(RteVk *v, VkCommandBuffer cb, const RteVkSource *s, unsigned wrap)
{
    if (!v || !s) {
        return 0;
    }
    try {
        return v->b->netBegin(cb, to_source(s), wrap);
    } catch (...) {
        return 0;
    }
}

uint32_t rte_vk_net_step(RteVk *v, VkCommandBuffer cb, uint32_t net, uint32_t layers)
{
    return v ? v->b->netStep(cb, net, layers) : 0;
}

void rte_vk_net_cancel(RteVk *v, uint32_t net)
{
    if (v) {
        v->b->netCancel(net);
    }
}

void rte_vk_evict(RteVk *v, uint32_t entry)
{
    v->b->evict(entry);
}

bool rte_vk_entry(const RteVk *v, uint32_t entry, VkImage *image, VkImageView *view, uint32_t *shift)
{
    const rte::vk::EntryImage *e = v->b->entry(entry);
    if (!e) {
        return false;
    }
    if (image) {
        *image = e->image;
    }
    if (view) {
        *view = e->view;
    }
    if (shift) {
        *shift = e->shift;
    }
    return true;
}

void rte_vk_finish_frame(RteVk *v, VkCommandBuffer cb)
{
    v->b->finishFrame(cb);
}

double rte_vk_gpu_ms(const RteVk *v)
{
    return v->b->gpuMs();
}

void rte_vk_gpu_stats(RteVk *v, RteVkGpuStats *out, int reset)
{
    const rte::vk::Backend::GpuStats s = v->b->gpuStats(reset != 0);
    out->frames = s.frames;
    out->ms_sum = s.msSum;
    out->ms_max = s.msMax;
    out->jobs = s.jobs;
    out->px = s.px;
    for (int i = 0; i < 8; i++) {
        out->ns_per_px[i] = s.nsPerPx[i];
    }
    out->net_units = s.netUnits;
    out->ns_per_net_unit = s.nsPerNetUnit;
}

} // extern "C"
