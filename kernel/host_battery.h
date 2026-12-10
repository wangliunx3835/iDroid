// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdio>
#include <initializer_list>

namespace idroid::iokit {

struct BatterySample {
  int percent, present, plugged, charging, full;
  bool operator==(const BatterySample&) const = default;
};

inline bool read_battery(const char* file, BatterySample* sample) {
  FILE* f = std::fopen(file, "re");
  if (!f) return false;
  BatterySample s{};
  char extra;
  int count = std::fscanf(f, "%d %d %d %d %d %c", &s.percent, &s.present, &s.plugged, &s.charging, &s.full, &extra);
  std::fclose(f);
  if (count != 5 || s.percent < 0 || s.percent > 100) return false;
  for (int flag : {s.present, s.plugged, s.charging, s.full})
    if (flag != 0 && flag != 1) return false;
  *sample = s;
  return true;
}

}  // namespace idroid::iokit
