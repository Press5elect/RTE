/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 *
 * The GPU conformance test: each embedded shader (rte/shaders.h) run on a Vulkan device (in CI
 * and on the PC, lavapipe), its result compared with its CPU reference (rte/reference.h):
 *  - bc_encode: the same words, bit for bit (integer arithmetic);
 *  - the float filters: each byte within RTE_GPU_TOL of the reference (a GPU's sin, rounding and
 *    fused multiply-adds are not the CPU's), and under one byte in a hundred off at all. The
 *    tolerance, 1 (CMakeLists.txt), was measured: on lavapipe (Mesa main, December 2026) each
 *    filter's largest difference is 1, in 0.001% to 0.01% of the bytes (the test prints both).
 *    easu+rcas matched only once easu.comp rounded its rgba16f temporary itself: lavapipe's
 *    store rounds toward zero, which moved 4-6% of the bytes by up to 6. fsrcnn (the network in
 *    fp32, its sums in another order than the CPU's, then fsrcnn_merge) at 2x, 4x and 6x: largest
 *    1, in 0.002% of the bytes (lavapipe, Mesa main 2026-12-06).
 * Images: noise with alpha, opaque blocks, a cut-out disc, a smooth gradient; sizes that are and
 * are not multiples of the 8 x 8 workgroup and of the 4 x 4 block; 2x and 4x (fsrcnn 6x too);
 * each wrap mode.
 *
 *   test_gpu [device index]      (VK_DRIVER_FILES picks the driver; lavapipe's ICD in CI)
 */
#include "rte/reference.h"
#include "rte/shaders.h"
#include "../rte_test.h"
#include "xbrz_ref.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

#define VK_OK(x) do { \
    const VkResult _r = (x); \
    if (_r != VK_SUCCESS) { \
        fprintf(stderr, "%s:%d: %s = %d\n", __FILE__, __LINE__, #x, (int)_r); \
        std::exit(2); \
    } \
} while (0)

namespace {

struct Gpu {
    VkInstance inst = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties mem{};
};

Gpu g;

uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < g.mem.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (g.mem.memoryTypes[i].propertyFlags & want) == want) {
            return i;
        }
    }
    fprintf(stderr, "no memory type %x for %x\n", (unsigned)want, (unsigned)bits);
    std::exit(2);
}

struct Buffer {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    void *map = nullptr;
    VkDeviceSize size = 0;
};

Buffer make_buffer(VkDeviceSize size, VkBufferUsageFlags usage)
{
    Buffer b;
    b.size = size;
    VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = size;
    bi.usage = usage;
    VK_OK(vkCreateBuffer(g.dev, &bi, nullptr, &b.buf));
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(g.dev, b.buf, &r);
    VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    ai.allocationSize = r.size;
    ai.memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK_OK(vkAllocateMemory(g.dev, &ai, nullptr, &b.mem));
    VK_OK(vkBindBufferMemory(g.dev, b.buf, b.mem, 0));
    VK_OK(vkMapMemory(g.dev, b.mem, 0, VK_WHOLE_SIZE, 0, &b.map));
    return b;
}

void free_buffer(Buffer &b)
{
    vkDestroyBuffer(g.dev, b.buf, nullptr);
    vkFreeMemory(g.dev, b.mem, nullptr);
    b = Buffer();
}

struct Image {
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t w = 0, h = 0;
};

Image make_image(uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage)
{
    Image im;
    im.w = w;
    im.h = h;
    VkImageCreateInfo ii{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = fmt;
    ii.extent = { w, h, 1 };
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = usage;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VK_OK(vkCreateImage(g.dev, &ii, nullptr, &im.img));
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(g.dev, im.img, &r);
    VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    ai.allocationSize = r.size;
    ai.memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VK_OK(vkAllocateMemory(g.dev, &ai, nullptr, &im.mem));
    VK_OK(vkBindImageMemory(g.dev, im.img, im.mem, 0));
    VkImageViewCreateInfo vi{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = im.img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VK_OK(vkCreateImageView(g.dev, &vi, nullptr, &im.view));
    return im;
}

void free_image(Image &im)
{
    vkDestroyImageView(g.dev, im.view, nullptr);
    vkDestroyImage(g.dev, im.img, nullptr);
    vkFreeMemory(g.dev, im.mem, nullptr);
    im = Image();
}

void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags src,
             VkAccessFlags dst, VkPipelineStageFlags ss, VkPipelineStageFlags ds)
{
    VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdPipelineBarrier(cb, ss, ds, 0, 0, nullptr, 0, nullptr, 1, &b);
}

/* A shader's pipeline and its set layout, made from rte::shader_info alone (as the backend will) */
struct Pipe {
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    VkShaderModule mod = VK_NULL_HANDLE;
};

Pipe make_pipe(rte::ShaderId id)
{
    const rte::ShaderInfo &si = rte::shader_info(id);
    Pipe p;
    VkDescriptorSetLayoutBinding b[4];
    uint32_t n = 0;
    const VkDescriptorType types[4] = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER };
    for (uint32_t i = 0; i < 4; i++) {
        if (si.bindings & (1u << i)) {
            b[n] = VkDescriptorSetLayoutBinding{ i, types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
            n++;
        }
    }
    VkDescriptorSetLayoutCreateInfo dl{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    dl.bindingCount = n;
    dl.pBindings = b;
    VK_OK(vkCreateDescriptorSetLayout(g.dev, &dl, nullptr, &p.dsl));
    VkPushConstantRange pr{ VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(rte::ShaderPush) };
    VkPipelineLayoutCreateInfo pl{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &p.dsl;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &pr;
    VK_OK(vkCreatePipelineLayout(g.dev, &pl, nullptr, &p.layout));
    VkShaderModuleCreateInfo mi{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    mi.codeSize = si.words * 4;
    mi.pCode = si.code;
    VK_OK(vkCreateShaderModule(g.dev, &mi, nullptr, &p.mod));
    VkComputePipelineCreateInfo ci{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
    ci.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = p.mod;
    ci.stage.pName = "main";
    ci.layout = p.layout;
    VK_OK(vkCreateComputePipelines(g.dev, VK_NULL_HANDLE, 1, &ci, nullptr, &p.pipe));
    return p;
}

Pipe g_pipes[(unsigned)rte::ShaderId::Count];
VkDescriptorPool g_dpool = VK_NULL_HANDLE;

/* One dispatch's bindings: images by binding, the words buffer */
struct Binds {
    VkImageView src = VK_NULL_HANDLE, dst = VK_NULL_HANDLE, orig = VK_NULL_HANDLE;
    VkImageLayout srcLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkBuffer words = VK_NULL_HANDLE;
};

void dispatch(VkCommandBuffer cb, rte::ShaderId id, const Binds &bd, const rte::ShaderPush &push)
{
    const Pipe &p = g_pipes[(unsigned)id];
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo ai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    ai.descriptorPool = g_dpool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &p.dsl;
    VK_OK(vkAllocateDescriptorSets(g.dev, &ai, &set));
    const uint32_t used = rte::shader_info(id).bindings;
    VkDescriptorImageInfo ii[3] = {
        { g.sampler, bd.src, bd.srcLayout },
        { VK_NULL_HANDLE, bd.dst, VK_IMAGE_LAYOUT_GENERAL },
        { g.sampler, bd.orig, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
    };
    VkDescriptorBufferInfo bi{ bd.words, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet w[4];
    uint32_t n = 0;
    for (uint32_t i = 0; i < 4; i++) {
        if (!(used & (1u << i))) {
            continue;
        }
        w[n] = VkWriteDescriptorSet{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        w[n].dstSet = set;
        w[n].dstBinding = i;
        w[n].descriptorCount = 1;
        if (i == 3) {
            w[n].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w[n].pBufferInfo = &bi;
        } else {
            w[n].descriptorType = i == 1 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[n].pImageInfo = &ii[i];
        }
        n++;
    }
    vkUpdateDescriptorSets(g.dev, n, w, 0, nullptr);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cb, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    const uint32_t L = rte::kShaderLocalSize;
    const bool tiles = id == rte::ShaderId::Fsrcnn;     /* fsrcnn: a workgroup an 8 x 8 input tile */
    const uint32_t gw = tiles ? push.srcW : push.dstW, gh = tiles ? push.srcH : push.dstH;
    vkCmdDispatch(cb, (gw + L - 1) / L, (gh + L - 1) / L, 1);
}

VkCommandBuffer begin()
{
    VkCommandBufferAllocateInfo ai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    ai.commandPool = g.pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cb;
    VK_OK(vkAllocateCommandBuffers(g.dev, &ai, &cb));
    VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_OK(vkBeginCommandBuffer(cb, &bi));
    return cb;
}

void finish(VkCommandBuffer cb)
{
    VK_OK(vkEndCommandBuffer(cb));
    VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    VK_OK(vkQueueSubmit(g.queue, 1, &si, VK_NULL_HANDLE));
    VK_OK(vkQueueWaitIdle(g.queue));
    vkFreeCommandBuffers(g.dev, g.pool, 1, &cb);
    VK_OK(vkResetDescriptorPool(g.dev, g_dpool, 0));
}

/* the source image, uploaded and ready to sample */
Image upload(const std::vector<uint8_t> &px, uint32_t w, uint32_t h)
{
    Image im = make_image(w, h, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    Buffer st = make_buffer(px.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    std::memcpy(st.map, px.data(), px.size());
    VkCommandBuffer cb = begin();
    barrier(cb, im.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy c{};
    c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    c.imageExtent = { w, h, 1 };
    vkCmdCopyBufferToImage(cb, st.buf, im.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    barrier(cb, im.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    finish(cb);
    free_buffer(st);
    return im;
}

const VkImageUsageFlags kOut = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

/* a filter on the GPU: rcasCon < 0 runs id alone, else easu_premul then rcas */
std::vector<uint8_t> run_filter(rte::ShaderId id, const std::vector<uint8_t> &px, uint32_t w, uint32_t h,
                                unsigned f, unsigned wrap, float rcasCon)
{
    const uint32_t dw = w * f, dh = h * f;
    Image src = upload(px, w, h);
    Image dst = make_image(dw, dh, VK_FORMAT_R8G8B8A8_UNORM, kOut);
    Image tmp;
    Buffer rb = make_buffer((VkDeviceSize)dw * dh * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VkCommandBuffer cb = begin();
    barrier(cb, dst.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    rte::ShaderPush push{ w, h, f, wrap, dw, dh, 0, rcasCon };
    Binds bd;
    bd.src = src.view;
    bd.dst = dst.view;
    if (rcasCon < 0.0f) {
        dispatch(cb, id, bd, push);
    } else {
        tmp = make_image(dw, dh, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        barrier(cb, tmp.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        Binds b1 = bd;
        b1.dst = tmp.view;
        dispatch(cb, rte::ShaderId::EasuPremul, b1, push);
        barrier(cb, tmp.img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        Binds b2;
        b2.src = tmp.view;
        b2.srcLayout = VK_IMAGE_LAYOUT_GENERAL;
        b2.dst = dst.view;
        b2.orig = src.view;
        dispatch(cb, rte::ShaderId::Rcas, b2, push);
    }
    barrier(cb, dst.img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy c{};
    c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    c.imageExtent = { dw, dh, 1 };
    vkCmdCopyImageToBuffer(cb, dst.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buf, 1, &c);
    finish(cb);
    std::vector<uint8_t> out((size_t)dw * dh * 4);
    std::memcpy(out.data(), rb.map, out.size());
    free_buffer(rb);
    if (tmp.img) {
        free_image(tmp);
    }
    free_image(dst);
    free_image(src);
    return out;
}

/* FSRCNN's buffer: the weights and the level tables, as the backend uploads them */
Buffer g_fsr;
bool g_f16 = false;                     /* shaderFloat16 enabled: fsrcnn16.comp runs */

void make_fsr()
{
    size_t n = 0;
    const float *w = rte::fsrcnn_weights(&n);
    std::vector<float> all(w, w + n);
    for (unsigned sc = 2; sc <= 4; sc++) {
        const std::vector<float> t = rte::fsrcnn_level_table(sc);
        all.insert(all.end(), t.begin(), t.end());
    }
    const std::vector<uint32_t> h16 = rte::fsrcnn16_pack();     /* fsrcnn16.comp's halves, after them */
    const size_t at = all.size();
    all.resize(at + h16.size());
    std::memcpy(all.data() + at, h16.data(), h16.size() * 4);
    g_fsr = make_buffer(all.size() * sizeof(float), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    std::memcpy(g_fsr.map, all.data(), all.size() * sizeof(float));
}

/* fsrcnn on the GPU: the network (x2 then x3 at 6x) into r32f lumas, then fsrcnn_merge */
std::vector<uint8_t> run_fsrcnn(const std::vector<uint8_t> &px, uint32_t w, uint32_t h, unsigned f, unsigned wrap,
                                rte::ShaderId net = rte::ShaderId::Fsrcnn)
{
    const uint32_t dw = w * f, dh = h * f;
    Image src = upload(px, w, h);
    Image dst = make_image(dw, dh, VK_FORMAT_R8G8B8A8_UNORM, kOut);
    Buffer rb = make_buffer((VkDeviceSize)dw * dh * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const unsigned nets = f == 6 ? 2 : 1;
    Image y[2];
    VkCommandBuffer cb = begin();
    uint32_t iw = w, ih = h;
    for (unsigned k = 0; k < nets; k++) {
        const unsigned m = f == 6 ? 2 + k : f;
        y[k] = make_image(iw * m, ih * m, VK_FORMAT_R32_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        barrier(cb, y[k].img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        Binds bd;
        bd.src = k ? y[k - 1].view : src.view;
        bd.srcLayout = k ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        bd.dst = y[k].view;
        bd.words = g_fsr.buf;
        dispatch(cb, net, bd, rte::ShaderPush{ iw, ih, m, wrap, iw * m, ih * m, k ? 1u : 0u, 0.0f });
        barrier(cb, y[k].img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        iw *= m;
        ih *= m;
    }
    barrier(cb, dst.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    Binds bm;
    bm.src = y[nets - 1].view;
    bm.srcLayout = VK_IMAGE_LAYOUT_GENERAL;
    bm.dst = dst.view;
    bm.orig = src.view;
    dispatch(cb, rte::ShaderId::FsrcnnMerge, bm, rte::ShaderPush{ w, h, f, wrap, dw, dh, 0, 0.0f });
    barrier(cb, dst.img, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy c{};
    c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    c.imageExtent = { dw, dh, 1 };
    vkCmdCopyImageToBuffer(cb, dst.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buf, 1, &c);
    finish(cb);
    std::vector<uint8_t> out((size_t)dw * dh * 4);
    std::memcpy(out.data(), rb.map, out.size());
    free_buffer(rb);
    for (unsigned k = 0; k < nets; k++) {
        free_image(y[k]);
    }
    free_image(dst);
    free_image(src);
    return out;
}

std::vector<uint32_t> run_bc(unsigned kind, const std::vector<uint8_t> &px, uint32_t w, uint32_t h)
{
    Image src = upload(px, w, h);
    Buffer words = make_buffer(rte::bc_words(kind, w, h) * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    std::memset(words.map, 0xA5, words.size);
    VkCommandBuffer cb = begin();
    rte::ShaderPush push{ w, h, 1, 0, (w + 3) / 4, (h + 3) / 4, kind, 0.0f };
    Binds bd;
    bd.src = src.view;
    bd.words = words.buf;
    dispatch(cb, rte::ShaderId::BcEncode, bd, push);
    VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr,
                         0, nullptr);
    finish(cb);
    std::vector<uint32_t> out(rte::bc_words(kind, w, h));
    std::memcpy(out.data(), words.map, out.size() * 4);
    free_buffer(words);
    free_image(src);
    return out;
}

std::vector<uint8_t> test_image(uint32_t w, uint32_t h, unsigned kind)
{
    std::vector<uint8_t> s((size_t)w * h * 4);
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint8_t *q = &s[4 * ((size_t)y * w + x)];
            const uint64_t r = rt_rand();
            switch (kind) {
            case 0:                     /* noise, alpha too */
                std::memcpy(q, &r, 4);
                break;
            case 1:                     /* opaque blocks */
                q[0] = ((x / 3) ^ (y / 5)) & 1 ? 230 : 20;
                q[1] = (uint8_t)(r >> 8);
                q[2] = (uint8_t)(x * 7 + y * 3);
                q[3] = 255;
                break;
            case 2: {                   /* a cut-out disc */
                const float dx = (float)x - (float)w / 2, dy = (float)y - (float)h / 2;
                const bool in = dx * dx + dy * dy < (float)(w * h) / 8;
                q[0] = in ? 250 : 0;
                q[1] = in ? 40 : 255;
                q[2] = (uint8_t)r;
                q[3] = in ? 255 : 0;
                break;
            }
            default:                    /* a smooth gradient, alpha too */
                q[0] = (uint8_t)(x * 255 / (w > 1 ? w - 1 : 1));
                q[1] = (uint8_t)(y * 255 / (h > 1 ? h - 1 : 1));
                q[2] = (uint8_t)((x + y) * 4);
                q[3] = (uint8_t)(128 + (x * y) % 128);
                break;
            }
        }
    }
    return s;
}

/* pixel art for xbrz: a few flat colours in diagonal bands and steps, a glyph cut out of
 * transparency, a dithered checker */
std::vector<uint8_t> pixel_art(uint32_t w, uint32_t h, unsigned kind)
{
    static const uint8_t pal[5][4] = { { 20, 20, 40, 255 }, { 240, 200, 40, 255 }, { 200, 40, 40, 255 },
                                       { 40, 160, 60, 255 }, { 250, 250, 250, 255 } };
    std::vector<uint8_t> s((size_t)w * h * 4);
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint8_t *q = &s[4 * ((size_t)y * w + x)];
            unsigned c;
            switch (kind) {
            case 0:                     /* bands at 45 degrees and a shallow step */
                c = ((x + y) / 3 + (x > 2 * y ? 2 : 0)) % 5;
                std::memcpy(q, pal[c], 4);
                break;
            case 1: {                   /* a ring glyph, opaque on transparent */
                const int dx = 2 * (int)x - (int)w, dy = 2 * (int)y - (int)h, r = dx * dx + dy * dy;
                const int big = (int)(w * w + h * h) / 4;
                const bool in = r < big && r > big / 4;
                std::memcpy(q, pal[in ? 4 : 0], 4);
                q[3] = in ? 255 : 0;
                break;
            }
            default:                    /* a checker with a few odd texels */
                c = ((x ^ y) & 1) ? 1 : 3;
                if ((x * 7 + y * 5) % 11 == 0) {
                    c = 2;
                }
                std::memcpy(q, pal[c], 4);
                break;
            }
        }
    }
    return s;
}

struct Tally {
    const char *name;
    int tol;
    uint64_t bytes = 0, differ = 0, over = 0;
    int worst = 0;
};

void compare(Tally &t, const std::vector<uint8_t> &gpu, const std::vector<uint8_t> &ref)
{
    for (size_t i = 0; i < gpu.size(); i++) {
        const int d = std::abs((int)gpu[i] - (int)ref[i]);
        t.bytes++;
        t.differ += d != 0;
        t.over += d > t.tol;
        t.worst = std::max(t.worst, d);
    }
}

void init(int index)
{
    VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "rte-test-gpu";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ic{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ic.pApplicationInfo = &app;
    VK_OK(vkCreateInstance(&ic, nullptr, &g.inst));
    uint32_t n = 0;
    VK_OK(vkEnumeratePhysicalDevices(g.inst, &n, nullptr));
    std::vector<VkPhysicalDevice> devs(n);
    VK_OK(vkEnumeratePhysicalDevices(g.inst, &n, devs.data()));
    if ((uint32_t)index >= n) {
        fprintf(stderr, "test_gpu: no Vulkan device %d (%u found)\n", index, n);
        std::exit(77);
    }
    g.phys = devs[(size_t)index];
    VkPhysicalDeviceProperties pp;
    vkGetPhysicalDeviceProperties(g.phys, &pp);
    printf("test_gpu: %s, Vulkan %u.%u.%u, driver %#x; shaders: %s\n", pp.deviceName, VK_API_VERSION_MAJOR(pp.apiVersion),
           VK_API_VERSION_MINOR(pp.apiVersion), VK_API_VERSION_PATCH(pp.apiVersion), pp.driverVersion,
           rte::shader_compiler());
    vkGetPhysicalDeviceMemoryProperties(g.phys, &g.mem);
    uint32_t nf = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &nf, nullptr);
    std::vector<VkQueueFamilyProperties> fams(nf);
    vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &nf, fams.data());
    g.family = nf;
    for (uint32_t i = 0; i < nf; i++) {
        if (fams[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
            g.family = i;
            break;
        }
    }
    if (g.family == nf) {
        fprintf(stderr, "test_gpu: no compute queue\n");
        std::exit(77);
    }
    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qi{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qi.queueFamilyIndex = g.family;
    qi.queueCount = 1;
    qi.pQueuePriorities = &prio;
    /* shaderFloat16 where offered: fsrcnn16.comp */
    VkPhysicalDeviceShaderFloat16Int8Features f16{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES };
    VkPhysicalDeviceFeatures2 f2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f16 };
    vkGetPhysicalDeviceFeatures2(g.phys, &f2);
    g_f16 = f16.shaderFloat16 != VK_FALSE;
    VkPhysicalDeviceShaderFloat16Int8Features e16{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES };
    e16.shaderFloat16 = g_f16 ? VK_TRUE : VK_FALSE;
    VkDeviceCreateInfo di{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    di.pNext = g_f16 ? &e16 : nullptr;
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    VK_OK(vkCreateDevice(g.phys, &di, nullptr, &g.dev));
    vkGetDeviceQueue(g.dev, g.family, 0, &g.queue);
    VkCommandPoolCreateInfo pc{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pc.queueFamilyIndex = g.family;
    VK_OK(vkCreateCommandPool(g.dev, &pc, nullptr, &g.pool));
    VkSamplerCreateInfo sc{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sc.magFilter = sc.minFilter = VK_FILTER_NEAREST;
    sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VK_OK(vkCreateSampler(g.dev, &sc, nullptr, &g.sampler));
    const VkDescriptorPoolSize ps[3] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16 },
                                         { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 8 },
                                         { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8 } };
    VkDescriptorPoolCreateInfo dp{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    dp.maxSets = 8;
    dp.poolSizeCount = 3;
    dp.pPoolSizes = ps;
    VK_OK(vkCreateDescriptorPool(g.dev, &dp, nullptr, &g_dpool));
    for (unsigned i = 0; i < (unsigned)rte::ShaderId::Count; i++) {
        if (i == (unsigned)rte::ShaderId::Fsrcnn16 && !g_f16) {
            continue;
        }
        g_pipes[i] = make_pipe((rte::ShaderId)i);
    }
    make_fsr();
}

void shutdown()
{
    for (auto &p : g_pipes) {
        vkDestroyPipeline(g.dev, p.pipe, nullptr);
        vkDestroyShaderModule(g.dev, p.mod, nullptr);
        vkDestroyPipelineLayout(g.dev, p.layout, nullptr);
        vkDestroyDescriptorSetLayout(g.dev, p.dsl, nullptr);
    }
    free_buffer(g_fsr);
    vkDestroyDescriptorPool(g.dev, g_dpool, nullptr);
    vkDestroySampler(g.dev, g.sampler, nullptr);
    vkDestroyCommandPool(g.dev, g.pool, nullptr);
    vkDestroyDevice(g.dev, nullptr);
    vkDestroyInstance(g.inst, nullptr);
}

} // namespace

int main(int argc, char **argv)
{
    init(argc > 1 ? std::atoi(argv[1]) : 0);

    /* the float filters: largest difference allowed a byte (measured; see the header) */
    Tally t[5] = { { "edge_lanczos2", RTE_GPU_TOL_EDGE }, { "lanczos3", RTE_GPU_TOL_L3 }, { "easu", RTE_GPU_TOL_EASU },
                   { "easu+rcas 0", RTE_GPU_TOL_RCAS }, { "easu+rcas 1", RTE_GPU_TOL_RCAS } };
    static const uint32_t sizes[][2] = { { 16, 16 }, { 17, 23 }, { 40, 9 }, { 1, 1 }, { 3, 2 } };
    for (const auto &sz : sizes) {
        for (unsigned kind = 0; kind < 4; kind++) {
            for (unsigned f = 2; f <= 4; f += 2) {
                for (unsigned wrap = 0; wrap < 4; wrap++) {
                    const uint32_t w = sz[0], h = sz[1];
                    const std::vector<uint8_t> s = test_image(w, h, kind);
                    std::vector<uint8_t> ref((size_t)w * f * h * f * 4);
                    rte::edge_lanczos2(s.data(), w, h, f, wrap, ref.data());
                    compare(t[0], run_filter(rte::ShaderId::EdgeLanczos2, s, w, h, f, wrap, -1.0f), ref);
                    rte::lanczos3_scale(s.data(), w, h, f, wrap, ref.data());
                    compare(t[1], run_filter(rte::ShaderId::Lanczos3, s, w, h, f, wrap, -1.0f), ref);
                    rte::easu(s.data(), w, h, f, wrap, ref.data());
                    compare(t[2], run_filter(rte::ShaderId::Easu, s, w, h, f, wrap, -1.0f), ref);
                    rte::easu_rcas(s.data(), w, h, f, wrap, 1.0f, ref.data());
                    compare(t[3], run_filter(rte::ShaderId::Rcas, s, w, h, f, wrap, 1.0f), ref);
                    rte::easu_rcas(s.data(), w, h, f, wrap, 0.5f, ref.data());
                    compare(t[4], run_filter(rte::ShaderId::Rcas, s, w, h, f, wrap, 0.5f), ref);
                }
            }
        }
    }
    for (const Tally &x : t) {
        printf("test_gpu: %-14s %8llu bytes, %6llu differ (%.3f%%), largest %d (allowed %d)\n", x.name,
               (unsigned long long)x.bytes, (unsigned long long)x.differ, 100.0 * (double)x.differ / (double)x.bytes,
               x.worst, x.tol);
        RT_EQ(x.over, 0);
        /* off at all: under one byte in a hundred (a rounding, not a wrong tap) */
        RT_CHECK(x.differ * 100 < x.bytes);
    }

    /* fsrcnn: the network in float (its sums in another order on the GPU), then the edge filter */
    Tally tf{ "fsrcnn", RTE_GPU_TOL_FSRCNN };
    static const uint32_t fsizes[][2] = { { 16, 16 }, { 17, 23 }, { 40, 9 }, { 1, 1 }, { 3, 2 } };
    for (const auto &sz : fsizes) {
        for (unsigned kind = 0; kind < 4; kind++) {
            for (unsigned f = 2; f <= 6; f += 2) {
                for (unsigned wrap = 0; wrap < 4; wrap++) {
                    const uint32_t w = sz[0], h = sz[1];
                    const std::vector<uint8_t> s = test_image(w, h, kind);
                    std::vector<uint8_t> ref((size_t)w * f * h * f * 4);
                    rte::fsrcnn(s.data(), w, h, f, wrap, ref.data());
                    compare(tf, run_fsrcnn(s, w, h, f, wrap), ref);
                }
            }
        }
    }
    printf("test_gpu: %-14s %8llu bytes, %6llu differ (%.3f%%), largest %d (allowed %d)\n", tf.name,
           (unsigned long long)tf.bytes, (unsigned long long)tf.differ, 100.0 * (double)tf.differ / (double)tf.bytes,
           tf.worst, tf.tol);
    RT_EQ(tf.over, 0);
    RT_CHECK(tf.differ * 100 < tf.bytes);

    /* fsrcnn16: the network in half precision, against the same 32-bit reference */
    if (g_f16) {
        Tally th{ "fsrcnn16", 255 };     /* stored bytes: unpremultiplied, any at alpha near 0 */
        Tally pm{ "fsrcnn16 x a", RTE_GPU_TOL_FSRCNN16 };
        uint64_t sum = 0;
        for (const auto &sz : fsizes) {
            for (unsigned kind = 0; kind < 4; kind++) {
                for (unsigned f = 2; f <= 6; f += 2) {
                    for (unsigned wrap = 0; wrap < 4; wrap++) {
                        const uint32_t w = sz[0], h = sz[1];
                        const std::vector<uint8_t> s = test_image(w, h, kind);
                        std::vector<uint8_t> ref((size_t)w * f * h * f * 4);
                        rte::fsrcnn(s.data(), w, h, f, wrap, ref.data());
                        const std::vector<uint8_t> gpu = run_fsrcnn(s, w, h, f, wrap, rte::ShaderId::Fsrcnn16);
                        /* what the screen gets: colour times alpha (a texel at alpha 2 may change its
                         * stored colour much and its blend not at all), and alpha itself */
                        for (size_t i = 0; i < gpu.size(); i += 4) {
                            for (unsigned c = 0; c < 4; c++) {
                                const int g = c == 3 ? gpu[i + 3] * 255 : gpu[i + c] * gpu[i + 3];
                                const int r = c == 3 ? ref[i + 3] * 255 : ref[i + c] * ref[i + 3];
                                const int d = (std::abs(g - r) + 127) / 255;
                                sum += (uint64_t)d;
                                pm.bytes++;
                                pm.differ += d != 0;
                                pm.worst = d > pm.worst ? d : pm.worst;
                                pm.over += d > pm.tol;
                            }
                        }
                        compare(th, gpu, ref);
                    }
                }
            }
        }
        printf("test_gpu: %-14s %8llu bytes, %6llu differ (%.3f%%), largest %d (stored bytes)\n", th.name,
               (unsigned long long)th.bytes, (unsigned long long)th.differ,
               100.0 * (double)th.differ / (double)th.bytes, th.worst);
        printf("test_gpu: %-14s %8llu bytes, %6llu differ (%.3f%%), largest %d (allowed %d), mean %.4f\n", pm.name,
               (unsigned long long)pm.bytes, (unsigned long long)pm.differ,
               100.0 * (double)pm.differ / (double)pm.bytes, pm.worst, pm.tol, (double)sum / (double)pm.bytes);
        RT_EQ(pm.over, 0);
        RT_CHECK(pm.differ * 4 < pm.bytes);    /* under one value in four off (measured: 14%, by 1 to 3) */
    } else {
        printf("test_gpu: fsrcnn16       skipped: no shaderFloat16 on this device\n");
    }

    /* xbrz: against xBRZ 1.8 itself (xbrz_ref.cpp). Pixel art bit for bit; the other images (noise,
     * gradients) in 32-bit float against xBRZ's double: a near tie may go the other way, under a
     * texel in ten thousand (measured on lavapipe: 0.006%) */
    {
        static const uint32_t xsizes[][2] = { { 16, 16 }, { 17, 23 }, { 40, 9 }, { 1, 1 }, { 3, 2 }, { 32, 24 } };
        uint64_t texels = 0, differ = 0, art = 0, artDiffer = 0;
        int worst = 0;
        for (const auto &sz : xsizes) {
            for (unsigned kind = 0; kind < 7; kind++) {
                for (unsigned f = 2; f <= 6; f++) {
                    for (unsigned wrap = 0; wrap < 4; wrap++) {
                        const uint32_t w = sz[0], h = sz[1];
                        const std::vector<uint8_t> s = kind < 4 ? test_image(w, h, kind) : pixel_art(w, h, kind - 4);
                        std::vector<uint8_t> ref((size_t)w * f * h * f * 4);
                        xbrz_ref(s.data(), w, h, f, wrap, ref.data());
                        const std::vector<uint8_t> gpu = run_filter(rte::ShaderId::Xbrz, s, w, h, f, wrap, -1.0f);
                        for (size_t i = 0; i < ref.size(); i += 4) {
                            int d = 0;
                            for (unsigned c = 0; c < 4; c++) {
                                d = std::max(d, std::abs((int)gpu[i + c] - (int)ref[i + c]));
                            }
                            texels++;
                            differ += d != 0;
                            worst = std::max(worst, d);
                            art += kind >= 4;
                            artDiffer += kind >= 4 && d != 0;
                        }
                    }
                }
            }
        }
        printf("test_gpu: xbrz           %8llu texels, %6llu differ (%.4f%%), largest %d; pixel art %llu texels, %llu differ\n",
               (unsigned long long)texels, (unsigned long long)differ, 100.0 * (double)differ / (double)texels, worst,
               (unsigned long long)art, (unsigned long long)artDiffer);
        RT_EQ(artDiffer, 0);
        RT_CHECK(differ * 10000 < texels);

        /* a sheet of tiles: each as xBRZ makes it on its own, whatever lies beside it */
        uint64_t sheet = 0, sheetDiffer = 0, whole = 0;
        static const unsigned tiles[][2] = { { 4, 4 }, { 3, 3 }, { 4, 3 }, { 0, 4 }, { 4, 0 } };
        const uint32_t w = 64, h = 32;
        const std::vector<uint8_t> s = pixel_art(w, h, 2);
        for (const auto &t : tiles) {
            for (unsigned f = 2; f <= 6; f += 2) {
                const uint32_t tw = t[0] ? 1u << t[0] : w, th = t[1] ? 1u << t[1] : h;
                const std::vector<uint8_t> gpu =
                    run_filter(rte::ShaderId::Xbrz, s, w, h, f, t[0] << 8 | t[1] << 12, -1.0f);
                const std::vector<uint8_t> plain = run_filter(rte::ShaderId::Xbrz, s, w, h, f, 0, -1.0f);
                for (uint32_t ty = 0; ty < h; ty += th) {
                    for (uint32_t tx = 0; tx < w; tx += tw) {
                        std::vector<uint8_t> one((size_t)tw * th * 4), ref((size_t)tw * f * th * f * 4);
                        for (uint32_t y = 0; y < th; y++) {
                            std::memcpy(&one[(size_t)y * tw * 4], &s[((size_t)(ty + y) * w + tx) * 4], tw * 4);
                        }
                        xbrz_ref(one.data(), tw, th, f, 0, ref.data());
                        for (uint32_t y = 0; y < th * f; y++) {
                            for (uint32_t x = 0; x < tw * f; x++) {
                                const size_t at = ((size_t)(ty * f + y) * w * f + tx * f + x) * 4;
                                sheet++;
                                sheetDiffer += std::memcmp(&gpu[at], &ref[((size_t)y * tw * f + x) * 4], 4) != 0;
                                whole += std::memcmp(&plain[at], &ref[((size_t)y * tw * f + x) * 4], 4) != 0;
                            }
                        }
                    }
                }
            }
        }
        printf("test_gpu: xbrz tiles     %8llu texels, %llu differ (as one picture: %llu)\n", (unsigned long long)sheet,
               (unsigned long long)sheetDiffer, (unsigned long long)whole);
        RT_EQ(sheetDiffer, 0);
        RT_CHECK(whole > 0);
    }

    /* the block encoder: bit for bit */
    static const uint32_t bsizes[][2] = { { 16, 16 }, { 17, 23 }, { 64, 8 }, { 2, 1 }, { 36, 44 } };
    uint64_t blocks = 0, bad = 0;
    for (const auto &sz : bsizes) {
        for (unsigned kind = 0; kind < 4; kind++) {
            for (unsigned bc = 1; bc <= 3; bc++) {
                const std::vector<uint8_t> s = test_image(sz[0], sz[1], kind);
                std::vector<uint32_t> ref(rte::bc_words(bc, sz[0], sz[1]));
                rte::bc_encode(bc, s.data(), sz[0], sz[1], ref.data());
                const std::vector<uint32_t> gpu = run_bc(bc, s, sz[0], sz[1]);
                for (size_t i = 0; i < ref.size(); i++) {
                    bad += gpu[i] != ref[i];
                }
                blocks += ref.size() / (bc == 1 ? 2 : 4);
            }
        }
    }
    printf("test_gpu: bc_encode      %8llu blocks, %llu words differ\n", (unsigned long long)blocks,
           (unsigned long long)bad);
    RT_EQ(bad, 0);
    shutdown();
    RT_DONE();
}
