"""Set up the standalone head over USB. The API key is never echoed."""

import argparse
import getpass
import re
import time

import serial

from head_demo import GEMINI_API_KEY


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="USB serial port, e.g. COM3")
    parser.add_argument("--wifi", metavar="SSID", help="set an alternate 2.4 GHz Wi-Fi network")
    args = parser.parse_args()
    if args.wifi:
        ssid = args.wifi.encode("utf-8")
        password = getpass.getpass("Mật khẩu Wi-Fi: ").encode("utf-8")
        if not 1 <= len(ssid) <= 32 or (password and not 8 <= len(password) <= 64):
            raise SystemExit("Tên hoặc mật khẩu Wi-Fi không hợp lệ.")
        command = f"live wifi {ssid.hex()} {password.hex() or '-'}"
        expected, success = b"[WIFI] settings saved", "Bo đầu đã lưu cấu hình Wi-Fi."
    else:
        if not GEMINI_API_KEY or not re.fullmatch(r"[A-Za-z0-9_.-]{21,180}", GEMINI_API_KEY):
            raise SystemExit("Chưa có API key Gemini hợp lệ trong cấu hình head-demo.")
        command = f"live key {GEMINI_API_KEY}"
        expected, success = b"[LIVE] key saved", "Bo đầu đã lưu cấu hình Gemini Live."

    link = serial.Serial()
    link.port, link.baudrate, link.timeout = args.port, 115200, 0.25
    link.write_timeout = 2
    link.dtr = link.rts = False
    with link:
        link.reset_input_buffer()
        link.write(f"{command}\n".encode("ascii"))
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            if expected in link.readline():
                print(success)
                return
    raise SystemExit("Bo đầu chưa xác nhận. Kiểm tra firmware standalone và cổng USB.")


if __name__ == "__main__":
    main()
