// SPDX-License-Identifier: GPL-3.0-or-later
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "memobj.h"
#include "path.h"
#include "shm.h"
#include "proc.h"

namespace idroid {
char g_exe_path[1024];
}

namespace {
void require(bool condition, const char* message) {
  if (!condition) {
    fprintf(stderr, "vmcopytest: %s\n", message);
    exit(1);
  }
}
}

int main(int argc, char** argv) {
  const char* temp = argc > 1 ? argv[1] : "/data/local/tmp";
  idroid::path::set_shm_parent(temp);
  idroid::shm::init();
  idroid::proc::init_first(1);
  constexpr size_t page = 0x4000;
  constexpr size_t size = page * 8;
  constexpr int writable = PROT_READ | PROT_WRITE;
  auto* source = static_cast<unsigned char*>(mmap(
      reinterpret_cast<void*>(0x200000000ull), size, writable,
      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0));
  require(source != MAP_FAILED, "map source in guest address range");
  unsigned char expected[size];
  for (size_t i = 0; i < size; ++i) expected[i] = static_cast<unsigned char>(i * 17 + i / page + 11);
  memcpy(source, expected, size);

  char filename[1024];
  int length = snprintf(filename, sizeof(filename), "%s/prismguest-vmcopy-XXXXXX", temp);
  require(length > 0 && size_t(length) < sizeof(filename), "temporary directory path");
  int fd = mkstemp(filename);
  require(fd >= 0, "create backing file");
  unlink(filename);
  require(ftruncate(fd, size) == 0, "size backing file");
  auto* destination = static_cast<unsigned char*>(mmap(
      reinterpret_cast<void*>(0x210000000ull), size, writable,
      MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0));
  require(destination != MAP_FAILED, "map shared destination");

  require(idroid::memobj::vm_copy(reinterpret_cast<uint64_t>(source), size,
      reinterpret_cast<uint64_t>(destination)) == 0, "copy into shared destination");
  unsigned char actual[size];
  require(pread(fd, actual, size, 0) == static_cast<ssize_t>(size), "read backing file");
  require(memcmp(expected, actual, size) == 0, "shared copy must update backing file");

  require(idroid::memobj::vm_copy(reinterpret_cast<uint64_t>(source + 3), 1021,
      reinterpret_cast<uint64_t>(destination + 7)) == 0, "unaligned copy");
  require(pread(fd, actual, 1021, 7) == 1021 && memcmp(expected + 3, actual, 1021) == 0,
      "unaligned copy must update backing file");
  require(idroid::memobj::vm_copy(0, 0, 0) == 0, "empty copy");

  // Both endpoints are private. A shared mapping lies inside the copied range.
  auto* mixed = static_cast<unsigned char*>(mmap(
      reinterpret_cast<void*>(0x220000000ull), size, writable,
      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0));
  require(mixed != MAP_FAILED, "map mixed destination");
  require(mmap(mixed + page * 2, page, writable, MAP_SHARED | MAP_FIXED, fd, 0) != MAP_FAILED,
      "map shared interior page");
  require(idroid::memobj::vm_copy(reinterpret_cast<uint64_t>(source), size,
      reinterpret_cast<uint64_t>(mixed)) == 0, "copy across mixed destination");
  require(pread(fd, actual, page, 0) == static_cast<ssize_t>(page) &&
      memcmp(expected + page * 2, actual, page) == 0, "interior shared page must update file");

  munmap(source, size);
  munmap(destination, size);
  munmap(mixed, size);
  close(fd);
  puts("vmcopy: shared file, unaligned, empty and mixed mapping passed");
  constexpr uint32_t kauthNone = 0xffffff9bu, legacyNone = 0xffffffffu;
  using idroid::proc::assume_identity;
  using idroid::proc::cred;
  require(assume_identity(33, 33) == 0 && cred().euid == 33 && cred().egid == 33, "assume 33/33");
  require(assume_identity(42, 42) != 0 && cred().euid == 33, "reject nesting");
  require(assume_identity(kauthNone, kauthNone) == 0 && cred().euid == 0 && cred().egid == 0,
          "restore process credentials using Darwin sentinel");
  require(assume_identity(legacyNone, legacyNone) != 0, "reject unmatched restore");
  require(assume_identity(33, kauthNone) == 0 && cred().egid == 0, "preserve group");
  require(assume_identity(legacyNone, legacyNone) == 0 && cred().euid == 0, "legacy restore");
  cred().euid = 33;
  require(assume_identity(0, 0) != 0 && cred().euid == 33, "reject non-root assumption");
  puts("guest credentials: drop, preserve group, restore, nesting and non-root checks passed");
}
