// SPDX-License-Identifier: GPL-2.0-or-later
#include "gx_ltvir.h"
#include "engine.h"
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
  float previous_rate = 1, previous_mix = 1;
  bool first = true;
  float held_position = -1;
  Prepared(const ltvir::Bank &b, unsigned frames, bool grouped)
      : q(frames), player(b, q, ltvir_backend(b, q, grouped)) {}
};
class Rack final : public PluginDef, public sigc::trackable {
  ParamMap &params;
  EngineControl &engine;
  const unsigned channels;
  Glib::ustring path;
  float rate_control = 1, mix_control = 1;
  float position_control = 0, hz_display = 0;
  float valid_min_display = 0, valid_max_display = 0;
  std::atomic<float> valid_min{0}, valid_max{0};
  float beats_per_cycle = 4;
  bool grouped_control = true, reset_control = false;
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
  void prepare() {
    valid_min.store(0);
    valid_max.store(0);
    if (!active || !fs || !q || path.empty()) {
      captured_hz.store(0);
      publish(nullptr);
      return;
    }
    try {
      auto b = ltvir::load_bank(path.raw());
      if (b.fs != int(fs) || b.channels != channels)
        throw std::runtime_error(
            "Bank rate or channel count disagrees with rack");
      publish(std::make_unique<Prepared>(b, q, grouped_control));
      captured_hz.store(b.fs / b.period);
      if (b.mixing && b.mixing->validated.size() == 2) {
        valid_min.store(b.mixing->validated.front());
        valid_max.store(b.mixing->validated.back());
      }
    } catch (const std::exception &e) {
      captured_hz.store(0);
      gx_print_error(id, e.what());
      publish(nullptr);
    }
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
      // Apply a recalled position to each new bank, even if the control
      // hasn't changed. Moving playback must ignore position automation.
      const bool hold = frozen.load();
      const float target = hold ? position.load() : -1;
      const bool reset = reset_requested.exchange(false);
      if (hold && (reset || state->held_position != target))
        state->player.seek_phase(target);
      else if (reset)
        state->player.seek_phase(0);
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
    params.reg_preset_string(key("bank"), "Bank directory", &path, "", true)
        ->signal_changed()
        .connect([this](const Glib::ustring &) { reload(); });
    reg.registerFloatVar(key("rate").c_str(), "Rate", "S",
                         "LFO rate multiplier", &rate_control, 1, 0, 4, 0.01,
                         nullptr);
    reg.registerFloatVar(key("mix").c_str(), "Mix", "S", "Wet fraction",
                         &mix_control, 1, 0, 1, 0.01, nullptr);
    reg.registerBoolVar(key("grouped").c_str(), "Grouped outputs", "BN",
                        "Use prototype B", &grouped_control, true);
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
    reg.registerFloatVar(key("phase_position").c_str(), "Position", "S",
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
    params[key("grouped")].signal_changed_bool().connect(
        [this](bool) { reload(); });
    params[key("reset")].signal_changed_bool().connect([this](bool v) {
      if (v) {
        params[key("phase_position")].getFloat().set(0);
        reset_requested.store(true);
      }
    });
    return 0;
  }

public:
  Rack(bool stereo, ParamMap &p, EngineControl &e)
      : PluginDef{}, params(p), engine(e), channels(stereo ? 2 : 1) {
    id = stereo ? "ltvir_st" : "ltvir";
    name = stereo ? "LTVIR Stereo" : "LTVIR Mono";
    category = "Modulation";
    version = PLUGINDEF_VERSION;
    description = "Periodic impulse-response bank player";
    if (stereo)
      stereo_audio = [](int n, float *l, float *r, float *a, float *b,
                        PluginDef *d) {
        float *in[] = {l, r};
        float *out[] = {a, b};
        static_cast<Rack *>(d)->audio(n, in, out);
      };
    else
      mono_audio = [](int n, float *x, float *y, PluginDef *d) {
        float *in[] = {x, nullptr};
        float *out[] = {y, nullptr};
        static_cast<Rack *>(d)->audio(n, in, out);
      };
    set_samplerate = [](unsigned value, PluginDef *d) {
      auto &r = *static_cast<Rack *>(d);
      std::lock_guard<std::mutex> lock(r.control);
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
    load_ui = [](const UiBuilder &b, int form) {
      if (!(form & UI_FORM_STACK))
        return -1;
      auto &r = *static_cast<Rack *>(b.plugin);
      b.openTabBox("");
      b.openVerticalBox("Play");
      b.create_fload_switch(sw_button, nullptr, r.key("bank").c_str());
      b.openHorizontalBox("");
      b.set_next_flags(UI_NUM_SHOW_ALWAYS);
      b.create_small_rackknob(r.key("rate").c_str(), "Rate ×");
      b.create_small_rackknob(r.key("mix").c_str(), "Mix");
      b.create_switch(sw_pbutton, r.key("tap").c_str(), "Tap");
      b.create_switch(sw_switch, r.key("freeze").c_str(), "Freeze");
      b.create_small_rackknob(r.key("phase_position").c_str(), "Position");
      b.create_switch(sw_pbutton, r.key("reset").c_str(), "Reset phase");
      b.closeBox();
      b.closeBox();
      b.openHorizontalBox("Advanced");
      b.create_spin_value(r.key("beats").c_str(), "Beats/cycle");
      b.create_switch(sw_switch, r.key("grouped").c_str(), "Grouped (B)");
      b.create_spin_value(r.key("valid_min").c_str(), "Valid from Hz (0 unknown)");
      b.create_spin_value(r.key("valid_max").c_str(), "To Hz");
      b.closeBox();
      b.closeBox();
      return 0;
    };
    delete_instance = [](PluginDef *d) { delete static_cast<Rack *>(d); };
    e.signal_buffersize_change().connect(sigc::mem_fun(*this, &Rack::resize));
  }
};
} // namespace
PluginDef *ltvir_plugin(bool stereo, ParamMap &params, EngineControl &engine) {
  return new Rack(stereo, params, engine);
}
} // namespace gx_engine
