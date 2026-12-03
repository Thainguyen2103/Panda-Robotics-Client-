"""Regression checks for Moon's microphone during and after playback."""

from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path

import numpy as np


spec = spec_from_file_location(
    "head_live_audio",
    Path(__file__).resolve().parents[1] / "firmware/kt_firmware/head-demo/tools/live_audio.py",
)
live_audio = module_from_spec(spec)
spec.loader.exec_module(live_audio)


def test_speaker_echo_stays_out_of_the_microphone_stream():
    audio = live_audio.LiveAudio()
    rng = np.random.default_rng(15)
    speaker = np.repeat(rng.integers(-4500, 4500, 3200), 4)
    audio.pending.extend(speaker.astype("<i2").tobytes())
    echo = np.pad(speaker * 0.42, (1600, 0)).astype("<i2")
    captured = bytearray()
    for index in range(0, len(echo), 320):
        now = 1000 + index / 16000
        audio.next_frame(now)
        captured.extend(audio.gate_mic(echo[index:index + 320].tobytes(), now + 0.02))

    assert captured
    assert not any(captured)
    assert audio.last_voice_at == 0


def test_next_question_is_sent_when_playback_tail_ends():
    audio = live_audio.LiveAudio()
    rng = np.random.default_rng(67)
    speaker = np.repeat(rng.integers(-4500, 4500, 3200), 4)
    audio.pending.extend(speaker.astype("<i2").tobytes())
    for index in range(0, len(speaker), 320):
        now = 1000 + index / 16000
        audio.next_frame(now)
    echo = speaker[:320].astype("<i2").tobytes()
    assert audio.gate_mic(echo, audio.play_until + 0.40) == bytes(len(echo))
    audio.clear()
    assert audio.next_frame(1002) == b""

    captured = bytearray()
    position = np.arange(6400)
    voice = (2300 * np.sin(position * 2 * np.pi * 380 / 16000)).astype("<i2")
    for index in range(0, len(voice), 320):
        now = 1002 + index / 16000
        mic = voice[index:index + 320].tobytes() if index >= 2240 else bytes(640)
        captured.extend(audio.gate_mic(mic, now))

    assert audio.last_voice_at > 1002
    sent = np.frombuffer(captured, dtype="<i2")
    assert np.max(np.abs(sent[2240:])) > 1000


def test_quiet_onset_is_preserved_and_speech_gain_adapts():
    audio = live_audio.LiveAudio()
    t = np.arange(320) / 16000
    quiet_onset = (40 * np.sin(t * 2 * np.pi * 280)).astype("<i2")
    onset = np.frombuffer(audio.gate_mic(quiet_onset.tobytes(), 1000), dtype="<i2")
    assert np.max(np.abs(onset)) >= 30

    voice = (420 * np.sin(t * 2 * np.pi * 400)).astype("<i2")
    for frame in range(10):
        pcm = audio.gate_mic(voice.tobytes(), 1000.02 + frame * 0.02)
    assert np.max(np.abs(np.frombuffer(pcm, dtype="<i2"))) > 2500
