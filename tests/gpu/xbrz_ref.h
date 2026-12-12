/*
 * RTE - Runtime Texture Enhancement
 * Copyright (C) 2026 Press5elect
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Additional terms (GPL-3.0 section 7(b)): keep the attribution "RTE by Press5elect"; see NOTICE.
 *
 * xBRZ 1.8 itself on RGBA bytes (xbrz_ref.cpp): f 2..6, wrap bit 0 on x, bit 1 on y.
 */
#ifndef RTE_TESTS_XBRZ_REF_H
#define RTE_TESTS_XBRZ_REF_H
#include <cstdint>
void xbrz_ref(const uint8_t *rgba, uint32_t w, uint32_t h, unsigned f, unsigned wrap, uint8_t *out);
#endif
