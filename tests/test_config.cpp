/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 *
 * RTEConfig: the defaults are OGBox's texture upscaling's (tex/texup.h), the readings of its
 * environment words are the same, settings by name are checked and rejected whole.
 */
#include "rte/config.h"
#include "rte_test.h"

int main()
{
    const rte::Config d;
    RT_EQ(d.factor, 0);                         /* off by default */
    RT_CHECK(d.keepBlockFormat);
    RT_EQ(d.budget, 1024ull << 20);             /* HLE_TEXUP_BUDGET_MIB */
    RT_EQ(d.minSide, 16);                       /* HLE_TEXUP_MIN_SIDE */
    RT_EQ(d.maxSide, 2048);                     /* HLE_TEXUP_MAX_SIDE */
    RT_EQ(d.stableFrames, 60);                  /* HLE_TEXUP_STABLE */
    RT_EQ(d.entries, 1024);                     /* HLE_TEXUP_ENTRIES */
    RT_EQ(d.framePx, 8u << 20);                 /* HLE_TEXUP_FRAME_PX */
    RT_EQ(d.frameJobs, 16);                     /* HLE_TEXUP_FRAME_N */
    RT_EQ(d.recentFrames, 2);
    RT_CHECK(!d.adaptive);
    RT_CHECK(d.algo == rte::Algo::EdgeLanczos2);
    RT_CHECK(rte::config_valid(d));

    /* hle_texup_parse */
    RT_EQ(rte::parse_factor(nullptr), 0);
    RT_EQ(rte::parse_factor("0"), 0);
    RT_EQ(rte::parse_factor("2"), 2);
    RT_EQ(rte::parse_factor("4"), 4);
    RT_EQ(rte::parse_factor("6"), 6);
    RT_EQ(rte::parse_factor("3"), 0);
    RT_EQ(rte::parse_factor("8"), 0);
    /* hle_texup_budget */
    RT_EQ(rte::parse_budget_mib(nullptr), 1024ull << 20);
    RT_EQ(rte::parse_budget_mib("63"), 1024ull << 20);
    RT_EQ(rte::parse_budget_mib("64"), 64ull << 20);
    RT_EQ(rte::parse_budget_mib("4096"), 4096ull << 20);
    RT_EQ(rte::parse_budget_mib("4097"), 1024ull << 20);

    rte::Config c;
    RT_CHECK(rte::config_set(c, "factor", "4"));
    RT_EQ(c.factor, 4);
    RT_CHECK(!rte::config_set(c, "factor", "3"));
    RT_EQ(c.factor, 4);                         /* a rejected value changes nothing */
    RT_CHECK(rte::config_set(c, "factor", "6"));
    RT_EQ(c.factor, 6);
    RT_CHECK(rte::config_valid(c));
    RT_CHECK(rte::config_set(c, "factor", "4"));
    RT_CHECK(rte::config_set(c, "keep_block_format", "0"));
    RT_CHECK(!c.keepBlockFormat);
    RT_CHECK(!rte::config_set(c, "keep_block_format", "maybe"));
    RT_CHECK(rte::config_set(c, "budget_mib", "512"));
    RT_EQ(c.budget, 512ull << 20);
    RT_CHECK(!rte::config_set(c, "budget_mib", "32"));
    RT_CHECK(!rte::config_set(c, "budget_mib", "512x"));
    RT_CHECK(!rte::config_set(c, "budget_mib", "-512"));
    RT_CHECK(rte::config_set(c, "algo", "lanczos3"));
    RT_CHECK(c.algo == rte::Algo::Lanczos3);
    RT_CHECK(rte::config_set(c, "algo", "fsrcnn"));
    RT_CHECK(c.algo == rte::Algo::Fsrcnn);
    RT_CHECK(rte::config_set(c, "algo", "esr"));
    RT_CHECK(c.algo == rte::Algo::Esr);
    RT_CHECK(rte::config_set(c, "algo", "xbrz"));
    RT_CHECK(c.algo == rte::Algo::Xbrz);
    RT_CHECK(!rte::config_set(c, "algo", "waifu2x"));     /* not made */
    RT_CHECK(rte::config_set(c, "algo", "easu-rcas"));
    RT_CHECK(c.algo == rte::Algo::EasuRcas);
    RT_CHECK(d.sharpnessStops == 1.0f);
    RT_CHECK(rte::config_set(c, "sharpness_stops", "0.5"));
    RT_CHECK(c.sharpnessStops == 0.5f);
    RT_CHECK(!rte::config_set(c, "sharpness_stops", "-1"));
    RT_CHECK(!rte::config_set(c, "sharpness_stops", "9"));
    RT_CHECK(!rte::config_set(c, "sharpness_stops", "1x"));
    RT_CHECK(rte::config_set(c, "stable_frames", "0"));
    RT_EQ(c.stableFrames, 0);
    RT_CHECK(rte::config_set(c, "frame_jobs", "4"));
    RT_EQ(c.frameJobs, 4);
    RT_CHECK(!rte::config_set(c, "frame_jobs", "0"));
    RT_CHECK(!rte::config_set(c, "min_side", "2000"));    /* max_side < 2 min_side */
    RT_CHECK(rte::config_set(c, "adaptive", "on"));
    RT_CHECK(c.adaptive);
    RT_CHECK(!rte::config_set(c, "no_such_setting", "1"));
    RT_CHECK(!rte::config_set(c, nullptr, "1"));
    RT_CHECK(!rte::config_set(c, "factor", nullptr));
    RT_DONE();
}
