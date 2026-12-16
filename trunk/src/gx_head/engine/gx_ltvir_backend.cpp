// SPDX-License-Identifier: GPL-2.0-or-later
#include "engine.h"
#include "gx_ltvir.h"
#include <ltvir/render.hpp>
#include <sched.h>

namespace gx_engine {
namespace {
class Parallel final : public ltvir::Convolutions {
  gx_resample::BufferResampler resampler;
  std::vector<std::unique_ptr<GxSimpleConvolver>> engines;
  std::vector<ltvir::Route> routes;
  unsigned q, channels, snapshots;
  std::vector<float> blocks, scratch;

public:
  Parallel(const ltvir::Bank &bank, unsigned quantum)
      : routes(bank.routes), q(quantum), channels(bank.channels),
        snapshots(bank.snapshots), blocks(size_t(snapshots) * channels * q),
        scratch(q) {
    for (unsigned i = 0; i < snapshots; ++i)
      for (unsigned r = 0; r < routes.size(); ++r) {
        auto engine = std::make_unique<GxSimpleConvolver>(resampler);
        engine->set_buffersize(q);
        engine->set_samplerate(bank.fs);
        // Equal sample rates: the stock read-only configure path never
        // resamples the taps.
        if (!engine->configure(bank.length,
                               const_cast<float *>(bank.impulse(i, r)), bank.fs,
                               q) ||
            !engine->start(SCHED_OTHER, 0))
          throw std::runtime_error("Snapshot configuration failed");
        engines.push_back(std::move(engine));
      }
  }
  bool process(const float *const in[]) noexcept override {
    std::fill(blocks.begin(), blocks.end(), 0.f);
    size_t engine = 0;
    for (unsigned i = 0; i < snapshots; ++i)
      for (auto route : routes) {
        if (!engines[engine++]->compute(q, const_cast<float *>(in[route.input]),
                                        scratch.data()))
          return false;
        auto *out = &blocks[(size_t(i) * channels + route.output) * q];
        for (unsigned j = 0; j < q; ++j)
          out[j] += scratch[j];
      }
    return true;
  }
  const float *output(unsigned i, unsigned ch) const noexcept override {
    return &blocks[(size_t(i) * channels + ch) * q];
  }
};

class Outputs final : public GxConvolverBase {
public:
  Outputs(const ltvir::Bank &b, unsigned first, unsigned n, unsigned q) {
    if (Convproc::configure(b.channels, n * b.channels, b.length, q, q, q, 0))
      throw std::runtime_error("Grouped convolver configuration failed");
    for (unsigned i = 0; i < n; ++i)
      for (unsigned r = 0; r < b.routes.size(); ++r) {
        const auto route = b.routes[r];
        if (impdata_create(route.input, i * b.channels + route.output, 1,
                           const_cast<float *>(b.impulse(first + i, r)), 0,
                           b.length))
          throw std::runtime_error("Grouped impulse loading failed");
      }
    if (!start(SCHED_OTHER, 0))
      throw std::runtime_error("Grouped convolver start failed");
  }
  using Convproc::inpdata;
  using Convproc::outdata;
  using Convproc::process;
};
class Grouped final : public ltvir::Convolutions {
  unsigned q, channels, per_group;
  std::vector<std::unique_ptr<Outputs>> groups;

public:
  Grouped(const ltvir::Bank &b, unsigned quantum)
      : q(quantum), channels(b.channels),
        per_group(Convproc::MAXOUT / channels) {
    for (unsigned i = 0; i < b.snapshots; i += per_group)
      groups.push_back(std::make_unique<Outputs>(
          b, i, std::min(per_group, b.snapshots - i), q));
  }
  bool process(const float *const in[]) noexcept override {
    for (auto &group : groups) {
      for (unsigned ch = 0; ch < channels; ++ch)
        std::copy_n(in[ch], q, group->inpdata(ch));
      if (group->process())
        return false;
    }
    return true;
  }
  const float *output(unsigned i, unsigned ch) const noexcept override {
    return groups[i / per_group]->outdata((i % per_group) * channels + ch);
  }
};
} // namespace
std::unique_ptr<ltvir::SampleSource> ltvir_backend(const ltvir::Bank &b,
                                                   unsigned q, bool grouped) {
  if (q == 32)
    return ltvir::direct(b, q);
  if (q < Convproc::MINPART || q > Convproc::MAXQUANT || (q & (q - 1)))
    throw std::invalid_argument("Unsupported zita block size");
  // Dense research grids can contain thousands of phase bins. Keep
  // evaluation bounded to the active pair even at larger host quanta.
  if (!b.mixing && b.snapshots > 256)
    return ltvir::direct(b, q);
  if (grouped)
    return std::make_unique<Grouped>(b, q);
  return std::make_unique<Parallel>(b, q);
}
int ltvir_render(int argc, char **argv) {
  try {
    if (argc != 8)
      throw std::invalid_argument(
          "--ltvir-render BANK INPUT OUTPUT A|B BLOCK START_PHASE");
    auto b = ltvir::load_bank(argv[2]);
    std::string mode = argv[5];
    if (mode != "A" && mode != "B")
      throw std::invalid_argument("Expected prototype A or B");
    unsigned q = std::stoul(argv[6]);
    double phase = std::stod(argv[7]);
    if (!std::isfinite(phase))
      throw std::invalid_argument("Invalid start phase");
    ltvir::Player player(b, q, ltvir_backend(b, q, mode == "B"));
    player.reset_phase(phase);
    ltvir::render_wav(b, player, q, 1, 1, argv[3], argv[4]);
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "ltvir: " << e.what() << std::endl;
    return 1;
  }
}
} // namespace gx_engine
