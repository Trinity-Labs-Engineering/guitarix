import os
from pathlib import Path
import subprocess
import tempfile
import unittest


TRUNK = Path(__file__).resolve().parents[1]


class LoopCalibrationTests(unittest.TestCase):
    def test_device_profiles(self):
        with tempfile.TemporaryDirectory() as directory:
            program = Path(directory) / "loop-calibration"
            profile = Path(directory) / "profile.conf"
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-O2",
                            f"-I{TRUNK / 'src/headers'}", f"-I{TRUNK / 'src/zita-resampler-1.1.0'}",
                            str(TRUNK / "tests/loop_calibration_fixture.cpp"), "-o", str(program)],
                           check=True)
            for contents, target, invalid in [
                (None, 0, False),
                ("# Flat\nlow-shelf 70 0 .7\nhigh-shelf 8000 0 .7\n", 0, False),
                ("bell 1000 -6 1\nbell 1000 2 3 # second section\n", -4, False),
                ("bell 1000 -6 1\nunknown 1000 -6 1\n", 0, True),
                ("bell 1000 -6 1\n" * 17, 0, True),
            ]:
                with self.subTest(contents=contents):
                    if contents is not None:
                        profile.write_text(contents)
                    result = subprocess.run([str(program), str(target)], check=True,
                                            capture_output=True, text=True,
                                            env={**os.environ, "ARTEMIS_LOOP_CALIBRATION_FILE": str(profile)})
                    self.assertEqual("Invalid loop calibration" in result.stderr, invalid)
