// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

namespace Gtk {
class Window;
}
namespace gx_engine {
class GxMachineBase;
}
namespace vir_capture {
void show(Gtk::Window &, gx_engine::GxMachineBase &);

struct Take {
  std::vector<float> dry, wet, model, scratch;
  bool review = false;
  std::atomic<bool> listen_b{false}, broken{false}, stereo{false},
      started{false};
  std::atomic<unsigned> received{0};
  uint32_t origin = 0;
  unsigned sent = 0, cursor = 0;
  float mix = 0;
  float *send(uint32_t stamp, unsigned n, float *normal) noexcept {
    if (review)
      return normal;
    if (!started.load()) {
      origin = stamp;
      started.store(true);
    }
    if (sent >= dry.size())
      return normal;
    if (stamp - origin != sent)
      broken.store(true);
    unsigned count = std::min<size_t>(n, dry.size() - sent);
    auto ptr = dry.data() + sent;
    sent += count;
    if (count == n)
      return ptr;
    if (scratch.size() < n) {
      broken.store(true);
      return normal;
    }
    std::copy_n(ptr, count, scratch.data());
    std::fill(scratch.begin() + count, scratch.begin() + n, 0.f);
    return scratch.data();
  }
  void receive(uint32_t stamp, unsigned n, float *l, float *r) noexcept {
    if (review) {
      const float target = listen_b.load() ? 1.f : 0.f;
      for (unsigned i = 0; i < n; ++i) {
        mix += std::clamp(target - mix, -1.f / 480, 1.f / 480);
        l[i] = r[i] = wet[cursor] + mix * (model[cursor] - wet[cursor]);
        if (++cursor == wet.size())
          cursor = 0;
      }
      return;
    }
    unsigned p = received.load();
    if (p >= wet.size() || !started.load())
      return;
    if (stamp - origin != p)
      broken.store(true);
    unsigned count = std::min<size_t>(n, wet.size() - p);
    std::copy_n(l, count, wet.data() + p);
    if (r) {
      for (unsigned i = 0; i < count; ++i)
        if (std::abs(l[i] - r[i]) > 1e-4f)
          stereo.store(true);
      std::fill_n(l, n, 0.f);
      std::fill_n(r, n, 0.f);
    }
    received.store(p + count);
  }
};

// Buffers belong to GTK. Retire only after the last JACK reader has left.
struct Slot {
  std::atomic<Take *> current{nullptr};
  std::atomic<unsigned> readers{0};
  struct Access {
    Slot &slot;
    Take *take = nullptr;
    bool entered;
    explicit Access(Slot &s) : slot(s), entered(s.current.load() != nullptr) {
      if (entered) {
        slot.readers.fetch_add(1);
        take = slot.current.load();
      }
    }
    ~Access() {
      if (entered)
        slot.readers.fetch_sub(1);
    }
  };
  void stop() {
    current.store(nullptr);
    while (readers.load())
      std::this_thread::yield();
  }
};
inline Slot rack;
} // namespace vir_capture
