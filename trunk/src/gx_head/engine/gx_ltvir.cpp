// SPDX-License-Identifier: GPL-2.0-or-later
#include "gx_ltvir.h"
#include "engine.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <thread>

#ifdef HAVE_NM2_PLAYER
#include "gx_nm2_loader.h"
#endif
namespace gx_engine {
namespace {
struct Prepared {
  unsigned q;
  ltvir::Player player;
  float previous_rate = 1, previous_mix = 1;
  bool first = true;
  Prepared(const ltvir::Bank &b, unsigned frames, bool grouped)
      : q(frames), player(b, q, ltvir_backend(b, q, grouped)) {}
};
class Rack final : public PluginDef, public sigc::trackable {
  ParamMap &params;
  EngineControl &engine;
  const unsigned channels;
  const bool nm2_mode;
#ifdef HAVE_NM2_PLAYER
  std::unique_ptr<Nm2Loader> loader;
#endif
  Glib::ustring path;
  float rate_control = 1, mix_control = 1;
  float position_control = 0, hz_display = 0;
  float beats_per_cycle = 4;
  float has_rate = 0, has_phase = 0, has_depth = 0, has_nam = 0;
  float depth_percent = 100, nam_input_db = 0, nam_output_db = 0;
  std::atomic<float> depth_scale{1}, input_gain{1}, output_gain{1};
  bool grouped_control = true, reset_control = false;
  bool freeze_control = false, tap_control = false;
  std::atomic<float> rate{1}, mix{1};
  std::atomic<bool> frozen{false};
  std::atomic<float> seek{-1}, captured_hz{0};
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
    } catch (const std::exception &e) {
      captured_hz.store(0);
      gx_print_error(id, e.what());
      publish(nullptr);
    }
  }
  void resize(unsigned value) {
#ifdef HAVE_NM2_PLAYER
    if (loader) {
      loader->resize(value);
      return;
    }
#endif
    std::lock_guard<std::mutex> lock(control);
    q = value;
    prepare();
  }
  void reload() {
#ifdef HAVE_NM2_PLAYER
    if (loader) {
      loader->select(path.raw());
      return;
    }
#endif
    std::lock_guard<std::mutex> lock(control);
    prepare();
  }
  void audio(int count, float *const in[], float *const out[]) noexcept {
#ifdef HAVE_NM2_PLAYER
    if (loader) {
      bool hold = frozen.load();
      if (!loader->audio(count, in, out, rate.load(), mix.load(),
                         hold, seek, depth_scale.load(), input_gain.load(),
                         output_gain.load()))
        for (unsigned c = 0; c < channels; ++c)
          if (in[c] != out[c])
            std::copy_n(in[c], count, out[c]);
      return;
    }
#endif
    reading.store(true);
    auto *state = current.load();

    bool ok = false;
    if (state && count == int(state->q)) {
      const float position = seek.exchange(-1);
      if (position >= 0)
        state->player.seek_phase(position);
      const bool hold = frozen.load();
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
#ifdef HAVE_NM2_PLAYER
    if (loader) {
      const unsigned caps = loader->capabilities();
      params[key("has_rate")].getFloat().set((caps & 9) != 0);
      captured_hz.store(loader->frequency());
      params[key("has_phase")].getFloat().set((caps & 1) != 0);
      params[key("has_depth")].getFloat().set((caps & 2) != 0);
      params[key("has_nam")].getFloat().set((caps & 4) != 0);
    }
#endif
    const bool echo = nm2_mode && has_rate && !has_phase;
    if (echo && rate.load() < .25f) params[key("rate")].getFloat().set(.25f);
    const double effective_rate = echo ? std::max(.25f, rate.load()) : rate.load();
    params[key("hz")].getFloat().set(
        frozen.load() && !echo ? 0 : captured_hz.load() * effective_rate);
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
    params
        .reg_preset_string(key("bank"),
                           nm2_mode ? "Capture file" : "Bank directory", &path,
                           "", true)
        ->signal_changed()
        .connect([this](const Glib::ustring &) { reload(); });
    reg.registerFloatVar(key("rate").c_str(), "Rate", "S",
                         "Speed multiplier for the captured sweep or echo repeats", &rate_control, 1, 0, 4, 0.01,
                         nullptr);
    reg.registerFloatVar(key("mix").c_str(), "Mix", "S", "Wet fraction",
                         &mix_control, 1, 0, 1, 0.01, nullptr);
    if (nm2_mode) {
      reg.registerFloatVar(key("has_rate").c_str(), "Adjustable rate", "SO",
                           "Loaded capture has a sweep or timed echo repeats",
                           &has_rate, 0, 0, 1, 1, nullptr);
      reg.registerFloatVar(key("has_phase").c_str(), "Modulation clock", "SO",
                           "Loaded capture has a modulation phase", &has_phase,
                           0, 0, 1, 1, nullptr);
      reg.registerFloatVar(key("has_depth").c_str(), "Variable depth", "SO",
                           "Loaded capture has a DSP depth parameter",
                           &has_depth, 0, 0, 1, 1, nullptr);
      reg.registerFloatVar(key("has_nam").c_str(), "NAM stage", "SO",
                           "Loaded capture has an audio NAM stage", &has_nam, 0,
                           0, 1, 1, nullptr);
      reg.registerFloatVar(key("depth").c_str(), "Depth (%)", "S",
                           "Percentage of captured modulation depth",
                           &depth_percent, 100, 0, 100, 1, nullptr);
      // Keep the original parameter IDs for saved presets and MIDI mappings.
      reg.registerFloatVar(key("nam_input_db").c_str(), "Input Gain (dB)", "S",
                           "Gain into the NAM stage or the input of a capture without a NAM",
                           &nam_input_db, 0, -24, 24, 0.1, nullptr);
      reg.registerFloatVar(key("nam_output_db").c_str(), "Output Gain (dB)", "S",
                           "Gain on the NAM output or the final mix of a capture without a NAM",
                           &nam_output_db, 0, -24, 24, 0.1, nullptr);
      params[key("depth")].signal_changed_float().connect(
          [this](float v) { depth_scale.store(v * .01f); });
      params[key("nam_input_db")].signal_changed_float().connect(
          [this](float v) { input_gain.store(std::pow(10.f, v / 20.f)); });
      params[key("nam_output_db")].signal_changed_float().connect(
          [this](float v) { output_gain.store(std::pow(10.f, v / 20.f)); });
    }
    if (!nm2_mode)
      reg.registerBoolVar(key("grouped").c_str(), "Grouped outputs", "BN",
                          "Use prototype B", &grouped_control, true);
    reg.registerBoolVar(key("reset").c_str(), "Reset phase", "Bs",
                        "Reset on rising edge", &reset_control, false);
    reg.registerBoolVar(key("freeze").c_str(), "Freeze", "B",
                        "Hold the current phase", &freeze_control, false);
    reg.registerBoolVar(
        key("tap").c_str(), "Tap", "Bs",
        "Tap successive beats to set the modulation rate (up to 4x)",
        &tap_control, false);
    reg.registerFloatVar(key("beats").c_str(), nm2_mode ? "Beats/cycle" : "Beats per cycle", "S",
                         "Beats per sweep or first echo interval, applied on the next tempo tap",
                         &beats_per_cycle, 4, 1, 16, 1, nullptr);
    reg.registerFloatVar(key("phase_position").c_str(), "Position", "Ss",
                         "Seek to this position in the cycle (0 to 1)",
                         &position_control, 0, 0, 1, 0.001, nullptr);
    reg.registerFloatVar(key("hz").c_str(), "Speed in Hz", "SO",
                         "Current modulation cycles per second", &hz_display, 0,
                         0, 192000, 0.001, nullptr);
    params[key("freeze")].signal_changed_bool().connect(
        [this](bool v) { frozen.store(v); });
    params[key("phase_position")].signal_changed_float().connect(
        [this](float v) { seek.store(v); });
    params[key("tap")].signal_changed_bool().connect(
        sigc::mem_fun(*this, &Rack::tap));
    Glib::signal_timeout().connect(sigc::mem_fun(*this, &Rack::refresh_display),
                                   100);
    params[key("rate")].signal_changed_float().connect(
        [this](float v) { rate.store(v); });
    params[key("mix")].signal_changed_float().connect(
        [this](float v) { mix.store(v); });
    if (!nm2_mode)
      params[key("grouped")].signal_changed_bool().connect(
          [this](bool) { reload(); });
    params[key("reset")].signal_changed_bool().connect([this](bool v) {
      if (v) {
        params[key("phase_position")].getFloat().set(0);
        seek.store(0);
      }
    });
    return 0;
  }

public:
  Rack(bool stereo, ParamMap &p, EngineControl &e, bool nm2)
      : PluginDef{}, params(p), engine(e), channels(stereo ? 2 : 1),
        nm2_mode(nm2) {
    id = stereo ? "ltvir_st" : "ltvir";
    name = stereo ? "LTVIR Stereo" : "LTVIR Mono";
#ifdef HAVE_NM2_PLAYER
    if (nm2) {
      id = stereo ? "nm2_st" : "nm2";
      name = stereo ? "NM2 Player Stereo" : "NM2 Player Mono";
      loader = std::make_unique<Nm2Loader>(channels);
    }
#endif
    category = "Modulation";
    version = PLUGINDEF_VERSION;
    description = nm2 ? "Load a self-contained NM2 capture"
                      : "Periodic impulse-response bank player";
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
#ifdef HAVE_NM2_PLAYER
      if (r.loader) {
        r.loader->format(value, r.engine.get_buffersize());
        return;
      }
#endif
      std::lock_guard<std::mutex> lock(r.control);
      r.fs = value;
      r.q = r.engine.get_buffersize();
      r.prepare();
    };
    activate_plugin = [](bool start, PluginDef *d) {
      auto &r = *static_cast<Rack *>(d);
#ifdef HAVE_NM2_PLAYER
      if (r.loader) {
        r.loader->activate(start, r.engine.get_buffersize());
        return 0;
      }
#endif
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
      if (r.nm2_mode) {
        b.openVerticalBox("");
        b.create_fload_switch(sw_button, nullptr, r.key("bank").c_str());
        b.openHorizontalBox("");
        auto knob = [&](const char *id, const char *label) {
          b.set_next_flags(UI_NUM_SHOW_ALWAYS);
          b.create_big_rackknob(r.key(id).c_str(), label);
        };
        knob("mix", "Mix");
        knob("rate", "Rate ×");
        knob("depth", "Depth (%)");
        knob("nam_input_db", "Input Gain (dB)");
        knob("nam_output_db", "Output Gain (dB)");
        b.closeBox();
        b.openHorizontalhideBox(r.key("has_rate.advanced").c_str());
        b.set_next_flags(UI_LABEL_INVERSE);
        b.create_switch(sw_switch, r.key("freeze").c_str(), "Freeze");
        b.create_master_slider(r.key("phase_position").c_str(), "Position");
        b.set_next_flags(UI_LABEL_INVERSE);
        b.create_spin_value(r.key("beats").c_str(), "Beats/cycle");
        b.closeBox();
        b.openHorizontalhideBox(r.key("has_rate").c_str());
        b.create_switch(sw_pbutton, r.key("tap").c_str(), "Tap tempo");
        b.create_switch(sw_pbutton, r.key("reset").c_str(), "Reset phase");
        b.closeBox();
        b.closeBox();
        return 0;
      }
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
      if (!r.nm2_mode)
        b.create_switch(sw_switch, r.key("grouped").c_str(), "Grouped (B)");
      b.closeBox();
      b.closeBox();
      return 0;
    };
    delete_instance = [](PluginDef *d) { delete static_cast<Rack *>(d); };
    e.signal_buffersize_change().connect(sigc::mem_fun(*this, &Rack::resize));
  }
};
} // namespace
PluginDef *ltvir_plugin(bool stereo, ParamMap &params, EngineControl &engine,
                        bool nm2) {
  return new Rack(stereo, params, engine, nm2);
}
} // namespace gx_engine
