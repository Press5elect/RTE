/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 *
 * The C interface from C, as OGBox's vk/draw.c will use it: settings by name (a bad one
 * rejected), an object defined and sampled until made, the executor's calls, the stats.
 */
#include "rte/rte_c.h"
#include "rte_test.h"

#include <stdlib.h>

typedef struct Rec {
    unsigned made, evicted;
    RteJob last;
} Rec;

static bool can_make(void *u)
{
    (void)u;
    return true;
}

static void evicted(void *u, uint32_t e)
{
    (void)e;
    ((Rec *)u)->evicted++;
}

static bool make(void *u, const RteJob *j)
{
    Rec *r = (Rec *)u;
    r->made++;
    r->last = *j;
    return true;
}

int main(void)
{
    const char *bad_names[] = { "factor", "budget_mib" };
    const char *bad_values[] = { "4", "1" };
    unsigned bad = 99;
    RT_CHECK(rte_create(8, bad_names, bad_values, 2, &bad) == NULL);
    RT_EQ(bad, 1);

    const char *names[] = { "factor", "budget_mib" };
    const char *values[] = { "4", "256" };
    RteContext *c = rte_create(8, names, values, 2, NULL);
    RT_CHECK(c != NULL);
    if (!c) {
        RT_DONE();
    }
    RT_EQ(rte_factor(c), 4);
    RT_EQ(rte_entries(c), 1024);
    RT_EQ(rte_parse_factor("2"), 2);
    RT_EQ(rte_parse_budget_mib("100", 7), 100ull << 20);
    RT_EQ(rte_parse_algo("edge-lanczos2"), RTE_ALGO_EDGE_LANCZOS2);
    RT_EQ(rte_parse_algo("easu-rcas"), RTE_ALGO_EASU_RCAS);
    RT_EQ(rte_parse_algo("fsrcnn"), RTE_ALGO_FSRCNN);
    RT_EQ(rte_parse_algo("esr"), RTE_ALGO_ESR);
    RT_EQ(rte_parse_algo("xbrz"), RTE_ALGO_XBRZ);
    RT_EQ(rte_parse_algo("fsr"), -1);
    RT_EQ(rte_parse_algo(NULL), -1);
    RT_EQ(rte_parse_sharpness_stops("0.5", 1.0f) == 0.5f, 1);
    RT_EQ(rte_parse_sharpness_stops("9", 1.0f) == 1.0f, 1);
    RT_EQ(rte_parse_sharpness_stops("x", 2.0f) == 2.0f, 1);

    RteTextureDesc d;
    rte_desc_init(&d);
    d.w = 128;
    d.h = 64;
    d.levels = 8;
    d.fmt = RTE_FMT_BC3;
    rte_defined(c, 2, 0xABCDEFull, &d);
    Rec r = { 0 };
    const RteExecutor x = { &r, can_make, evicted, make };
    for (unsigned k = 0; k < 60; k++) {
        RT_EQ(rte_touched(c, 2, 0), -1);
        rte_frame_end(c, &x);
    }
    RT_EQ(r.made, 1);
    RT_EQ(r.last.id, 2);
    RT_EQ(r.last.key, 0xABCDEFull);
    RT_EQ(r.last.plan.factor, 4);
    RT_EQ(r.last.plan.w, 512);
    RT_EQ(r.last.plan.h, 256);
    RT_EQ(r.last.plan.fmt, RTE_FMT_BC3);
    RT_EQ(r.last.plan.algo, RTE_ALGO_EDGE_LANCZOS2);
    RT_EQ(rte_touched(c, 2, 0), 0);
    RT_EQ(rte_frame(c), 60);

    RteStats s;
    rte_stats(c, &s, true);
    RT_EQ(s.made, 1);
    RT_EQ(s.made_block, 1);
    RT_EQ(s.images, 1);
    RT_EQ(s.bytes, r.last.plan.bytes);
    RT_EQ(s.budget, 256ull << 20);
    rte_stats(c, &s, false);
    RT_EQ(s.made, 0);                           /* reset */
    RT_EQ(s.images, 1);

    /* the references from C */
    uint8_t src[16 * 16 * 4], dst[32 * 32 * 4];
    for (unsigned i = 0; i < sizeof(src); i++) {
        src[i] = (uint8_t)(i % 4 == 3 ? 255 : 77);
    }
    rte_edge_lanczos2(src, 16, 16, 2, 3, dst);
    RT_EQ(dst[0], 77);
    RT_EQ(dst[3], 255);
    rte_lanczos3(src, 16, 16, 2, 3, dst);
    RT_EQ(dst[4 * 100], 77);

    rte_released(c, 2);
    RT_EQ(rte_touched(c, 2, 0), -1);
    rte_destroy(c);
    RT_DONE();
}
