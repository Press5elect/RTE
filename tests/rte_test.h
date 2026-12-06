/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 *
 * The host tests' assertions (C and C++): each failure printed with its line, the exit status
 * the count of failures.
 */
#ifndef RTE_TESTS_RTE_TEST_H
#define RTE_TESTS_RTE_TEST_H

#include <stdint.h>
#include <stdio.h>

static int rt_failures;

#define RT_CHECK(c) do { \
    if (!(c)) { \
        fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #c); \
        rt_failures++; \
    } \
} while (0)

#define RT_EQ(a, b) do { \
    const long long _a = (long long)(a), _b = (long long)(b); \
    if (_a != _b) { \
        fprintf(stderr, "%s:%d: %s == %lld, expected %lld\n", __FILE__, __LINE__, #a, _a, _b); \
        rt_failures++; \
    } \
} while (0)

#define RT_DONE() do { \
    if (rt_failures) { \
        fprintf(stderr, "%s: %d failure(s)\n", __FILE__, rt_failures); \
    } else { \
        printf("%s: ok\n", __FILE__); \
    } \
    return rt_failures ? 1 : 0; \
} while (0)

/* A small deterministic generator (xorshift64*) for random cases */
static uint64_t rt_seed = 0x2545F4914F6CDD1Dull;
static inline uint64_t rt_rand(void)
{
    rt_seed ^= rt_seed >> 12;
    rt_seed ^= rt_seed << 25;
    rt_seed ^= rt_seed >> 27;
    return rt_seed * 0x2545F4914F6CDD1Dull;
}

#endif
