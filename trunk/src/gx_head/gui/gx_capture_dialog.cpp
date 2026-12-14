// SPDX-License-Identifier: GPL-2.0-or-later
#include "gx_capture_dialog.h"
#include "gx_capture_audio.h"
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <guitarix.h>
#include <json.hpp>
#include <sndfile.h>
#include <sstream>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace gx_capture {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

static std::string timestamp(const char *pattern) {
  auto now = g_date_time_new_now_utc();
  char *s = g_date_time_format(now, pattern);
  std::string value(s);
  g_free(s);
  g_date_time_unref(now);
  return value;
}
static fs::path session_root() {
  const char *value = g_getenv("NM2_SESSION_DIR");
  return value ? fs::path(value)
               : fs::path(g_get_user_data_dir()) / "nm2" / "User Captures";
}
static std::string contents(const fs::path &path) {
  std::ifstream in(path);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
static std::vector<float> load(const fs::path &path, unsigned channels,
                               std::vector<float> *right = nullptr) {
  SF_INFO info{};
  std::unique_ptr<SNDFILE, decltype(&sf_close)> wav(
      sf_open(path.c_str(), SFM_READ, &info), sf_close);
  if (!wav || info.samplerate != 48000 || unsigned(info.channels) != channels ||
      info.frames <= 0 || info.frames > 48000 * 600)
    throw std::runtime_error("Invalid audio file: " + path.string());
  std::vector<float> data(info.frames * channels), left(info.frames);
  if (sf_readf_float(wav.get(), data.data(), info.frames) != info.frames)
    throw std::runtime_error("Incomplete audio file: " + path.string());
  if (right)
    right->resize(info.frames);
  for (size_t i = 0; i < left.size(); ++i) {
    left[i] = data[i * channels];
    if (right)
      (*right)[i] = data[i * channels + channels - 1];
  }
  return left;
}
static void store_return(const fs::path &path, const Take &t) {
  SF_INFO info{};
  info.channels = t.channels;
  info.samplerate = 48000;
  info.format = SF_FORMAT_WAV | SF_FORMAT_FLOAT;
  const fs::path tmp = path.string() + ".part";
  std::unique_ptr<SNDFILE, decltype(&sf_close)> out(
      sf_open(tmp.c_str(), SFM_WRITE, &info), sf_close);
  if (!out)
    throw std::runtime_error("Cannot create return WAV");
  std::vector<float> buf(t.left.size() * t.channels);
  double side = 0, energy = 0;
  for (size_t i = 0; i < t.left.size(); ++i) {
    buf[i * t.channels] = t.left[i];
    if (t.channels == 2)
      buf[i * 2 + 1] = t.right[i];
    const double diff = t.left[i] - t.right[i];
    side += diff * diff;
    energy += double(t.left[i]) * t.left[i] + double(t.right[i]) * t.right[i];
  }
  if (t.channels == 1 && side > std::max(1e-8, energy * 1e-5))
    throw std::runtime_error(
        "The rack has a stereo return. Select Stereo return and record again.");
  if (sf_writef_float(out.get(), buf.data(), t.left.size()) !=
      sf_count_t(t.left.size()))
    throw std::runtime_error("Could not finish writing the return WAV");
  if (sf_close(out.release()))
    throw std::runtime_error("Could not close the return WAV");
  fs::rename(tmp, path);
}

class Dialog : public Gtk::Dialog {
  enum Phase {
    ready,
    preparing,
    recording,
    fitting,
    listening,
    saving,
    failed
  } phase = ready;
  gx_engine::GxMachine &machine;
  gx_jack::GxJack &jack;
  fs::path binary, worker, folder;
  Gtk::Label intro, rack, activity, control, result, location,
      name_label{"Capture name"};
  Gtk::CheckButton include{"Include the built-in tube amp"},
      stereo{"Stereo return"};
  Gtk::ProgressBar bar;
  Gtk::Box buttons{Gtk::ORIENTATION_HORIZONTAL, 8};
  Gtk::Button start{"Start capture"}, ab{"Switch A/B"}, save{"Save capture"};
  Gtk::Entry name;
  Gtk::Box history{Gtk::ORIENTATION_HORIZONTAL, 8};
  Gtk::ComboBoxText saved;
  Gtk::Button reopen{"Compare saved take"};
  Take take;
  Json timeline, previous_settings;
  Clock::time_point next_settings_check;
  std::string amp_scope;
  std::string current_stage;
  int amp = 0;
  float gain = 0;
  bool changed_amp = false;
  pid_t child = 0;
  Clock::time_point began, last_progress;
  unsigned previous_frames = 0;
  unsigned long long xruns = 0;
  sigc::connection timer, child_exit;
  int reaped_status = -1;
  void log(const std::string &message) {
    if (folder.empty())
      return;
    std::ofstream(folder / "events.jsonl", std::ios::app)
        << Json{{"utc", timestamp("%FT%T.%fZ")},
                {"elapsed_seconds",
                 std::chrono::duration<double>(Clock::now() - began).count()},
                {"message", message}}
               .dump()
        << '\n';
  }
  void update(const std::string &message) {
    activity.set_text(message);
    log(message);
  }
  void restore_amp() {
    if (!changed_amp)
      return;
    machine.set_parameter_value("amp2.stage2.gain1", gain);
    machine.set_parameter_value("tube.select", amp);
    changed_amp = false;
    log("Restored original tube selector and amp gain");
  }
  void stop() {
    transport().stop();
    restore_amp();
    if (child && reaped_status == -1) {
      kill(-child, SIGKILL);
      while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {
      }
      child = 0;
    }
  }
  void problem(const std::string &what) {
    stop();
    phase = failed;
    update(what);
    log("Capture stopped");
    control.set_text("The rack is back on its normal input.");
    bar.set_text("Capture stopped");
    ab.set_sensitive(false);
    save.set_sensitive(false);
    name.set_sensitive(false);
  }
  void spawn_worker(const std::string &action, const std::string &arg) {
    reaped_status = -1;
    fs::remove(folder / "error.txt");
    std::string exe = worker.string(), dir = folder.string();
    gchar *argv[] = {exe.data(), const_cast<char *>(action.c_str()), dir.data(),
                     const_cast<char *>(arg.c_str()), nullptr};
    GError *error = nullptr;
    // Direct argv preserves names containing spaces and punctuation. Linux
    // reaps the worker on an abrupt host exit; normal close also waits for GPU
    // memory release.
    auto setup = [](gpointer data) {
      pid_t parent = *static_cast<pid_t *>(data);
      if (setpgid(0, 0))
        _exit(1);
      sigset_t clear;
      sigemptyset(&clear);
      sigprocmask(SIG_SETMASK, &clear, nullptr);
      prctl(PR_SET_PDEATHSIG, SIGKILL);
      if (getppid() != parent)
        _exit(1);
    };
    pid_t parent = getpid();
    const fs::path logfile = folder / "worker.log";
    int fd = open(logfile.c_str(), O_CREAT | O_WRONLY | O_APPEND, 0600);
    if (fd < 0)
      throw std::runtime_error("Could not open the training log");
    gboolean ok = g_spawn_async_with_fds(nullptr, argv, nullptr,
                                         G_SPAWN_DO_NOT_REAP_CHILD, setup,
                                         &parent, &child, -1, fd, fd, &error);
    ::close(fd);
    if (!ok) {
      child = 0;
      std::string why = error->message;
      g_error_free(error);
      throw std::runtime_error(why);
    }
  }
  void begin() {
    if (jack.get_jack_sr() != 48000 ||
        machine.get_state() != gx_engine::kEngineOn)
      throw std::runtime_error(
          "Start the Guitarix engine at 48 kHz and enable the rack.");
    if (!fs::exists(worker))
      throw std::runtime_error(
          "Install the NM2 capture worker with scripts/build_g4.sh.");
    const auto parent = session_root();
    fs::create_directories(parent);
    std::string templ =
        (parent / (timestamp("%Y%m%d-%H%M%S") + "-XXXXXX")).string();
    if (!g_mkdtemp(templ.data()))
      throw std::runtime_error("Could not create a capture folder");
    folder = templ;
    began = Clock::now();
    location.set_text(folder.string());
    std::ofstream(folder / "rack.json") << preset_json();
    take.channels = stereo.get_active() ? 2 : 1;
    std::ofstream(folder / "session.json")
        << Json{{"started_utc", timestamp("%FT%T.%fZ")},
                {"preset", machine.get_current_name().raw()},
                {"bank", machine.get_current_bank().raw()},
                {"include_tube_amp", include.get_active()},
                {"input", "Guitarix mono guitar input"},
                {"return_channels", take.channels},
                {"sample_rate", 48000},
                {"jack_quantum", jack.get_jack_bs()},
                {"monitor_gain", 0.125},
                {"pedal_automation", "fixed"}}
               .dump(2);
    history.set_sensitive(false);
    start.set_sensitive(false);
    stereo.set_sensitive(false);
    include.set_sensitive(false);
    phase = preparing;
    update("Preparing the probe and guitar passage");
    spawn_worker("prepare", std::to_string(take.channels));
  }
  std::string preset_json() {
    gx_system::JsonStringWriter writer;
    machine.write_capture_preset(writer);
    return writer.get_string();
  }
  Json settings() { return Json::parse(preset_json()).at("engine"); }
  void observe_controls() {
    const auto now = Clock::now();
    if (now < next_settings_check)
      return;
    next_settings_check = now + std::chrono::milliseconds(500);
    auto values = settings();
    Json edits = Json::object();
    for (auto it = values.begin(); it != values.end(); ++it) {
      const auto &key = it.key();
      if (key.rfind("ui.", 0) == 0 || !it->is_primitive() ||
          !previous_settings.contains(key) || previous_settings[key] == *it)
        continue;
      edits[key] = {{"from", previous_settings[key]}, {"to", *it}};
    }
    previous_settings = std::move(values);
    if (edits.empty())
      return;
    std::ofstream(folder / "parameter-changes.jsonl", std::ios::app)
        << Json{{"utc", timestamp("%FT%T.%fZ")},
                {"frame", take.recorded.load()},
                {"changes", edits}}
               .dump()
        << '\n';
    const auto first = edits.begin();
    const auto message = first.key() + " → " + first.value().at("to").dump();
    control.set_text(amp_scope + " · Observed change: " + message);
    log("Observed control change: " + message);
  }
  void arm() {
    take.input = load(folder / "input.wav", take.channels);
    take.left.resize(take.input.size());
    take.right.resize(take.input.size());
    take.tail.resize(std::max(16384u, jack.get_jack_bs()));
    timeline = Json::parse(contents(folder / "timeline.json"));
    if (!include.get_active()) {
      amp = machine.get_parameter_value<int>("tube.select");
      gain = machine.get_parameter_value<float>("amp2.stage2.gain1");
      changed_amp = true;
      machine.set_parameter_value(
          "tube.select",
          int(machine.get_parameter("tube.select").getUpperAsFloat()));
      machine.set_parameter_value("amp2.stage2.gain1", 0.f);
      amp_scope = "Tube amp bypassed at unity gain";
      log("Set tube.select to No Amp and amp2.stage2.gain1 to 0 dB");
    } else
      amp_scope = "Tube amp included";
    control.set_text(amp_scope + " · Fixed pedal settings");
    previous_settings = settings();
    next_settings_check = Clock::now() + std::chrono::milliseconds(500);
    phase = recording;
    last_progress = Clock::now();
    xruns = jack.get_xrun_count();
    log("Recording started");
    transport().current.store(&take);
  }
  void review() {
    take.left = load(folder / "original.wav", take.channels, &take.right);
    take.model_left =
        load(folder / "model.wav", take.channels, &take.model_right);
    if (take.left.size() != take.model_left.size())
      throw std::runtime_error("A/B loop lengths differ");
    // Both sides use the same output gain and 5 ms edge fades at the loop seam.
    float peak = 1;
    for (auto v :
         {&take.left, &take.right, &take.model_left, &take.model_right})
      for (float s : *v)
        peak = std::max(peak, std::abs(s));
    for (auto v :
         {&take.left, &take.right, &take.model_left, &take.model_right})
      for (size_t i = 0; i < v->size(); ++i)
        (*v)[i] *=
            std::min<size_t>({240, i, v->size() - 1 - i}) / (240.f * peak);
    take.comparison = true;
    phase = listening;
    transport().current.store(&take);
    ab.set_sensitive(true);
    name.set_sensitive(true);
    save.set_sensitive(true);
    result.set_text(contents(folder / "score.txt") +
                    "\nA more negative error and a correlation closer to 1 "
                    "mean a closer match.");
    update("Listening to A · Original rack");
    control.set_text(include.get_active()
                         ? "A and B include the tube amp. Both follow the same "
                           "guitar playhead."
                         : "A and B both skip the tube amp. Both follow the "
                           "same guitar playhead.");
    bar.set_fraction(1);
    bar.set_text(
        "Capture complete · " +
        std::to_string(std::chrono::duration_cast<std::chrono::seconds>(
                           Clock::now() - began)
                           .count()) +
        " s total");
  }
  void open_saved() {
    folder = saved.get_active_id().raw();
    const Json info = Json::parse(contents(folder / "session.json"));
    if (jack.get_jack_sr() != 48000)
      throw std::runtime_error("Set the rack to 48 kHz for this comparison.");
    began = Clock::now();
    take.channels = info.at("return_channels").get<unsigned>();
    if (take.channels != 1 && take.channels != 2)
      throw std::runtime_error("Invalid saved channel count");
    include.set_active(info.at("include_tube_amp").get<bool>());
    stereo.set_active(take.channels == 2);
    for (Gtk::Widget *w :
         std::vector<Gtk::Widget *>{&start, &include, &stereo, &history})
      w->set_sensitive(false);
    auto title = contents(folder / "name.txt");
    if (title.empty())
      title = info.at("preset").get<std::string>();
    name.set_text(title);
    rack.set_text("Saved comparison · " + title);
    location.set_text(folder.string());
    log("Reopened saved comparison");
    review();
    bar.set_text("Saved comparison");
  }
  void tick() {
    if (phase == ready || phase == failed)
      return;
    if (phase == listening)
      return;
    if (Clock::now() - began > std::chrono::hours(2) && phase != saving)
      throw std::runtime_error("Two-hour time limit reached. The recording and "
                               "fitting checkpoints are saved.");
    if (child) {
      int status = reaped_status;
      pid_t done = status >= 0 ? child : waitpid(child, &status, WNOHANG);
      if (done < 0 && errno == EINTR)
        return;
      if (done < 0)
        throw std::runtime_error("Lost the capture worker");
      if (!done) {
        if (phase == fitting) {
          const auto latest = contents(folder / "status.txt");
          if (!latest.empty())
            activity.set_text(latest);
        }
        if (phase != saving) {
          bar.pulse();
          bar.set_text(
              (phase == preparing ? "Preparing" : "Training") +
              std::string(" · ") +
              std::to_string(std::chrono::duration_cast<std::chrono::seconds>(
                                 Clock::now() - began)
                                 .count()) +
              " s elapsed");
        }
        return;
      }
      child = 0;
      if (!WIFEXITED(status) || WEXITSTATUS(status)) {
        auto reason = contents(folder / "error.txt");
        auto why = reason.empty() ? "Worker failed. See worker.log." : reason;
        if (phase == saving) {
          phase = listening;
          save.set_sensitive(true);
          activity.set_text(why);
          return;
        }
        throw std::runtime_error(why);
      }
      if (phase == preparing)
        arm();
      else if (phase == fitting)
        review();
      else if (phase == saving) {
        phase = listening;
        activity.set_text(contents(folder / "status.txt"));
        save.set_sensitive(true);
      }
      return;
    }
    if (phase != recording)
      return;
    unsigned p = take.recorded.load(std::memory_order_acquire);
    if (p != previous_frames)
      last_progress = Clock::now();
    previous_frames = p;
    if (take.broken.load() || jack.get_jack_sr() != 48000 ||
        Clock::now() - last_progress > std::chrono::seconds(5))
      throw std::runtime_error(
          "Interrupted audio clock. Close the dialog and retry at 48 kHz.");
    observe_controls();
    std::string stage;
    for (const auto &row : timeline)
      if (p >= row[0].get<unsigned>())
        stage = row[1].get<std::string>();
    if (stage != current_stage) {
      current_stage = stage;
      update(stage);
    }
    bar.set_fraction(double(p) / take.left.size());
    bar.set_text(std::to_string(p / 48000) + " / " +
                 std::to_string(take.left.size() / 48000) + " s");
    if (p == take.left.size()) {
      transport().stop();
      restore_amp();
      log("Recording complete. JACK xruns reported during take: " +
          std::to_string(jack.get_xrun_count() - xruns));
      store_return(folder / "return.wav", take);
      phase = fitting;
      control.set_text(
          "Original rack restored. The GPU is fitting the recorded audio.");
      update("Starting blind training");
      spawn_worker("fit", binary.string());
    }
  }
  template <class F> void guarded(F action) {
    try {
      action();
    } catch (const std::exception &e) {
      problem(e.what());
    }
  }

public:
  Dialog(Gtk::Window &parent, gx_engine::GxMachine &m)
      : Gtk::Dialog("NM2 Capture", parent, true), machine(m),
        jack(*m.get_jack()),
        binary(fs::path("/proc") / std::to_string(getpid()) / "exe"),
        worker(fs::read_symlink(binary).parent_path() / "nm2-capture-worker") {
    child_exit = gx_child_process::signal_child_exit().connect(
        [this](pid_t pid, int status) {
          if (pid == child)
            reaped_status = status;
        });
    set_default_size(580, -1);
    auto box = get_content_area();
    box->set_spacing(10);
    box->set_border_width(16);
    intro.set_text(
        "Record the current rack, fit an NM2, then compare it on a looping "
        "guitar. The audible test includes noise, level changes and isolated "
        "clicks. Monitoring is reduced by 18 dB during recording.");
    for (auto label :
         {&intro, &rack, &activity, &control, &result, &location}) {
      label->set_xalign(0);
      label->set_line_wrap(true);
      label->set_max_width_chars(72);
    }
    std::vector<std::string> pedals;
    for (auto lane : {PLUGIN_TYPE_MONO, PLUGIN_TYPE_STEREO}) {
      for (const auto &id : m.get_rack_unit_order(lane)) {
        const auto key = id + ".on_off";
        if (!m.parameter_hasId(key) || !m.get_parameter(key).on_off_value())
          continue;
        auto unit = m.pluginlist_lookup_plugin(id);
        pedals.push_back(unit && unit->get_pdef()->name
                             ? gettext(unit->get_pdef()->name)
                             : id);
        if (lane == PLUGIN_TYPE_STEREO)
          stereo.set_active(true);
      }
    }
    std::ostringstream description;
    description << "Current preset · "
                << (m.get_current_name().empty() ? Glib::ustring("Unsaved rack")
                                                 : m.get_current_name());
    if (!pedals.empty()) {
      description << "\nEnabled rack units · ";
      for (size_t i = 0; i < pedals.size(); ++i)
        description << (i ? ", " : "") << pedals[i];
    }
    rack.set_text(description.str());
    location.set_selectable(true);
    location.set_ellipsize(Pango::ELLIPSIZE_MIDDLE);
    location.property_has_tooltip() = true;
    location.signal_query_tooltip().connect(
        [this](int, int, bool, const Glib::RefPtr<Gtk::Tooltip> &tip) {
          tip->set_text(folder.string());
          return !folder.empty();
        });
    name.set_placeholder_text("Capture name");
    name.set_text(m.get_current_name());
    name.set_sensitive(false);
    ab.set_sensitive(false);
    save.set_sensitive(false);
    control.set_text("The built-in tube amp is skipped by default. Separate "
                     "cabinet and amp pedals follow their rack switches.");
    bar.set_show_text(true);
    bar.set_text("Ready");
    for (Gtk::Widget *w : std::vector<Gtk::Widget *>{
             &rack, &intro, &include, &stereo, &control, &start, &bar,
             &activity, &result, &ab, &buttons, &location})
      box->pack_start(*w, Gtk::PACK_SHRINK);
    if (fs::is_directory(session_root())) {
      std::vector<fs::path> takes;
      for (const auto &entry : fs::directory_iterator(session_root())) {
        if (fs::is_regular_file(entry.path() / "score.txt") &&
            fs::is_regular_file(entry.path() / "session.json"))
          takes.push_back(entry.path());
      }
      std::sort(takes.rbegin(), takes.rend());
      for (const auto &path : takes) {
        const auto title = contents(path / "name.txt");
        saved.append(path.string(),
                     title.empty()
                         ? path.filename().string()
                         : title + " · " +
                               path.filename().string().substr(0, 15));
      }
      if (!takes.empty()) {
        saved.set_active(0);
        history.pack_start(saved);
        history.pack_start(reopen, Gtk::PACK_SHRINK);
        box->pack_start(history, Gtk::PACK_SHRINK);
        reopen.signal_clicked().connect(
            [this] { guarded([this] { open_saved(); }); });
      }
    }
    name_label.set_mnemonic_widget(name);
    buttons.pack_start(name_label, Gtk::PACK_SHRINK);
    buttons.pack_start(name, true, true);
    buttons.pack_start(save, Gtk::PACK_SHRINK);
    add_button("Close", Gtk::RESPONSE_CLOSE);
    start.signal_clicked().connect([this] { guarded([this] { begin(); }); });
    ab.signal_clicked().connect([this] {
      const bool b = !take.model.load();
      take.model.store(b);
      update(b ? "Listening to B · NM2 capture"
               : "Listening to A · Original rack");
    });
    save.signal_clicked().connect([this] {
      guarded([this] {
        save.set_sensitive(false);
        phase = saving;
        spawn_worker("save", name.get_text().raw());
      });
    });
    timer = Glib::signal_timeout().connect(
        [this] {
          guarded([this] { tick(); });
          return true;
        },
        125);
    show_all_children();
  }
  ~Dialog() {
    timer.disconnect();
    child_exit.disconnect();
    stop();
    log(phase == listening || phase == saving ? "Comparison closed"
        : phase == failed                     ? "Failed capture closed"
                                              : "Capture cancelled");
  }
};
void show_dialog(Gtk::Window &parent, gx_engine::GxMachineBase &m) {
  if (auto local = dynamic_cast<gx_engine::GxMachine *>(&m)) {
    try {
      Dialog dialog(parent, *local);
      dialog.run();
    } catch (const std::exception &e) {
      Gtk::MessageDialog error(parent, e.what(), false, Gtk::MESSAGE_ERROR);
      error.run();
    }
  }
}
} // namespace gx_capture
