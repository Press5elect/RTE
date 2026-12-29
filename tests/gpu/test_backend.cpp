/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 *
 * The Vulkan backend (rte/vk.h) under a fake emulator, on a real device (lavapipe in CI). The
 * emulator here does what OGBox and Crux2 do: it owns the instance, the device, the one queue and
 * the command buffers, records a frame, calls the scheduler's frameEnd with a BackendExecutor and
 * the backend's finishFrame in it, submits it itself with its own fence, keeps two frames in
 * flight, and destroys what was retired in a frame once that frame's fence has signalled.
 *
 * Checked:
 *  - RTE asks the emulator for no function that submits, waits or makes a device, queue, fence or
 *    command buffer (every name it asks for is recorded);
 *  - every object RTE creates is destroyed, by RTE's own failure paths, the retire list or the
 *    backend's destruction (counted per type);
 *  - the images: for each filter (EdgeLanczos2, Lanczos3, Easu, EasuRcas, Fsrcnn, Esr) at 2x, 4x and 6x, RGBA8
 *    sources (wrapping and clamped, with levels) and BC1 and BC3 sources (kept in their format):
 *    level 0 (BC: each new level) against the CPU reference, the halved levels against level 0,
 *    the game's levels against the source, bit for bit where they are copies;
 *  - eviction: an image no longer sampled goes when the budget needs its bytes, and its object
 *    samples its own texture again;
 *  - with the Khronos validation layer present (VK_LAYER_KHRONOS_validation), with synchronization
 *    validation on: no error or hazard reported (the test fails on any).
 *
 *   test_backend [device index]
 */
#include "rte/reference.h"
#include "rte/scheduler.h"
#include "rte/vk.h"
#include "../rte_test.h"
#include "xbrz_ref.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <functional>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define RTE_TEST_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(RTE_TEST_ASAN)
/* Under AddressSanitizer the loader's dlclose of the driver leaves lavapipe's (LLVM's) global
 * state unreachable, and LeakSanitizer reports it (112 bytes, frames in the unloaded library).
 * Keeping the driver mapped lets it see those globals; RTE's own allocations are still checked. */
extern "C" int dlclose(void *) { return 0; }
#endif

#define VK_OK(x) do { \
    const VkResult _r = (x); \
    if (_r != VK_SUCCESS) { \
        fprintf(stderr, "%s:%d: %s = %d\n", __FILE__, __LINE__, #x, (int)_r); \
        std::exit(2); \
    } \
} while (0)

namespace {

/* ---- the fake emulator's device ---- */

struct Emu {
    VkInstance inst = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties mem{};
    bool validation = false;
    /* two frames in flight, each with what was retired while it was recorded */
    struct Frame {
        VkCommandBuffer cb = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        bool submitted = false;
        std::vector<rte::vk::Retired> retired;
    } frames[2];
    unsigned cur = 0;
};

Emu E;
bool g_f16 = false;                     /* shaderFloat16 enabled on the device */
int g_validation_errors = 0;

/* what RTE asked for, and what it made and destroyed (by type) */
std::set<std::string> g_asked;
std::map<std::string, long> g_live;

VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT,
                                          const VkDebugUtilsMessengerCallbackDataEXT *d, void *)
{
    if (sev & (VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)) {
        fprintf(stderr, "validation: %s\n", d->pMessage);
        g_validation_errors++;
    }
    return VK_FALSE;
}

uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < E.mem.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (E.mem.memoryTypes[i].propertyFlags & want) == want) {
            return i;
        }
    }
    std::exit(2);
}

/* ---- the functions RTE gets: counting wrappers for its creations and destructions ---- */

PFN_vkCreateImage real_vkCreateImage;
PFN_vkDestroyImage real_vkDestroyImage;
PFN_vkCreateImageView real_vkCreateImageView;
PFN_vkDestroyImageView real_vkDestroyImageView;
PFN_vkCreateBuffer real_vkCreateBuffer;
PFN_vkDestroyBuffer real_vkDestroyBuffer;
PFN_vkAllocateMemory real_vkAllocateMemory;
PFN_vkFreeMemory real_vkFreeMemory;
PFN_vkCreateDescriptorPool real_vkCreateDescriptorPool;
PFN_vkDestroyDescriptorPool real_vkDestroyDescriptorPool;

VKAPI_ATTR VkResult VKAPI_CALL w_vkCreateImage(VkDevice d, const VkImageCreateInfo *i, const VkAllocationCallbacks *a,
                                               VkImage *o)
{
    const VkResult r = real_vkCreateImage(d, i, a, o);
    g_live["image"] += r == VK_SUCCESS;
    return r;
}
VKAPI_ATTR void VKAPI_CALL w_vkDestroyImage(VkDevice d, VkImage x, const VkAllocationCallbacks *a)
{
    g_live["image"] -= x != VK_NULL_HANDLE;
    real_vkDestroyImage(d, x, a);
}
VKAPI_ATTR VkResult VKAPI_CALL w_vkCreateImageView(VkDevice d, const VkImageViewCreateInfo *i,
                                                   const VkAllocationCallbacks *a, VkImageView *o)
{
    const VkResult r = real_vkCreateImageView(d, i, a, o);
    g_live["view"] += r == VK_SUCCESS;
    return r;
}
VKAPI_ATTR void VKAPI_CALL w_vkDestroyImageView(VkDevice d, VkImageView x, const VkAllocationCallbacks *a)
{
    g_live["view"] -= x != VK_NULL_HANDLE;
    real_vkDestroyImageView(d, x, a);
}
VKAPI_ATTR VkResult VKAPI_CALL w_vkCreateBuffer(VkDevice d, const VkBufferCreateInfo *i, const VkAllocationCallbacks *a,
                                                VkBuffer *o)
{
    const VkResult r = real_vkCreateBuffer(d, i, a, o);
    g_live["buffer"] += r == VK_SUCCESS;
    return r;
}
VKAPI_ATTR void VKAPI_CALL w_vkDestroyBuffer(VkDevice d, VkBuffer x, const VkAllocationCallbacks *a)
{
    g_live["buffer"] -= x != VK_NULL_HANDLE;
    real_vkDestroyBuffer(d, x, a);
}
VKAPI_ATTR VkResult VKAPI_CALL w_vkAllocateMemory(VkDevice d, const VkMemoryAllocateInfo *i,
                                                  const VkAllocationCallbacks *a, VkDeviceMemory *o)
{
    const VkResult r = real_vkAllocateMemory(d, i, a, o);
    g_live["memory"] += r == VK_SUCCESS;
    return r;
}
VKAPI_ATTR void VKAPI_CALL w_vkFreeMemory(VkDevice d, VkDeviceMemory x, const VkAllocationCallbacks *a)
{
    g_live["memory"] -= x != VK_NULL_HANDLE;
    real_vkFreeMemory(d, x, a);
}
VKAPI_ATTR VkResult VKAPI_CALL w_vkCreateDescriptorPool(VkDevice d, const VkDescriptorPoolCreateInfo *i,
                                                        const VkAllocationCallbacks *a, VkDescriptorPool *o)
{
    const VkResult r = real_vkCreateDescriptorPool(d, i, a, o);
    g_live["pool"] += r == VK_SUCCESS;
    return r;
}
VKAPI_ATTR void VKAPI_CALL w_vkDestroyDescriptorPool(VkDevice d, VkDescriptorPool x, const VkAllocationCallbacks *a)
{
    g_live["pool"] -= x != VK_NULL_HANDLE;
    real_vkDestroyDescriptorPool(d, x, a);
}

PFN_vkVoidFunction device_proc(void *, const char *name)
{
    g_asked.insert(name);
#define W(n) \
    if (!std::strcmp(name, #n)) { \
        return reinterpret_cast<PFN_vkVoidFunction>(w_##n); \
    }
    W(vkCreateImage) W(vkDestroyImage) W(vkCreateImageView) W(vkDestroyImageView) W(vkCreateBuffer)
    W(vkDestroyBuffer) W(vkAllocateMemory) W(vkFreeMemory) W(vkCreateDescriptorPool) W(vkDestroyDescriptorPool)
#undef W
    return vkGetDeviceProcAddr(E.dev, name);
}

/* the retire list: what the frame being recorded retired goes when its fence has signalled */
void retire(void *, const rte::vk::Retired *r)
{
    E.frames[E.cur].retired.push_back(*r);
}

void destroy_retired(std::vector<rte::vk::Retired> &v)
{
    for (const rte::vk::Retired &r : v) {
        if (r.view) {
            w_vkDestroyImageView(E.dev, r.view, nullptr);
        }
        if (r.image) {
            w_vkDestroyImage(E.dev, r.image, nullptr);
        }
        if (r.buffer) {
            w_vkDestroyBuffer(E.dev, r.buffer, nullptr);
        }
        if (r.memory) {
            w_vkFreeMemory(E.dev, r.memory, nullptr);
        }
        if (r.pool) {
            w_vkDestroyDescriptorPool(E.dev, r.pool, nullptr);
        }
    }
    v.clear();
}

std::vector<std::string> g_log;
void log_line(void *, const char *line)
{
    g_log.push_back(line);
    printf("  %s\n", line);
}

void init(int index)
{
    VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "rte-test-backend";
    app.apiVersion = VK_API_VERSION_1_1;
    uint32_t nl = 0;
    vkEnumerateInstanceLayerProperties(&nl, nullptr);
    std::vector<VkLayerProperties> layers(nl);
    vkEnumerateInstanceLayerProperties(&nl, layers.data());
    for (const VkLayerProperties &l : layers) {
        E.validation |= !std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation");
    }
    if (getenv("RTE_NO_VALIDATION")) {
        E.validation = false;
    }
    const char *layer = "VK_LAYER_KHRONOS_validation";
    const char *ext = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    /* synchronization validation, through VK_EXT_layer_settings (the layer's current way), with
     * the shaders' own accesses (their descriptors) taken into account: without the heuristic the
     * layer checks only commands' accesses and misses a compute pass's (a barrier between two
     * dispatches removed went unreported until it was on) */
    const VkBool32 on = VK_TRUE;
    const VkLayerSettingEXT settings[] = {
        { "VK_LAYER_KHRONOS_validation", "validate_sync", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &on },
        { "VK_LAYER_KHRONOS_validation", "syncval_shader_accesses_heuristic", VK_LAYER_SETTING_TYPE_BOOL32_EXT, 1, &on },
    };
    VkLayerSettingsCreateInfoEXT vf{ VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT };
    vf.settingCount = 2;
    vf.pSettings = settings;
    VkDebugUtilsMessengerCreateInfoEXT mi{ VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
    mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
    mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
    mi.pfnUserCallback = on_message;
    mi.pNext = &vf;
    VkInstanceCreateInfo ic{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ic.pApplicationInfo = &app;
    if (E.validation) {
        ic.enabledLayerCount = 1;
        ic.ppEnabledLayerNames = &layer;
        ic.enabledExtensionCount = 1;
        ic.ppEnabledExtensionNames = &ext;
        ic.pNext = &mi;
    }
    VK_OK(vkCreateInstance(&ic, nullptr, &E.inst));
    if (E.validation) {
        auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(E.inst, "vkCreateDebugUtilsMessengerEXT"));
        mi.pNext = nullptr;
        VK_OK(create(E.inst, &mi, nullptr, &E.messenger));
    }
    printf("test_backend: validation layer %s\n", E.validation ? "on (synchronization validation too)" : "not found: off");
    uint32_t n = 0;
    VK_OK(vkEnumeratePhysicalDevices(E.inst, &n, nullptr));
    std::vector<VkPhysicalDevice> devs(n);
    VK_OK(vkEnumeratePhysicalDevices(E.inst, &n, devs.data()));
    if ((uint32_t)index >= n) {
        fprintf(stderr, "test_backend: no Vulkan device %d\n", index);
        std::exit(77);
    }
    E.phys = devs[(size_t)index];
    vkGetPhysicalDeviceMemoryProperties(E.phys, &E.mem);
    uint32_t nf = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(E.phys, &nf, nullptr);
    std::vector<VkQueueFamilyProperties> fams(nf);
    vkGetPhysicalDeviceQueueFamilyProperties(E.phys, &nf, fams.data());
    E.family = nf;
    for (uint32_t i = 0; i < nf && E.family == nf; i++) {
        if ((fams[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
            (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
            E.family = i;               /* the emulators' one graphics queue */
        }
    }
    if (E.family == nf) {
        std::exit(77);
    }
    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qi{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qi.queueFamilyIndex = E.family;
    qi.queueCount = 1;
    qi.pQueuePriorities = &prio;
    /* shaderFloat16 where offered, as an emulator that wants FSRCNN in half precision enables it */
    VkPhysicalDeviceShaderFloat16Int8Features q16{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES };
    VkPhysicalDeviceFeatures2 q2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &q16 };
    vkGetPhysicalDeviceFeatures2(E.phys, &q2);
    g_f16 = q16.shaderFloat16 != VK_FALSE;
    VkPhysicalDeviceShaderFloat16Int8Features e16{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES };
    e16.shaderFloat16 = VK_TRUE;
    VkDeviceCreateInfo di{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    di.pNext = g_f16 ? &e16 : nullptr;
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    VK_OK(vkCreateDevice(E.phys, &di, nullptr, &E.dev));
    vkGetDeviceQueue(E.dev, E.family, 0, &E.queue);
#define R(n) real_##n = reinterpret_cast<PFN_##n>(vkGetDeviceProcAddr(E.dev, #n));
    R(vkCreateImage) R(vkDestroyImage) R(vkCreateImageView) R(vkDestroyImageView) R(vkCreateBuffer)
    R(vkDestroyBuffer) R(vkAllocateMemory) R(vkFreeMemory) R(vkCreateDescriptorPool) R(vkDestroyDescriptorPool)
#undef R
    VkCommandPoolCreateInfo pc{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pc.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pc.queueFamilyIndex = E.family;
    VK_OK(vkCreateCommandPool(E.dev, &pc, nullptr, &E.pool));
    for (auto &f : E.frames) {
        VkCommandBufferAllocateInfo ai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.commandPool = E.pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        VK_OK(vkAllocateCommandBuffers(E.dev, &ai, &f.cb));
        VkFenceCreateInfo fi{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        VK_OK(vkCreateFence(E.dev, &fi, nullptr, &f.fence));
    }
}

/* the emulator's frame: wait for this slot's last use, destroy what it retired, record */
VkCommandBuffer frame_begin()
{
    Emu::Frame &f = E.frames[E.cur];
    if (f.submitted) {
        VK_OK(vkWaitForFences(E.dev, 1, &f.fence, VK_TRUE, UINT64_MAX));
        VK_OK(vkResetFences(E.dev, 1, &f.fence));
        f.submitted = false;
    }
    destroy_retired(f.retired);
    VK_OK(vkResetCommandBuffer(f.cb, 0));
    VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_OK(vkBeginCommandBuffer(f.cb, &bi));
    return f.cb;
}

void frame_submit()
{
    Emu::Frame &f = E.frames[E.cur];
    VK_OK(vkEndCommandBuffer(f.cb));
    VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &f.cb;
    VK_OK(vkQueueSubmit(E.queue, 1, &si, f.fence));
    f.submitted = true;
    E.cur ^= 1;
}

void idle()
{
    VK_OK(vkQueueWaitIdle(E.queue));
    for (auto &f : E.frames) {
        if (f.submitted) {
            VK_OK(vkWaitForFences(E.dev, 1, &f.fence, VK_TRUE, UINT64_MAX));
            VK_OK(vkResetFences(E.dev, 1, &f.fence));
            f.submitted = false;
        }
        destroy_retired(f.retired);
    }
}

/* ---- the game's textures ---- */

struct Buf {
    VkBuffer b = VK_NULL_HANDLE;
    VkDeviceMemory m = VK_NULL_HANDLE;
    void *map = nullptr;
};

Buf host_buffer(VkDeviceSize size, VkBufferUsageFlags usage)
{
    Buf b;
    VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bi.size = size;
    bi.usage = usage;
    VK_OK(vkCreateBuffer(E.dev, &bi, nullptr, &b.b));
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(E.dev, b.b, &r);
    VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    ai.allocationSize = r.size;
    ai.memoryTypeIndex =
        mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK_OK(vkAllocateMemory(E.dev, &ai, nullptr, &b.m));
    VK_OK(vkBindBufferMemory(E.dev, b.b, b.m, 0));
    VK_OK(vkMapMemory(E.dev, b.m, 0, VK_WHOLE_SIZE, 0, &b.map));
    return b;
}

void free_buffer(Buf &b)
{
    vkDestroyBuffer(E.dev, b.b, nullptr);
    vkFreeMemory(E.dev, b.m, nullptr);
    b = Buf();
}

uint32_t side(uint32_t v, uint32_t l)
{
    return std::max(v >> l, 1u);
}

struct Tex {
    rte::Format fmt;
    uint32_t w, h, levels;
    uint8_t clamp;                          /* the samplers' clamp bits (touched) */
    std::vector<std::vector<uint8_t>> rgba; /* each level's texels as sampled (BC: decoded) */
    std::vector<std::vector<uint32_t>> words;   /* BC: each level's blocks */
    VkImage img = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
};

std::vector<uint8_t> pattern(uint32_t w, uint32_t h, unsigned kind)
{
    std::vector<uint8_t> s((size_t)w * h * 4);
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint8_t *q = &s[4 * ((size_t)y * w + x)];
            const uint64_t r = rt_rand();
            if (kind == 0) {
                std::memcpy(q, &r, 4);
            } else {
                const float dx = (float)x - (float)w / 2, dy = (float)y - (float)h / 2;
                const bool in = dx * dx + dy * dy < (float)(w * h) / 6;
                q[0] = (uint8_t)(x * 255 / std::max(w - 1, 1u));
                q[1] = (uint8_t)(y * 255 / std::max(h - 1, 1u));
                q[2] = (uint8_t)(r & 63);
                q[3] = in ? 255 : (uint8_t)(r >> 8 & 15);
            }
        }
    }
    return s;
}

/* the texture, made and uploaded as the emulator would (SHADER_READ_ONLY afterwards) */
void make_tex(Tex &t, unsigned kind)
{
    const VkFormat fmt = rte::vk::vk_format(t.fmt);
    const unsigned bc = t.fmt == rte::Format::BC1 ? 1 : t.fmt == rte::Format::BC3 ? 3 : 0;
    VkDeviceSize total = 0;
    std::vector<VkDeviceSize> off(t.levels);
    for (uint32_t l = 0; l < t.levels; l++) {
        const uint32_t lw = side(t.w, l), lh = side(t.h, l);
        std::vector<uint8_t> px = pattern(lw, lh, kind);
        if (bc) {
            std::vector<uint32_t> wd(rte::bc_words(bc, lw, lh));
            rte::bc_encode(bc, px.data(), lw, lh, wd.data());
            rte::bc_decode(bc, wd.data(), lw, lh, px.data());
            t.words.push_back(wd);
        }
        t.rgba.push_back(px);
        off[l] = total;
        total += bc ? t.words[l].size() * 4 : px.size();
    }
    VkImageCreateInfo ii{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = fmt;
    ii.extent = { t.w, t.h, 1 };
    ii.mipLevels = t.levels;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VK_OK(vkCreateImage(E.dev, &ii, nullptr, &t.img));
    VkMemoryRequirements r;
    vkGetImageMemoryRequirements(E.dev, t.img, &r);
    VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    ai.allocationSize = r.size;
    ai.memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VK_OK(vkAllocateMemory(E.dev, &ai, nullptr, &t.mem));
    VK_OK(vkBindImageMemory(E.dev, t.img, t.mem, 0));
    VkImageViewCreateInfo vi{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = t.img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, t.levels, 0, 1 };
    VK_OK(vkCreateImageView(E.dev, &vi, nullptr, &t.view));
    Buf st = host_buffer(total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    for (uint32_t l = 0; l < t.levels; l++) {
        if (bc) {
            std::memcpy((uint8_t *)st.map + off[l], t.words[l].data(), t.words[l].size() * 4);
        } else {
            std::memcpy((uint8_t *)st.map + off[l], t.rgba[l].data(), t.rgba[l].size());
        }
    }
    VkCommandBuffer cb = frame_begin();
    VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t.img;
    b.subresourceRange = vi.subresourceRange;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
                         1, &b);
    for (uint32_t l = 0; l < t.levels; l++) {
        VkBufferImageCopy c{};
        c.bufferOffset = off[l];
        c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1 };
        c.imageExtent = { side(t.w, l), side(t.h, l), 1 };
        vkCmdCopyBufferToImage(cb, st.b, t.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    }
    /* as an emulator does: ready for its fragment shaders (RTE's own barrier covers compute) */
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
    frame_submit();
    idle();
    free_buffer(st);
}

void free_tex(Tex &t)
{
    vkDestroyImageView(E.dev, t.view, nullptr);
    vkDestroyImage(E.dev, t.img, nullptr);
    vkFreeMemory(E.dev, t.mem, nullptr);
}

/* ---- reading an entry's image back (the emulator's later commands: a copy after RTE's work) ---- */

/* each level's bytes (RGBA8 texels, or BC words as bytes) */
std::vector<std::vector<uint8_t>> read_back(const rte::vk::EntryImage &e, uint32_t w, uint32_t h, uint32_t levels)
{
    const unsigned bc = e.fmt == rte::Format::BC1 ? 1 : e.fmt == rte::Format::BC2 ? 2 : e.fmt == rte::Format::BC3 ? 3 : 0;
    std::vector<VkDeviceSize> off(levels), size(levels);
    VkDeviceSize total = 0;
    for (uint32_t l = 0; l < levels; l++) {
        size[l] = bc ? rte::bc_words(bc, side(w, l), side(h, l)) * 4 : (VkDeviceSize)side(w, l) * side(h, l) * 4;
        off[l] = total;
        total += (size[l] + 15) / 16 * 16;
    }
    Buf rb = host_buffer(total, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VkCommandBuffer cb = frame_begin();
    VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.srcAccessMask = 0;
    b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = e.image;
    b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1 };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
    for (uint32_t l = 0; l < levels; l++) {
        VkBufferImageCopy c{};
        c.bufferOffset = off[l];
        c.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1 };
        c.imageExtent = { side(w, l), side(h, l), 1 };
        vkCmdCopyImageToBuffer(cb, e.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.b, 1, &c);
    }
    b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
    VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0,
                         nullptr);
    frame_submit();
    idle();
    std::vector<std::vector<uint8_t>> out(levels);
    for (uint32_t l = 0; l < levels; l++) {
        out[l].resize(size[l]);
        std::memcpy(out[l].data(), (uint8_t *)rb.map + off[l], size[l]);
    }
    free_buffer(rb);
    return out;
}

/* ---- the scenarios ---- */

struct Hooks {
    std::vector<Tex> *tex;
    unsigned made = 0, evicted = 0;
};

bool h_source(void *u, uint32_t id, rte::vk::Source *s)
{
    const Tex &t = (*static_cast<Hooks *>(u)->tex)[id];
    *s = rte::vk::Source{ t.img, t.view, rte::vk::vk_format(t.fmt), t.w, t.h, t.levels,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    return true;
}

void h_made(void *u, uint32_t, const rte::vk::EntryImage &)
{
    static_cast<Hooks *>(u)->made++;
}

void h_evicted(void *u, uint32_t)
{
    static_cast<Hooks *>(u)->evicted++;
}

struct Diff {
    uint64_t bytes = 0, differ = 0;
    int worst = 0;
    /* colour times alpha, and alpha: what a blend shows (half precision moves the stored colour of
     * texels at alpha near 0 much, their blend not at all) */
    void addPremul(const uint8_t *a, const uint8_t *b, size_t n)
    {
        for (size_t i = 0; i + 3 < n; i += 4) {
            for (unsigned c = 0; c < 4; c++) {
                const int ga = c == 3 ? a[i + 3] * 255 : a[i + c] * a[i + 3];
                const int rb = c == 3 ? b[i + 3] * 255 : b[i + c] * b[i + 3];
                const int d = (std::abs(ga - rb) + 127) / 255;
                bytes++;
                differ += d != 0;
                worst = std::max(worst, d);
            }
        }
    }
    void add(const uint8_t *a, const uint8_t *b, size_t n)
    {
        for (size_t i = 0; i < n; i++) {
            const int d = std::abs((int)a[i] - (int)b[i]);
            bytes++;
            differ += d != 0;
            worst = std::max(worst, d);
        }
    }
};

void reference(rte::Algo a, const uint8_t *src, uint32_t w, uint32_t h, unsigned f, unsigned wrap, float stops,
               uint8_t *dst)
{
    switch (a) {
    case rte::Algo::Lanczos3: rte::lanczos3_scale(src, w, h, f, wrap, dst); break;
    case rte::Algo::Easu: rte::easu(src, w, h, f, wrap, dst); break;
    case rte::Algo::EasuRcas: rte::easu_rcas(src, w, h, f, wrap, std::exp2(-stops), dst); break;
    case rte::Algo::Fsrcnn: rte::fsrcnn(src, w, h, f, wrap, dst); break;
    case rte::Algo::Esr: rte::esr(src, w, h, f, wrap, dst); break;
    case rte::Algo::Xbrz: xbrz_ref(src, w, h, f, wrap, dst); break;
    default: rte::edge_lanczos2(src, w, h, f, wrap, dst); break;
    }
}

const char *algo_name(rte::Algo a)
{
    return a == rte::Algo::Lanczos3   ? "lanczos3"
           : a == rte::Algo::Easu     ? "easu"
           : a == rte::Algo::EasuRcas ? "easu-rcas"
           : a == rte::Algo::Fsrcnn   ? "fsrcnn"
           : a == rte::Algo::Esr      ? "esr"
           : a == rte::Algo::Xbrz     ? "xbrz"
                                      : "edge-lanczos2";
}

/* fsrcnn's largest difference a byte (test_gpu measures it on every image; RTE_GPU_TOL_FSRCNN), and
 * in half precision colour times alpha's (RTE_GPU_TOL_FSRCNN16); esr's colour times alpha's too (its
 * activations are half precision: a texel of little alpha, unpremultiplied, moves by more; measured
 * on lavapipe, Mesa main 2026-12-12: largest 1, in 2% of the bytes) */
constexpr int kFsrcnnTol = 1, kFsrcnn16Tol = 3, kEsrTol = 1;

/* spread: Config::spread (fsrcnn, esr): the edge filter's images first, the filter's in their
 * place over later frames (esr's network in steps), which must end as the same images */
void scenario(rte::Algo algo, unsigned factor, bool f16 = false, bool spread = false)
{
    rte::Config c;
    c.factor = factor;
    c.algo = algo;
    c.spread = spread;
    c.spreadMs = 8.0f;
    c.stableFrames = 3;
    c.sharpnessStops = 1.0f;
    std::vector<Tex> tex = {
        { rte::Format::RGBA8, 24, 20, 3, 0, {}, {} },   /* wraps: levels as the game's */
        { rte::Format::RGBA8, 33, 17, 1, 3, {}, {} },   /* clamped, one level */
        { rte::Format::BC1, 32, 32, 3, 0, {}, {} },
        { rte::Format::BC3, 16, 24, 2, 1, {}, {} },
    };
    for (size_t i = 0; i < tex.size(); i++) {
        make_tex(tex[i], (unsigned)i & 1);
    }
    rte::TextureScheduler sch(c, (uint32_t)tex.size());
    rte::vk::Host h;
    h.getInstanceProcAddr = vkGetInstanceProcAddr;
    h.instance = E.inst;
    h.physicalDevice = E.phys;
    h.device = E.dev;
    h.queueFamily = E.family;
    h.deviceProc = device_proc;
    h.retire = retire;
    h.log = (algo == rte::Algo::EdgeLanczos2 && factor == 2) || (f16 && factor == 2) ? log_line : nullptr;
    h.float16 = f16;
    std::string why;
    auto be = rte::vk::Backend::create(h, c.entries, c.sharpnessStops, &why);
    if (!be) {
        fprintf(stderr, "test_backend: no backend: %s\n", why.c_str());
        std::exit(1);
    }
    if (h.log) {
        be->logCaps();
    }
    rte::vk::Backend::prepare(c.algo);
    Hooks hk{ &tex };
    for (uint32_t i = 0; i < tex.size(); i++) {
        rte::TextureDesc d;
        d.w = tex[i].w;
        d.h = tex[i].h;
        d.levels = tex[i].levels;
        d.fmt = tex[i].fmt;
        sch.defined(i, 0x1000u + i, d);
    }
    /* the frames: every texture sampled each frame, until all are made (spread: and upgraded) */
    for (int frame = 0; frame < (spread ? 2000 : 12) && (!spread || sch.stats().upgraded < tex.size()); frame++) {
        VkCommandBuffer cb = frame_begin();
        for (uint32_t i = 0; i < tex.size(); i++) {
            sch.touched(i, tex[i].clamp);
        }
        rte::vk::BackendExecutor::Hooks xh;
        xh.source = h_source;
        xh.made = h_made;
        xh.evicted = h_evicted;
        xh.user = &hk;
        rte::vk::BackendExecutor x(*be, cb, xh);
        sch.frameEnd(x);
        be->finishFrame(cb);
        frame_submit();
    }
    idle();
    const unsigned images = spread ? 2u * (unsigned)tex.size() : (unsigned)tex.size();
    if (spread) {
        printf("test_backend: %s %ux spread: %u upgraded (%u networks begun, %u let go), %u frames\n",
               algo_name(algo), factor, sch.stats().upgraded, sch.stats().netBegun, sch.stats().netCancelled,
               (unsigned)sch.frame());
        RT_EQ(sch.stats().upgraded, tex.size());
        RT_EQ(sch.stats().upFailed, 0u);
        RT_EQ(hk.evicted, tex.size());          /* every edge-filter image given up */
    }
    RT_EQ(hk.made, images);
    /* the GPU statistics: the ring's frames read (the GPU is idle), every image counted, the
     * filter's cost a texel learnt (only one filter ran) */
    if (be->caps().timestampBits) {
        for (int k = 0; k < 8; k++) {
            be->finishFrame(VK_NULL_HANDLE);
        }
        const rte::vk::Backend::GpuStats gs = be->gpuStats(true);
        printf("test_backend: %s %ux: GPU statistics: %u frames measured, %llu images, %.2f Mpx, %.3f ms "
               "(the longest %.3f), %.3f ns a texel\n", algo_name(algo), factor, gs.frames,
               (unsigned long long)gs.jobs, (double)gs.px / 1.0e6, gs.msSum, gs.msMax,
               gs.nsPerPx[(unsigned)algo]);
        RT_EQ(gs.jobs, (uint64_t)images);
        RT_CHECK(gs.px > 0 && gs.msSum > 0.0 && gs.msMax <= gs.msSum);
        if (gs.px < rte::vk::Backend::kLearnPx) {
            RT_CHECK(gs.nsPerPx[(unsigned)algo] < 0.0);    /* learnt only from sums of kLearnPx texels */
        }
        RT_EQ(be->gpuStats(false).frames, 0u);
    }

    /* each image against its reference */
    Diff filt, halved, bcw;
    double bc_err_gpu = 0.0, bc_err_ref = 0.0;   /* half precision: the BC blocks against the texels */
    uint64_t copied_bad = 0, bc_blocks = 0;
    for (uint32_t i = 0; i < tex.size(); i++) {
        const Tex &t = tex[i];
        const int e = sch.touched(i, t.clamp);
        RT_CHECK(e >= 0);
        if (e < 0) {
            continue;
        }
        const rte::vk::EntryImage *img = be->entry((uint32_t)e);
        RT_CHECK(img != nullptr);
        const rte::TextureState &st = sch.state(i);
        (void)st;
        /* 6x: every level made (level 0 and its halvings), none of the game's, always RGBA8 */
        const bool exact = factor != 6;
        const uint32_t f = img->factor, n = img->levels, s = exact ? img->shift : n;
        RT_EQ(f, factor);
        RT_CHECK(!exact || (1u << img->shift) == factor);
        RT_EQ(n, exact ? img->shift + t.levels : 3u);
        const uint32_t W = t.w * f, H = t.h * f;
        const unsigned wrap = ~(unsigned)t.clamp & 3u;
        const auto back = read_back(*img, W, H, n);
        const unsigned bc = !exact ? 0 : t.fmt == rte::Format::BC1 ? 1 : t.fmt == rte::Format::BC3 ? 3 : 0;
        if (!bc) {
            /* (a BC source at 6x: its texels are the driver's decoding, which need not be
             * rte::bc_decode's, so only its levels' halvings are compared) */
            if (t.fmt == rte::Format::RGBA8) {
                std::vector<uint8_t> ref((size_t)W * H * 4);
                reference(algo, t.rgba[0].data(), t.w, t.h, f, wrap, c.sharpnessStops, ref.data());
                if (f16 || algo == rte::Algo::Esr) {
                    filt.addPremul(back[0].data(), ref.data(), ref.size());
                } else {
                    filt.add(back[0].data(), ref.data(), ref.size());
                }
            }
            for (uint32_t l = 1; l < s; l++) {  /* halved: the 2 x 2 average of the level above */
                const uint32_t pw = side(W, l - 1), lw = side(W, l), lh = side(H, l);
                if ((pw & 1) || (side(H, l - 1) & 1)) {
                    continue;                   /* an odd level above (6x: 99 -> 49): a linear
                                                   blit, not a 2 x 2 average */
                }
                std::vector<uint8_t> avg((size_t)lw * lh * 4);
                for (uint32_t y = 0; y < lh; y++) {
                    for (uint32_t x = 0; x < lw; x++) {
                        for (int k = 0; k < 4; k++) {
                            const auto at = [&](uint32_t xx, uint32_t yy) {
                                return (int)back[l - 1][4 * ((size_t)yy * pw + xx) + (size_t)k];
                            };
                            avg[4 * ((size_t)y * lw + x) + (size_t)k] =
                                (uint8_t)((at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) +
                                           at(2 * x + 1, 2 * y + 1) + 2) / 4);
                        }
                    }
                }
                halved.add(back[l].data(), avg.data(), avg.size());
            }
            for (uint32_t j = 0; exact && j < t.levels; j++) {
                copied_bad += back[s + j] != t.rgba[j];
            }
        } else {
            for (uint32_t l = 0; l < s; l++) {
                const uint32_t lw = side(W, l), lh = side(H, l);
                std::vector<uint8_t> ref((size_t)lw * lh * 4);
                reference(algo, t.rgba[0].data(), t.w, t.h, f >> l, wrap, c.sharpnessStops, ref.data());
                std::vector<uint32_t> wd(rte::bc_words(bc, lw, lh));
                rte::bc_encode(bc, ref.data(), lw, lh, wd.data());
                /* the blocks: the same words wherever the filter gave the same texels; the
                 * decoded texels within the filter's own tolerance otherwise */
                const uint32_t *gw = reinterpret_cast<const uint32_t *>(back[l].data());
                const size_t per = bc == 1 ? 2 : 4;
                for (size_t b = 0; b < wd.size() / per; b++) {
                    bc_blocks++;
                    bcw.bytes++;
                    bcw.differ += std::memcmp(&wd[b * per], &gw[b * per], per * 4) != 0;
                }
                std::vector<uint8_t> gd(ref.size()), rd(ref.size());
                rte::bc_decode(bc, gw, lw, lh, gd.data());
                rte::bc_decode(bc, wd.data(), lw, lh, rd.data());
                Diff dd;
                if (f16 || algo == rte::Algo::Esr) {
                    /* half precision: the GPU's blocks as close to the 32-bit texels as the
                     * reference's own blocks (two encodings of texels a level apart may pick other
                     * endpoints: compared with each other, they differ by the encoding's error) */
                    double ge = 0.0, re = 0.0;
                    for (size_t i = 0; i < gd.size(); i++) {
                        ge += std::abs((int)gd[i] - (int)ref[i]);
                        re += std::abs((int)rd[i] - (int)ref[i]);
                    }
                    bc_err_gpu += ge;
                    bc_err_ref += re;
                } else {
                    dd.add(gd.data(), rd.data(), gd.size());
                }
                bcw.worst = std::max(bcw.worst, dd.worst);
            }
            for (uint32_t j = 0; j < t.levels; j++) {
                copied_bad += std::memcmp(back[s + j].data(), t.words[j].data(), t.words[j].size() * 4) != 0;
            }
        }
    }
    printf("test_backend: %-13s %ux: filter %llu bytes, %llu differ, largest %d; halved largest %d; "
           "BC %llu blocks, %llu differ (decoded: largest %d); game levels copied wrong: %llu; GPU %.3f ms\n",
           f16 ? "fsrcnn16 (xa)" : algo_name(algo), factor, (unsigned long long)filt.bytes, (unsigned long long)filt.differ, filt.worst,
           halved.worst, (unsigned long long)bc_blocks, (unsigned long long)bcw.differ, bcw.worst,
           (unsigned long long)copied_bad, be->gpuMs());
    if (algo == rte::Algo::Xbrz) {
        /* xBRZ in 32-bit float against its double (test_gpu): a near tie may go the other way, and
         * that texel takes another colour */
        RT_CHECK(filt.differ * 1000 < filt.bytes);
    } else {
        RT_CHECK(filt.worst <= (f16 ? kFsrcnn16Tol : algo == rte::Algo::Fsrcnn ? kFsrcnnTol : algo == rte::Algo::Esr ? kEsrTol : 1));
        RT_CHECK(filt.differ * (f16 ? 4 : algo == rte::Algo::Esr ? 20 : 100) < filt.bytes);
    }
    RT_CHECK(!f16 || be->caps().fsrcnn16);
    RT_CHECK(halved.worst <= 1);
    RT_EQ(copied_bad, 0);
    /* at most 2% of blocks (a filter byte off by 1); in half precision, with more texels off by 1 or
     * 2, a third (measured: 35% at 2x, 31% at 4x) */
    RT_CHECK(bcw.differ * (f16 || algo == rte::Algo::Esr ? 2 : 50) <= bcw.bytes);
    RT_CHECK(bcw.worst <= 32);                  /* and those only by a palette step */
    if ((f16 || algo == rte::Algo::Esr) && bc_err_ref > 0.0) { /* (the encodings' mean error: within 5%) */
        printf("test_backend: %s %ux: BC blocks' error against the texels: %.4f, the reference's %.4f\n",
               f16 ? "fsrcnn16 (xa)" : algo_name(algo), factor, bc_err_gpu / (double)bcw.bytes, bc_err_ref / (double)bcw.bytes);
        RT_CHECK(bc_err_gpu <= bc_err_ref * 1.05);
    }

    be.reset();
    for (Tex &t : tex) {
        free_tex(t);
    }
}

/* eviction, by the budget (as OGBox's hle_texup_room: a full entry table only waits): three
 * images of 2048 x 2048 (with their levels, 21 MiB each) fill the 64 MiB budget; the first no
 * longer sampled, a fourth makes it go, and its texture samples its own again */
void eviction()
{
    rte::Config c;
    c.factor = 4;
    c.stableFrames = 1;
    c.budget = 64ull << 20;
    c.algo = rte::Algo::Lanczos3;
    std::vector<Tex> tex(4, Tex{ rte::Format::RGBA8, 512, 512, 1, 3, {}, {} });
    for (Tex &t : tex) {
        make_tex(t, 1);
    }
    rte::TextureScheduler sch(c, 4);
    rte::vk::Host h;
    h.getInstanceProcAddr = vkGetInstanceProcAddr;
    h.instance = E.inst;
    h.physicalDevice = E.phys;
    h.device = E.dev;
    h.queueFamily = E.family;
    h.deviceProc = device_proc;
    h.retire = retire;
    std::string why;
    auto be = rte::vk::Backend::create(h, c.entries, c.sharpnessStops, &why);
    Hooks hk{ &tex };
    for (uint32_t i = 0; i < 4; i++) {
        rte::TextureDesc d;
        d.w = d.h = 512;
        sch.defined(i, 0x3000u + i, d);
    }
    for (int frame = 0; frame < 10; frame++) {
        VkCommandBuffer cb = frame_begin();
        for (uint32_t i = 0; i < 4; i++) {
            if (frame < 5 ? i < 3 : i > 0) {
                sch.touched(i, 3);
            }
        }
        rte::vk::BackendExecutor::Hooks xh;
        xh.source = h_source;
        xh.made = h_made;
        xh.evicted = h_evicted;
        xh.user = &hk;
        rte::vk::BackendExecutor x(*be, cb, xh);
        sch.frameEnd(x);
        be->finishFrame(cb);
        frame_submit();
    }
    idle();
    printf("test_backend: eviction: %u made, %u evicted, %.1f MiB held\n", hk.made, hk.evicted,
           (double)be->bytesHeld() / 1048576.0);
    RT_EQ(hk.made, 4);
    RT_EQ(hk.evicted, 1);
    RT_CHECK(sch.touched(0, 3) < 0);
    for (uint32_t i = 1; i < 4; i++) {
        RT_CHECK(sch.touched(i, 3) >= 0);
    }
    RT_CHECK(be->bytesHeld() <= c.budget);
    be.reset();
    for (Tex &t : tex) {
        free_tex(t);
    }
}

/* Esr in steps (netBegin, netStep, make with the network): the same image as in one recording,
 * byte for byte; a network used up once made; a cancelled one let go; the cost of a layer learnt
 * from the frames that only stepped */
void esr_steps()
{
    Tex t{ rte::Format::RGBA8, 24, 20, 1, 0, {}, {} };
    make_tex(t, 0);
    rte::vk::Host h;
    h.getInstanceProcAddr = vkGetInstanceProcAddr;
    h.instance = E.inst;
    h.physicalDevice = E.phys;
    h.device = E.dev;
    h.queueFamily = E.family;
    h.deviceProc = device_proc;
    h.retire = retire;
    std::string why;
    auto be = rte::vk::Backend::create(h, 4, 1.0f, &why);
    RT_CHECK(be != nullptr);
    if (!be || !be->caps().esr) {
        printf("test_backend: esr in steps skipped: %s\n", be ? "no Caps::esr" : why.c_str());
        free_tex(t);
        return;
    }
    const rte::vk::Source src{ t.img, t.view, VK_FORMAT_R8G8B8A8_UNORM, t.w, t.h, 1,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    rte::Job job;
    job.wrap = 3;
    job.plan.factor = 4;
    job.plan.shift = 2;
    job.plan.w = t.w * 4;
    job.plan.h = t.h * 4;
    job.plan.levels = 3;
    job.plan.bytes = 4ull * job.plan.w * job.plan.h * 4 / 3;
    job.plan.fmt = rte::Format::RGBA8;
    job.plan.algo = rte::Algo::Esr;
    const auto frame = [&](const std::function<void(VkCommandBuffer)> &work) {
        VkCommandBuffer cb = frame_begin();
        work(cb);
        be->finishFrame(cb);
        frame_submit();
    };
    frame([&](VkCommandBuffer cb) {     /* entry 0: in one recording */
        job.entry = 0;
        RT_CHECK(be->make(cb, job, src));
    });
    uint32_t net = 0, left = 0, steps = 0;
    frame([&](VkCommandBuffer cb) { net = be->netBegin(cb, src, job.wrap); });
    RT_CHECK(net != 0);
    job.entry = 1;
    frame([&](VkCommandBuffer cb) { RT_CHECK(!be->make(cb, job, src, net)); });    /* not finished yet */
    do {
        frame([&](VkCommandBuffer cb) { left = be->netStep(cb, net, 5); });
        steps++;
    } while (left && steps < 20);
    RT_EQ(steps, 7u);                   /* 32 layers, 5 a frame */
    frame([&](VkCommandBuffer cb) {     /* entry 1: from the network */
        RT_CHECK(be->make(cb, job, src, net));
        job.entry = 2;
        RT_CHECK(!be->make(cb, job, src, net));      /* used up */
    });
    uint32_t net2 = 0;
    frame([&](VkCommandBuffer cb) {
        net2 = be->netBegin(cb, src, job.wrap);
        RT_EQ(be->netStep(cb, net2, 3), 29u);
    });
    be->netCancel(net2);
    RT_EQ(be->netStep(VK_NULL_HANDLE, net2, 1), 0u);
    idle();                             /* (cancelled between frames: retired into the next frame's slot) */
    /* in row bands (Caps::esrBands): about 3 bands a frame, the last layer only with the source */
    uint32_t net3 = 0, bandFrames = 0;
    uint64_t bandUnits = 0;
    const uint32_t rowsAll = (t.h + 7) / 8;
    if (be->caps().esrBands) {
        net3 = be->netOpen(src, job.wrap);   /* nothing recorded: the first layer in bands too */
        RT_CHECK(net3 != 0);
        /* the first layer waits for the source */
        frame([&](VkCommandBuffer cb) { RT_EQ(be->netWork(cb, net3, 3ull * t.w * 8, nullptr), 34u); });
        left = 34;
        while (left > 33 && bandFrames < 400) {
            frame([&](VkCommandBuffer cb) { left = be->netWork(cb, net3, 3ull * t.w * 8, &src); });
            bandFrames++;
        }
        while (left > 1 && bandFrames < 400) {
            frame([&](VkCommandBuffer cb) { left = be->netWork(cb, net3, 3ull * t.w * 8, nullptr); });
            bandFrames++;
        }
        RT_EQ(left, 1u);                /* the body done; the last layer waits for the source */
        frame([&](VkCommandBuffer cb) { RT_EQ(be->netWork(cb, net3, 3ull * t.w * 8, nullptr), 1u); });
        while (left && bandFrames < 800) {
            frame([&](VkCommandBuffer cb) { left = be->netWork(cb, net3, 3ull * t.w * 8, &src); });
            bandFrames++;
        }
        RT_EQ(left, 0u);
        printf("test_backend: esr in bands: %u rows of workgroups, %u frames\n", rowsAll, bandFrames);
        bandUnits = 34ull * rowsAll * 8 * t.w;
        RT_CHECK(bandFrames >= (34u * rowsAll + 2) / 3 && bandFrames <= 34u * ((rowsAll + 2) / 3));
        job.entry = 3;
        frame([&](VkCommandBuffer cb) { RT_CHECK(be->make(cb, job, src, net3)); });
    } else {
        printf("test_backend: esr in bands skipped: no vkCmdDispatchBase\n");
    }
    idle();
    const rte::vk::EntryImage *a = be->entry(0), *b = be->entry(1);
    RT_CHECK(a && b && !be->entry(2));
    if (a && b) {
        const auto ba = read_back(*a, job.plan.w, job.plan.h, 1), bb = read_back(*b, job.plan.w, job.plan.h, 1);
        RT_CHECK(ba[0] == bb[0]);
        std::vector<uint8_t> ref((size_t)job.plan.w * job.plan.h * 4);
        rte::esr(t.rgba[0].data(), t.w, t.h, 4, job.wrap, ref.data());
        Diff d;
        d.addPremul(bb[0].data(), ref.data(), ref.size());
        printf("test_backend: esr in %u steps: the same bytes as in one recording: %s; against the reference: "
               "largest %d (colour times alpha)\n", steps, ba[0] == bb[0] ? "yes" : "no", d.worst);
        RT_CHECK(d.worst <= kEsrTol);
        const rte::vk::EntryImage *c3 = be->entry(3);
        if (be->caps().esrBands) {
            RT_CHECK(c3 != nullptr);
            if (c3) {
                const auto bc3 = read_back(*c3, job.plan.w, job.plan.h, 1);
                printf("test_backend: esr in %u frames of row bands: the same bytes as in one recording: %s\n",
                       bandFrames, bc3[0] == ba[0] ? "yes" : "no");
                RT_CHECK(bc3[0] == ba[0]);
            }
        }
    }
    if (be->caps().timestampBits) {
        for (int k = 0; k < 8; k++) {
            be->finishFrame(VK_NULL_HANDLE);
        }
        const rte::vk::Backend::GpuStats gs = be->gpuStats(true);
        printf("test_backend: esr in steps: %llu layer texels, %.1f ns a layer and source texel\n",
               (unsigned long long)gs.netUnits, gs.nsPerNetUnit);
        RT_EQ(gs.netUnits, (uint64_t)t.w * t.h * (33 + 33 + 4) + bandUnits);
        /* learnt only from steps of 256 Ki layer texels and more (5 layers here) */
        RT_CHECK(gs.netUnits < rte::vk::Backend::kLearnUnits && gs.nsPerNetUnit < 0.0);
        /* learnt from the sum of many small frames: whole networks of 24 x 20, 16320 layer texels
         * a frame (with the bands' above, kLearnUnits in about 61) */
        std::vector<uint32_t> nets;
        double before = -1.0;
        for (unsigned k = 0; k < 70; k++) {
            frame([&](VkCommandBuffer cb) {
                const uint32_t q = be->netOpen(src, job.wrap);
                RT_CHECK(q != 0);
                RT_EQ(be->netWork(cb, q, 1u << 30, &src), 0u);
                nets.push_back(q);
            });
            if (k == 40) {
                for (int i = 0; i < 8; i++) {
                    be->finishFrame(VK_NULL_HANDLE);
                }
                before = be->gpuStats(false).nsPerNetUnit;
            }
        }
        for (int i = 0; i < 8; i++) {
            be->finishFrame(VK_NULL_HANDLE);
        }
        const double after = be->gpuStats(false).nsPerNetUnit;
        printf("test_backend: esr's cost from sums of small steps: not learnt after 41 frames (%.1f), learnt "
               "after 70: %.1f ns a layer and source texel\n", before, after);
        RT_CHECK(before < 0.0 && after > 0.0);
        for (uint32_t q : nets) {
            be->netCancel(q);
        }
        idle();
    }
    be.reset();
    free_tex(t);
}


/* A large image's level 0 in row bands over frames (partOpen, partWork, make with the part): the
 * same image as in one recording, every level, byte for byte, for each one-pass filter; a part
 * refused another source, used up once made, and one cancelled let go */
void parts()
{
    Tex t{ rte::Format::RGBA8, 40, 36, 1, 0, {}, {} };
    make_tex(t, 0);
    rte::vk::Host h;
    h.getInstanceProcAddr = vkGetInstanceProcAddr;
    h.instance = E.inst;
    h.physicalDevice = E.phys;
    h.device = E.dev;
    h.queueFamily = E.family;
    h.deviceProc = device_proc;
    h.retire = retire;
    std::string why;
    auto be = rte::vk::Backend::create(h, 8, 1.0f, &why);
    RT_CHECK(be != nullptr);
    if (!be || !be->caps().esrBands) {
        printf("test_backend: images in bands skipped: %s\n", be ? "no vkCmdDispatchBase" : why.c_str());
        free_tex(t);
        return;
    }
    const rte::vk::Source src{ t.img, t.view, VK_FORMAT_R8G8B8A8_UNORM, t.w, t.h, 1,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    const auto frame = [&](const std::function<void(VkCommandBuffer)> &work) {
        VkCommandBuffer cb = frame_begin();
        work(cb);
        be->finishFrame(cb);
        frame_submit();
    };
    unsigned k = 0;
    for (rte::Algo a : { rte::Algo::EdgeLanczos2, rte::Algo::Lanczos3, rte::Algo::Easu, rte::Algo::Xbrz }) {
        rte::Job job;
        job.wrap = 1;
        job.plan.factor = 4;
        job.plan.shift = 2;
        job.plan.w = t.w * 4;
        job.plan.h = t.h * 4;
        job.plan.levels = 3;
        job.plan.bytes = 4ull * job.plan.w * job.plan.h * 4 / 3;
        job.plan.fmt = rte::Format::RGBA8;
        job.plan.algo = a;
        job.entry = 2 * k;
        frame([&](VkCommandBuffer cb) { RT_CHECK(be->make(cb, job, src)); });
        const uint32_t part = be->partOpen(job, src);
        RT_CHECK(part != 0);
        const uint32_t rowsAll = (job.plan.h + 7) / 8;
        uint32_t left = rowsAll, frames = 0;
        job.entry = 2 * k + 1;
        frame([&](VkCommandBuffer cb) { RT_CHECK(!be->make(cb, job, src, 0, part)); });    /* not made yet */
        const rte::vk::Source other{ t.img, t.view, VK_FORMAT_R8G8B8A8_UNORM, t.w, t.h - 1, 1,
                                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        frame([&](VkCommandBuffer cb) { RT_EQ(be->partWork(cb, part, other, 1), rte::kPartFailed); });
        while (left && frames < 100) {  /* about 4 rows of workgroups a frame */
            frame([&](VkCommandBuffer cb) { left = be->partWork(cb, part, src, 4ull * 8 * job.plan.w); });
            frames++;
        }
        RT_EQ(left, 0u);
        RT_EQ(frames, (rowsAll + 3) / 4);
        frame([&](VkCommandBuffer cb) {
            RT_CHECK(be->make(cb, job, src, 0, part));
            job.entry = 7;
            RT_CHECK(!be->make(cb, job, src, 0, part));     /* used up */
        });
        idle();
        const rte::vk::EntryImage *wa = be->entry(2 * k), *pa = be->entry(2 * k + 1);
        RT_CHECK(wa && pa && !be->entry(7));
        if (wa && pa) {
            const auto bw = read_back(*wa, job.plan.w, job.plan.h, 3), bp = read_back(*pa, job.plan.w, job.plan.h, 3);
            const bool same = bw == bp;
            printf("test_backend: %s 4x in %u frames of row bands: every level the same bytes as in one recording: %s\n",
                   algo_name(a), frames, same ? "yes" : "no");
            RT_CHECK(same);
        }
        k++;
        if (k == 2) {
            break;                      /* (8 entries: two filters here, the rest below) */
        }
    }
    for (unsigned e = 0; e < 4; e++) {
        be->evict(e);
    }
    k = 0;
    for (rte::Algo a : { rte::Algo::Easu, rte::Algo::Xbrz }) {
        rte::Job job;
        job.wrap = 2;
        job.plan.factor = 2;
        job.plan.shift = 1;
        job.plan.w = t.w * 2;
        job.plan.h = t.h * 2;
        job.plan.levels = 2;
        job.plan.bytes = 4ull * job.plan.w * job.plan.h * 4 / 3;
        job.plan.fmt = rte::Format::RGBA8;
        job.plan.algo = a;
        job.entry = 2 * k;
        frame([&](VkCommandBuffer cb) { RT_CHECK(be->make(cb, job, src)); });
        const uint32_t part = be->partOpen(job, src);
        RT_CHECK(part != 0);
        uint32_t left = 1, frames = 0;
        while (left && frames < 100) {
            frame([&](VkCommandBuffer cb) { left = be->partWork(cb, part, src, 1); });  /* one band a frame */
            frames++;
        }
        RT_EQ(frames, (job.plan.h + 7) / 8);
        job.entry = 2 * k + 1;
        frame([&](VkCommandBuffer cb) { RT_CHECK(be->make(cb, job, src, 0, part)); });
        idle();
        const rte::vk::EntryImage *wa = be->entry(2 * k), *pa = be->entry(2 * k + 1);
        RT_CHECK(wa && pa);
        if (wa && pa) {
            const auto bw = read_back(*wa, job.plan.w, job.plan.h, 2), bp = read_back(*pa, job.plan.w, job.plan.h, 2);
            printf("test_backend: %s 2x in %u frames of one band: every level the same bytes as in one recording: %s\n",
                   algo_name(a), frames, bw == bp ? "yes" : "no");
            RT_CHECK(bw == bp);
        }
        k++;
    }
    rte::Job job;                       /* cancelled half made: let go */
    job.plan.factor = 4;
    job.plan.shift = 2;
    job.plan.w = t.w * 4;
    job.plan.h = t.h * 4;
    job.plan.levels = 1;
    job.plan.bytes = 4ull * job.plan.w * job.plan.h;
    job.plan.fmt = rte::Format::RGBA8;
    job.plan.algo = rte::Algo::EdgeLanczos2;
    job.entry = 6;
    const uint32_t part = be->partOpen(job, src);
    RT_CHECK(part != 0);
    frame([&](VkCommandBuffer cb) { RT_CHECK(be->partWork(cb, part, src, 1) > 0); });
    be->partCancel(part);
    idle();
    frame([&](VkCommandBuffer cb) { RT_CHECK(!be->make(cb, job, src, 0, part)); });
    job.plan.algo = rte::Algo::Esr;     /* not a one-pass filter: whole */
    RT_EQ(be->partOpen(job, src), 0u);
    idle();
    /* the edge filter's cost learnt from the sum of its frames: 23040 texels each, kLearnPx in 46 */
    if (be->caps().timestampBits) {
        job.plan.algo = rte::Algo::EdgeLanczos2;
        job.plan.levels = 3;
        job.plan.bytes = 4ull * job.plan.w * job.plan.h * 4 / 3;
        double before = -1.0;
        for (unsigned k = 0; k < 50; k++) {
            job.entry = k & 7u;
            be->evict(job.entry);
            frame([&](VkCommandBuffer cb) { RT_CHECK(be->make(cb, job, src)); });
            if (k == 40) {
                for (int i = 0; i < 8; i++) {
                    be->finishFrame(VK_NULL_HANDLE);
                }
                before = be->gpuStats(false).nsPerPx[0];
            }
        }
        for (int i = 0; i < 8; i++) {
            be->finishFrame(VK_NULL_HANDLE);
        }
        const double after = be->gpuStats(false).nsPerPx[0];
        printf("test_backend: the edge filter's cost from sums of frames: learnt after 41 frames: %s; after 50: "
               "%.2f ns a texel\n", before > 0.0 ? "yes" : "no", after);
        RT_CHECK(after > 0.0);
        idle();
    }
    be.reset();
    free_tex(t);
}

} // namespace

int main(int argc, char **argv)
{
    init(argc > 1 ? std::atoi(argv[1]) : 0);
    for (rte::Algo a :
         { rte::Algo::EdgeLanczos2, rte::Algo::Lanczos3, rte::Algo::Easu, rte::Algo::EasuRcas, rte::Algo::Fsrcnn,
           rte::Algo::Esr, rte::Algo::Xbrz }) {
        for (unsigned f = 2; f <= 6; f += 2) {
            scenario(a, f);
        }
    }
    if (g_f16) {                        /* FSRCNN in half precision (fsrcnn16.comp) */
        for (unsigned f = 2; f <= 6; f += 2) {
            scenario(rte::Algo::Fsrcnn, f, true);
        }
    } else {
        printf("test_backend: fsrcnn16 skipped: no shaderFloat16 on this device\n");
    }
    scenario(rte::Algo::Fsrcnn, 4, false, true);
    scenario(rte::Algo::Esr, 4, false, true);
    eviction();
    esr_steps();
    parts();
    /* what RTE asked for: nothing that submits, waits or makes the emulator's objects */
    static const char *const forbidden[] = { "vkQueueSubmit", "vkQueueSubmit2", "vkQueueSubmit2KHR", "vkQueueWaitIdle",
                                             "vkDeviceWaitIdle", "vkWaitForFences", "vkCreateFence", "vkResetFences",
                                             "vkGetDeviceQueue", "vkAllocateCommandBuffers", "vkBeginCommandBuffer",
                                             "vkEndCommandBuffer", "vkCreateCommandPool", "vkQueuePresentKHR" };
    unsigned bad = 0;
    for (const char *f : forbidden) {
        bad += g_asked.count(f) != 0;
    }
    printf("test_backend: RTE asked for %zu functions, %u that submit, wait or make the emulator's objects\n",
           g_asked.size(), bad);
    RT_EQ(bad, 0);
    for (const auto &kv : g_live) {
        printf("test_backend: %-7s left alive: %ld\n", kv.first.c_str(), kv.second);
        RT_EQ(kv.second, 0);
    }
    printf("test_backend: validation messages: %d\n", g_validation_errors);
    RT_EQ(g_validation_errors, 0);
    for (auto &f : E.frames) {
        vkDestroyFence(E.dev, f.fence, nullptr);
    }
    vkDestroyCommandPool(E.dev, E.pool, nullptr);
    vkDestroyDevice(E.dev, nullptr);
    if (E.messenger) {
        reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(E.inst, "vkDestroyDebugUtilsMessengerEXT"))(E.inst, E.messenger, nullptr);
    }
    vkDestroyInstance(E.inst, nullptr);
    RT_DONE();
}
