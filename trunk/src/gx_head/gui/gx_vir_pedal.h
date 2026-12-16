// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "gx_vir_take.h"
#include <jack/jack.h>
#include <stdexcept>
#include <string>

namespace vir_capture {
// A separate, initially silent client. Never auto-connect a physical output
// or mix the return into the send. Only the operator patches these ports.
struct Pedal {
  Slot slot;
  jack_client_t *client = nullptr;
  jack_port_t *out = nullptr, *in = nullptr, *out_r = nullptr, *in_r = nullptr;
  std::atomic<bool> gone{false};
  std::atomic<unsigned> xruns{0}, changes{0};
  static int process(jack_nframes_t n, void *arg) noexcept {
    auto &p = *static_cast<Pedal *>(arg);
    auto dest = static_cast<float *>(jack_port_get_buffer(p.out, n));
    auto src = static_cast<float *>(jack_port_get_buffer(p.in, n));
    std::fill_n(dest, n, 0.f);
    float *dest_r = nullptr, *src_r = nullptr;
    if (p.out_r) {
      dest_r = static_cast<float *>(jack_port_get_buffer(p.out_r, n));
      src_r = static_cast<float *>(jack_port_get_buffer(p.in_r, n));
      std::fill_n(dest_r, n, 0.f);
    }
    Slot::Access access(p.slot);
    if (auto t = access.take) {
      if (t->broken.load())
        return 0;
      auto stamp = jack_last_frame_time(p.client);
      auto right = dest_r;
      auto ptr = t->send(stamp, n, dest, &right);
      if (right != dest_r && dest_r)
        std::copy_n(right, n, dest_r);
      if (ptr != dest)
        std::copy_n(ptr, n, dest);
      t->receive(stamp, n, src, src_r, false);
    }
    return 0;
  }
  void open(bool pair) {
    client = jack_client_open("ltvir-pedal", JackNoStartServer, nullptr);
    if (!client)
      throw std::runtime_error("Cannot start JACK pedal ports.");
    jack_on_shutdown(
        client, [](void *ctx) { static_cast<Pedal *>(ctx)->gone.store(true); },
        this);
    out = jack_port_register(client, "send", JACK_DEFAULT_AUDIO_TYPE,
                             JackPortIsOutput, 0);
    in = jack_port_register(client, "return", JACK_DEFAULT_AUDIO_TYPE,
                            JackPortIsInput, 0);
    if (pair) {
      out_r = jack_port_register(client, "send_R", JACK_DEFAULT_AUDIO_TYPE,
                                 JackPortIsOutput, 0);
      in_r = jack_port_register(client, "return_R", JACK_DEFAULT_AUDIO_TYPE,
                                JackPortIsInput, 0);
      if (!out_r || !in_r)
        throw std::runtime_error("Cannot create right pedal ports.");
    }
    if (!out || !in || jack_get_sample_rate(client) != 48000 ||
        jack_set_process_callback(client, process, this) ||
        jack_set_xrun_callback(
            client,
            [](void *p) {
              static_cast<Pedal *>(p)->xruns.fetch_add(1);
              return 0;
            },
            this) ||
        jack_set_port_connect_callback(
            client,
            [](jack_port_id_t a, jack_port_id_t b, int, void *ctx) {
              auto &p = *static_cast<Pedal *>(ctx);
              for (auto id : {a, b}) {
                auto port = jack_port_by_id(p.client, id);
                if (port && (port == p.out || port == p.in || port == p.out_r ||
                             port == p.in_r)) {
                  p.changes.fetch_add(1);
                  Slot::Access access(p.slot);
                  if (access.take)
                    access.take->broken.store(true);
                }
              }
            },
            this) ||
        jack_activate(client))
      throw std::runtime_error("Cannot activate the 48 kHz pedal ports.");
  }
  std::string peer(jack_port_t *port) {
    if (gone.load())
      throw std::runtime_error("JACK stopped.");
    const char **links = jack_port_get_connections(port);
    std::string name = links && links[0] && !links[1] ? links[0] : "";
    if (links)
      jack_free(links);
    auto other =
        name.empty() ? nullptr : jack_port_by_name(client, name.c_str());
    if (!other || jack_port_is_mine(client, other) ||
        jack_port_connected(other) != 1)
      throw std::runtime_error(
          "Patch one exclusive send and one exclusive return. Disconnect "
          "monitors and other links on those codec channels.");
    return name;
  }
  ~Pedal() {
    slot.stop();
    if (client)
      jack_client_close(client);
  }
};
} // namespace vir_capture
