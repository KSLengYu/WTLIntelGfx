/*
 * Inline MSB bitreader, RBSP unescaper, Exp-Golomb, AV1/VP9 primitives.
 * Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT OR BSD-2-Clause
 */
#ifndef XEDEC_BITS_H
#define XEDEC_BITS_H

#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const uint8_t *buf;
    size_t         size_bytes;
    size_t         bit_pos;
} XeBitReader;

static inline void br_init(XeBitReader *br, const uint8_t *buf, size_t len) {
    br->buf = buf;
    br->size_bytes = len;
    br->bit_pos = 0;
}

static inline size_t br_bits_left(const XeBitReader *br) {
    size_t total = br->size_bytes * 8;
    return br->bit_pos < total ? (total - br->bit_pos) : 0;
}

static inline size_t br_bytes_read(const XeBitReader *br) {
    return (br->bit_pos + 7) >> 3;
}

static inline void br_byte_align(XeBitReader *br) {
    br->bit_pos = (br->bit_pos + 7) & ~(size_t)7;
}

static inline uint32_t br_u(XeBitReader *br, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        v <<= 1;
        if (br->bit_pos < br->size_bytes * 8) {
            v |= (br->buf[br->bit_pos >> 3] >> (7 - (br->bit_pos & 7))) & 1U;
            br->bit_pos++;
        }
    }
    return v;
}

static inline int32_t br_s(XeBitReader *br, int n) {
    if (n <= 0) return 0;
    uint32_t v = br_u(br, n);
    if (n < 32 && (v & (1U << (n - 1)))) {
        v |= ~((1U << n) - 1U);
    }
    return (int32_t)v;
}

static inline uint32_t br_u1(XeBitReader *br) { return br_u(br, 1); }

static inline void br_skip(XeBitReader *br, size_t bits) {
    br->bit_pos += bits;
}

static inline uint32_t br_ue(XeBitReader *br) {
    int lz = 0;
    while (lz < 31 && br_bits_left(br) > 0 && br_u1(br) == 0) lz++;
    if (lz == 0) return 0;
    return ((1U << lz) - 1U) + br_u(br, lz);
}

static inline int32_t br_se(XeBitReader *br) {
    uint32_t c = br_ue(br);
    int32_t s = (int32_t)((c + 1U) >> 1);
    return (c & 1U) ? s : -s;
}

/* AV1 unsigned variable-length integer */
static inline uint32_t br_uvlc(XeBitReader *br) {
    int lz = 0;
    while (lz < 32 && br_bits_left(br) > 0 && !br_u1(br)) lz++;
    if (lz >= 32) return 0xFFFFFFFFU;
    return ((1U << lz) - 1U) + br_u(br, lz);
}

/* AV1 non-symmetric coding in [0, n-1] */
static inline uint32_t br_ns(XeBitReader *br, uint32_t n) {
    if (n <= 1) return 0;
    uint32_t w = 0, tmp = n;
    while (tmp) { w++; tmp >>= 1; }
    uint32_t m = (1U << w) - n;
    uint32_t v = br_u(br, (int)(w - 1));
    if (v < m) return v;
    return (v << 1) - m + br_u1(br);
}

/* AV1 subexp in [0, k-1] helpers */
static inline int32_t br_su(XeBitReader *br, int n) {
    uint32_t v = br_u(br, n);
    uint32_t m = 1U << (n - 1);
    return (v & m) ? (int32_t)(v - (m << 1)) : (int32_t)v;
}

static inline uint32_t br_le_bytes(XeBitReader *br, int nbytes) {
    uint32_t v = 0;
    for (int i = 0; i < nbytes; i++) {
        v |= br_u(br, 8) << (i * 8);
    }
    return v;
}

/* Remove H.264/HEVC emulation prevention bytes (0x00 0x00 0x03 -> 0x00 0x00). */
static inline size_t xedec_nal_to_rbsp(const uint8_t *nal, size_t nal_len,
                                       uint8_t *rbsp, size_t max_rbsp) {
    size_t j = 0;
    int zeros = 0;
    for (size_t i = 0; i < nal_len && j < max_rbsp; i++) {
        uint8_t b = nal[i];
        if (zeros == 2 && b == 0x03) {
            zeros = 0;
            continue;
        }
        rbsp[j++] = b;
        zeros = (b == 0) ? (zeros + 1) : 0;
    }
    return j;
}

static inline bool xedec_buf_reserve(uint8_t **buf, size_t *cap, size_t need) {
    if (need <= *cap) return true;
    if (need > SIZE_MAX / 2) return false;
    size_t ncap = (*cap == 0) ? 65536 : *cap;
    while (ncap < need) ncap *= 2;
    uint8_t *nb = (uint8_t *)realloc(*buf, ncap);
    if (!nb) return false;
    *buf = nb;
    *cap = ncap;
    return true;
}

static inline int xedec_ceil_log2(uint32_t x) {
    int r = 0;
    if (x <= 1) return 0;
    x--;
    while (x > 0) { r++; x >>= 1; }
    return r;
}

#endif /* XEDEC_BITS_H */
