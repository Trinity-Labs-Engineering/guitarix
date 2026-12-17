# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the branch's own headless WAV entry point against the v0 reference."""

import os
import subprocess
from pathlib import Path

import numpy as np
import soundfile as sf
from vir.bank import Bank, read_vir, write_vir
from vir.player_ref import render


def test_fork_players(tmp_path: Path) -> None:
    """Cross the zita output limit with distinct matrix routes, tail and wraparound."""
    binary = Path(
        os.getenv(
            "LTVIR_TEST_BINARY",
            Path(__file__).resolve().parents[1] / "build/src/gx_head/guitarix",
        )
    )
    rng = np.random.default_rng(1306)
    path = tmp_path / "matrix.vir"
    write_vir(path, Bank(rng.normal(0, 0.01, (35, 4, 391)), 48000, 601.25, "matrix"))
    x = rng.normal(0, 0.09, (1307, 2)).astype("float32")
    sf.write(tmp_path / "in.wav", x, 48000, subtype="FLOAT")
    expected = render(read_vir(path), x, 0.97)
    for mode in ("A", "B"):
        for block in (64, 128, 256):
            output = tmp_path / "out.wav"
            subprocess.run(
                [
                    str(binary),
                    "--ltvir-render",
                    str(path),
                    str(tmp_path / "in.wav"),
                    str(output),
                    mode,
                    str(block),
                    "0.97",
                ],
                check=True,
            )
            audio, rate = sf.read(output)
            assert rate == 48000
            np.testing.assert_allclose(audio, expected, rtol=3e-6, atol=1.2e-7)


def test_two_rotors_keep_independent_phase(tmp_path: Path) -> None:
    """Render mono basis FIRs from a start beyond one full bass rotation."""
    from vir.bank import Mixing

    binary = Path(
        os.getenv(
            "LTVIR_TEST_BINARY",
            Path(__file__).resolve().parents[1] / "build/src/gx_head/guitarix",
        )
    )
    path = tmp_path / "rotors.vir"
    phase = np.arange(512) * (2 * np.pi / 512)
    tables = np.zeros((1, 2, 512, 2))
    tables[0, 0, :, 0] = 0.5 + 0.2 * np.cos(phase)
    tables[0, 1, :, 1] = 0.3 * np.sin(phase)
    ir = np.zeros((2, 1, 1024))
    ir[0, 0, 13] = ir[1, 0, 412] = 1
    write_vir(path, Bank(ir, 48000, 24000, mixing=Mixing([2.0, 3.7], [2.0], tables)))
    dry = np.random.default_rng(91774).normal(0, 0.1, 4800).astype("float32")
    sf.write(tmp_path / "in.wav", dry, 48000, subtype="FLOAT")
    expected = render(read_vir(path), dry, 3.25)
    for block in (32, 512):
        output = tmp_path / "out.wav"
        subprocess.run(
            [
                binary,
                "--ltvir-render",
                path,
                tmp_path / "in.wav",
                output,
                "B",
                str(block),
                "3.25",
            ],
            check=True,
        )
        actual, rate = sf.read(output)
        assert rate == 48000
        np.testing.assert_allclose(actual, expected, rtol=3e-6, atol=1.2e-7)
