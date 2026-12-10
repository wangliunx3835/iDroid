// SPDX-License-Identifier: GPL-3.0-or-later

// The app's end of the display link (kernel/display_link.h): the panel's pictures arrive as
// AHardwareBuffers the GPU drew into, and each becomes the buffer of a layer over the panel's
// view (a child of its surface), which SurfaceFlinger composes or scans out as it is. Nothing
// is copied: not into this process, not into a bitmap.
//
// Java (DisplayLink) says what the layer lies on and where; a thread here serves the link.
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <android/native_window_jni.h>
#include <android/surface_control.h>
#include <dlfcn.h>
#include <errno.h>
#include <jni.h>
#include <android/bitmap.h>
#include <poll.h>
#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "../../kernel/display_link.h"
#include "../../third_party/lz4/lz4.h"
#include <limits.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "iDroid", __VA_ARGS__)

enum { kBuffers = 16 };
struct Buffer {
  uint64_t id;
  AHardwareBuffer* buffer;
  uint32_t width, height;
};

// The layer, held by the surface it lies on and by each transaction whose end is yet to come
// (ASurfaceControl_acquire is Android 12's; this runs from 10).
struct Layer {
  ASurfaceControl* control;
  int holds;  // guarded by g_lock
};

static void layer_drop(struct Layer* layer) {  // g_lock held
  if (--layer->holds) return;
  ASurfaceControl_release(layer->control);
  free(layer);
}

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
// Guarded by g_lock.
static ANativeWindow* g_window;
static struct Layer* g_layer;
static int g_left, g_top, g_width, g_height;  // the panel's rectangle on the surface
static int g_shown = 1;                       // the panel is on
static float g_alpha = 0;                     // how much the layer shows (Java's boot animation is under it)
static int64_t g_frames;                      // frames the host has sent, all told
static int g_client = -1;                     // the host's connection
static uint32_t g_generation;                 // of g_client
static int g_raw;
static int g_show_guest_boot;  // a completed guest buffer may show before SpringBoard is ready
static uint64_t g_received, g_applied, g_visible_applied, g_completed;
static int g_last_power, g_last_width, g_last_height;
static float g_last_alpha;

static int g_on_screen;                       // a frame of this client's is the layer's buffer
static uint32_t g_on_screen_seq;
static uint32_t g_frame_width, g_frame_height;  // of the frame on the screen
static struct Buffer g_buffers[kBuffers];
static int g_started;
static float g_rate;      // the pictures a second the layer gets at most (0: not said)
static float g_rate_set;  // what the layer was last told

// The layer's frame rate goes with the next transaction where it changed (g_lock held). The
// call is Android 11's, looked up: this library loads from 10.
static void set_rate(ASurfaceTransaction* t) {
  static void (*set)(ASurfaceTransaction*, ASurfaceControl*, float, int8_t);
  static int looked;
  if (!looked) {
    looked = 1;
    set = (void (*)(ASurfaceTransaction*, ASurfaceControl*, float, int8_t))dlsym(RTLD_DEFAULT,
                                                                                 "ASurfaceTransaction_setFrameRate");
  }
  if (!set || !g_layer || g_rate == g_rate_set) return;
  set(t, g_layer->control, g_rate, 0 /* ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT */);
  g_rate_set = g_rate;
}

static void send_released(int fd, uint32_t seq) {
  struct DisplayPacket p = {kDisplayReleased, seq, 0, 0, 0};
  send(fd, &p, sizeof p, MSG_NOSIGNAL);
}

static void send_showing(void) {  // g_lock held
  if (g_client < 0) return;
  struct DisplayPacket p = {kDisplayShowing, g_layer != NULL, 0, 0, 0};
  send(g_client, &p, sizeof p, MSG_NOSIGNAL);
}

// A transaction's end: the frame it replaced is off the screen once its release fence
// signals. The context is the frame replaced.
struct Shown {
  uint32_t generation;
  uint32_t replaced_seq;
  int fence;
  int counts_frame;
  int has_previous;
  struct Layer* layer;  // held
};

static void finish_release(struct Shown* shown) {
  pthread_mutex_lock(&g_lock);
  if (shown->has_previous && shown->generation == g_generation && g_client >= 0)
    send_released(g_client, shown->replaced_seq);
  layer_drop(shown->layer);
  pthread_mutex_unlock(&g_lock);
  free(shown);
}

static void* finish_after_fence(void* context) {
  struct Shown* shown = context;
  struct pollfd p = {shown->fence, POLLIN, 0};
  while (poll(&p, 1, -1) < 0 && errno == EINTR) {}
  close(shown->fence);
  finish_release(shown);
  return NULL;
}

// Latch timestamps are supplied by SurfaceFlinger, not by our submit loop. Keep recent
// intervals (including stalls). Duplicate transactions can latch at the same vsync.
enum { kLatches = 241 };
static int64_t g_latches[kLatches];
static unsigned g_latch_next, g_latch_count;
static int g_new_series;
static uint64_t g_latch_total;
static void on_complete(void* context, ASurfaceTransactionStats* stats) {
  struct Shown* shown = context;
  if (shown->counts_frame) {
    int64_t ns = ASurfaceTransactionStats_getLatchTime(stats);
    pthread_mutex_lock(&g_lock);
    if (shown->generation == g_generation && shown->layer == g_layer) ++g_completed;
    if (shown->generation == g_generation && shown->layer == g_layer && ns > 0 && g_new_series) {
      g_latch_next = g_latch_count = 0;
      g_new_series = 0;
    }
    if (shown->generation == g_generation && shown->layer == g_layer && ns > 0 &&
        (!g_latch_count || ns > g_latches[(g_latch_next + kLatches - 1) % kLatches])) {
      g_latches[g_latch_next] = ns;
      g_latch_next = (g_latch_next + 1) % kLatches;
      if (g_latch_count < kLatches) ++g_latch_count;
      ++g_latch_total;
    }
    pthread_mutex_unlock(&g_lock);
  }
  shown->fence = shown->has_previous ? ASurfaceTransactionStats_getPreviousReleaseFenceFd(stats, shown->layer->control) : -1;
  if (shown->fence >= 0) {
    struct pollfd p = {shown->fence, POLLIN, 0};
    int ready;
    do ready = poll(&p, 1, 0); while (ready < 0 && errno == EINTR);
    if (ready == 0) {
      // A stalled GPU must not hold the compositor callback thread across surface recreation.
      // The reader bounds the number of distinct images awaiting release.
      pthread_t waiter;
      if (pthread_create(&waiter, NULL, finish_after_fence, shown) == 0) {
        pthread_detach(waiter);
        return;
      }
      finish_after_fence(shown);
      return;
    }
    close(shown->fence);
  }
  finish_release(shown);
}

static void watch_transaction(ASurfaceTransaction* t, int has_previous, int counts_frame) {
  if (!has_previous && !counts_frame) return;
  struct Shown* shown = calloc(1, sizeof *shown);
  shown->generation = g_generation;
  shown->counts_frame = counts_frame;
  shown->has_previous = has_previous;
  shown->replaced_seq = g_on_screen_seq;
  shown->layer = g_layer;
  ++g_layer->holds;
  ASurfaceTransaction_setOnComplete(t, shown, on_complete);
}

static float panel_alpha(void) { return g_show_guest_boot ? 1.f : g_alpha; }

static int can_show_buffer(void) {
  return g_layer && !g_raw && g_shown && g_width > 0 && g_height > 0 && panel_alpha() > 0;
}

static void set_shown(ASurfaceTransaction* t) {
  int visible = g_on_screen && can_show_buffer();
  ASurfaceTransaction_setVisibility(t, g_layer->control,
                                    visible ? ASURFACE_TRANSACTION_VISIBILITY_SHOW : ASURFACE_TRANSACTION_VISIBILITY_HIDE);
  if (visible) ASurfaceTransaction_setBufferAlpha(t, g_layer->control, panel_alpha());
}

// Places the layer and shows or hides it (g_lock held). With a buffer, a frame of it.
static void apply(AHardwareBuffer* buffer, uint32_t width, uint32_t height, int fence, uint32_t seq) {
  if (!g_layer) {
    if (fence >= 0) close(fence);
    if (buffer && g_client >= 0) send_released(g_client, seq);
    return;
  }
  ASurfaceTransaction* t = ASurfaceTransaction_create();
  if (buffer) {
    ASurfaceTransaction_setBuffer(t, g_layer->control, buffer, fence);
    ASurfaceTransaction_setBufferTransparency(t, g_layer->control, ASURFACE_TRANSACTION_TRANSPARENCY_OPAQUE);
    ARect source = {0, 0, (int32_t)width, (int32_t)height};
    ARect dest = {g_left, g_top, g_left + g_width, g_top + g_height};
    if (g_width > 0 && g_height > 0)
      ASurfaceTransaction_setGeometry(t, g_layer->control, &source, &dest, ANATIVEWINDOW_TRANSFORM_IDENTITY);
    int visible = can_show_buffer();
    watch_transaction(t, g_on_screen, visible);
    ++g_applied;
    if (visible) ++g_visible_applied;
    g_last_power = g_shown; g_last_alpha = panel_alpha(); g_last_width = g_width; g_last_height = g_height;
    g_on_screen = 1;
    g_on_screen_seq = seq;
    g_frame_width = width, g_frame_height = height;
  }
  set_shown(t);
  ASurfaceTransaction_setZOrder(t, g_layer->control, 1);
  set_rate(t);
  ASurfaceTransaction_apply(t);
  ASurfaceTransaction_delete(t);
}

static void forget_buffers(void) {
  for (int i = 0; i < kBuffers; ++i) {
    if (g_buffers[i].buffer) AHardwareBuffer_release(g_buffers[i].buffer);
    g_buffers[i].buffer = NULL;
  }
}

static void serve(int fd) {
  pthread_mutex_lock(&g_lock);
  g_client = fd;
  g_latch_next = g_latch_count = 0;
  g_latch_total = g_received = g_applied = g_visible_applied = g_completed = 0;
  g_last_power = g_last_width = g_last_height = 0;
  g_last_alpha = 0;
  ++g_generation;
  g_on_screen = 0;
  send_showing();
  pthread_mutex_unlock(&g_lock);
  LOGI("display link: the host is here");
  for (;;) {
    struct DisplayPacket p;
    char control[CMSG_SPACE(sizeof(int) * 4)];
    struct iovec iov = {&p, sizeof p};
    struct msghdr msg = {0};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof control;
    ssize_t n = recvmsg(fd, &msg, MSG_CMSG_CLOEXEC);
    if (n < 0 && errno == EINTR) continue;
    if (n != (ssize_t)sizeof p) break;
    int fence = -1;
    for (struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
      if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
      int count = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
      for (int i = 0; i < count; ++i) {
        int got;
        memcpy(&got, CMSG_DATA(c) + i * sizeof(int), sizeof got);
        if (fence < 0) fence = got; else close(got);
      }
    }
    uint64_t id = (uint64_t)p.b << 32 | p.a;
    if (p.magic == kDisplayBuffer) {
      if (fence >= 0) close(fence);
      AHardwareBuffer* buffer = NULL;
      if (AHardwareBuffer_recvHandleFromUnixSocket(fd, &buffer) != 0 || !buffer) break;
      pthread_mutex_lock(&g_lock);
      int slot = -1;
      for (int i = 0; i < kBuffers; ++i)
        if (g_buffers[i].buffer && g_buffers[i].id == id) slot = i;
      for (int i = 0; slot < 0 && i < kBuffers; ++i)
        if (!g_buffers[i].buffer) slot = i;
      if (slot < 0) slot = (int)(id % kBuffers);
      if (g_buffers[slot].buffer) AHardwareBuffer_release(g_buffers[slot].buffer);
      g_buffers[slot] = (struct Buffer){id, buffer, p.c, p.d};
      pthread_mutex_unlock(&g_lock);
    } else if (p.magic == kDisplayRaw) {
      if (fence >= 0) close(fence);
      pthread_mutex_lock(&g_lock);
      g_raw = 1;
      apply(NULL, 0, 0, -1, 0);
      pthread_mutex_unlock(&g_lock);
    } else if (p.magic == kDisplayFrame) {
      pthread_mutex_lock(&g_lock);
      struct Buffer* b = NULL;
      for (int i = 0; i < kBuffers; ++i)
        if (g_buffers[i].buffer && g_buffers[i].id == id) b = &g_buffers[i];
      ++g_received;
      if (b) {
        g_raw = 0;
        ++g_frames;
        apply(b->buffer, b->width, b->height, fence, p.c);
      } else {
        if (fence >= 0) close(fence);
        send_released(fd, p.c);
      }
      pthread_mutex_unlock(&g_lock);
    } else {
      if (fence >= 0) close(fence);
      break;
    }
  }
  pthread_mutex_lock(&g_lock);
  g_client = -1;
  ++g_generation;
  g_on_screen = 0;
  forget_buffers();
  apply(NULL, 0, 0, -1, 0);  // the layer hides: what is under it shows
  pthread_mutex_unlock(&g_lock);
  close(fd);
  LOGI("display link: the host is gone");
}

static void* listen_main(void* arg) {
  (void)arg;
  struct sockaddr_un sa = {0};
  sa.sun_family = AF_UNIX;
  const size_t n = strlen(IDROID_DISPLAY_LINK_NAME);
  memcpy(sa.sun_path + 1, IDROID_DISPLAY_LINK_NAME, n);
  int ls = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  if (ls < 0 || bind(ls, (struct sockaddr*)&sa, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n)) != 0 ||
      listen(ls, 1) != 0) {
    LOGI("display link: cannot listen: %s", strerror(errno));
    if (ls >= 0) close(ls);
    return NULL;
  }
  for (;;) {
    int fd = accept4(ls, NULL, NULL, SOCK_CLOEXEC);
    if (fd < 0) {
      if (errno == EINTR) continue;
      break;
    }
    serve(fd);
  }
  close(ls);
  return NULL;
}

// The surface the layer lies on (null: none), from the panel's view.
JNIEXPORT void JNICALL Java_dev_prismguest_panel_DisplayLink_setSurface(JNIEnv* env, jclass cls, jobject surface, jboolean show_guest_boot) {
  (void)cls;
  pthread_mutex_lock(&g_lock);
  if (g_layer) {
    ASurfaceTransaction* t = ASurfaceTransaction_create();
    ASurfaceTransaction_reparent(t, g_layer->control, NULL);
    watch_transaction(t, g_on_screen, 0);
    ASurfaceTransaction_apply(t);
    ASurfaceTransaction_delete(t);
    layer_drop(g_layer);
  }
  if (g_window) ANativeWindow_release(g_window);
  g_layer = NULL;
  g_show_guest_boot = show_guest_boot;
  g_width = g_height = 0;  // geometry belongs to the new SurfaceView
  g_window = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
  ASurfaceControl* control = g_window ? ASurfaceControl_createFromWindow(g_window, "iDroid panel") : NULL;
  if (control) {
    g_layer = calloc(1, sizeof *g_layer);
    g_layer->control = control;
    g_layer->holds = 1;
  }
  g_new_series = 1;  // keep the last visible history for the settings log export
  g_rate_set = 0;  // a new layer has no rate yet
  // The frame that was on the old layer went with it.
  g_on_screen = 0;
  send_showing();
  if (!g_started) {
    g_started = 1;
    pthread_t t;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_create(&t, &attr, listen_main, NULL);
    pthread_attr_destroy(&attr);
  }
  pthread_mutex_unlock(&g_lock);
}

// How many pictures a second the host sends at most.
JNIEXPORT void JNICALL Java_dev_prismguest_panel_DisplayLink_setFrameRate(JNIEnv* env, jclass cls, jfloat hz) {
  (void)env;
  (void)cls;
  pthread_mutex_lock(&g_lock);
  g_rate = hz;
  if (g_layer && g_rate != g_rate_set) {
    ASurfaceTransaction* t = ASurfaceTransaction_create();
    set_rate(t);
    ASurfaceTransaction_apply(t);
    ASurfaceTransaction_delete(t);
  }
  pthread_mutex_unlock(&g_lock);
}

// The panel's rectangle on the surface, in its pixels, and whether the panel is on.
JNIEXPORT void JNICALL Java_dev_prismguest_panel_DisplayLink_setPanel(JNIEnv* env, jclass cls, jint left, jint top,
                                                                   jint width, jint height, jboolean on) {
  (void)env;
  (void)cls;
  pthread_mutex_lock(&g_lock);
  const int was_visible = g_on_screen && can_show_buffer();
  g_left = left, g_top = top, g_width = width, g_height = height;
  g_shown = on;
  if (g_layer) {
    ASurfaceTransaction* t = ASurfaceTransaction_create();
    if (g_on_screen && g_width > 0 && g_height > 0) {
      ARect source = {0, 0, (int32_t)g_frame_width, (int32_t)g_frame_height};
      ARect dest = {g_left, g_top, g_left + g_width, g_top + g_height};
      ASurfaceTransaction_setGeometry(t, g_layer->control, &source, &dest, ANATIVEWINDOW_TRANSFORM_IDENTITY);
    }
    if (!was_visible && g_on_screen && can_show_buffer()) {
      watch_transaction(t, 0, 1);  // reveal of a previously hidden, stationary buffer
      ++g_visible_applied;
    }
    set_shown(t);
    ASurfaceTransaction_apply(t);
    ASurfaceTransaction_delete(t);
  }
  pthread_mutex_unlock(&g_lock);
}

// How much the layer shows, from 0 (hidden) to 1: the panel fades in over the boot animation.
JNIEXPORT void JNICALL Java_dev_prismguest_panel_DisplayLink_setAlpha(JNIEnv* env, jclass cls, jfloat alpha) {
  (void)env;
  (void)cls;
  if (alpha < 0) alpha = 0;
  if (alpha > 1) alpha = 1;
  pthread_mutex_lock(&g_lock);
  if (alpha != g_alpha) {
    const int was_visible = g_on_screen && can_show_buffer();
    g_alpha = alpha;
    if (g_layer) {
      ASurfaceTransaction* t = ASurfaceTransaction_create();
      if (!was_visible && g_on_screen && can_show_buffer()) {
        watch_transaction(t, 0, 1);
        ++g_visible_applied;
      }
      set_shown(t);
      ASurfaceTransaction_apply(t);
      ASurfaceTransaction_delete(t);
    }
  }
  pthread_mutex_unlock(&g_lock);
}

JNIEXPORT jboolean JNICALL Java_dev_prismguest_panel_DisplayLink_hasGuestBuffer(JNIEnv* env, jclass cls) {
  (void)env; (void)cls;
  pthread_mutex_lock(&g_lock);
  int active = g_layer && g_on_screen && !g_raw;
  pthread_mutex_unlock(&g_lock);
  return active ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL Java_dev_prismguest_panel_DisplayLink_presentationState(JNIEnv* env, jclass cls) {
  (void)cls;
  char line[320];
  pthread_mutex_lock(&g_lock);
  snprintf(line, sizeof line, "Boot display: received=%llu applied=%llu visible transactions=%llu completed visible=%llu; last buffer power=%d alpha=%.2f geometry=%dx%d; current surface=%d",
           (unsigned long long)g_received, (unsigned long long)g_applied,
           (unsigned long long)g_visible_applied, (unsigned long long)g_completed,
           g_last_power, g_last_alpha, g_last_width, g_last_height, g_layer != NULL);
  pthread_mutex_unlock(&g_lock);
  return (*env)->NewStringUTF(env, line);
}

// How many frames the host has sent: the panel tells from them when iOS's screen moves.
JNIEXPORT jlong JNICALL Java_dev_prismguest_panel_DisplayLink_frameCount(JNIEnv* env, jclass cls) {
  (void)env;
  (void)cls;
  pthread_mutex_lock(&g_lock);
  int64_t n = g_frames;
  pthread_mutex_unlock(&g_lock);
  return n;
}

JNIEXPORT jlongArray JNICALL Java_dev_prismguest_panel_DisplayLink_latchHistory(JNIEnv* env, jclass cls) {
  (void)cls;
  jlong data[2 + kLatches];
  pthread_mutex_lock(&g_lock);
  unsigned n = g_latch_count;
  data[0] = (jlong)g_latch_total;
  data[1] = (jlong)g_rate;
  for (unsigned i = 0; i < n; ++i)
    data[i+2] = g_latches[(g_latch_next + kLatches - n + i) % kLatches];
  pthread_mutex_unlock(&g_lock);
  jlongArray result = (*env)->NewLongArray(env, (jsize)n + 2);
  if (result) (*env)->SetLongArrayRegion(env, result, 0, (jsize)n + 2, data);
  return result;
}

JNIEXPORT jboolean JNICALL Java_dev_prismguest_panel_DisplayLink_copyBgraRows(
    JNIEnv* env, jclass cls, jobject bitmap, jbyteArray data, jint first, jint rows, jint packed_size) {
  (void)cls;
  AndroidBitmapInfo info;
  if (!bitmap || !data || AndroidBitmap_getInfo(env, bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS ||
      info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 || first < 0 || rows <= 0 ||
      (uint64_t)(uint32_t)first + (uint32_t)rows > info.height) return JNI_FALSE;
  const size_t row = (size_t)info.width * 4;
  const size_t bytes = row * (uint32_t)rows;
  size_t available = (size_t)(*env)->GetArrayLength(env, data);
  if (row > info.stride || bytes > INT_MAX || packed_size < 0 || (size_t)packed_size > bytes ||
      (packed_size ? (size_t)packed_size : bytes) > available) return JNI_FALSE;
  void* pixels = NULL;
  if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS) return JNI_FALSE;
  uint8_t* out = (uint8_t*)pixels + (size_t)first * info.stride;
  int ok = 1;
  if (packed_size) {
    // An Android bitmap can pad each row. Only use a temporary image in that case.
    char* dst = info.stride == row ? (char*)out : (char*)malloc(bytes);
    const char* src = dst ? (*env)->GetPrimitiveArrayCritical(env, data, NULL) : NULL;
    ok = src && LZ4_decompress_safe(src, dst, packed_size, (int)bytes) == (int)bytes;
    if (src) (*env)->ReleasePrimitiveArrayCritical(env, data, (void*)src, JNI_ABORT);
    if (dst != (char*)out) {
      if (ok) for (jint i = 0; i < rows; ++i) memcpy(out + (size_t)i * info.stride, dst + (size_t)i * row, row);
      free(dst);
    }
  } else if (info.stride == row) {
    (*env)->GetByteArrayRegion(env, data, 0, (jsize)bytes, (jbyte*)out);
  } else {
    for (jint i = 0; i < rows && !(*env)->ExceptionCheck(env); ++i)
      (*env)->GetByteArrayRegion(env, data, (jsize)(i * row), (jsize)row, (jbyte*)(out + i * info.stride));
  }
  return AndroidBitmap_unlockPixels(env, bitmap) == ANDROID_BITMAP_RESULT_SUCCESS && ok &&
         !(*env)->ExceptionCheck(env);
}
