#include <stdint.h>
#include <stddef.h>

uint32_t scan_packed(const int32_t *values, size_t n, int32_t limit) {
    uint32_t out = 0;
    for (size_t i = 0; i < n; ++i) {
        int64_t v = values[i];
        out += v > limit || v < -(int64_t)limit;
    }
    return out;
}

uint32_t scan_rect(const int32_t *values, size_t stride, size_t row,
    size_t col, size_t height, size_t width, int32_t limit) {
    uint32_t out = 0;
    for (size_t i = 0; i < height; ++i)
        out += scan_packed(values + (row + i)*stride + col, width, limit);
    return out;
}
