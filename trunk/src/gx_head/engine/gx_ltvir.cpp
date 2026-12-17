// SPDX-License-Identifier: GPL-2.0-or-later
#include "gx_ltvir.h"
#include "engine.h"
#include <ltvir/render.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <thread>

namespace gx_engine {
namespace {
struct Prepared {
  unsigned q;
  ltvir::Player player;
  double hz;
  unsigned snapshots, taps;
  float minimum = 0, maximum = 0;
  float previous_rate = 1, previous_mix = 1;
  bool first = true;
  float held_position = -1;
  Prepared(const ltvir::Bank &b, unsigned frames)
      : q(frames), player(b, q, ltvir::direct(b, q)), hz(b.fs / b.period),
        snapshots(b.snapshots), taps(b.length) {
    if (b.mixing && b.mixing->validated.size() == 2) {
      minimum = b.mixing->validated.front();
      maximum = b.mixing->validated.back();
    }
  }
};
class Rack final : public PluginDef, public sigc::trackable {
  ParamMap &params;
  EngineControl &engine;
  static constexpr unsigned channels = 1;
  Glib::ustring path, requested;
  float loaded = 0, channels_display = 0, fs_display = 0;
  float snapshots_display = 0, taps_display = 0, captured_display = 0;
  float error_display = 0;
  bool failed = false;
  std::unique_ptr<Prepared> pending;
  Glib::ustring pending_path;
  float rate_control = 1, mix_control = 1;
  float position_control = 0, hz_display = 0;
  float valid_min_display = 0, valid_max_display = 0;
  std::atomic<float> valid_min{0}, valid_max{0};
  float beats_per_cycle = 4;
  bool reset_control = false;
  bool freeze_control = false, tap_control = false;
  std::atomic<float> rate{1}, mix{1};
  std::atomic<bool> frozen{false};
  std::atomic<float> position{0}, captured_hz{0};
  std::atomic<bool> reset_requested{false};
  std::chrono::steady_clock::time_point last_tap{};
  unsigned fs = 0, q = 0;
  bool active = false;
  std::mutex control;
  std::unique_ptr<Prepared> owned;
  std::atomic<Prepared *> current{nullptr};
  std::atomic<bool> reading{false};
  std::string key(const char *suffix) const {
    return std::string(id) + "." + suffix;
  }
  // All allocation, destruction and waiting remain on the control side.
  void publish(std::unique_ptr<Prepared> next) {
    current.store(next.get());
    if (owned)
      while (reading.load())
        std::this_thread::yield();
    owned = std::move(next);
  }
  std::unique_ptr<Prepared> load(const Glib::ustring &bank) {
    auto b = ltvir::load_bank(bank.raw());
    if (b.fs != int(fs) || b.channels != channels)
      throw std::runtime_error("Expected a mono bank at the JACK sample rate");
    return std::make_unique<Prepared>(b, q);
  }
  void preload() {
    std::lock_guard<std::mutex> lock(control);
    pending.reset();
    if (!requested.empty() && q && fs) {
      try {
        pending_path = requested;
        pending = load(requested);
      } catch (const std::exception &e) {
        gx_print_error(id, e.what());
      }
    }
  }
  void prepare() {
    std::unique_ptr<Prepared> next;
    if (active && fs && q && !path.empty()) {
      try {
        next = pending && pending_path == path && pending->q == q
                   ? std::move(pending) : load(path);
      } catch (const std::exception &e) {
        gx_print_error(id, e.what());
      }
    }
    failed = active && fs && q && !path.empty() && !next;
    captured_hz.store(next ? next->hz : 0);
    valid_min.store(next ? next->minimum : 0);
    valid_max.store(next ? next->maximum : 0);
    publish(std::move(next));
  }
  void resize(unsigned value) {
    std::lock_guard<std::mutex> lock(control);
    q = value;
    prepare();
  }
  void reload() {
    std::lock_guard<std::mutex> lock(control);
    prepare();
  }
  void audio(int count, float *const in[], float *const out[]) noexcept {
    reading.store(true);
    auto *state = current.load();

    bool ok = false;
    if (state && count == int(state->q)) {
      const bool hold = frozen.load();
      const float target = hold ? position.load() : -1;
      // A recalled frozen preset must use its stored phase even after a
      // bank swap. Position automation must not keep restarting a moving LFO.
      if (reset_requested.exchange(false))
        state->player.seek_phase(0);
      if (hold && state->held_position != target)
        state->player.seek_phase(target);
      state->held_position = target;
      const float speed = hold ? 0 : rate.load();
      const float wet = mix.load();
      const float *inputs[] = {in[0], channels == 2 ? in[1] : nullptr};
      ok = state->player.process_ramp(
          inputs, out, state->first || hold ? speed : state->previous_rate,
          speed, state->first ? wet : state->previous_mix, wet);
      state->previous_rate = speed;
      state->previous_mix = wet;
      state->first = false;
    }
    reading.store(false);
    if (!ok)
      for (unsigned c = 0; c < channels; ++c)
        if (in[c] != out[c])
          std::copy_n(in[c], count, out[c]);
  }
  bool refresh_display() {
    // Snapshot the control-side owner without holding the mutex while
    // notifying listeners. Never dereference the audio pointer here.
    unsigned sample_rate, snapshots, taps;
    bool error;
    double hz;
    {
      std::lock_guard<std::mutex> lock(control);
      sample_rate = owned ? fs : 0;
      snapshots = owned ? owned->snapshots : 0;
      taps = owned ? owned->taps : 0;
      hz = owned ? owned->hz : 0;
      error = failed;
    }
    params[key("loaded")].getFloat().set(hz > 0);
    params[key("load_error")].getFloat().set(error);
    params[key("channels")].getFloat().set(hz > 0 ? channels : 0);
    params[key("sample_rate")].getFloat().set(sample_rate);
    params[key("snapshots")].getFloat().set(snapshots);
    params[key("taps")].getFloat().set(taps);
    params[key("captured_hz")].getFloat().set(hz);
    params[key("valid_min")].getFloat().set(valid_min.load());
    params[key("valid_max")].getFloat().set(valid_max.load());
    params[key("hz")].getFloat().set(
        frozen.load() ? 0 : captured_hz.load() * rate.load());
    return true;
  }
  void tap(bool pressed) {
    if (!pressed)
      return;
    const auto now = std::chrono::steady_clock::now();
    const double seconds =
        std::chrono::duration<double>(now - last_tap).count();
    last_tap = now;
    const double hz = captured_hz.load();
    if (hz > 0 && seconds >= 0.12 && seconds <= 5) {
      const double multiple =
          1.0 / (seconds * std::round(beats_per_cycle) * hz);
      params[key("rate")].getFloat().set(std::clamp(multiple, 0.0, 4.0));
    }
  }
  int controls(const ParamReg &reg) {
    params.reg_preset_string(key("prepare"), "Prepare bank", &requested, "", false)
        ->signal_changed()
        .connect([this](const Glib::ustring &) { preload(); });
    reg.registerFloatVar(key("loaded").c_str(), "Bank loaded", "SO",
                         "A validated bank is active", &loaded, 0, 0, 1, 1, nullptr);
    auto diagnostic = [&](const char *suffix, const char *label, float *value,
                          float maximum, float step = 1) {
      reg.registerFloatVar(key(suffix).c_str(), label, "SO", label, value, 0,
                           0, maximum, step, nullptr);
    };
    diagnostic("channels", "Bank channels", &channels_display, 1);
    diagnostic("sample_rate", "Bank sample rate", &fs_display, 384000);
    diagnostic("snapshots", "Bank snapshots", &snapshots_display, 134217728);
    diagnostic("taps", "Taps per response", &taps_display, 134217728);
    diagnostic("captured_hz", "Captured rate in Hz", &captured_display, 192000, 0.001);
    diagnostic("load_error", "Bank load failed", &error_display, 1);
    params.reg_preset_string(key("bank"), "Bank directory", &path, "", true)
        ->signal_changed()
        .connect([this](const Glib::ustring &) { reload(); });
    reg.registerFloatVar(key("rate").c_str(), "Rate", "S",
                         "LFO rate multiplier", &rate_control, 1, 0, 4, 0.01,
                         nullptr);
    reg.registerFloatVar(key("mix").c_str(), "Mix", "S", "Wet fraction",
                         &mix_control, 1, 0, 1, 0.01, nullptr);
    reg.registerBoolVar(key("reset").c_str(), "Reset phase", "Bs",
                        "Reset on rising edge", &reset_control, false);
    reg.registerBoolVar(key("freeze").c_str(), "Freeze", "B",
                        "Hold the selected phase", &freeze_control, false);
    reg.registerBoolVar(
        key("tap").c_str(), "Tap", "Bs",
        "Tap successive beats to set the modulation rate (up to 4x)",
        &tap_control, false);
    reg.registerFloatVar(key("beats").c_str(), "Beats per cycle", "S",
                         "Number of tapped beats per complete sweep",
                         &beats_per_cycle, 4, 1, 16, 1, nullptr);
    reg.registerFloatVar(key("phase_position").c_str(), "Position", "Ss",
                         "Position in the frozen cycle (0 to 1)",
                         &position_control, 0, 0, 1, 0.001, nullptr);
    reg.registerFloatVar(key("hz").c_str(), "Speed in Hz", "SO",
                         "Current modulation cycles per second", &hz_display, 0,
                         0, 192000, 0.001, nullptr);
    reg.registerFloatVar(key("valid_min").c_str(), "Validated minimum Hz", "SO",
                         "Zero means unverified", &valid_min_display, 0, 0,
                         192000, 0.001, nullptr);
    reg.registerFloatVar(key("valid_max").c_str(), "Validated maximum Hz", "SO",
                         "Zero means unverified", &valid_max_display, 0, 0,
                         192000, 0.001, nullptr);
    params[key("freeze")].signal_changed_bool().connect(
        [this](bool v) { frozen.store(v); });
    params[key("phase_position")].signal_changed_float().connect(
        [this](float v) { position.store(v); });
    params[key("tap")].signal_changed_bool().connect(
        sigc::mem_fun(*this, &Rack::tap));
    Glib::signal_timeout().connect(sigc::mem_fun(*this, &Rack::refresh_display),
                                   100);
    params[key("rate")].signal_changed_float().connect(
        [this](float v) { rate.store(v); });
    params[key("mix")].signal_changed_float().connect(
        [this](float v) { mix.store(v); });
    params[key("reset")].signal_changed_bool().connect([this](bool v) {
      if (v) {
        params[key("phase_position")].getFloat().set(0);
        reset_requested.store(true);
      }
    });
    return 0;
  }

public:
  Rack(ParamMap &p, EngineControl &e)
      : PluginDef{}, params(p), engine(e) {
    id = "ltvir";
    name = "LTVIR Mono";
    category = "Modulation";
    version = PLUGINDEF_VERSION;
    description = "Periodic impulse-response bank player";
    mono_audio = [](int n, float *x, float *y, PluginDef *d) {
        float *in[] = {x, nullptr};
        float *out[] = {y, nullptr};
        static_cast<Rack *>(d)->audio(n, in, out);
      };
    set_samplerate = [](unsigned value, PluginDef *d) {
      auto &r = *static_cast<Rack *>(d);
      std::lock_guard<std::mutex> lock(r.control);
      if (r.fs != value) r.pending.reset();
      r.fs = value;
      r.q = r.engine.get_buffersize();
      r.prepare();
    };
    activate_plugin = [](bool start, PluginDef *d) {
      auto &r = *static_cast<Rack *>(d);
      std::lock_guard<std::mutex> lock(r.control);
      if (r.active != start) {
        r.active = start;
        r.q = r.engine.get_buffersize();
        r.prepare();
      }
      return 0;
    };
    register_params = [](const ParamReg &reg) {
      return static_cast<Rack *>(reg.plugin)->controls(reg);
    };
    delete_instance = [](PluginDef *d) { delete static_cast<Rack *>(d); };
    e.signal_buffersize_change().connect(sigc::mem_fun(*this, &Rack::resize));
  }
};
} // namespace
PluginDef *ltvir_plugin(ParamMap &params, EngineControl &engine) {
  return new Rack(params, engine);
}
int ltvir_render(int argc, char **argv) {
  try {
    if (argc != 8 || std::string(argv[5]) != "direct")
      throw std::invalid_argument(
          "--ltvir-render BANK INPUT OUTPUT direct BLOCK START_PHASE");
    auto b = ltvir::load_bank(argv[2]);
    unsigned q = std::stoul(argv[6]);
    double phase = std::stod(argv[7]);
    if (!std::isfinite(phase) || b.channels != 1 || b.fs != 48000)
      throw std::invalid_argument("Expected a mono 48 kHz bank and finite phase");
    ltvir::Player player(b, q, ltvir::direct(b, q));
    player.reset_phase(phase);
    ltvir::render_wav(b, player, q, 1, 1, argv[3], argv[4]);
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "ltvir: " << e.what() << std::endl;
    return 1;
  }
}
} // namespace gx_engine
