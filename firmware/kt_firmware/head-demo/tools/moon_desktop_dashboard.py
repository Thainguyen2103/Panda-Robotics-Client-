"""Windows dashboard and laptop services for Moon's standalone Wi-Fi firmware."""

import argparse
import http.client
import io
import ipaddress
import json
import os
import queue
import re
import subprocess
import sys
import threading
import time
import webbrowser
from collections import deque
from pathlib import Path
from xml.etree.ElementTree import ParseError

import tkinter as tk
from tkinter import messagebox, ttk

from moon_weather import publish_weather
from moon_web_search import LaptopSearch, evidence_for, lookup
from moon_grounding_view import GroundingView

try:
    from PIL import Image, ImageTk
except ImportError:
    raise SystemExit('Thiếu Pillow. Chạy py -3 -m pip install pillow rồi mở lại dashboard.')


PORT = 8766
DEFAULT_HOST = '172.31.206.139'
SETTINGS = Path(os.environ.get('LOCALAPPDATA', Path.home())) / 'Moon' / 'dashboard.json'
FER_SCRIPT = Path(__file__).with_name('laptop_emotion.py')
NO_WINDOW = getattr(subprocess, 'CREATE_NO_WINDOW', 0)
EMPTY = '—'
VOICES = {
    'connecting': 'Đang nối Gemini Live', 'listening': 'Đang chờ người nói',
    'hearing': 'Đang nghe mic', 'preparing': 'Đang nhận lời đáp',
    'speaking': 'Đang phát loa', 'camera': 'Chế độ chỉ xem camera',
}
EVENTS = {1: 'Bắt chuyện khi thấy nụ cười', 2: 'Hỏi về điều bất ngờ', 3: 'Hỏi thăm',
          4: 'Ngỏ lời giúp đỡ', 5: 'Hỏi bạn có ổn không', 6: 'Chào người trước camera'}
MOTION = {'idle': 'Đứng yên', 'running': 'Đang chạy', 'completed': 'Đã chạy xong', 'stopped': 'Đã dừng',
          'obstacle': 'Dừng vì vật cản', 'no_clear_path': 'Chưa có đường trống', 'link_lost': 'Mất kết nối bo thân',
          'none': EMPTY, 'accepted': 'Đã nhận', 'locked': 'Bánh đang khóa', 'body_unavailable': 'Bo thân chưa online',
          'blocked': 'Bị chặn', 'invalid': 'Lệnh chưa hợp lệ'}


def private_address(value):
    address = ipaddress.IPv4Address(value.strip())
    if not address.is_private or address.is_unspecified or address.is_link_local:
        raise ValueError('Nhập IPv4 của Moon trên hotspot, ví dụ ' + DEFAULT_HOST)
    return str(address)


def load_host():
    try:
        return private_address(json.loads(SETTINGS.read_text(encoding='utf-8'))['host'])
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return DEFAULT_HOST


def fetch_view(connection, after):
    connection.request('GET', f'/api/view?after={after}&stats=1')
    response = connection.getresponse()
    body = response.read(65537)
    if response.status != 200:
        raise ValueError(f'Moon trả HTTP {response.status}')
    if not 2 < len(body) <= 65536:
        raise ValueError('Gói ảnh có kích thước sai')
    length = int.from_bytes(body[:2], 'little')
    if not 0 < length <= len(body) - 2:
        raise ValueError('Gói ảnh thiếu thông tin')
    scene = json.loads(body[2:2 + length])
    if not isinstance(scene, dict) or not all(isinstance(scene.get(k), int) for k in ('frame', 'uptimeMs', 'detections')):
        raise ValueError('Thiếu số liệu camera của Moon')
    jpeg = body[2 + length:]
    if jpeg and (not jpeg.startswith(b'\xff\xd8') or not jpeg.endswith(b'\xff\xd9')):
        raise ValueError('Khung JPEG chưa đầy đủ')
    return scene, jpeg


def existing_laptop_helper(host):
    if os.name != 'nt':
        return False
    command = (
        f"Get-NetTCPConnection -State Established -RemoteAddress '{host}' -RemotePort {PORT} "
        "-ErrorAction SilentlyContinue | ForEach-Object { "
        f"if ($_.OwningProcess -ne {os.getpid()}) {{ "
        "(Get-Process -Id $_.OwningProcess -ErrorAction SilentlyContinue).ProcessName } }"
    )
    try:
        result = subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-Command', command],
                                capture_output=True, text=True, timeout=5, creationflags=NO_WINDOW)
        return any(re.fullmatch(r'python(?:w|\d+)?', name.strip(), re.I) for name in result.stdout.splitlines())
    except (OSError, subprocess.TimeoutExpired):
        return False


class Connection:
    def __init__(self, host, messages):
        self.host = host
        self.messages = messages
        self.ended = threading.Event()
        self.child = None
        self.model_thread = None
        self.weather_thread = None
        self.weather_refresh = threading.Event()
        self.search_job = 0
        threading.Thread(target=self.poll, daemon=True).start()

    def send(self, kind, value):
        if not self.ended.is_set():
            self.messages.put((kind, value))

    def close(self):
        self.ended.set()
        self.weather_refresh.set()
        if self.child is not None and self.child.poll() is None:
            self.child.terminate()

    def poll(self):
        conn = http.client.HTTPConnection(self.host, PORT, timeout=2.5)
        after, uptime = 0, None
        remote_since = None
        try:
            while not self.ended.is_set():
                started = time.monotonic()
                try:
                    scene, jpeg = fetch_view(conn, after)
                    reset = uptime is not None and scene['uptimeMs'] < uptime
                    uptime = scene['uptimeMs']
                    after = 0 if reset and not jpeg else scene['frame']
                    self.send('scene', (scene, jpeg, (time.monotonic() - started) * 1000, reset))
                    stats = scene.get('telemetry') or {}
                    ticket = stats.get('searchPending')
                    if isinstance(ticket, int) and 0 < ticket <= 0xffffffff and ticket != self.search_job:
                        self.search_job = ticket
                        threading.Thread(target=self.serve_search, args=(ticket,), daemon=True).start()
                    if stats.get('weatherLink') and self.weather_thread is None:
                        self.weather_thread = threading.Thread(target=self.refresh_weather, daemon=True)
                        self.weather_thread.start()
                    elif reset and self.weather_thread is not None:
                        self.weather_refresh.set()
                    if scene.get('remoteEmotion'):
                        if remote_since is None:
                            remote_since = started
                        if self.model_thread is None and started - remote_since >= 1.5:
                            client = (scene.get('telemetry') or {}).get('emotionClient', False)
                            self.model_thread = threading.Thread(target=self.start_model, args=(client,), daemon=True)
                            self.model_thread.start()
                    else:
                        remote_since = None
                    period = 0.5 if scene.get('voice') in ('hearing', 'preparing', 'speaking') else 0.32
                except (OSError, http.client.HTTPException, ValueError) as error:
                    conn.close()
                    detail = 'Không nhận được dữ liệu kịp thời' if isinstance(error, TimeoutError) else str(error)
                    self.send('error', detail)
                    period = 1.0
                self.ended.wait(max(0.06, period - (time.monotonic() - started)))
        finally:
            conn.close()

    def start_model(self, client_active):
        if self.ended.is_set():
            return
        if client_active or existing_laptop_helper(self.host):
            self.send('model', 'CoordConvNeXt • đã kết nối')
            return
        try:
            from laptop_emotion import KEY_FILE, MODEL
        except ImportError:
            self.send('model', 'Thiếu numpy hoặc onnxruntime trên laptop')
            return
        if not KEY_FILE.is_file() or not MODEL.is_file():
            self.send('model', 'Chưa có khóa ghép USB' if not KEY_FILE.is_file() else 'Chưa có file CoordConvNeXt ONNX')
            return
        if self.ended.is_set():
            return
        self.send('model', 'Đang mở CoordConvNeXt trên laptop')
        try:
            self.child = subprocess.Popen([sys.executable, '-u', str(FER_SCRIPT), self.host],
                                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                          text=True, encoding='utf-8', errors='replace',
                                          env={**os.environ, 'PYTHONIOENCODING': 'utf-8'}, creationflags=NO_WINDOW)
            with self.child.stdout as output:
                if self.ended.is_set():
                    self.child.terminate()
                error = ''
                for line in output:
                    if line.startswith('CoordConvNeXt ready'):
                        self.send('model', 'CoordConvNeXt đang chờ vùng mặt')
                    elif line.startswith('Retrying Moon:'):
                        self.send('model', 'CoordConvNeXt đang nối lại với Moon')
                    elif elapsed := re.search(r'\| model (\d+) ms', line):
                        self.send('model', f'CoordConvNeXt • suy luận {elapsed[1]} ms trên laptop')
                    elif 'rejected this key' in line:
                        error = 'Moon cần ghép lại khóa qua USB'
                self.child.wait()
                self.send('model', error or 'Tiến trình CoordConvNeXt đã dừng')
        except OSError:
            self.send('model', 'Lỗi mở tiến trình CoordConvNeXt')

    def refresh_weather(self):
        last_observed = None
        while not self.ended.is_set():
            try:
                reading = publish_weather(self.host, SETTINGS.with_name('emotion.key'))
            except (OSError, http.client.HTTPException, ValueError, KeyError, TypeError):
                period = 35
            else:
                period = 180
                if reading.observed_at != last_observed:
                    last_observed = reading.observed_at
                    self.send('weather', f'Đã cập nhật Đà Nẵng · {reading.temperature_tenths / 10:g} °C · Open-Meteo')
            self.weather_refresh.wait(period)
            self.weather_refresh.clear()

    def serve_search(self, ticket):
        client = LaptopSearch(self.host)
        try:
            query = client.query(ticket)
            if not query or self.search_job != ticket or self.ended.is_set():
                return
            self.send('search', (query, 'Đang tìm trên web', []))
            try:
                result = lookup(query)
                evidence, sources = evidence_for(result)
                grounding = result if result.suggestions_html and sources else None
                status = (f'{result.provider} • {len(sources)} nguồn' if sources
                          else f'{result.provider} • Chưa tìm thấy nguồn')
            except (OSError, ValueError, TypeError, AttributeError, ParseError):
                evidence, sources = b'', []
                grounding = None
                status = 'Dịch vụ tra cứu chưa phản hồi hoặc đã hết hạn mức'
            if not self.ended.is_set():
                accepted = client.submit(ticket, evidence)
                if self.search_job == ticket:
                    display = (query, status, sources, grounding) if accepted else (query, 'Moon đã kết thúc lượt tra cứu', [])
                    self.send('search', display)
        except (OSError, http.client.HTTPException, ValueError):
            if self.search_job == ticket:
                self.send('search', ('', 'Laptop chưa gửi được kết quả đến Moon', []))


def counter_rate(points, key):
    available = [(at, counters[key]) for at, counters in points if isinstance(counters.get(key), int)]
    if len(available) < 2 or available[-1][0] - available[0][0] < 1000:
        return EMPTY
    start, end = available[0], available[-1]
    if end[1] < start[1]:
        return EMPTY
    return f'{(end[1] - start[1]) * 1000 / (end[0] - start[0]):.1f} FPS'


def metric(value, unit='', scale=1):
    if not isinstance(value, (int, float)) or value < 0:
        return EMPTY
    number = f'{value / scale:.1f}' if scale != 1 else f'{value:g}'
    return f'{number} {unit}'.rstrip()


class Dashboard:
    def __init__(self, root, host):
        self.root = root
        self.host = tk.StringVar(value=host)
        self.messages = queue.Queue()
        self.connection = None
        self.grounding_view = GroundingView()
        self.samples, self.images = deque(), deque()
        self.values = {}
        self.clear_session()
        root.title('Moon • Bảng theo dõi robot')
        root.minsize(980, 635)
        root.geometry('1280x790')
        if os.name == 'nt':
            root.state('zoomed')
        root.columnconfigure(0, weight=1)
        root.rowconfigure(1, weight=1)
        root.protocol('WM_DELETE_WINDOW', self.close)
        root.bind('<F11>', lambda _: self.fullscreen())
        root.bind('<Escape>', lambda _: root.attributes('-fullscreen', False))

        top = ttk.Frame(root, padding=(18, 12))
        top.grid(row=0, column=0, sticky='ew')
        ttk.Label(top, text='Moon', font=('Segoe UI', 21, 'bold')).pack(side='left')
        self.network = ttk.Label(top, text='Đang kết nối', padding=(18, 0), font=('Segoe UI', 12))
        self.network.pack(side='left')
        ttk.Button(top, text='Toàn màn hình', command=self.fullscreen).pack(side='right')
        ttk.Button(top, text='Kết nối', command=self.connect).pack(side='right', padx=8)
        ip = ttk.Entry(top, textvariable=self.host, width=17)
        ip.pack(side='right')
        ip.bind('<Return>', lambda _: self.connect())
        ttk.Label(top, text='IP của Moon', padding=(0, 0, 7, 0)).pack(side='right')

        content = ttk.Frame(root, padding=(18, 0, 18, 14))
        content.grid(row=1, column=0, sticky='nsew')
        content.columnconfigure(0, weight=1)
        content.rowconfigure(0, weight=1)
        camera = ttk.LabelFrame(content, text='Camera của Moon', padding=8)
        camera.grid(row=0, column=0, sticky='nsew', padx=(0, 12))
        self.canvas = tk.Canvas(camera, bg='#10191f', highlightthickness=0)
        self.canvas.pack(fill='both', expand=True)
        self.canvas.bind('<Configure>', lambda _: self.draw_camera())
        self.camera_status = ttk.Label(camera, text='Đang chờ khung hình', padding=(2, 8, 2, 0))
        self.camera_status.pack(anchor='w')
        sources = ttk.LabelFrame(camera, text='Nguồn tra cứu web', padding=(6, 4))
        sources.pack(fill='x', pady=(6, 0))
        self.search_status = ttk.Label(sources, text='Chưa có lượt tra cứu', wraplength=470)
        self.search_status.pack(anchor='w')
        row = ttk.Frame(sources)
        row.pack(fill='x')
        self.source_list = tk.Listbox(row, height=3, font=('Segoe UI', 10), exportselection=False)
        self.source_list.pack(side='left', fill='x', expand=True)
        self.source_list.bind('<Double-Button-1>', self.open_source)
        self.source_list.bind('<Return>', self.open_source)
        self.source_button = ttk.Button(row, text='Mở nguồn', command=self.open_source)
        self.source_button.pack(side='right', padx=(6, 0))
        self.google_button = ttk.Button(sources, text='Kết quả và gợi ý Google', command=self.grounding_view.open)

        details = ttk.Frame(content)
        details.grid(row=0, column=1, sticky='nsew')
        self.fields(details, 'Hội thoại và nhận diện', (
            ('voice', 'Gemini Live'), ('faces', 'Số người'), ('emotion', 'Biểu cảm'), ('model', 'Phân loại biểu cảm'),
            ('focus', 'Moon đang nhìn'), ('detector', 'Bộ dò khuôn mặt'),
            ('frame_rates', 'Bo lấy ảnh / dò / bám'), ('latency', 'Dò mặt / nhãn về bo'),
        ))
        self.fields(details, 'Bo đầu và âm thanh', (
            ('cpu', 'CPU 0 / CPU 1'), ('heap', 'RAM nội / khối liền'), ('psram', 'PSRAM trống'),
            ('wifi', 'Wi-Fi / lượt đo HTTP'), ('audio', 'Âm thanh gửi / nhận'), ('drops', 'Hụt mic / loa'),
        ))
        self.fields(details, 'Bo thân và bánh xe', (
            ('body', 'Kết nối bo thân'), ('motor', 'Khóa bánh / chương trình'),
            ('wheels', 'PWM lệnh trái / phải'), ('distance', 'Khoảng cách phía trước'),
        ))
        activity = ttk.LabelFrame(details, text='Sự kiện gần đây', padding=7)
        activity.pack(fill='both', pady=(6, 0), expand=True)
        self.log = tk.Listbox(activity, height=4, borderwidth=0, highlightthickness=0, font=('Segoe UI', 10))
        self.log.pack(fill='both', expand=True)

        self.connect()
        root.after(65, self.refresh)

    def fields(self, parent, title, fields):
        group = ttk.LabelFrame(parent, text=title, padding=(9, 4))
        group.pack(fill='x', pady=(0, 6))
        for row, (key, label) in enumerate(fields):
            ttk.Label(group, text=label, width=27).grid(row=row, column=0, sticky='nw', pady=1)
            value = ttk.Label(group, text=EMPTY, wraplength=210, width=30, font=('Segoe UI', 10, 'bold'))
            value.grid(row=row, column=1, sticky='nw', pady=1)
            self.values[key] = value

    def clear_session(self):
        self.samples.clear()
        self.images.clear()
        self.latest_image = None
        self.photo = None
        self.frame_boxes = []
        self.frame_focus = -1
        self.image_window_start = None
        self.last_voice = None
        self.last_motor = None
        self.last_move_result = None
        self.event_id = 0
        self.model_state = EMPTY
        self.last_scene = None
        self.last_scene_at = None
        self.offline = True

    def connect(self):
        try:
            host = private_address(self.host.get())
        except ValueError:
            messagebox.showwarning('Địa chỉ Moon', f'Nhập IPv4 của Moon, ví dụ {DEFAULT_HOST}.')
            return
        if self.connection:
            self.connection.close()
        self.host.set(host)
        try:
            SETTINGS.parent.mkdir(parents=True, exist_ok=True)
            SETTINGS.write_text(json.dumps({'host': host}), encoding='utf-8')
        except OSError:
            pass
        self.clear_session()
        self.log.delete(0, 'end')
        self.reset_values()
        self.show_search('', 'Chưa có lượt tra cứu', [])
        self.camera_status.configure(text='Đang chờ khung hình')
        self.draw_camera()
        self.network.configure(text=f'Đang nối {host}')
        self.messages = queue.Queue()
        self.connection = Connection(host, self.messages)

    def reset_values(self):
        for label in self.values.values():
            label.configure(text=EMPTY)

    def fullscreen(self):
        self.root.attributes('-fullscreen', not self.root.attributes('-fullscreen'))

    def event(self, description):
        self.log.insert(0, f'{time.strftime("%H:%M:%S")}   {description}')
        if self.log.size() > 30:
            self.log.delete(30, 'end')

    def show_search(self, query, state, sources, grounding=None):
        self.search_status.configure(text=f'{state} · {query}' if query else state)
        self.sources = sources
        self.source_list.delete(0, 'end')
        for index, source in enumerate(sources, 1):
            details = ' · '.join(part for part in (source.publisher, source.date) if part)
            self.source_list.insert('end', f'{index}. ' + (f'{details} — ' if details else '') + source.title)
        if sources:
            self.source_list.selection_set(0)
        self.source_button.configure(state='normal' if sources else 'disabled')
        self.grounding_view.update(grounding)
        if grounding:
            self.google_button.pack(anchor='w', pady=(4, 0))
        else:
            self.google_button.pack_forget()

    def open_source(self, _event=None):
        selected = self.source_list.curselection()
        if selected:
            webbrowser.open_new_tab(self.sources[selected[0]].url)

    def refresh(self):
        while True:
            try:
                kind, data = self.messages.get_nowait()
            except queue.Empty:
                break
            if kind == 'scene':
                self.update_scene(*data)
            elif kind == 'model':
                self.model_state = data
                if not self.offline and self.last_scene.get('remoteEmotion'):
                    self.values['model'].configure(text=data)
            elif kind == 'weather':
                self.event(data)
            elif kind == 'search':
                self.show_search(*data)
            elif kind == 'error':
                if self.last_scene_at is not None and time.monotonic() - self.last_scene_at < 3:
                    continue
                if not self.offline:
                    self.event('Tạm mất kết nối Wi-Fi với Moon')
                self.offline = True
                self.reset_values()
                self.network.configure(text='Đang nối lại với Moon')
                state = 'Khung gần nhất' if self.latest_image else 'Đang chờ ảnh'
                self.camera_status.configure(text=f'{state} • {data}')
        self.root.after(65, self.refresh)

    def update_scene(self, data, jpeg, rtt, reset):
        if reset:
            self.clear_session()
            if not jpeg:
                self.draw_camera()
            self.event('Bo đầu vừa khởi động lại')
        if self.offline:
            self.event('Đã kết nối bo đầu qua Wi-Fi')
        self.offline = False
        self.last_scene = data
        self.network.configure(text='Bo đầu đã kết nối')
        voice = VOICES.get(data.get('voice'), EMPTY)
        if self.last_voice != voice:
            if self.last_voice is None or data.get('voice') in ('connecting', 'preparing', 'speaking', 'camera'):
                self.event(voice)
            self.last_voice = voice

        now = time.monotonic()
        self.last_scene_at = now
        if self.image_window_start is None:
            self.image_window_start = now
        stats = data.get('telemetry') or {}
        self.samples.append((data['uptimeMs'], {**stats, 'detections': data['detections']}))
        while len(self.samples) > 1 and data['uptimeMs'] - self.samples[1][0] >= 4000:
            self.samples.popleft()
        while len(self.samples) > 30:
            self.samples.popleft()
        if jpeg:
            try:
                with Image.open(io.BytesIO(jpeg)) as image:
                    self.latest_image = image.convert('RGB')
            except (OSError, ValueError):
                self.camera_status.configure(text='Đang chờ khung JPEG tiếp theo')
            else:
                self.frame_focus = data.get('focus', -1)
                self.frame_boxes = data.get('boxes', [])
                self.images.append(now)
                self.draw_camera()
        elif not data.get('detecting') and self.frame_boxes:
            self.frame_boxes = []
            self.frame_focus = -1
            self.draw_camera()
        while self.images and self.images[0] < now - 4:
            self.images.popleft()

        faces = data.get('faces') if data.get('detecting') else None
        emotion = data.get('emotion') if faces else None
        label = f'{emotion} • {data["confidence"]}%' if emotion and 'confidence' in data else emotion or EMPTY
        frame_age = data.get('frameAgeMs', 0)
        width, height = data.get('width', 0), data.get('height', 0)
        image_status = 'Khung gần nhất • ưu tiên hội thoại' if frame_age > 900 else 'Ảnh hiển thị'
        if not data.get('camera'):
            image_status = 'Camera đang tắt'
        elif self.latest_image:
            seconds = min(4, now - self.image_window_start)
            fps = f'{len(self.images) / seconds:.1f} FPS' if seconds >= 1 else EMPTY
            jpeg_time = metric(stats.get('jpegMs'), 'ms')
            image_status += f'  |  {width}×{height}  |  {fps}  |  tuổi ảnh {frame_age / 1000:.1f} s  |  JPEG {jpeg_time}'
        else:
            image_status = 'Đang chờ khung hình từ bo'
        self.camera_status.configure(text=image_status)

        event = data.get('event') or {}
        if event.get('id') and event['id'] != self.event_id:
            self.event_id = event['id']
            text = EVENTS.get(event.get('kind'), 'Lời chào theo người trước camera')
            prefix = 'Moon vừa bắt chuyện' if event.get('ageMs', 0) < 6000 else 'Lần bắt chuyện gần nhất'
            self.event(f'{prefix} · {text}')
        motor = stats.get('motorResult')
        if motor and motor != self.last_motor:
            self.last_motor = motor
            self.event('Bánh xe · ' + MOTION.get(motor, motor))
        result = stats.get('lastMoveResult')
        if result and result != 'none' and result != self.last_move_result:
            self.last_move_result = result
            self.event('Lệnh di chuyển · ' + MOTION.get(result, result))

        active_peer = stats.get('emotionClient')
        if data.get('remoteEmotion'):
            model = self.model_state if self.model_state != EMPTY else 'CoordConvNeXt trên laptop'
            if active_peer is False and self.model_state == EMPTY:
                model += ' • chờ kết nối'
        else:
            model = 'Phân loại trên bo' if data.get('detecting') else EMPTY
        armed = stats.get('armed')
        armed_text = ('Đã mở' if armed else 'Đang khóa') if armed is not None else EMPTY
        rssi = stats.get('rssi')
        wifi = f'{rssi} dBm' if isinstance(rssi, int) and rssi < 0 else EMPTY
        expr_ms = stats.get('expressionAgeMs') if emotion else data.get('ferMs') if not data.get('remoteEmotion') else None
        distance = metric(stats.get('distanceCm'), 'cm') if stats.get('body') else EMPTY
        if stats.get('blocked'):
            distance += ' • có vật cản'
        fields = {
            'voice': voice, 'faces': str(faces) if faces is not None else EMPTY, 'emotion': label, 'model': model,
            'focus': 'Mặt gần giữa ảnh • khung xanh' if faces and self.frame_focus >= 0 else EMPTY,
            'detector': stats.get('detector') or EMPTY,
            'frame_rates': ' / '.join(counter_rate(self.samples, key) for key in ('cameraFrames', 'detections', 'trackedFrames')),
            'latency': f'{metric(stats.get("detectMs"), "ms")} / {metric(expr_ms or None, "ms")}',
            'cpu': f'{metric(stats.get("cpu0"), "%")} / {metric(stats.get("cpu1"), "%")}',
            'heap': f'{metric(stats.get("heapFree"), "KiB", 1024)} / {metric(stats.get("heapLargest"), "KiB", 1024)}',
            'psram': metric(stats.get('psramFree'), 'MiB', 1024 * 1024), 'wifi': f'{wifi} / {rtt:.0f} ms',
            'audio': f'{metric(stats.get("audioSent"), "KiB", 1024)} / {metric(stats.get("audioReceived"), "KiB", 1024)}',
            'drops': (f'{stats["micDrops"]} / {stats["speakerStarves"]} lần, bỏ {stats["speakerDrops"]} B'
                      if 'speakerDrops' in stats else EMPTY),
            'body': ('Đang kết nối' if stats['body'] else 'Chưa thấy bo thân') if 'body' in stats else EMPTY,
            'motor': f'{armed_text} / {MOTION.get(motor, motor) or EMPTY}',
            'wheels': f'{stats["left"]} / {stats["right"]}' if stats.get('body') and 'left' in stats else EMPTY,
            'distance': distance,
        }
        if not stats:
            fields['body'] = 'Chờ firmware có số liệu qua Wi-Fi'
        for key, value in fields.items():
            self.values[key].configure(text=value)

    def draw_camera(self):
        self.canvas.delete('all')
        width, height = self.canvas.winfo_width(), self.canvas.winfo_height()
        if self.latest_image is None:
            self.canvas.create_text(width / 2, height / 2, text='Đang chờ ảnh từ Moon',
                                    font=('Segoe UI', 14), fill='#d1e2ee')
            return
        image = self.latest_image
        scale = min(width / image.width, height / image.height)
        fitted = (max(1, int(image.width * scale)), max(1, int(image.height * scale)))
        left, top = (width - fitted[0]) / 2, (height - fitted[1]) / 2
        self.photo = ImageTk.PhotoImage(image.resize(fitted, Image.Resampling.BILINEAR))
        self.canvas.create_image(left, top, image=self.photo, anchor='nw')
        for index, box in enumerate(self.frame_boxes):
            if len(box) != 4 or not all(isinstance(v, (int, float)) for v in box):
                continue
            x1, y1, x2, y2 = box
            color = '#73f2ba' if index == self.frame_focus else '#79c9fa'
            self.canvas.create_rectangle(left + x1 * scale, top + y1 * scale,
                                         left + x2 * scale, top + y2 * scale, outline=color, width=3)

    def close(self):
        if self.connection:
            self.connection.close()
        self.grounding_view.close()
        self.root.destroy()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', type=private_address, default=load_host(), help='Địa chỉ IPv4 của bo đầu')
    args = parser.parse_args()
    root = tk.Tk()
    Dashboard(root, args.host)
    root.mainloop()


if __name__ == '__main__':
    main()
