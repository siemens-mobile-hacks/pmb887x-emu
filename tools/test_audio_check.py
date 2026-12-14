import unittest

import numpy as np

from audio_check import Recording, check_dialog_clicks


def pulse(hz, duty, cycles, gain=1):
    phase = np.arange(round(48000 * cycles / hz)) * (2 * np.pi * hz / 48000)
    return gain * sum(np.sin(np.pi * duty * k) * np.cos(k * phase) / k for k in (1, 2, 3))


class DialogClicks(unittest.TestCase):
    def setUp(self):
        self.samples = np.zeros(48000)
        self.lines = []
        for pitch, hz in enumerate((1460, 2881, 4377, 5762)):
            for mode in range(4):
                slot = pitch * 4 + mode
                self.add(slot, pitch * 64 + 28, mode * 32 + 31, "play", pulse(hz, (mode + 1) / 8, 31))
        self.add(16, 0x62, 31, "play", pulse(2881, 1/8, 31, 0.355))
        self.add(17, 0x79, 0x67, "player", pulse(2881, 1/2, 7, 0.355))
        muted = pulse(1460, 1/8, 31)
        muted[6 * 48:12 * 48] = 0
        self.add(18, 0x1C, 31, "mute", muted)
        self.lines.append("END us=980000")

    def add(self, slot, gain, tone, action, signal):
        offset = 480 + slot * 2400
        self.samples[offset:offset + len(signal)] = signal
        self.lines.append(f"CLICK us={offset * 1000 // 48} gain={gain} tone={tone} action={action}")

    def test_waveform_and_silence(self):
        recording = Recording(48000, self.samples)
        passed, messages = check_dialog_clicks(recording, self.lines)
        self.assertTrue(passed, messages)
        for offset_ms, signal, error in [
            (40, pulse(2881, 1/8, 31), "unexpected audio"),
            (960, pulse(1460, 1/8, 31), "unexpected audio"),
            (660, pulse(5762, 1/4, 32), "cycles instead of 31"),
            (610, pulse(5762, 1/2, 31), "pulse width"),
            (860, pulse(2881, 1/8, 7), "incorrect gain or waveform"),
            (910, pulse(1460, 1/8, 31), "no gap during mute"),
        ]:
            with self.subTest(offset_ms=offset_ms):
                damaged = self.samples.copy()
                offset = offset_ms * 48
                damaged[offset:offset + len(signal)] = signal
                passed, messages = check_dialog_clicks(Recording(48000, damaged), self.lines)
                self.assertFalse(passed)
                self.assertIn(error, " ".join(messages))
