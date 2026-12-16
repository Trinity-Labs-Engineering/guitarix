// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <ltvir/player.hpp>
struct PluginDef;
namespace gx_engine {
class ParamMap;
class EngineControl;
PluginDef *ltvir_plugin(bool stereo, ParamMap &params, EngineControl &engine);
/// Prepare active FIRs at 32 frames or the selected zita backend otherwise.
std::unique_ptr<ltvir::SampleSource>
ltvir_backend(const ltvir::Bank &, unsigned quantum, bool grouped);
/// Offline WAV rendering using the same convolutions and sample clock as the
/// rack.
int ltvir_render(int argc, char **argv);
} // namespace gx_engine
