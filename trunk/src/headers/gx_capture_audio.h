// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

namespace gx_capture {
// The GTK thread owns the buffers. Each JACK callback holds a reader reference
// until it has finished using them. Only the output callback advances the A/B
// loop.
struct Take {
  bool comparison = false;
  unsigned channels = 1;
  std::vector<float> input, left, right, model_left, model_right;
  std::atomic<unsigned> recorded{0};
  std::atomic<bool> started{false}, broken{false}, model{false};
  std::atomic<uint32_t> origin{0};
  unsigned sent = 0, cursor = 0;
  float mix = 0;
  std::vector<float> tail;
  float *send(uint32_t stamp, unsigned n, float *normal) {
    if (comparison)
      return normal;
    if (!started.load(std::memory_order_relaxed)) {
      origin.store(stamp, std::memory_order_relaxed);
      started.store(true, std::memory_order_release);
    }
    if (sent >= input.size())
      return normal;
    if (stamp - origin.load(std::memory_order_relaxed) != sent)
      broken.store(true);
    const unsigned count = std::min<size_t>(n, input.size() - sent);
    auto data = input.data() + sent;
    sent += count;
    if (count == n)
      return data;
    // Continue with silence to the end of the final JACK quantum.
    if (n > tail.size()) {
      broken.store(true);
      return normal;
    }
    std::copy_n(data, count, tail.data());
    std::fill(tail.begin() + count, tail.begin() + n, 0.f);
    return tail.data();
  }
  void receive(uint32_t stamp, unsigned n, float *l, float *r) {
    if (comparison) {
      const float target = model.load(std::memory_order_relaxed) ? 1.f : 0.f;
      for (unsigned i = 0; i < n; ++i) {
        mix += std::clamp(target - mix, -1.f / 480, 1.f / 480);
        l[i] = left[cursor] + mix * (model_left[cursor] - left[cursor]);
        r[i] = right[cursor] + mix * (model_right[cursor] - right[cursor]);
        if (++cursor == left.size())
          cursor = 0;
      }
      return;
    }
    if (!started.load(std::memory_order_acquire))
      return;
    unsigned p = recorded.load(std::memory_order_relaxed);
    if (p >= left.size())
      return;
    if (stamp - origin.load(std::memory_order_relaxed) != p)
      broken.store(true);
    const unsigned count = std::min<size_t>(n, left.size() - p);
    std::copy_n(l, count, left.data() + p);
    std::copy_n(r, count, right.data() + p);
    for (unsigned i = 0; i < count; ++i) {
      l[i] *= 0.125f;
      r[i] *= 0.125f;
    }
    recorded.store(p + count, std::memory_order_release);
  }
};

struct Transport {
  std::atomic<Take *> current{nullptr};
  std::atomic<unsigned> readers{0};
  struct Access {
    Transport &transport;
    Take *take;
    bool entered;
    explicit Access(Transport &t)
        : transport(t), take(nullptr), entered(t.current.load() != nullptr) {
      if (entered) {
        t.readers.fetch_add(1);
        take = t.current.load();
      }
    }
    ~Access() {
      if (entered)
        transport.readers.fetch_sub(1);
    }
  };
  void stop() {
    current.store(nullptr);
    while (readers.load())
      std::this_thread::yield();
  }
};
inline Transport &transport() {
  static Transport t;
  return t;
}
} // namespace gx_capture
