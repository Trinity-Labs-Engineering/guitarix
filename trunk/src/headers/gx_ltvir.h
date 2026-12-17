// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <ltvir/player.hpp>
struct PluginDef;
namespace gx_engine {
class ParamMap;
class EngineControl;
PluginDef *ltvir_plugin(ParamMap &params, EngineControl &engine);
/// Offline WAV rendering using the same convolutions and sample clock as the
/// rack.
int ltvir_render(int argc, char **argv);
} // namespace gx_engine
