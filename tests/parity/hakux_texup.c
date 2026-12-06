/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 *
 * OGBox's own texture upscaling header (hakuX with OGBox's ps5.patch: hw/xbox/hle/tex/texup.h),
 * and its block encoder (tex/texbc.h), compiled as C and called from the parity test: the
 * references RTE must equal.
 */
#include "hw/xbox/hle/tex/texbc.h"
#include "hw/xbox/hle/tex/texup.h"

void hk_ref(const uint8_t *src, uint32_t w, uint32_t h, unsigned f, unsigned wrap, uint8_t *dst)
{
    hle_texup_ref(src, w, h, f, wrap, dst);
}

bool hk_plan(uint32_t w, uint32_t h, uint32_t levels, unsigned f, uint32_t out[5], uint64_t *bytes)
{
    HleTexupPlan p;
    if (!hle_texup_plan(w, h, levels, f, &p)) {
        return false;
    }
    out[0] = p.f;
    out[1] = p.shift;
    out[2] = p.w;
    out[3] = p.h;
    out[4] = p.levels;
    *bytes = p.bytes;
    return true;
}

bool hk_size_ok(uint32_t w, uint32_t h)
{
    return hle_texup_size_ok(w, h);
}

static HleTexupCache g_c;

void hk_cache_reset(uint64_t budget)
{
    memset(&g_c, 0, sizeof(g_c));
    g_c.budget = budget;
}

int hk_cache_find(uint64_t key)
{
    return hle_texup_find(&g_c, key);
}

int hk_cache_room(uint64_t bytes, uint64_t now, unsigned *ev, unsigned max, unsigned *n)
{
    return hle_texup_room(&g_c, bytes, now, ev, max, n);
}

void hk_cache_put(unsigned i, uint64_t key, uint64_t bytes, uint64_t now)
{
    hle_texup_put(&g_c, i, key, bytes, now);
}

void hk_cache_touch(unsigned i, uint64_t now)
{
    g_c.e[i].last = now;
}

uint64_t hk_cache_bytes(void)
{
    return g_c.bytes;
}

uint32_t hk_cache_gen(unsigned i)
{
    return g_c.e[i].gen;
}

unsigned hk_cache_entries(void)
{
    return HLE_TEXUP_ENTRIES;
}

void hk_bc_block(unsigned kind, const uint8_t px[16][4], uint32_t out[4])
{
    hle_texbc_block(kind, px, out);
}

void hk_bc_decode(unsigned kind, const uint32_t w[4], uint8_t px[16][4])
{
    hle_texbc_decode(kind, w, px);
}
