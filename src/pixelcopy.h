#pragma once
#include <stdint.h>
enum { MW_PIXEL_COPY = 1006, MW_PIXEL_FILL };
struct mw_pixel_copy {
    uint64_t src, dst;
    int64_t src_stride; /* negative for bottom-up framebuffers */
    uint64_t dst_stride;
    uint32_t width, height;
    int32_t src_rgb[3], dst_rgba[4];
};
struct mw_pixel_fill {
    uint64_t dst, stride;
    uint32_t width, height, pixel;
};
#ifdef __cplusplus
#include <cstring>
static inline void mw_fill_pixels(const mw_pixel_fill *p) {
    auto *dst = (uint8_t *)(uintptr_t)p->dst;
    for (uint32_t y = 0; y < p->height; ++y) {
        uint8_t *row = dst + y * p->stride;
        for (uint32_t x = 0; x < p->width; ++x) std::memcpy(row + x * 4, &p->pixel, 4);
    }
}
static inline void mw_copy_opaque_pixels(const mw_pixel_copy *p) {
    auto *src = (const uint8_t *)(uintptr_t)p->src;
    auto *dst = (uint8_t *)(uintptr_t)p->dst;
    /* Common BGRA/RGBA presentation path. Keep the loop vectorizable,
       including for unaligned buffers. Both Scion hosts are little endian. */
    if (p->dst_rgba[3] == 3 &&
        p->src_rgb[0] == 0 && p->src_rgb[1] == 1 && p->src_rgb[2] == 2 &&
        p->dst_rgba[0] == 2 && p->dst_rgba[1] == 1 && p->dst_rgba[2] == 0) {
        for (uint32_t y = 0; y < p->height; ++y) {
            const auto *s = src + y * p->src_stride;
            auto *d = dst + y * p->dst_stride;
            for (size_t x = 0; x < p->width; ++x) {
                uint32_t pixel;
                std::memcpy(&pixel, s + x * 4, 4);
                pixel = 0xff000000u | ((pixel & 255) << 16) | (pixel & 0xff00) | ((pixel >> 16) & 255);
                std::memcpy(d + x * 4, &pixel, 4);
            }
        }
        return;
    }
    for (uint32_t y = 0; y < p->height; ++y) {
        const uint8_t *s = src + y * p->src_stride;
        uint8_t *d = dst + y * p->dst_stride;
        for (uint32_t x = 0; x < p->width; ++x, d += 4) {
            const uint8_t *q = s + x * 4;
            d[p->dst_rgba[0]] = q[p->src_rgb[0]];
            d[p->dst_rgba[1]] = q[p->src_rgb[1]];
            d[p->dst_rgba[2]] = q[p->src_rgb[2]];
            if (p->dst_rgba[3] >= 0) d[p->dst_rgba[3]] = 255;
        }
    }
}
#endif
