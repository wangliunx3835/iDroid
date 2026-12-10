// SPDX-License-Identifier: GPL-3.0-or-later

// The host's end of the display link (kernel/display_link.h): the window the library presents
// the panel's pictures into, and each picture's way to the app as the buffer it was drawn in.
//
// The window is an AImageReader's: a buffer queue this process consumes. The library's swapchain
// on it gives each presented frame as an image whose AHardwareBuffer goes to the app, which
// sets it on its panel layer and says when it is off the screen; then the image goes back to
// the queue. Nothing reads or copies a pixel here.
//
// The app listens on a socket this process (adb's shell user) may not connect to, so a relay
// run as the app's user carries the packets: `relay` is its command line, to which the number
// of the inherited socket is appended.
#pragma once
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <media/NdkImageReader.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>

#include "display_link.h"

class DisplayOut {
 public:
  // `say` writes a line of the host's log.
  explicit DisplayOut(void (*say)(const char* fmt, ...)) : say_(say) {}

  bool start(uint32_t width, uint32_t height, const std::string& relay) {
    width_ = width, height_ = height, relay_ = relay;
    retain_ = getenv("PRISMGUEST_RETAIN_GPU_FRAME") != nullptr;
    const uint64_t usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY;
    media_status_t r = AImageReader_newWithUsage(static_cast<int32_t>(width), static_cast<int32_t>(height),
                                                 AIMAGE_FORMAT_RGBA_8888, usage, kImages, &reader_);
    if (r != AMEDIA_OK || !reader_) {
      say_("the display: no image reader (%d)", r);
      return false;
    }
    AImageReader_ImageListener listener = {this, [](void* ctx, AImageReader*) {
                                             static_cast<DisplayOut*>(ctx)->image_available();
                                           }};
    AImageReader_setImageListener(reader_, &listener);
    if (AImageReader_getWindow(reader_, &window_) != AMEDIA_OK || !window_) {
      say_("the display: the image reader has no window");
      return false;
    }
    std::thread([this] { link_loop(); }).detach();
    return true;
  }

  ANativeWindow* window() const { return window_; }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

  // Whether the app shows what is presented now.
  bool showing() {
    std::lock_guard<std::mutex> hold(lock_);
    return retain_ || (link_ >= 0 && showing_);
  }

  // A CPU-only boot surface uses the existing panel link. Hide the native layer
  // before publishing it; the next native frame makes the layer visible again.
  void select_native(bool native) {
    std::lock_guard<std::mutex> hold(lock_);
    if (native_ == native) return;
    native_ = native;
    if (native && link_ >= 0 && showing_ && latest_) deliver(latest_);
    if (!native) {
      latest_.reset();
      if (link_ >= 0) {
        DisplayPacket p = {kDisplayRaw, 0, 0, 0, 0};
        send(link_, &p, sizeof p, MSG_NOSIGNAL);
      }
    }
  }

  // A direct renderer owns its Vulkan images. Each Android lease pins the gralloc
  // allocation until the compositor's release fence signals, including across layer recreation.
  int buffer_busy(AHardwareBuffer* buffer) {
    std::lock_guard<std::mutex> hold(lock_);
    if (orphaned_.erase(buffer)) return -1;
    if (latest_ && latest_->hardware == buffer) return true;
    for (const auto& item : held_) if (item.second->hardware == buffer) return true;
    return false;
  }
  void submit_buffer(AHardwareBuffer* buffer) {
    std::lock_guard<std::mutex> hold(lock_);
    if (!direct_seen_) {
      direct_seen_ = true;
      say_("native panel: first completed Vulkan draw handed to Android as its original hardware buffer");
    }
    auto frame = std::make_shared<Frame>(buffer);
    ++drawn_;
    drawn_changed_.notify_all();
    latest_ = frame;
    if (native_ && link_ >= 0 && showing_) deliver(frame);
  }

  // How many pictures the library has drawn into the window so far.
  uint64_t drawn() {
    std::lock_guard<std::mutex> hold(lock_);
    return drawn_;
  }

  // Waits until more than `before` are, `ms` at most: whether one came.
  bool wait_drawn(uint64_t before, int ms) {
    std::unique_lock<std::mutex> hold(lock_);
    return drawn_changed_.wait_for(hold, std::chrono::milliseconds(ms), [&] { return drawn_ > before; });
  }

  // A second's count, for the log: frames sent, and since the start.
  void note_presented() {
    std::lock_guard<std::mutex> hold(lock_);
    ++presented_;
  }

 private:
  static constexpr int32_t kImages = 8;

  static double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }

  // The reader's thread: a frame the library presented.
  void image_available() {
    std::lock_guard<std::mutex> hold(lock_);
    acquire_frame();
  }

  void acquire_frame() {  // lock_ held
    AImage* image = nullptr;
    int fence = -1;
    media_status_t r = AImageReader_acquireNextImageAsync(reader_, &image, &fence);
    acquire_pending_ = r == AMEDIA_IMGREADER_MAX_IMAGES_ACQUIRED;
    if (acquire_pending_) return;  // retry after a real release instead of recycling an in-use buffer
    if (r != AMEDIA_OK || !image) {
      if (++failures_ <= 5) say_("the display: no image of a presented frame (%d)", r);
      return;
    }
    ++drawn_;
    drawn_changed_.notify_all();
    auto frame = std::make_shared<Frame>(image, fence);
    if (retain_) latest_ = frame;
    if (native_ && link_ >= 0 && showing_) deliver(frame);
  }

  struct Frame {
    Frame(AImage* image, int fence) : image(image), fence(fence) {}
    explicit Frame(AHardwareBuffer* buffer) : image(nullptr), fence(-1), hardware(buffer) {
      AHardwareBuffer_acquire(hardware);
    }
    ~Frame() {
      if (hardware) AHardwareBuffer_release(hardware);
      else if (fence >= 0) AImage_deleteAsync(image, fence);
      else AImage_delete(image);
    }
    AImage* image;
    int fence;
    AHardwareBuffer* hardware = nullptr;
  };

  // Keep the same image lease for every layer displaying it, including a recreated layer.
  void deliver(const std::shared_ptr<Frame>& frame) {
    AHardwareBuffer* buffer = frame->hardware;
    if (!buffer && (AImage_getHardwareBuffer(frame->image, &buffer) != AMEDIA_OK || !buffer)) return;
    const int fence = frame->fence;
    uint64_t id = 0;
    AHardwareBuffer_getId(buffer, &id);
    bool ok = true;
    if (!sent_.count(id)) {
      AHardwareBuffer_Desc d = {};
      AHardwareBuffer_describe(buffer, &d);
      DisplayPacket p = {kDisplayBuffer, static_cast<uint32_t>(id), static_cast<uint32_t>(id >> 32), d.width,
                         d.height};
      ok = send(link_, &p, sizeof p, MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof p) &&
           AHardwareBuffer_sendHandleToUnixSocket(buffer, link_) == 0;
      if (ok) sent_.insert(id);
    }
    const uint32_t seq = ++seq_;
    if (ok) {
      DisplayPacket p = {kDisplayFrame, static_cast<uint32_t>(id), static_cast<uint32_t>(id >> 32), seq,
                         fence >= 0 ? 1u : 0u};
      iovec iov = {&p, sizeof p};
      msghdr msg = {};
      msg.msg_iov = &iov;
      msg.msg_iovlen = 1;
      alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))] = {};
      if (fence >= 0) {
        msg.msg_control = control;
        msg.msg_controllen = sizeof control;
        cmsghdr* cm = CMSG_FIRSTHDR(&msg);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cm), &fence, sizeof(int));
      }
      ok = sendmsg(link_, &msg, MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof p);
    }
    if (!ok) {
      ++dropped_;
      return;
    }
    held_[seq] = frame;
    if (!delivered_first_) {
      AHardwareBuffer_Desc desc = {};
      AHardwareBuffer_describe(buffer, &desc);
      say_("the display: first GPU output buffer delivered to the app: %ux%u", desc.width, desc.height);
      delivered_first_ = true;
    }
    ++frames_;
    const double t = now();
    if (!since_) since_ = t;
    if (t - since_ >= 1.0) {
      say_("the display: %u frames to the app in %.2f s (%u presents asked, %u released, %u dropped, %u taken "
          "back, %zu held)",
          frames_, t - since_, presented_, released_, dropped_, forced_, held_.size());
      since_ = t, frames_ = presented_ = released_ = dropped_ = forced_ = 0;
    }
  }

  void forget_link() {  // lock_ held
    for (const auto& lease : held_) if (auto* b = lease.second->hardware) orphaned_.insert(b);
    held_.clear();
    sent_.clear();
    showing_ = false;
  }

  // The relay, for as long as it lives, again and again: the app may come and go.
  void link_loop() {
    for (;;) {
      int sv[2];
      if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) != 0) {
        say_("the display: no socket pair (%s)", strerror(errno));
        return;
      }
      const std::string command = "exec " + relay_ + " " + std::to_string(sv[1]);
      const pid_t pid = fork();
      if (pid == 0) {
        fcntl(sv[1], F_SETFD, 0);
        for (int fd = 3; fd < 1024; ++fd)
          if (fd != sv[1]) close(fd);
        execl("/system/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
        _exit(127);
      }
      close(sv[1]);
      if (pid < 0) {
        close(sv[0]);
        say_("the display: no relay (%s)", strerror(errno));
        return;
      }
      {
        std::lock_guard<std::mutex> hold(lock_);
        link_ = sv[0];
      }
      for (;;) {
        DisplayPacket p;
        ssize_t n;
        do n = recv(sv[0], &p, sizeof p, 0);
        while (n < 0 && errno == EINTR);
        if (n != static_cast<ssize_t>(sizeof p)) break;
        std::lock_guard<std::mutex> hold(lock_);
        if (p.magic == kDisplayReleased) {
          auto it = held_.find(p.a);
          if (it != held_.end()) {
            held_.erase(it);
            ++released_;
            if (acquire_pending_) acquire_frame();
          }
        } else if (p.magic == kDisplayShowing) {
          const bool showing = p.a != 0;
          if (showing != showing_) say_("the display: the app %s", showing ? "shows it" : "has no surface");
          showing_ = showing;
          // A stationary desktop may never submit another swap. A "showing" message also
          // denotes a replacement surface when both old and new layers exist at the handoff.
          if (showing && native_ && latest_) {
            deliver(latest_);
            say_("the display: replayed the latest GPU frame on the new layer");
          }
        }
      }
      {
        std::lock_guard<std::mutex> hold(lock_);
        if (showing_) say_("the display: the app is gone");
        link_ = -1;
        forget_link();
      }
      close(sv[0]);
      int status = 0;
      waitpid(pid, &status, 0);
      // The relay ends with 0 (this end closed) or 3 (the app went); anything else is a relay
      // that cannot run, or run-as refusing the package.
      if (!WIFEXITED(status) || (WEXITSTATUS(status) != 0 && WEXITSTATUS(status) != 3)) {
        say_("the display: the relay cannot run (%s: status %#x); frames go the panel link's way", relay_.c_str(),
            status);
        return;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
  }

  void (*say_)(const char* fmt, ...);
  uint32_t width_ = 0, height_ = 0;
  std::string relay_;
  AImageReader* reader_ = nullptr;
  ANativeWindow* window_ = nullptr;

  std::mutex lock_;  // all below
  std::condition_variable drawn_changed_;
  bool delivered_first_ = false;
  uint64_t drawn_ = 0;  // images the library queued
  int link_ = -1;
  bool showing_ = false;
  std::set<uint64_t> sent_;          // the buffers this link's app knows
  bool retain_ = false, acquire_pending_ = false, native_ = true;
  std::shared_ptr<Frame> latest_;
  bool direct_seen_ = false;
  std::set<AHardwareBuffer*> orphaned_;
  std::map<uint32_t, std::shared_ptr<Frame>> held_;  // the frames the app has, by sequence
  uint32_t seq_ = 0;
  double since_ = 0;
  uint32_t frames_ = 0, presented_ = 0, released_ = 0, dropped_ = 0, forced_ = 0, failures_ = 0;
};
