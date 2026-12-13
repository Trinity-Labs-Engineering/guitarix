// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
namespace Gtk { class Window; }
namespace gx_engine { class GxMachineBase; }
namespace gx_capture {
void show_dialog(Gtk::Window&, gx_engine::GxMachineBase&);
}
