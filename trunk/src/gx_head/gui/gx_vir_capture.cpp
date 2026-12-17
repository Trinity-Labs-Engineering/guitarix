// SPDX-License-Identifier: GPL-2.0-or-later
#include "gx_vir_pedal.h"
#include <filesystem>
#include <fstream>
#include <guitarix.h>
#include <iomanip>
#include <json.hpp>
#include <sndfile.h>
#include <sstream>
#include <unistd.h>

namespace vir_capture {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

static std::string text(const fs::path &file) {
  std::ifstream stream(file);
  return {std::istreambuf_iterator<char>(stream), {}};
}
static std::string fixed(double value, int digits = 1) {
  std::ostringstream out;
  out << std::fixed << std::setprecision(digits) << value;
  return out.str();
}
static std::vector<float> load(const fs::path &file, int channels) {
  SF_INFO info{};
  std::unique_ptr<SNDFILE, decltype(&sf_close)> wav(
      sf_open(file.c_str(), SFM_READ, &info), sf_close);
  if (!wav || info.channels != channels || info.frames <= 0 ||
      info.frames > 48000 * 900 || info.samplerate != 48000)
    throw std::runtime_error("Unexpected 48 kHz WAV layout.");
  std::vector<float> x(info.frames * channels);
  if (sf_readf_float(wav.get(), x.data(), info.frames) != info.frames)
    throw std::runtime_error("Short WAV read.");
  return x;
}
static void store(const fs::path &file, const std::vector<float> &x,
                  int channels) {
  SF_INFO info{};
  info.channels = channels;
  info.samplerate = 48000;
  info.format = SF_FORMAT_WAV | SF_FORMAT_FLOAT;
  auto wav = sf_open(file.c_str(), SFM_WRITE, &info);
  if (!wav)
    throw std::runtime_error("Could not create return WAV.");
  auto n = sf_writef_float(wav, x.data(), x.size() / channels);
  if (sf_close(wav) || n != sf_count_t(x.size() / channels))
    throw std::runtime_error("Incomplete return WAV. Check free space.");
}

class Studio : public Gtk::Dialog {
  gx_engine::GxMachineBase &machine;
  gx_jack::GxJack &jack;
  Gtk::Box settings{Gtk::ORIENTATION_HORIZONTAL, 8},
      buttons{Gtk::ORIENTATION_HORIZONTAL, 8};
  Gtk::ComboBoxText source, profile, level;
  Gtk::Button start{"Start capture"}, listen{"Listen to A"},
      toggle{"Switch to B"}, save{"Save bank"};
  Gtk::Entry name;
  Gtk::Label guide, step, metrics, location, details;
  Gtk::DrawingArea scope;
  Gtk::Image image;
  Gtk::ProgressBar bar;
  std::unique_ptr<Take> take;
  std::unique_ptr<Pedal> pedal;
  fs::path folder, bin;
  std::string action, stage;
  Json config;
  sigc::connection timer, exit;
  gx_child_process::GxChild *child = nullptr;
  unsigned previous = 0, links = 0;
  float peak = 0;
  unsigned long long xruns = 0;
  Clock::time_point last;
  bool pair = false, bypass = false, calibrated = false, failed = false,
       finished = false;
  int amp = 0;
  float gain = 0;

  void restore() {
    if (!bypass)
      return;
    machine.set_parameter_value("tube.select", amp);
    machine.set_parameter_value("amp2.stage2.gain1", gain);
    bypass = false;
  }
  void detach() {
    rack.stop();
    if (pedal)
      pedal->slot.stop();
  }
  void stop() {
    detach();
    restore();
    exit.disconnect();
    if (child) {
      child->kill();
      child = nullptr;
    }
    pedal.reset();
  }
  template <class F> void guard(F f) {
    try {
      f();
    } catch (const std::exception &e) {
      stop();
      failed = true;
      step.set_text(e.what());
      bar.set_text("Stopped  ·  Close and reopen to retry");
      start.set_sensitive(false);
      settings.set_sensitive(false);
      toggle.set_sensitive(false);
      listen.set_sensitive(false);
      save.set_sensitive(false);
    }
  }
  void write_config() {
    std::ofstream out(folder / "session.json");
    out << config.dump(2) << std::endl;
    if (!out)
      throw std::runtime_error("Cannot write session. Check free space.");
  }
  void worker(const std::string &task) {
    action = task;
    fs::remove(folder / "done.txt");
    const std::string program = bin / "ltvir-capture-worker",
                      renderer = bin / "vir-render";
    if (access(program.c_str(), X_OK) || access(renderer.c_str(), X_OK))
      throw std::runtime_error(
          "Install the LTVIR worker with ./init.sh --rate-demo.");
    const char *args[] = {program.c_str(), action.c_str(), folder.c_str(),
                          renderer.c_str(), nullptr};
    child = gx_child_process::childprocs.launch("ltvir-studio", args, SIGTERM);
    if (!child)
      throw std::runtime_error("Cannot start capture worker.");
    exit = child->terminated.connect([this](bool) {
      child = nullptr;
      guard([&]() {
        if (text(folder / "done.txt") != action) {
          auto why = text(folder / "error.txt");
          throw std::runtime_error(
              why.empty() ? "Worker did not finish. Check the launch terminal."
                          : why);
        }
        config = Json::parse(text(folder / "session.json"));
        if (action == "setup")
          arm(pedal ? "loop" : "pilot");
        else if (action == "calibrate") {
          calibrated = true;
          step.set_text("Cable delay  ·  " +
                        std::to_string(config.at("delay").get<int>()) +
                        " samples");
          guide.set_text(
              "Insert the pedal in place of the cable. Keep the same levels "
              "and ports. Enable the effect and leave its controls fixed.");
          bar.set_text("Waiting for pedal");
          start.set_label("Record pedal");
          start.set_sensitive(true);
        } else if (action == "levels") {
          arm(config.at("levels_ready").get<bool>() ? "pilot" : "levels");
        } else if (action == "schedule") {
          details.set_text(fixed(config["clock"]["hz"], 5) + " Hz   ·   " +
                           std::to_string(config["N"].get<int>()) +
                           " phases   ·   " +
                           std::to_string(config["L"].get<int>()) +
                           " taps   ·   Two levels");
          if (config["clock"].contains("detected"))
            details.set_text("Two rotors   ·   " +
                             fixed(config["clock"]["detected"][0], 4) +
                             " and " + fixed(config["clock"]["detected"][1], 4) +
                             " Hz   ·   Two click levels");
          arm("take");
        } else
          ready();
      });
    });
  }
  void routes() {
    if (!pedal)
      return;
    auto output = pedal->peer(pedal->out), input = pedal->peer(pedal->in);
    if (pair) {
      output += " | " + pedal->peer(pedal->out_r);
      input += " | " + pedal->peer(pedal->in_r);
    }
    if (config.contains("send") &&
        (config["send"] != output || config["return"] != input ||
         links != pedal->changes.load()))
      throw std::runtime_error("Pedal routing changed. Calibrate again.");
    links = pedal->changes.load();
    config["send"] = output;
    config["return"] = input;
  }
  void begin() {
    if (jack.get_jack_sr() != 48000 ||
        machine.get_state() != gx_engine::kEngineOn)
      throw std::runtime_error("Enable Guitarix and use a 48 kHz session.");
    start.set_sensitive(false);
    settings.set_sensitive(false);
    if (calibrated) {
      routes();
      arm(config.value("auto_levels", false) ? "levels" : "pilot");
      return;
    }
    const char *dir = g_getenv("LTVIR_SESSION_DIR");
    fs::path root =
        dir ? fs::path(dir)
            : fs::path(g_get_user_data_dir()) / "ltvir" / "Captures";
    fs::create_directories(root);
    auto stamp = Glib::DateTime::create_now_utc().format("%Y%m%d-%H%M%S").raw();
    std::string pattern = root / (stamp + "-XXXXXX");
    if (!g_mkdtemp(pattern.data()))
      throw std::runtime_error("Cannot create the capture folder.");
    folder = pattern;
    location.set_text(pattern);
    location.set_tooltip_text(pattern);
    config = {{"external", bool(pedal)},
              {"channels", pair ? 2 : 1},
              {"auto_levels", bool(pedal) && !pair},
              {"profile", profile.get_active_row_number()},
              {"trim_db", -6 * level.get_active_row_number()},
              {"preset", machine.get_current_name().raw()},
              {"jack_quantum", jack.get_jack_bs()},
              {"started_utc", stamp}};
    if (!pedal) {
      config["delay"] = 0;
      amp = machine.get_parameter_value<int>("tube.select");
      gain = machine.get_parameter_value<float>("amp2.stage2.gain1");
      bypass = true;
      machine.set_parameter_value(
          "tube.select",
          int(machine.get_parameter("tube.select").getUpperAsFloat()));
      machine.set_parameter_value("amp2.stage2.gain1", 0.f);
    }
    routes();
    const uint64_t reserve[] = {64, 160, 320, 768, 512};
    if (fs::space(folder).available <
        (uint64_t(384) +
         reserve[profile.get_active_row_number()] * (pair ? 4 : 1)) *
            1024 * 1024)
      throw std::runtime_error("Insufficient recording space. Free storage or "
                               "choose a smaller profile.");
    write_config();
    step.set_text("Preparing the 48 kHz probe");
    worker("setup");
  }
  void arm(std::string label) {
    if (jack.get_jack_bs() != config["jack_quantum"] ||
        jack.get_jack_sr() != 48000)
      throw std::runtime_error(
          "Audio clock or buffer changed. Restart capture.");
    stage = label;
    take = std::make_unique<Take>();
    take->pair = pair;
    take->dry = load(folder / (stage + "-send.wav"), take->channels());
    take->wet.resize(take->dry.size());
    take->scratch.resize(16384 * take->channels());
    previous = 0;
    peak = 0;
    last = Clock::now();
    routes();
    xruns = pedal ? pedal->xruns.load() : jack.get_xrun_count();
    if (pedal)
      pedal->slot.current.store(take.get());
    else
      rack.current.store(take.get());
    step.set_text(
        stage == "levels" ? "Check bass response and headroom at " +
                                fixed(config.at("level_db"), 0) + " dB"
        : stage == "pilot"  ? "01   Find the LFO period from repeating noise"
        : stage == "loop" ? "Measure the cable round trip with two noise bursts"
                          : "02   Leave space for the last response to decay");
  }
  void progress() {
    if (failed || finished)
      return;
    if (child) {
      bar.pulse();
      bar.set_text(action == "fit" ? "Building and checking the bank"
                                   : "Analysing the recording");
      auto msg = text(folder / "status.txt");
      if (!msg.empty())
        step.set_text(msg);
      return;
    }
    if (!take || take->review)
      return;
    unsigned p = take->received.load();
    if (p != previous)
      last = Clock::now();
    for (unsigned i = previous * take->channels(); i < p * take->channels();
         i++)
      peak = std::max(peak, std::abs(take->wet[i]));
    metrics.set_text(
        "Return peak   " +
        (peak > 0 ? fixed(20 * std::log10(peak)) + " dBFS" : "Silence") +
        "     ·     Scope shows the last 0.5 seconds");
    if (peak >= .999f)
      throw std::runtime_error("Return clipped. Reduce the gain and retry.");
    previous = p;
    if (take->broken.load() || Clock::now() - last > std::chrono::seconds(4) ||
        jack.get_jack_sr() != 48000 ||
        jack.get_jack_bs() != config["jack_quantum"] ||
        (pedal && (pedal->gone.load() || pedal->changes.load() != links)))
      throw std::runtime_error("Interrupted audio or changed routing. Check "
                               "the clock, ports and buffer.");
    if (pedal)
      routes();
    scope.queue_draw();
    bar.set_fraction(double(p) / take->frames());
    bar.set_text(fixed(p / 48000.) + " / " + fixed(take->frames() / 48000.) +
                 " s");
    if (stage == "take") {
      const auto &s = config["sections"];
      std::string label;
      if (p >= s["Record guitar for A/B"])
        label = "05   Guitar DI  ·  independent listening test";
      else if (p >= s["Test on new noise"])
        label = "04   Fresh noise  ·  held-out accuracy";
      else if (p >= s["Select N and L"])
        label = "03   Validation noise  ·  choose phases and tail length";
      else if (p >= s["Repeat check"])
        label = "02   Closing click  ·  check cycle repeatability";
      else {
        const auto &onsets = config["onsets"];
        auto count =
            std::upper_bound(onsets.begin(), onsets.end(), p) - onsets.begin();
        const bool right = pair && p >= s["Right quiet"];
        const bool full = right ? p >= s["Right full"] : p >= s["Full clicks"];
        label =
            std::string(pair ? (right ? "02   Right" : "02   Left") : "02") +
            (full ? "   Full clicks" : "   Quiet clicks") + "   ·   " +
            std::to_string(count) + " / " + std::to_string(onsets.size()) +
            " responses";
      }
      step.set_text(label);
    }
    if (p != take->frames())
      return;
    detach();
    auto lost = (pedal ? pedal->xruns.load() : jack.get_xrun_count()) - xruns;
    config[stage + "_xruns"] = lost;
    write_config();
    store(folder / (stage + "-return.wav"), take->wet, take->channels());
    if (lost)
      throw std::runtime_error(
          "Audio xrun during recording. Increase the JACK buffer and retry.");
    if (take->stereo.load())
      throw std::runtime_error(
          "Stereo return detected. Use a mono rack for this capture.");
    take.reset();
    if (stage == "take") {
      restore();
      pedal.reset();
      step.set_text("06   Building output-phase snapshots");
      worker("fit");
    } else
      worker(stage == "loop" ? "calibrate"
             : stage == "levels" ? "levels"
                                 : "schedule");
  }
  void ready() {
    finished = true;
    bar.set_fraction(1);
    bar.set_text("Capture complete");
    step.set_text(
        "07   Review  ·  Same guitar and playback position on both sides");
    auto scores = Json::parse(text(folder / "scores.json"));
    details.set_text("One cycle   ·   " + fixed(config["clock"]["hz"], 5) +
                     " Hz   ·   " + std::to_string(scores["trials"].size()) +
                     " banks compared");
    guide.set_text(
        scores["L"] == 1
            ? "One tap is enough. The curve shows gain over a cycle, with zero "
              "at the grey line. Compare A and B on separate monitors at low "
              "volume."
            : "The map shows one cycle from left to right. Delay increases "
              "downwards. Bright cells are stronger taps. Listen at low volume "
              "using separate monitor outputs.");
    if (scores.contains("rotary")) {
      const auto &rates = scores.at("rotary").at("rates_hz");
      details.set_text("Bass " + fixed(rates.at(0), 5) + " Hz   ·   Treble " +
                       fixed(rates.at(1), 5) + " Hz");
      guide.set_text("The map follows one bass rotation with the treble "
                     "rotor moving independently. Rate scales both speeds.");
    }
    image.set((folder / "phase.ppm").string());
    image.show();
    scope.hide();
    metrics.set_text(text(folder / "status.txt"));
    listen.set_sensitive(true);
    save.set_sensitive(true);
    name.set_sensitive(true);
  }
  void audition() {
    if (take) {
      detach();
      take.reset();
      toggle.set_sensitive(false);
      listen.set_label("Listen to A");
      return;
    }
    take = std::make_unique<Take>();
    take->review = true;
    take->pair = pair;
    take->wet = load(folder / "original.wav", take->channels());
    take->model = load(folder / "model.wav", take->channels());
    if (take->wet.size() != take->model.size())
      throw std::runtime_error("Mismatched listening clips.");
    float peak = 1.f;
    for (auto v : {&take->wet, &take->model})
      for (float x : *v)
        peak = std::max(peak, std::abs(x));
    for (auto v : {&take->wet, &take->model})
      for (size_t i = 0; i < v->size(); ++i)
        (*v)[i] *= .5f *
                   std::min<size_t>({240, i / take->channels(),
                                     (v->size() - 1 - i) / take->channels()}) /
                   (240.f * peak);
    rack.current.store(take.get());
    listen.set_label("Stop A/B");
    toggle.set_sensitive(true);
    toggle.set_label("Switch to B");
    step.set_text("A   ·   Recorded return");
  }
  void publish() {
    auto title = name.get_text().raw();
    if (title.empty() || title.size() > 100 || title[0] == '.' ||
        title.find('/') != std::string::npos) {
      step.set_text("Use a short bank name without slashes or an initial dot.");
      return;
    }
    fs::path dest = folder / (title + ".vir");
    if (fs::exists(dest)) {
      step.set_text("Choose a different name.");
      return;
    }
    fs::rename(folder / "candidate.vir", dest);
    location.set_text(dest.string());
    location.set_tooltip_text(dest.string());
    step.set_text(
        pair ? "Saved  ·  Open this folder in LTVIR Stereo"
             : "Saved  ·  Open this folder with Choose bank in LTVIR Mono");
    save.set_sensitive(false);
    name.set_sensitive(false);
  }
  bool draw(const Cairo::RefPtr<Cairo::Context> &cr) {
    double w = scope.get_allocated_width(), h = scope.get_allocated_height();
    cr->set_source_rgb(.06, .095, .12);
    cr->paint();
    unsigned end = take && !take->review ? take->received.load() : 0;
    for (unsigned lane : {0, 1}) {
      double y = h * (lane ? .75 : .25);
      cr->set_source_rgb(lane ? .32 : .98, lane ? .89 : .72, lane ? .75 : .36);
      cr->move_to(10, y + 4);
      cr->show_text(lane ? "Return" : "Send");
      unsigned begin = end > 24000 ? end - 24000 : 0;
      cr->set_line_width(1);
      for (int x = 76; x < w; x++) {
        unsigned a = begin + unsigned((x - 76) * 24000 / (w - 76));
        unsigned b =
            std::min(end, begin + unsigned((x - 75) * 24000 / (w - 76)));
        float peak = 0;
        if (a < b) {
          const auto &v = lane ? take->wet : take->dry;
          for (unsigned i = a * take->channels(); i < b * take->channels(); i++)
            peak = std::max(peak, std::abs(v[i]));
        }
        double size = std::max(.5, std::min(1., double(peak) * 6) * h * .21);
        cr->move_to(x, y - size);
        cr->line_to(x, y + size);
      }
      cr->stroke();
    }
    return true;
  }
  void select_route() {
    pedal.reset();
    pair = source.get_active_row_number() >= 2;
    const int old = profile.get_active_row_number();
    profile.remove_all();
    profile.append(pair ? "Quick · 256 × 640" : "Quick · 256 × 512");
    profile.append("Detail · 1024 × 1536");
    profile.append("Dense · 4096 × 1024");
    if (!pair) {
      profile.append("Long · 4096 × 4096");
      profile.append("Denser · 4096 × 2048");
    }
    profile.set_active(old < 0 || (pair && old >= 3) ? 0 : old);
    details.set_text(
        pair ? "48 kHz   ·   Stereo   ·   Probe left then right   ·   One "
               "shared LFO"
             : "48 kHz   ·   Mono   ·   One free-running LFO   ·   0.15–12 Hz");
    if (source.get_active_row_number() % 2 == 1) {
      if (!pair)
        details.set_text("48 kHz   ·   Mono   ·   Use Detail for two rotors. "
                         "Send trim limits automatic level checks.");
      pedal = std::make_unique<Pedal>();
      pedal->open(pair);
      const std::string client = jack_get_client_name(pedal->client);
      if (pair)
        guide.set_text("Patch " + client +
                       " send and return to the left codec pair, send_R and "
                       "return_R to the right. Connect both cables directly. "
                       "Disable monitoring and start with low levels.");
      else
        guide.set_text(
            "Patch " + client +
            ":send to one free codec output and one free codec input to " +
            client +
            ":return. Connect those jacks directly first. Disable monitoring "
            "and "
            "use low hardware levels.");
      start.set_label("Calibrate cable");
    } else {
      if (pair)
        guide.set_text("Measure the stereo section alone. Left and right "
                       "clicks measure all four paths. Disconnect external "
                       "inserts and keep controls fixed.");
      else
        guide.set_text("Measure the mono rack with the built-in amp bypassed. "
                       "Keep settings "
                       "fixed. The main outputs are muted during the probes. "
                       "Disconnect any "
                       "external insert or send first.");
      start.set_label("Start capture");
    }
  }

public:
  Studio(Gtk::Window &parent, gx_engine::GxMachineBase &m)
      : Gtk::Dialog("LTVIR Capture", parent, true), machine(m),
        jack(*m.get_jack()),
        bin(fs::read_symlink("/proc/self/exe").parent_path()) {
    auto box = get_content_area();
    box->set_border_width(16);
    box->set_spacing(10);
    set_default_size(610, -1);
    source.append("Guitarix rack");
    source.append("Physical pedal");
    source.append("Stereo rack");
    source.append("Stereo pedal");
    source.set_active(g_getenv("LTVIR_STEREO_CAPTURE") ? 2 : 0);
    profile.set_tooltip_text(
        "Measured phase count and impulse length in samples. A fitted delay "
        "can use more playback phases.");
    for (auto s : {"0 dB", "−6 dB", "−12 dB", "−18 dB"})
      level.append(s);
    level.set_active(1);
    level.set_tooltip_text(
        "Maximum send trim for mono pedals. Full click peaks at −12 dBFS before trim.");
    settings.pack_start(source);
    settings.pack_start(profile);
    settings.pack_start(level);
    for (auto l : {&guide, &details, &metrics, &step, &location}) {
      l->set_xalign(0);
      l->set_line_wrap(true);
      l->set_max_width_chars(72);
    }
    location.set_selectable(true);
    location.set_ellipsize(Pango::ELLIPSIZE_MIDDLE);
    details.set_text(
        "48 kHz   ·   Mono   ·   One free-running LFO   ·   0.15–12 Hz");
    auto describe = [this]() {
      if (profile.get_active_row_number() < 0)
        return;
      const char *stereo_times[] = {"about 1 min", "about 3 min", "about 8 min",
                                    "over 15 min · choose Detail or Dense"};
      const char *durations[] = {"about 45 s", "about 2 min", "about 4 min",
                                 "about 13 min", "about 7 min"};
      step.set_text(std::string("Recording takes ") +
                    (source.get_active_row_number() >= 2
                         ? stereo_times
                         : durations)[profile.get_active_row_number()] +
                    ". Noise finds the rate. Two click passes measure the "
                    "changing filter.");
    };
    profile.signal_changed().connect(describe);

    describe();
    bar.set_show_text(true);
    bar.set_text("Ready");
    scope.set_size_request(512, 100);
    scope.signal_draw().connect(sigc::mem_fun(*this, &Studio::draw));
    name.set_text("My capture");
    name.set_sensitive(false);
    for (auto b : {&listen, &toggle, &save})
      b->set_sensitive(false);
    buttons.pack_start(listen, Gtk::PACK_SHRINK);
    buttons.pack_start(toggle, Gtk::PACK_SHRINK);
    buttons.pack_start(name);
    buttons.pack_start(save, Gtk::PACK_SHRINK);
    for (Gtk::Widget *w : std::vector<Gtk::Widget *>{
             &settings, &guide, &start, &details, &scope, &image, &step, &bar,
             &metrics, &buttons, &location})
      box->pack_start(*w, Gtk::PACK_SHRINK);
    source.signal_changed().connect(
        [this]() { guard([this]() { select_route(); }); });
    start.signal_clicked().connect([this]() { guard([this]() { begin(); }); });
    listen.signal_clicked().connect(
        [this]() { guard([this]() { audition(); }); });
    toggle.signal_clicked().connect([this]() {
      bool b = !take->listen_b.load();
      take->listen_b.store(b);
      toggle.set_label(b ? "Switch to A" : "Switch to B");
      step.set_text(b ? "B   ·   Captured LTVIR" : "A   ·   Recorded return");
    });
    save.signal_clicked().connect([this]() { guard([this]() { publish(); }); });
    add_button("Close", Gtk::RESPONSE_CLOSE);
    select_route();
    show_all_children();
    image.hide();
    timer = Glib::signal_timeout().connect(
        [this]() {
          guard([this]() { progress(); });
          return true;
        },
        100);
  }
  ~Studio() {
    timer.disconnect();
    stop();
  }
};

void show(Gtk::Window &parent, gx_engine::GxMachineBase &machine) {
  try {
    Studio dialog(parent, machine);
    dialog.run();
  } catch (const std::exception &e) {
    Gtk::MessageDialog msg(parent, e.what(), false, Gtk::MESSAGE_ERROR);
    msg.run();
  }
}
} // namespace vir_capture
