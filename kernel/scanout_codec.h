// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "../third_party/lz4/lz4.h"
#include <climits>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace idroid::hostlink {

// Incompressible pictures stay raw. Sample several rows before spending a full-frame pass.
inline uint32_t compress_rows(const uint8_t* pixels, size_t bytes, std::vector<char>& output) {
  constexpr size_t sample_size = 2048;
  if (bytes < 16384 || bytes > INT_MAX) return 0;
  if (bytes >= 262144) {
    char sample[sample_size];
    int hits = 0;
    for (size_t i = 0; i < 4; ++i) {
      size_t offset = (bytes - sample_size) * i / 3;
      int n = LZ4_compress_fast(reinterpret_cast<const char*>(pixels + offset), sample,
                                sample_size, sample_size * 7 / 8, 4);
      if (n) ++hits;
    }
    if (!hits) return 0;
  }
  const size_t limit = bytes - bytes / 8;
  if (output.size() < limit) output.resize(limit);
  return static_cast<uint32_t>(LZ4_compress_fast(reinterpret_cast<const char*>(pixels), output.data(),
                                                 static_cast<int>(bytes), static_cast<int>(limit), 4));
}

}  // namespace idroid::hostlink
