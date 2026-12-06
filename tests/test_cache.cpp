/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "OGBox by Press5elect" for the
 * cases taken from OGBox's tests/hle/test_texup.c; see NOTICE.
 *
 * TextureCache: OGBox's test_cache cases (budget, least recently sampled out first, nothing
 * sampled this frame evicted, generations), then the index choices the adapters rely on.
 */
#include "rte/cache.h"
#include "rte_test.h"

#include <vector>

static void test_ogbox_cases()
{
    rte::TextureCache c(1024, 10u << 20);
    std::vector<uint32_t> ev;
    int i = c.room(4u << 20, 1, ev, 16);
    RT_CHECK(i >= 0 && ev.empty());
    c.put((uint32_t)i, 0xA, 4u << 20, 1);
    i = c.room(4u << 20, 2, ev, 16);
    RT_CHECK(i >= 0 && ev.empty());
    c.put((uint32_t)i, 0xB, 4u << 20, 2);
    const int ia = c.find(0xA);
    const uint32_t gen_a = c.entry((uint32_t)ia).gen;
    c.touch((uint32_t)c.find(0xB), 3);          /* B sampled at 3, A at 1 */
    i = c.room(4u << 20, 5, ev, 16);
    RT_CHECK(i >= 0);
    RT_EQ(ev.size(), 1);
    RT_EQ(ev[0], ia);
    RT_EQ(c.find(0xA), -1);
    RT_CHECK(c.entry((uint32_t)ia).gen != gen_a);
    c.put((uint32_t)i, 0xC, 4u << 20, 5);
    RT_EQ(c.bytes(), 8u << 20);
    RT_CHECK(c.find(0xB) >= 0 && c.find(0xC) >= 0);
    /* everything sampled this frame: no room, nothing evicted */
    c.touch((uint32_t)c.find(0xB), 6);
    c.touch((uint32_t)c.find(0xC), 6);
    ev.clear();
    RT_EQ(c.room(4u << 20, 6, ev, 16), -1);
    RT_CHECK(ev.empty());
    RT_CHECK(c.find(0xB) >= 0 && c.find(0xC) >= 0);
    /* larger than the budget: never */
    RT_EQ(c.room(11u << 20, 9, ev, 16), -1);
    RT_CHECK(ev.empty());
    /* a later frame: both may go for an 8 MiB one */
    i = c.room(8u << 20, 7, ev, 16);
    RT_CHECK(i >= 0);
    RT_EQ(ev.size(), 2);
    RT_EQ(c.bytes(), 0);
    RT_EQ(c.count(), 0);
    RT_EQ(c.find(0), -1);                       /* key 0 is no key */
}

static void test_indices()
{
    rte::TextureCache c(4, 64u << 20);
    std::vector<uint32_t> ev;
    for (uint32_t k = 1; k <= 4; k++) {
        const int i = c.room(1, k, ev, 16);
        RT_EQ(i, (int)k - 1);                   /* the lowest free index */
        c.put((uint32_t)i, 0x100 + k, 1, k);
    }
    RT_EQ(c.room(1, 10, ev, 16), -1);           /* all entries taken, bytes not the limit */
    c.drop(1);
    RT_EQ(c.room(1, 10, ev, 16), 1);
    /* among equally old entries the lowest index goes first */
    rte::TextureCache d(3, 3);
    for (uint32_t k = 0; k < 3; k++) {
        d.put(k, 0x200 + k, 1, 7);
    }
    ev.clear();
    RT_EQ(d.room(1, 8, ev, 16), 0);
    RT_EQ(ev.size(), 1);
    RT_EQ(ev[0], 0);
    /* at most max evicted for one: then no room, the evicted stay evicted */
    rte::TextureCache e(8, 8);
    for (uint32_t k = 0; k < 8; k++) {
        e.put(k, 0x300 + k, 1, 1);
    }
    ev.clear();
    RT_EQ(e.room(8, 2, ev, 3), -1);
    RT_EQ(ev.size(), 3);
    RT_EQ(e.count(), 5);
    RT_EQ(e.bytes(), 5);
}

int main()
{
    test_ogbox_cases();
    test_indices();
    RT_DONE();
}
