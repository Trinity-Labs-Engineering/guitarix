/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "gx_artemis_eq.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace gx_engine {

// Device calibration belongs to the signal path, outside the preset rack.
// Load the profile once during engine construction, never in an audio callback.
class LoopCalibration {
    std::array<artemis_eq::Settings, 16> settings{};
    std::array<artemis_eq::Filter, 16> filters{};
    unsigned count = 0;
public:
    LoopCalibration() {
        const char* path = std::getenv("ARTEMIS_LOOP_CALIBRATION_FILE");
        if (!path || !*path) path = "/data/artemis/calibration/virtual-loop-eq.conf";
        std::ifstream file(path);
        if (!file) return;
        std::string line;
        unsigned line_number = 0, rows = 0;
        while (std::getline(file, line)) {
            ++line_number;
            std::istringstream row(line.substr(0, line.find('#')));
            std::string shape, extra;
            if (!(row >> shape)) continue;
            artemis_eq::Settings band;
            band.enabled = 1;
            if (shape == "bell") band.shape = artemis_eq::bell;
            else if (shape == "low-shelf") band.shape = artemis_eq::low_shelf;
            else if (shape == "high-shelf") band.shape = artemis_eq::high_shelf;
            else band.shape = -1;
            if (++rows > settings.size() || band.shape < 0 ||
                !(row >> band.frequency >> band.gain >> band.q) || (row >> extra) ||
                !(band.frequency >= 20 && band.frequency <= 20000 &&
                  band.gain >= -24 && band.gain <= 24 && band.q >= .1f && band.q <= 18)) {
                std::fprintf(stderr, "Invalid loop calibration at %s:%u; using flat response\n", path, line_number);
                count = 0;
                return;
            }
            if (band.gain != 0) settings[count++] = band;
        }
        if (file.bad()) count = 0;
    }
    void set_samplerate(unsigned rate) {
        for (unsigned i = 0; i < count; ++i)
            filters[i] = artemis_eq::design(settings[i], rate).filters[0];
    }
    void process(float* audio, int frames) {
        if (!count) return;
        for (int i = 0; i < frames; ++i) {
            double sample = audio[i];
            for (unsigned b = 0; b < count; ++b) sample = filters[b].tick(sample);
            audio[i] = static_cast<float>(sample);
        }
    }
};
}
