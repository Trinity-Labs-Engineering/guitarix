# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the fork's NM2 entry point on an independently constructed single-file capture."""

import json
import os
import struct
import subprocess
from pathlib import Path

import numpy as np
import soundfile as sf


def test_nm2_render(tmp_path: Path) -> None:
    binary = Path(
        os.getenv(
            "NM2_TEST_BINARY", Path(__file__).resolve().parents[1] / "build/src/gx_head/guitarix"
        )
    )
    header = json.dumps(
        {
            "version": 1,
            "kind": "bank",
            "topology": "snapshots",
            "channels": 1,
            "fs": 48000,
            "nominal_hz": 2,
            "preroll_samples": 0,
            "afe_256": 0.1,
            "tap_shape": [1, 1, 2],
            "parameters": {},
            "name": "Two taps",
        }
    ).encode()
    capture = tmp_path / "test.nm2"
    capture.write_bytes(
        b"NM2\x01" + struct.pack("<I", len(header)) + header + struct.pack("<ff", 0.5, -0.25)
    )
    x = np.random.default_rng(206).normal(0, 0.07, 1027).astype("float32")
    sf.write(tmp_path / "dry.wav", x, 48000, subtype="FLOAT")
    subprocess.run(
        [
            str(binary),
            "--nm2-render",
            str(capture),
            str(tmp_path / "dry.wav"),
            str(tmp_path / "out.wav"),
        ],
        check=True,
    )
    y, rate = sf.read(tmp_path / "out.wav")
    assert rate == 48000
    np.testing.assert_allclose(y, np.convolve(x, [0.5, -0.25])[: len(x)], atol=1e-7)


def test_nm2_capture_transport(tmp_path: Path) -> None:
    """Wrap JACK timestamps, finish a partial block, detect a gap and crossfade at the same cursor."""
    tests = Path(__file__).resolve().parent
    binary = tmp_path / "capture-transport"
    subprocess.run(
        [os.getenv("CXX", "c++"), "-std=c++17", "-O2", "-Wall", "-Werror",
         "-I", str(tests.parent / "src/headers"), str(tests / "nm2_capture_fixture.cpp"),
         "-o", str(binary)],
        check=True,
    )
    subprocess.run([str(binary)], check=True)
