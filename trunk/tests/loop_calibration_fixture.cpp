/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "gx_loop_calibration.h"
#include <cassert>
#include <cstring>

int main(int argc, char** argv) {
    assert(argc == 2);
    const double target_db = std::stod(argv[1]);
    gx_engine::LoopCalibration calibration;
    for (unsigned rate : {44100, 48000, 96000}) {
        calibration.set_samplerate(rate);
        std::array<float, 128> audio, original;
        double input_power = 0, output_power = 0;
        for (unsigned block = 0; block < 100; ++block) {
            for (unsigned i = 0; i < audio.size(); ++i)
                original[i] = std::sin(2 * std::acos(-1.0) * 1000 * (block * audio.size() + i) / rate);
            audio = original;
            calibration.process(audio.data(), audio.size());
            if (target_db == 0)
                assert(std::memcmp(audio.data(), original.data(), sizeof(audio)) == 0);
            if (block < 50) continue;
            for (unsigned i = 0; i < audio.size(); ++i) {
                input_power += original[i] * original[i];
                output_power += audio[i] * audio[i];
            }
        }
        assert(std::abs(10 * std::log10(output_power / input_power) - target_db) < 0.001);
    }
}
