// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "hostlink.h"
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace idroid::hostlink {
// One swap producer, any number of panel readers. A reader can retain a frame
// across a slow send or a guest re-use of the original IOSurface.
struct PanelFrame {
  std::vector<uint8_t> pixels;
  uint32_t width = 0, height = 0;
  Picture picture() const { return {pixels.data(), width, height, uint64_t(width) * 4}; }
};
class PanelFrames {
 public:
  bool publish(const Picture& src, uint64_t length) {
    const uint64_t row = uint64_t(src.width) * 4;
    if (!src.bgra || !src.width || !src.height || src.width > 8192 || src.height > 8192 ||
        src.bytes_per_row < row || length < row ||
        (src.height > 1 && src.bytes_per_row > (length - row) / (src.height - 1))) return false;
    if (!spare_ || spare_.use_count() != 1) spare_ = std::make_shared<PanelFrame>();
    spare_->pixels.resize(row * src.height);
    spare_->width = src.width;
    spare_->height = src.height;
    if (row == src.bytes_per_row) {
      memcpy(spare_->pixels.data(), src.bgra, spare_->pixels.size());
    } else {
      for (uint32_t y = 0; y < src.height; ++y)
        memcpy(spare_->pixels.data() + row * y, src.bgra + src.bytes_per_row * y, row);
    }
    std::lock_guard<std::mutex> held(lock_);
    current_.swap(spare_);
    return true;
  }
  std::shared_ptr<const PanelFrame> latest() {
    std::lock_guard<std::mutex> held(lock_);
    return current_;
  }
 private:
  std::mutex lock_;
  std::shared_ptr<PanelFrame> current_, spare_;
};
}  // namespace idroid::hostlink
