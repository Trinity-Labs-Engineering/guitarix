// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace gx_engine {

// Complementary three-band EQ. The dry signal is the reference: at unity
// there is no filtering, gain change, latency or filter-state dependency.
class CaptureTone {
    std::array<float, 3> db{}, last_db{}, gain{1, 1, 1}, target{1, 1, 1}, step{};
    float bass_memory = 0, upper_memory = 0, bass_coeff = 0, upper_coeff = 0;
    unsigned ramp_frames = 1, remaining = 0;
    bool flat = true;
public:
    template<class Registry>
    void register_controls(const Registry& reg, const std::string& prefix) {
        const char* keys[] = {"bass", "middle", "treble"};
        const char* labels[] = {"Bass", "Middle", "Treble"};
        for (int i = 0; i < 3; ++i)
            reg.registerFloatVar((prefix + keys[i]).c_str(), labels[i], "S",
                "Capture tone gain (dB)", &db[i], 0.f, -12.f, 12.f, .1f, 0);
    }

    void init(unsigned rate) {
        const float scale = -6.28318530718f / std::max(1u, rate);
        bass_coeff = -std::expm1(scale * 200.f);
        upper_coeff = -std::expm1(scale * 2400.f);
        ramp_frames = std::max(1u, rate / 200); // 5 ms gain ramp
        remaining = 0;
        last_db = {};
        gain = target = {1, 1, 1};
        flat = true;
    }

    void process(float* audio, int count) {
        if (count <= 0) return;
        if (db != last_db) {
            last_db = db;
            remaining = ramp_frames;
            for (int i = 0; i < 3; ++i) {
                target[i] = std::pow(10.f, db[i] * .05f);
                step[i] = (target[i] - gain[i]) / remaining;
            }
            if (flat) bass_memory = upper_memory = audio[0];
            flat = false;
        }
        if (flat) return;
        for (int i = 0; i < count; ++i) {
            if (remaining) {
                for (int j = 0; j < 3; ++j) gain[j] += step[j];
                if (--remaining == 0) {
                    gain = target;
                    if (gain[0] == 1 && gain[1] == 1 && gain[2] == 1) {
                        flat = true;
                        return;
                    }
                }
            }
            const float x = audio[i];
            bass_memory += bass_coeff * (x - bass_memory);
            upper_memory += upper_coeff * (x - upper_memory);
            audio[i] = gain[2] * x + (gain[1] - gain[2]) * upper_memory
                                   + (gain[0] - gain[1]) * bass_memory;
        }
    }
};
}
