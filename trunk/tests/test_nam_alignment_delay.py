"""Compare the two Guitarix alignment delay implementations across control changes."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ENGINE = Path(__file__).resolve().parents[1] / 'src/gx_head/engine/gx_neural_plugins.cpp'


def delay_body(source, owner):
    start = source.index(f'{owner}::processDelay(')
    return source[source.index('{', start):source.index('\n}', start) + 2]


class NamAlignmentDelayTests(unittest.TestCase):
    def test_zero_delay_history_survives_changes_and_wrap(self):
        compiler = os.environ.get('CXX', 'c++')
        if not shutil.which(compiler):
            self.skipTest('C++ compiler unavailable')
        source = ENGINE.read_text()
        fixture = '''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <vector>
struct Delay {
    float fVslider02 = 0;
    int IOTA0 = 0;
    double fDel0[2]{}, fDel1[2]{}, fDel2[2]{}, fDel3[2]{}, fDel4[2]{};
    double fDec0[16384]{};
    void nam(int count, float* buf) NAM_BODY
    void rtneural(int count, float* buf) RTNEURAL_BODY
};
int main() {
    Delay nam, reference;
    unsigned random = 11;
    for (float delay : {0.f, 1.f, 70.f, 0.f, -40.f, 0.f, 135.f}) {
        nam.fVslider02 = reference.fVslider02 = delay;
        for (int block = 0; block < 800; ++block) {
            const int count = block % 3 == 0 ? 127 : 32;
            std::vector<float> x(count);
            for (auto& sample : x) {
                random = 1664525u * random + 1013904223u;
                sample = float(random >> 8) / 8388608.f - 1.f;
            }
            auto y = x;
            nam.nam(count, x.data());
            reference.rtneural(count, y.data());
            assert(x == y);
            assert(nam.IOTA0 == (reference.IOTA0 & 16383));
        }
    }
}
'''
        fixture = fixture.replace('NAM_BODY', delay_body(source, 'NeuralAmpMulti'))
        fixture = fixture.replace('RTNEURAL_BODY', delay_body(source, 'RtNeuralMulti'))
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            cpp = path / 'delay.cpp'
            cpp.write_text(fixture)
            exe = path / 'delay'
            subprocess.run([compiler, '-std=c++17', '-O2', str(cpp), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
