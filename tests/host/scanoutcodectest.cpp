// SPDX-License-Identifier: GPL-3.0-or-later
#include "scanout_codec.h"
#include "scanout_rows.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <random>

static void check(bool valid, const char* message) {
  if (!valid) { std::fprintf(stderr, "%s\n", message); std::exit(1); }
}

int main() {
  constexpr size_t width = 1170, height = 2532, stride = width * 4;
  std::vector<uint32_t> image(width * height), displayed(width * height);
  std::vector<char> encoded;
  idroid::hostlink::ScanoutRows rows;
  uint64_t raw_total = 0, wire_total = 0;
  for (int frame = 0; frame < 60; ++frame) {
    // Full-sized synthetic scrolling list; each band moves one row per frame.
    for (size_t y = 0; y < height; ++y) {
      size_t offset = (y + frame) % 96;
      uint32_t fill = offset < 3 ? 0xff606060 : 0xffeaeaea;
      auto start = image.begin() + y * width;
      std::fill_n(start, width, fill);
      if (offset > 12 && offset < 82) std::fill_n(start + 30, 70, 0xff4088d0);
      if (offset > 25 && offset < 38) std::fill_n(start + 140, 600, 0xff204060);
    }
    check(rows.update(reinterpret_cast<uint8_t*>(image.data()), width, height, stride), "missing frame");
    size_t bytes = (rows.end - rows.first) * stride;
    const uint8_t* src = rows.pixels.data() + rows.first * stride;
    int n = idroid::hostlink::compress_rows(src, bytes, encoded);
    check(n > 0, "expected a compressible frame");
    char* dst = reinterpret_cast<char*>(displayed.data()) + rows.first * stride;
    check(LZ4_decompress_safe(encoded.data(), dst, n, bytes) == static_cast<int>(bytes), "decode length");
    check(displayed == image, "decoded pixels differ");
    wire_total += n;
    raw_total += bytes;
  }
  std::mt19937 random(711);
  for (auto& pixel : image) pixel = random();
  auto* noise = reinterpret_cast<uint8_t*>(image.data());
  check(!idroid::hostlink::compress_rows(noise, width * height * 4, encoded), "send high-entropy image raw");
  check(!idroid::hostlink::compress_rows(noise, 1024, encoded), "send tiny range raw");
  check(LZ4_decompress_safe("\xff", reinterpret_cast<char*>(displayed.data()), 1, 64) < 0, "reject invalid block");
  std::printf("60 exact native frames: %llu wire bytes / %llu raw bytes; entropy, small and corrupt cases passed\n",
              (unsigned long long)wire_total, (unsigned long long)raw_total);
}
