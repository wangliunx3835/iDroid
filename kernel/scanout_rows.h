// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

namespace idroid::hostlink {

// Keep a packed copy per client. An omitted row must still match the receiver byte for byte.
struct ScanoutRows {
  uint32_t width = 0, height = 0, first = 0, end = 0;
  std::vector<uint8_t> pixels;

  bool update(const uint8_t* src, uint32_t w, uint32_t h, size_t stride) {
    if (!src || !w || !h || w > 8192 || h > 8192 || stride < size_t(w) * 4) return false;
    const size_t row = size_t(w) * 4;
    const bool reset = w != width || h != height;
    first = h;
    end = 0;
    if (reset) {
      width = w;
      height = h;
      pixels.resize(row * h);
    }
    for (uint32_t y = 0; y < h; ++y) {
      uint8_t* saved = pixels.data() + size_t(y) * row;
      const uint8_t* line = src + size_t(y) * stride;
      if (!reset && std::memcmp(saved, line, row) == 0) continue;
      std::memcpy(saved, line, row);
      if (first == h) first = y;
      end = y + 1;
    }
    return end > first;
  }
};

}  // namespace idroid::hostlink
