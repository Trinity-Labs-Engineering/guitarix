// SPDX-License-Identifier: GPL-2.0-or-later
#include "gx_capture_audio.h"
#include <array>
#include <cassert>
#include <cmath>

int main() {
  gx_capture::Take take;
  take.input = {1, 2, 3, 4, 5};
  take.left.resize(5);
  take.right.resize(5);
  take.tail.resize(4);
  std::array<float, 4> l{4, 3, 2, 1}, r{1, 2, 3, 4};
  const uint32_t start = UINT32_MAX - 2;
  // A callback on the stereo side can precede the first captured mono block.
  take.receive(start - 4, 4, l.data(), r.data());
  assert(take.recorded == 0 && l[0] == 4);
  assert(take.send(start, 4, nullptr)[2] == 3);
  take.receive(start, 4, l.data(), r.data());
  assert(l[0] == .5f && r[0] == .125f);
  auto partial = take.send(start + 4, 4, nullptr);
  assert(partial[0] == 5 && partial[1] == 0);
  take.receive(start + 4, 4, l.data(), r.data());
  assert(!take.broken && take.recorded == 5 && take.left[0] == 4 &&
         take.right[4] == .125f);

  gx_capture::Take gap;
  gap.input.resize(32);
  gap.left.resize(32);
  gap.right.resize(32);
  gap.send(0, 4, nullptr);
  gap.receive(0, 4, l.data(), r.data());
  gap.send(8, 4, nullptr); // one missing JACK period
  assert(gap.broken);

  gx_capture::Take ab;
  ab.comparison = true;
  ab.left = {1, 2, 3, 4, 5};
  ab.right = {-1, -2, -3, -4, -5};
  ab.model_left = {2, 3, 4, 5, 6};
  ab.model_right = {0, -1, -2, -3, -4};
  assert(ab.send(0, 4, l.data()) == l.data());
  ab.receive(0, 4, l.data(), r.data());
  assert(l[3] == 4 && r[3] == -4 && ab.cursor == 4);
  ab.model = true;
  ab.receive(4, 4, l.data(), r.data());
  assert(std::abs(l[0] - (5 + 1.f / 480)) < 1e-6 && ab.cursor == 3);
  std::vector<float> left(480), right(480);
  ab.receive(8, 480, left.data(), right.data());
  assert(left.back() == 4 && right.back() == -2 && ab.cursor == 3);
}
