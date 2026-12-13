// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <nm2/player.hpp>
#include <thread>

namespace gx_engine {
// The control worker owns both preparation and reclamation. Guitarix may
// deliver activation and buffer changes from its engine thread.
class Nm2Loader {
  struct State {
    unsigned q;
    nm2::Player player;
    double rate = 1;
    float mix = 1;
    bool first = true;
    State(const std::string &file, unsigned fs, unsigned frames,
          unsigned channels)
        : q(frames), player(file, fs, frames, channels) {}
  };
  const unsigned channels;
  std::atomic<unsigned> fs{0}, q{0}, generation{0};
  std::atomic<bool> active{false}, done{false}, reading{false};
  std::atomic<State *> current{nullptr};
  std::atomic<float> hz{0};
  std::atomic<unsigned> supported{0};
  std::mutex file_mutex;
  std::string filename;
  std::unique_ptr<State> owned;
  std::thread worker;
  void publish(std::unique_ptr<State> next) {
    current.store(next.get());
    if (owned)
      while (reading.load())
        std::this_thread::yield();
    owned = std::move(next);
    const auto c = owned ? owned->player.capabilities() : nm2::Capabilities{};
    const bool echo = owned && owned->player.has_echo_rate();
    supported.store((echo ? 8u : 0u) | (c.phase ? 1u : 0u) | (c.depth ? 2u : 0u) |
                    (c.nam ? 4u : 0u));
    hz.store((c.phase || echo) ? owned->player.nominal_hz() : 0);
  }
  void work() {
    unsigned seen = ~0u;
    while (!done.load()) {
      unsigned serial = generation.load();
      if (serial != seen) {
        seen = serial;
        std::string file;
        {
          std::lock_guard<std::mutex> lock(file_mutex);
          file = filename;
        }
        auto frames = q.load(), rate = fs.load();
        std::unique_ptr<State> next;
        try {
          if (active.load() && frames && rate && !file.empty())
            next = std::make_unique<State>(file, rate, frames, channels);
        } catch (const std::exception &e) {
          gx_print_error("NM2 Player", e.what());
        }
        if (serial == generation.load())
          publish(std::move(next));
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    publish(nullptr);
  }

public:
  explicit Nm2Loader(unsigned ch)
      : channels(ch), worker(&Nm2Loader::work, this) {}
  ~Nm2Loader() {
    done.store(true);
    worker.join();
  }
  void format(unsigned rate, unsigned frames) {
    fs.store(rate);
    resize(frames);
  }
  void resize(unsigned frames) {
    q.store(frames);
    ++generation;
  }
  void activate(bool value, unsigned frames) {
    q.store(frames);
    active.store(value);
    ++generation;
  }
  void select(const std::string &file) {
    {
      std::lock_guard<std::mutex> lock(file_mutex);
      filename = file;
    }
    ++generation;
  }
  float frequency() const { return hz.load(); }
  unsigned capabilities() const { return supported.load(); }
  bool audio(int n, float *const in[], float *const out[], double speed,
             float wet, bool hold, std::atomic<float> &seek, float depth,
             float input_gain, float output_gain) noexcept {
    reading.store(true);
    auto *state = current.load();
    bool ok = false;
    if (active.load() && state && n == int(state->q)) {
      float pos = seek.exchange(-1);
      if (pos >= 0)
        state->player.seek_phase(pos);
      const float *input[] = {in[0], channels == 2 ? in[1] : nullptr};
      const auto caps = state->player.capabilities();
      hold = hold && caps.phase;
      if (hold) speed = 0;
      if (caps.depth)
        state->player.set_depth(depth);
      state->player.set_rack_gains(input_gain, output_gain);
      ok = state->player.process_ramp(
          input, out, (state->first || hold) ? speed : state->rate, speed,
          state->first ? wet : state->mix, wet);
      state->rate = speed;
      state->mix = wet;
      state->first = false;
    }
    reading.store(false);
    return ok;
  }
};
} // namespace gx_engine
