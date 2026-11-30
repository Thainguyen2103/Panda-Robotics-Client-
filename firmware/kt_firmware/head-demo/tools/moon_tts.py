"""Tạo giọng Gemini và đổi PCM về 16 kHz mono cho loa Moon."""
import base64
import io
import os
import wave

import numpy as np
import requests

SAMPLE_RATE = 16000
GEMINI_TTS_MODEL = os.environ.get("GEMINI_TTS_MODEL", "gemini-3.1-flash-tts-preview")
GEMINI_VOICE = os.environ.get("GEMINI_TTS_VOICE", "Kore")


def _resample(samples: np.ndarray, src_rate: int) -> np.ndarray:
    """Doi tan so lay mau ve 16kHz (noi suy tuyen tinh — du tot cho giong noi)."""
    if src_rate == SAMPLE_RATE or len(samples) == 0:
        return samples.astype(np.int16)
    n = int(len(samples) * SAMPLE_RATE / src_rate)
    x = np.linspace(0, len(samples) - 1, n)
    return np.interp(x, np.arange(len(samples)), samples).astype(np.int16)


def gemini_synth(text: str, api_key: str, timeout: float = 25.0) -> np.ndarray:
    response = requests.post(
        "https://generativelanguage.googleapis.com/v1beta/interactions",
        headers={"x-goog-api-key": api_key},
        json={
            "model": GEMINI_TTS_MODEL,
            "input": text,
            "response_format": {"type": "audio"},
            "generation_config": {"speech_config": [{"voice": GEMINI_VOICE}]},
        },
        timeout=(5, timeout),
    )
    response.raise_for_status()
    audio = next(
        (part for step in response.json().get("steps", [])
         if step.get("type") == "model_output"
         for part in step.get("content", [])
         if part.get("type") == "audio" and part.get("data")),
        None,
    )
    if not audio:
        raise RuntimeError("Gemini không trả âm thanh")
    data = base64.b64decode(audio["data"], validate=True)
    media_type = audio.get("mime_type", "").split(";", 1)[0].lower()
    if data.startswith(b"RIFF"):
        with wave.open(io.BytesIO(data), "rb") as wav:
            if wav.getsampwidth() != 2:
                raise ValueError("Gemini TTS cần trả PCM 16-bit")
            channels, rate = wav.getnchannels(), wav.getframerate()
            data = wav.readframes(wav.getnframes())
    elif media_type in {"audio/l16", "audio/pcm"}:
        channels, rate = int(audio.get("channels") or 1), int(audio.get("sample_rate") or 24000)
    else:
        raise ValueError(f"Định dạng Gemini TTS không hỗ trợ: {media_type}")
    if channels < 1 or rate < 1 or len(data) % (2 * channels):
        raise ValueError("Dữ liệu PCM Gemini không hợp lệ")
    samples = np.frombuffer(data, dtype="<i2")
    if channels > 1:
        samples = samples.reshape(-1, channels).mean(axis=1)
    return _resample(samples, rate)
