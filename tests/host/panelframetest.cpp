// SPDX-License-Identifier: GPL-3.0-or-later
#include "panel_frame.h"
#include <algorithm>
#include <cstdio>

using namespace idroid::hostlink;

int main() {
  constexpr unsigned width = 1170, height = 2532, padded = 1184;
  std::vector<uint32_t> pixels(padded * height, 0xfeedface);
  Picture src{reinterpret_cast<const uint8_t*>(pixels.data()), width, height, padded * sizeof(uint32_t)};
  const auto len = pixels.size() * sizeof(uint32_t);
  PanelFrames frames;
  if (frames.latest() || frames.publish(src, 10)) return 1;
  for (unsigned y = 0; y < height; ++y)
    std::fill_n(pixels.data() + y * padded, width, y);
  if (!frames.publish(src, len)) return 2;
  const auto held = frames.latest();
  for (unsigned i = 1; i <= 5; ++i) {
    std::fill(pixels.begin(), pixels.end(), i);
    if (!frames.publish(src, len)) return 3;
  }
  std::fill(pixels.begin(), pixels.end(), 0);
  for (unsigned i = 0; i < 10; ++i) {
    const auto last = frames.latest();
    if (!last || !held || last->pixels.size() != size_t(width) * height * 4) return 4;
    for (unsigned y = 0; y < height; ++y) {
      for (unsigned x = 0; x < width; ++x) {
        const size_t offset = (size_t(width) * y + x) * 4;
        uint32_t first = 0, final = 0;
        memcpy(&first, held->pixels.data() + offset, 4);
        memcpy(&final, last->pixels.data() + offset, 4);
        if (first != y || final != 5) return 5;
      }
    }
  }
  if (frames.publish({src.bgra, width, height, UINT64_MAX}, len) ||
      frames.publish({src.bgra, width, height, 4}, len) || !frames.latest()) return 6;
  puts("PASS 1170x2532 pixel-exact after buffer reuse and 10 static reads, slow reader retained");
}
