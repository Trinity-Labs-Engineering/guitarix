/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

namespace gx_dynamics {
// Each Guitarix process owns one virtual loop. Only its mono DSP thread writes
// blocks, and only the resident HTTP worker drains them. Never wait for a UI.
enum class Model { none, compressor, expander, studio_compressor, fet_compressor, opto_compressor };
struct Block {
    Model model;
    float input, output, reduction;
    unsigned count, rate;
};
inline thread_local bool tracking_bypassed_audio = false;
class Meter {
    static constexpr unsigned capacity = 512;
    std::array<Block, capacity> blocks{};
    std::atomic<unsigned> written{0}, read{0};
    static float peak(const float* buffer, int count) {
        float value = 0;
        for (int i = 0; i < count; ++i) value = std::max(value, std::abs(buffer[i]));
        return value;
    }
public:
    std::atomic<Model> selected{Model::none};
    static_assert(std::atomic<Model>::is_always_lock_free && std::atomic<unsigned>::is_always_lock_free);
    template<class Process>
    void process(Model model, int count, unsigned rate, const float* in, const float* out,
                 const float& reduction, Process compute) {
        if (selected.load(std::memory_order_relaxed) != model || tracking_bypassed_audio || count <= 0) { compute(); return; }
        const unsigned w = written.load(std::memory_order_relaxed);
        if (w - read.load(std::memory_order_acquire) >= capacity) { compute(); return; }
        // Input and output normally alias. Take the input peak before compute.
        const float input = peak(in, count);
        compute();
        blocks[w % capacity] = {model, input, peak(out, count), reduction, unsigned(count), rate};
        written.store(w + 1, std::memory_order_release);
    }
    Block drain(Model model) {
        Block result{model, 0, 0, 0, 0, 0};
        unsigned r = read.load(std::memory_order_relaxed);
        const unsigned w = written.load(std::memory_order_acquire);
        while (r != w) {
            const auto& b = blocks[r++ % capacity];
            if (b.model != model) continue;
            result.input = std::max(result.input, b.input);
            result.output = std::max(result.output, b.output);
            result.reduction = std::max(result.reduction, b.reduction);
            result.count += b.count;
            result.rate = b.rate;
        }
        read.store(r, std::memory_order_release);
        return result;
    }
};
inline Meter meter;
}
