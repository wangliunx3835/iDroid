// SPDX-License-Identifier: GPL-3.0-or-later
#include "scanout_rows.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

using idroid::hostlink::ScanoutRows;

static void check(bool ok, const char* what) {
  if (!ok) { std::fprintf(stderr, "scanouttest: %s\n", what); std::exit(1); }
}

static void motion(int width, int height);

int main() {
  ScanoutRows sender;
  uint8_t padded[32] = {};
  check(sender.update(padded, 3, 2, 16) && sender.first == 0 && sender.end == 2, "first frame");
  padded[15] = 7;
  check(!sender.update(padded, 3, 2, 16), "ignore source row padding");
  padded[17] = 3;
  check(sender.update(padded, 3, 2, 16) && sender.first == 1 && sender.end == 2, "last row changed");
  padded[0] = 19;
  check(sender.update(padded, 3, 2, 16) && sender.first == 0 && sender.end == 1, "first row changed");
  check(!sender.update(padded, 3, 2, 11), "reject short stride");
  check(sender.update(padded, 2, 2, 16) && sender.first == 0 && sender.end == 2, "resize refreshes all rows");
  ScanoutRows reconnected;
  check(reconnected.update(padded, 2, 2, 16) && reconnected.first == 0 && reconnected.end == 2,
        "reconnect starts with a full frame");

  motion(1170, 2532);
  motion(780, 1688);
}

static void motion(int width, int height) {
  ScanoutRows sender;
  constexpr int frames = 60, icon = 96;
  std::vector<uint32_t> source(width * height), display(width * height);
  size_t transferred = 0;
  for (int step = 0; step < frames; ++step) {
    std::fill(source.begin(), source.end(), 0x00102030u);
    for (int y = 120 + step; y < 120 + step + icon; ++y)
      std::fill_n(source.begin() + y * width + 4 * step, icon, 0x00fedcbau);
    check(sender.update(reinterpret_cast<const uint8_t*>(source.data()), width, height, width * 4),
          "motion must update the display");
    const size_t start = size_t(sender.first) * width;
    const size_t bytes = size_t(sender.end - sender.first) * width * 4;
    std::memcpy(display.data() + start, sender.pixels.data() + start * 4, bytes);
    check(source == display, "reconstructed frame matches the complete source");
    transferred += bytes;
    check(!sender.update(reinterpret_cast<const uint8_t*>(source.data()), width, height, width * 4),
          "stationary frame produces no payload");
  }
  std::printf("%dx%d: %d exact frames; %zu BGRA payload bytes vs %zu full-frame bytes\n",
              width, height, frames, transferred, size_t(frames) * width * height * 4);
}
