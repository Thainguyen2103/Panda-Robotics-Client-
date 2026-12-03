"""Fetch current Đà Nẵng conditions and publish them over Moon's paired laptop link."""

import argparse
import http.client
import ipaddress
import json
import os
import struct
import time
from pathlib import Path
from typing import NamedTuple
from urllib.request import urlopen


FORECAST = ('https://api.open-meteo.com/v1/forecast?latitude=16.0544&longitude=108.2022'
            '&current=temperature_2m,relative_humidity_2m,weather_code&timeformat=unixtime&forecast_days=1')
KEY_FILE = Path(os.environ.get('LOCALAPPDATA', Path.home())) / 'Moon' / 'emotion.key'


class Weather(NamedTuple):
    observed_at: int
    temperature_tenths: int
    code: int
    humidity: int


def fetch_weather():
    with urlopen(FORECAST, timeout=8) as response:
        current = json.load(response)['current']
    reading = Weather(int(current['time']), round(float(current['temperature_2m']) * 10),
                      int(current['weather_code']), int(current['relative_humidity_2m']))
    if not (-120 <= time.time() - reading.observed_at <= 1800 and
            -600 <= reading.temperature_tenths <= 650 and 0 <= reading.code <= 99 and 0 <= reading.humidity <= 100):
        raise ValueError('Open-Meteo chưa có dữ liệu thời tiết hợp lệ, gần thời điểm hiện tại.')
    return reading


def publish_weather(host, key_file=KEY_FILE):
    address = ipaddress.IPv4Address(host)
    if not address.is_private or address.is_loopback or address.is_unspecified or address.is_link_local:
        raise ValueError('Dùng IP nội bộ của Moon trên hotspot.')
    key = key_file.read_text(encoding='ascii').strip()
    if len(key) != 32 or any(ch not in '0123456789abcdef' for ch in key):
        raise ValueError('Moon cần ghép khóa laptop qua USB.')
    reading = fetch_weather()
    conn = http.client.HTTPConnection(str(address), 8766, timeout=3)
    try:
        conn.request('POST', '/api/weather', struct.pack('<IhBB', *reading),
                     headers={'X-Moon-Emotion-Key': key, 'Content-Type': 'application/octet-stream'})
        response = conn.getresponse()
        response.read()
        if response.status != 204:
            raise ValueError(f'Moon từ chối dữ liệu thời tiết (HTTP {response.status}).')
    finally:
        conn.close()
    return reading


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('host')
    sample = publish_weather(parser.parse_args().host)
    print(f'Đã gửi thời tiết Đà Nẵng từ Open-Meteo ({sample.temperature_tenths / 10:.1f} °C).')
