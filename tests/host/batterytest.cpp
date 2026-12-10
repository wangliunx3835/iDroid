// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_battery.h"
#include "iokit.h"
#include "ipc.h"
#include "path.h"
#include "proc.h"
#include "shm.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

namespace idroid { char g_exe_path[1024]; }

namespace {
using namespace idroid;
void check(bool value, const char* message) {
  if (!value) { std::fprintf(stderr, "batterytest: %s\n", message); std::exit(1); }
}

std::string properties(uint64_t node) {
  mig::Request rq{};
  rq.id = 2811;  // IORegistryEntryCreateCFProperties, XML
  rq.kobj_data = node;
  mig::ReplySpec out;
  check(iokit::serve(mig::Kobj::kIoObject, rq, out) && out.ret == 0 && out.ool_len, "read power source");
  return {static_cast<const char*>(out.ool), out.ool_len};
}

bool has_number(const std::string& xml, const std::string& key, int value) {
  char number[64];
  std::snprintf(number, sizeof number, "<integer size=\"32\">0x%x</integer>", value);
  return xml.find("<key>" + key + "</key>" + number) != std::string::npos;
}
}

int main(int argc, char** argv) {
  using namespace idroid;
  namespace fs = std::filesystem;
  std::string temp = std::string(argc > 1 ? argv[1] : "/data/local/tmp") + "/prism-battery-XXXXXX";
  check(mkdtemp(temp.data()), "create private test area");
  fs::path base(temp), root = base / "root", registry = root / "System/Library/Caches/idroid";
  fs::create_directories(registry);
  uint32_t emptyRegistry[] = {0xd3, 0x81000000};  // OSSerializeBinary empty root dictionary
  std::ofstream(registry / "registry.bin", std::ios::binary)
      .write(reinterpret_cast<const char*>(emptyRegistry), sizeof emptyRegistry);
  auto state = base / "host-battery-v1";
  iokit::BatterySample sample{53, 1, 0, 0, 0};
  check(!iokit::read_battery(state.c_str(), &sample), "missing sample");
  for (auto invalid : {"101 1 0 0 0", "-1 1 0 0 0", "47 7 0 0 0", "0 1", "17 1 0 0 0 unexpected"}) {
    std::ofstream(state) << invalid;
    check(!iokit::read_battery(state.c_str(), &sample) && sample.percent == 53, "reject invalid update");
  }
  std::ofstream(state) << "0 1 0 0 0\n";
  path::set_root(root.c_str());
  path::set_shm_parent(temp.c_str());
  shm::init();
  proc::init_first(1);
  ipc::init(1);
  mig::ReplySpec args;
  const char match[] = "<dict><key>IOProviderClass</key><string>IOPMPowerSource</string></dict>";
  args.cstr(match, sizeof match);
  mig::Request rq{};
  rq.id = 2873;
  rq.data = args.payload.data();
  mig::ReplySpec found;
  check(iokit::serve(mig::Kobj::kIoMain, rq, found) && !found.ret && found.ports.size() == 1, "match service");
  uint64_t node = 0;
  check(ipc::kobject_of(found.ports.front(), &node) == mig::Kobj::kIoObject, "get power source port");
  std::string xml = properties(node);
  check(has_number(xml, "CurrentCapacity", 0) && has_number(xml, "MaxCapacity", 100), "read real zero");
  std::ofstream(state) << "53 1 1 1 0\n";
  xml = properties(node);
  check(has_number(xml, "CurrentCapacity", 53) && xml.find("<key>IsCharging</key><true/>") != xml.npos
        && xml.find("<key>ExternalConnected</key><true/>") != xml.npos, "charging and power connection");
  std::ofstream(state) << "100 1 1 0 1\n";
  xml = properties(node);
  check(has_number(xml, "CurrentCapacity", 100) && xml.find("<key>FullyCharged</key><true/>") != xml.npos, "full");
  std::ofstream(state) << "99 1 0 0 0\n";
  xml = properties(node);
  check(has_number(xml, "CurrentCapacity", 99) && xml.find("<key>ExternalConnected</key><false/>") != xml.npos, "unplug");
  // Register the same 64-bit interest as powerd, with its callback references opaque to ikernel.
  std::strcpy(idroid::g_exe_path, "/usr/libexec/powerd");
  mig::ReplySpec registration;
  const char interest[] = "IOGeneralInterest";
  registration.cstr(interest, sizeof interest);
  registration.u32(4);
  uint64_t reference[] = {0, 17, 23, found.ports.front()};
  registration.append(reference, sizeof reference);
  rq.id = 2869;
  rq.body = rq.data = registration.payload.data();
  rq.size = 24 + registration.payload.size();
  rq.kobj_data = node;
  rq.ports[0] = ipc::port_allocate(1);
  rq.nports = 1;
  mig::ReplySpec notification;
  check(iokit::serve(mig::Kobj::kIoObject, rq, notification) && notification.ports.size() == 1, "register interest");
  // Exercise the actual ownership transfer of the notifier in a complex MIG reply.
  uint32_t port = ipc::port_allocate(1);
  uint32_t reply[10] = {0x80000000u, 40, 0, 0, 0, 2969, 1, notification.ports.front(), 0, 17u << 16};
  check(ipc::kernel_send(port, 20, reinterpret_cast<uint8_t*>(reply), sizeof reply) == 0, "send notifier");
  uint32_t message[64]{}, size = 0;
  check(ipc::receive_into(port, 0, reinterpret_cast<uint64_t>(message), sizeof message, &size) == 0, "receive notifier");
  uint32_t notifier = message[7];
  std::ofstream(state) << "80 1 0 0 0\n";
  for (int i = 0; i < 100 && !ipc::peek(rq.ports[0], &size); ++i) usleep(50000);
  check(ipc::peek(rq.ports[0], &size), "battery status event became readable");
  check(ipc::receive_into(rq.ports[0], 0, reinterpret_cast<uint64_t>(message), sizeof message, &size) == 0,
        "receive battery event");
  check(message[2] == notifier && message[5] == 53 && message[6] == 1 && message[11] == 160 &&
        message[28] == 0xe0024100u && !std::memcmp(message + 12, reference, sizeof reference),
        "IOKitLib notification layout and callback references");
  uint32_t refs = 0;
  check(!ipc::port_get_refs(ipc::current_task(), notifier, 0, &refs) && refs == 2, "notifier owned by client and message");
  uint64_t reportedNode = 0;
  check(ipc::kobject_of(message[7], &reportedNode) == mig::Kobj::kIoObject && reportedNode == node &&
        has_number(properties(reportedNode), "CurrentCapacity", 80), "event provider reports updated level");
  ipc::port_deallocate(message[7]);
  ipc::port_deallocate(message[2]);
  ipc::port_deallocate(notifier);
  std::ofstream(state) << "75 1 0 0 0\n";
  sleep(3);
  check(!ipc::peek(rq.ports[0], &size), "released interest stops notifications");
  fs::remove_all(base);
  std::puts("IOKit power source: match, missing/corrupt input, 0%, charging 53%, full, unplugged 99%, live notification, cancellation passed");
}
