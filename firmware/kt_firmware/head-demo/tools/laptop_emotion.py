"""Run the team's CoordConvNeXt model on face crops sent by Moon over the hotspot."""

import argparse
import http.client
import ipaddress
import os
import secrets
import struct
import time
from pathlib import Path

import numpy as np
import onnxruntime as ort


SIDE = 96
LABELS = ("Bình thường", "Vui", "Ngạc nhiên", "Buồn", "Tức giận", "Ghê tởm/Khinh thường", "Sợ")
MODEL = (Path(__file__).resolve().parents[4] / "models/vision/ferplus-custom-v1/model"
         / "CoordConvNeXt_seed2026_best.onnx")
KEY_FILE = Path(os.environ.get("LOCALAPPDATA", Path.home())) / "Moon" / "emotion.key"


def get_key(port):
    if KEY_FILE.is_file():
        key = KEY_FILE.read_text(encoding="ascii").strip()
    elif port:
        key = secrets.token_hex(16)
    else:
        raise SystemExit("Pair once with --pair COM3 while Moon is connected over USB.")
    if len(key) != 32 or any(c not in "0123456789abcdef" for c in key):
        raise SystemExit(f"Invalid pairing file: {KEY_FILE}")
    if port:
        import serial

        usb = serial.Serial()
        usb.port, usb.baudrate, usb.timeout = port, 115200, 0.2
        usb.dtr = usb.rts = False
        with usb:
            usb.write(f"live emotion key {key}\n".encode("ascii"))
            deadline = time.monotonic() + 6
            while time.monotonic() < deadline:
                if usb.readline().strip() == b"[VISION] laptop emotion paired":
                    KEY_FILE.parent.mkdir(parents=True, exist_ok=True)
                    KEY_FILE.write_text(key + "\n", encoding="ascii")
                    print("Paired with Moon.", flush=True)
                    break
            else:
                raise SystemExit("Moon did not confirm pairing.")
    return key


def load_model():
    options = ort.SessionOptions()
    options.intra_op_num_threads = 2
    options.inter_op_num_threads = 1
    model = ort.InferenceSession(str(MODEL), options, providers=["CPUExecutionProvider"])
    source = model.get_inputs()[0]
    if list(source.shape[1:]) != [1, SIDE, SIDE] or model.get_outputs()[0].shape[-1] != len(LABELS):
        raise SystemExit("Unexpected CoordConvNeXt input or label count.")
    model.run(None, {source.name: np.zeros((1, 1, SIDE, SIDE), dtype=np.float32)})
    return model, source.name


def recognize(model, input_name, frame):
    pixels = np.frombuffer(frame, dtype=np.uint8).astype(np.float32)
    pixels = pixels.reshape(1, 1, SIDE, SIDE) / np.float32(255)
    logits = model.run(None, {input_name: pixels})[0].reshape(-1)
    if logits.size != len(LABELS) or not np.isfinite(logits).all():
        raise ValueError("Invalid CoordConvNeXt output.")
    values = np.exp(logits - logits.max())
    values /= values.sum()
    label = int(values.argmax())
    return label, round(float(values[label]) * 100), round(float(values[1]) * 100)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", help="Moon's private IPv4 address on the hotspot")
    parser.add_argument("--pair", metavar="COM_PORT", help="Pair this laptop over USB before connecting over Wi-Fi")
    args = parser.parse_args()
    address = ipaddress.IPv4Address(args.host)
    if not address.is_private or address.is_loopback or address.is_unspecified:
        parser.error("Use Moon's IPv4 address on your local hotspot.")
    model, input_name = load_model()
    key = get_key(args.pair)
    headers = {"X-Moon-Emotion-Key": key}
    connection = http.client.HTTPConnection(str(address), 8766, timeout=2)
    last = 0
    print(f"CoordConvNeXt ready. Waiting for face crops from {address}.", flush=True)
    try:
        while True:
            try:
                connection.request("GET", f"/api/emotion?after={last}", headers=headers)
                response = connection.getresponse()
                body = response.read()
                if response.status == 204:
                    time.sleep(0.13)
                    continue
                if response.status == 401:
                    raise SystemExit("Moon rejected this key. Pair again with --pair COM3.")
                if response.status != 200 or len(body) != 4 + SIDE * SIDE:
                    raise ValueError(f"Unexpected crop response ({response.status}).")
                sample, = struct.unpack_from("<I", body)
                started = time.perf_counter()
                label, confidence, happy = recognize(model, input_name, body[4:])
                elapsed = (time.perf_counter() - started) * 1000
                result = struct.pack("<IBBB", sample, label, confidence, happy)
                connection.request("POST", "/api/emotion", body=result, headers=headers)
                response = connection.getresponse()
                response.read()
                if response.status != 204:
                    raise ValueError(f"Result rejected ({response.status}).")
                last = sample
                print(f"{sample} {LABELS[label]} {confidence}% | model {elapsed:.0f} ms", flush=True)
            except (OSError, http.client.HTTPException, ValueError) as error:
                connection.close()
                print(f"Retrying Moon: {error}", flush=True)
                time.sleep(0.6)
    except KeyboardInterrupt:
        pass
    finally:
        connection.close()


if __name__ == "__main__":
    main()
