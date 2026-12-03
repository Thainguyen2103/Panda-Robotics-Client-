"""Pace robot playback and condition the microphone stream."""

from collections import deque
import time

import numpy as np


RATE = 16000
FRAME_BYTES = 640  # 20 ms of mono PCM16
# Includes the head board's I2S buffering, capture latency and room echo.
SPEAKER_TAIL_SEC = 0.45


class LiveAudio:
    def __init__(self):
        self.pending = bytearray()
        self.play_until = 0.0
        self.noise_levels = deque([4.0] * 8, maxlen=80)
        self.recent_levels = deque(maxlen=30)
        self.recent_voice = deque(maxlen=5)
        self.gain = 3.0
        self.last_voice_at = 0.0

    def clear(self):
        self.pending.clear()

    def next_frame(self, now=None):
        now = time.monotonic() if now is None else now
        if not self.pending or self.play_until - now > 0.025:
            return b""
        pcm = bytes(self.pending[:FRAME_BYTES])
        del self.pending[:FRAME_BYTES]
        self.play_until = max(now, self.play_until) + len(pcm) / (2 * RATE)
        return pcm

    def speaker_active(self, now):
        return bool(self.pending or now < self.play_until + SPEAKER_TAIL_SEC)

    def gate_mic(self, raw, now):
        """Mute playback leakage and preserve faint speech for Gemini's VAD."""
        if self.speaker_active(now):
            self.recent_voice.clear()
            return bytes(len(raw))

        samples = np.frombuffer(raw, dtype="<i2").astype(np.int32)
        level = float(np.abs(np.diff(samples)).mean()) if len(samples) > 1 else 0
        noise = float(np.percentile(self.noise_levels, 20))
        voiced = level > max(7.0, noise * 1.6 + 2.0)
        self.recent_levels.append(level)
        if not voiced:
            self.noise_levels.append(level)
        elif len(self.recent_levels) == self.recent_levels.maxlen:
            low, high = np.percentile(self.recent_levels, (10, 90))
            if high - low < max(2.0, low * 0.2):
                self.noise_levels.append(level)
        self.recent_voice.append(voiced)
        if voiced and sum(self.recent_voice) >= 2:
            self.last_voice_at = now
        centered = samples - samples.mean()
        if voiced:
            peak = float(np.percentile(np.abs(centered), 95))
            target = min(10.0, max(1.5, 4200 / max(1.0, peak)))
            self.gain += (target - self.gain) * (0.4 if target < self.gain else 0.22)
        # Quiet consonants still reach the model. Only attenuation changes near
        # the noise floor, and gain stays steady through short gaps in speech.
        gain = self.gain if voiced or now - self.last_voice_at < 0.32 else min(self.gain, 1.3)
        return np.clip(centered * gain, -32768, 32767).astype("<i2").tobytes()
