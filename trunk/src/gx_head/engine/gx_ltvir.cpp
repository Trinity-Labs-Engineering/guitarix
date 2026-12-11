// SPDX-License-Identifier: GPL-2.0-or-later
#include "gx_ltvir.h"
#include "engine.h"
#include <atomic>
#include <mutex>
#include <thread>

namespace gx_engine {
namespace {
struct Prepared {
  unsigned q;
  ltvir::Player player;
  Prepared(const ltvir::Bank &b, unsigned frames, bool grouped)
      : q(frames), player(b, q, ltvir_backend(b, q, grouped)) {}
};
class Rack final : public PluginDef, public sigc::trackable {
  ParamMap &params;
  EngineControl &engine;
  const unsigned channels;
  Glib::ustring path;
  float rate_control = 1, mix_control = 1;
  bool grouped_control = false, reset_control = false;
  std::atomic<float> rate{1}, mix{1};
  std::atomic<unsigned> reset_requests{0};
  unsigned seen_reset = 0, fs = 0, q = 0;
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
      publish(nullptr);
      return;
    }
    try {
      auto b = ltvir::load_bank(path.raw());
      if (b.fs != int(fs) || b.channels != channels)
        throw std::runtime_error(
            "Bank rate or channel count disagrees with rack");
      publish(std::make_unique<Prepared>(b, q, grouped_control));
    } catch (const std::exception &e) {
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
    const auto request = reset_requests.load(std::memory_order_relaxed);
    bool ok = false;
    if (state && count == int(state->q)) {
      if (request != seen_reset)
        state->player.reset_phase();
      const float *inputs[] = {in[0], channels == 2 ? in[1] : nullptr};
      ok = state->player.process(inputs, out,
                                 rate.load(std::memory_order_relaxed),
                                 mix.load(std::memory_order_relaxed));
    }
    seen_reset = request;
    reading.store(false);
    if (!ok)
      for (unsigned c = 0; c < channels; ++c)
        if (in[c] != out[c])
          std::copy_n(in[c], count, out[c]);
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
                        "Use prototype B", &grouped_control, false);
    reg.registerBoolVar(key("reset").c_str(), "Reset phase", "Bs",
                        "Reset on rising edge", &reset_control, false);
    params[key("rate")].signal_changed_float().connect(
        [this](float v) { rate.store(v); });
    params[key("mix")].signal_changed_float().connect(
        [this](float v) { mix.store(v); });
    params[key("grouped")].signal_changed_bool().connect(
        [this](bool) { reload(); });
    params[key("reset")].signal_changed_bool().connect([this](bool v) {
      if (v)
        ++reset_requests;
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
      b.openHorizontalBox("");
      b.create_fload_switch(sw_button, nullptr, r.key("bank").c_str());
      b.create_small_rackknob(r.key("rate").c_str(), "Rate");
      b.create_small_rackknob(r.key("mix").c_str(), "Mix");
      b.create_switch(sw_switch, r.key("grouped").c_str(), "Grouped");
      b.create_switch(sw_pbutton, r.key("reset").c_str(), "Reset phase");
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
