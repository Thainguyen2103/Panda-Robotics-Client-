"""Đầu Moon chạy camera, màn hình và âm thanh qua USB hoặc Wi-Fi.

Mic robot -> Gemini Transcribe Live -> Gemini Flash-Lite -> Gemini TTS -> loa robot.
"""
import array
import asyncio
import logging
import os
import queue
import re
import struct
import sys
import threading
import time
import unicodedata
from concurrent.futures import ThreadPoolExecutor

try:
    import msvcrt  # doc phim go o cua so den (chi co tren Windows)
except ImportError:
    msvcrt = None
try:
    import ctypes
    _user32 = ctypes.windll.user32  # doc trang thai phim DANG GIU (nhieu phim cung luc)
except (ImportError, AttributeError):
    _user32 = None
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent  # thu muc head-demo


def find_team_repo():
    """Tim repo nhom (thu muc co server/vision): nam ke ben (MOON/) hoac bao ngoai."""
    for parent in HERE.parents:
        for candidate in (parent, parent / "Panda-Robotics-Client-"):
            if (candidate / "server" / "vision").is_dir():
                return candidate
    sys.exit("Khong tim thay repo Panda-Robotics-Client- (thu muc server/vision)")


TEAM_REPO = find_team_repo()

# --- Phai dat TRUOC khi import code cua nhom: config/settings.py doc luc import ---
os.environ.setdefault("MOON_VISION_MODEL_DIR", str(HERE / "models"))
os.environ.setdefault("MOON_VISION_DATA_DIR", str(HERE / "models" / "private"))
# Gemini API key: biến môi trường, file local hoặc config/secrets.py.
def read_key(path):
    """Nhan ca key tran ("AQ.xxx" / "AIza...") lan dong chep tu secrets.py/.env
    ("GEMINI_API_KEY = 'xxx'") -> chi lay phan gia tri."""
    text = path.read_text(encoding="utf-8-sig").strip()
    for sep in ("=", ":"):
        if sep in text and text.split(sep, 1)[0].strip().replace("_", "").isalpha():
            text = text.split(sep, 1)[1]
            break
    return text.strip().strip(",").strip().strip("'\"")


key_file = HERE / "gemini-key.txt"
if not os.environ.get("GEMINI_API_KEY") and key_file.is_file():
    os.environ["GEMINI_API_KEY"] = read_key(key_file)

# Mot so mang (vd WiFi truong/nha) co IPv6 bi hong: Python thu IPv6 truoc, cho het gio
# (moi dia chi ~15-20 giay) roi moi sang IPv4 -> Gemini bao "timed out during opening
# handshake". Trinh duyet/curl tu ne duoc nen khong thay loi. Sap xep IPv4 len truoc.
import socket  # noqa: E402

_getaddrinfo = socket.getaddrinfo
socket.getaddrinfo = lambda *a, **k: sorted(_getaddrinfo(*a, **k), key=lambda r: r[0] != socket.AF_INET)
sys.path.insert(0, str(TEAM_REPO))
# tts.py cua nhom import "llm.language" (duong dan tinh tu thu muc server/, giong khi chay
# brain.py) -> them server/ vao duong tim module de chon dung giong Viet/Anh/Nhat.
sys.path.insert(1, str(TEAM_REPO / "server"))
sys.path.append(str(Path(__file__).resolve().parent))  # gemini_stt.py nam canh file nay

import select  # noqa: E402

import cv2  # noqa: E402
import numpy as np  # noqa: E402
import serial  # noqa: E402
from serial.tools import list_ports  # noqa: E402

import mic_clean  # noqa: E402  (lam sach tieng mic robot truoc khi gui Gemini)
from config import settings  # noqa: E402

GEMINI_API_KEY = os.environ.get("GEMINI_API_KEY") or settings._key("GEMINI_API_KEY")

settings.VISION_POSE_ENABLED = False
settings.VISION_HANDS_ENABLED = False
settings.VISION_OBJECTS_ENABLED = False

from server.vision.pipeline.engine import EMOTIONS, VisionEngine  # noqa: E402

logging.getLogger("moon.vision").setLevel(logging.ERROR)

BAUD = 4_000_000
# Camera lap nam ngang trong dau robot -> anh bi xoay 90 do (dinh dau nguoi nam ben TRAI).
# Cam bien chi tu lat duoc 180 do (vflip/hmirror trong firmware), xoay 90 phai lam o laptop.
# Anh van nghieng sai chieu thi doi thanh cv2.ROTATE_90_COUNTERCLOCKWISE; lap thang lai
# camera thi dat None.
CAM_ROTATE = cv2.ROTATE_90_CLOCKWISE
REMOTE_URL = ""  # dia chi trang tay cam dien thoai (main() dien vao), hien o goc cua so
MAGIC = b"PNDA"      # 1 khung anh JPEG
MIC_MAGIC = b"PNDM"  # 1 khung tieng mic robot (PCM 16-bit mono, xem main.cpp micTask)
WINDOW = "PANDA head-demo (SPACE: noi | T: thu loa | +/-: am luong | Q: thoat)"
PANEL_W = 330
VOICE_H = 120
SAMPLE_RATE = 16000

NAME_VI = {
    "neutral": "Binh thuong", "happy": "Vui", "surprised": "Ngac nhien", "sad": "Buon",
    "angry": "Gian", "disgust": "Ghe tom", "fear": "So hai", "contempt": "Khinh",
}


def ascii_vi(text):
    """Bo dau tieng Viet: man TFT va cua so OpenCV chi ve duoc chu ASCII."""
    text = (text or "").replace("đ", "d").replace("Đ", "D")
    text = unicodedata.normalize("NFD", text)
    return "".join(c for c in text if unicodedata.category(c) != "Mn" and ord(c) < 128)


# Lenh di chuyen bang giong noi. Chi xet cau NGAN (<= 4 tu) de cau hoi binh thuong co chu
# "chay"/"dung" (vd "con meo chay tieng Anh la gi") khong bi hieu nham thanh lenh.
# So khop GIU DAU: bo dau thi "dùng" (dung) bi nham thanh "dừng".
STOP_WORDS = {"stop", "dừng", "thôi"}
RUN_WORDS = {"run", "chạy", "go", "tiến", "thẳng"}  # + "thẳng": bắt câu "đi thẳng"
LEFT_WORDS = {"left", "trái"}
RIGHT_WORDS = {"right", "phải"}
BACK_WORDS = {"back", "lùi"}


def body_command(text):
    words = re.findall(r"\w+", unicodedata.normalize("NFC", text or "").lower())
    if not words or len(words) > 4:
        return None
    wset = set(words)
    if STOP_WORDS & wset:  # xet DUNG truoc: an toan hon
        return "stop"
    if BACK_WORDS & wset:  # truoc "run": "chạy lùi" co ca "chạy" lan "lùi"
        return "back"
    if LEFT_WORDS & wset:  # xet trai/phai TRUOC run: "rẽ trái" co ca tu "rẽ" lan "trái"
        return "left"
    if RIGHT_WORDS & wset:
        return "right"
    if RUN_WORDS & wset:
        return "run"
    return None


# Che do TU DI DAO (tools/auto_drive.py). Cau dai hon lenh lai (toi 10 tu) vi tre hay noi
# "Moon oi tu di dao di". Cau hoi ("xe tu hanh la gi?") thi KHONG bat — de LLM tra loi.
AUTO_START_PHRASES = ("tự đi", "tự chạy", "đi dạo", "tự hành", "tự động", "khám phá", "lòng vòng",
                      "chạy quanh", "đi quanh", "explore", "auto")
# (cach noi khac, vd "Moon di tham quan can phong di": LLM tu hieu va gan [move:explore] -> moon_brain)
AUTO_STOP_WORDS = {"dừng", "thôi", "stop", "đứng", "tắt", "nghỉ"}
QUESTION_WORDS = {"gì", "sao", "nào", "không", "chưa", "what", "how", "why"}


def auto_command(text, running):
    """'start' / 'stop' / None. Dang tu di thi chi can cau co chu "dung/thoi/tat..." la dung."""
    t = unicodedata.normalize("NFC", text or "").lower()
    words = re.findall(r"\w+", t)
    if not words or len(words) > 10:
        return None
    wset = set(words)
    if AUTO_STOP_WORDS & wset:
        # "tat tu di" / "dung tu di dao" (ke ca luc chua chay) hoac dang chay ma noi "dung lai"
        return "stop" if running or any(p in t for p in AUTO_START_PHRASES) else None
    if "?" in t or QUESTION_WORDS & wset:
        return None
    return "start" if any(p in t for p in AUTO_START_PHRASES) else None


def held_drive_mode():
    """W/A/S/D dang giu -> che do lai (xem body_link.keyboard_mode). Chi khi cua so camera hoac
    cua so den "MOON head-demo" dang duoc chon."""
    import body_link
    body_link._user32 = _user32  # (test gia lap ban phim thay _user32 o day)
    return body_link.keyboard_mode(("PANDA head-demo", "MOON head-demo"))


def loudness(samples, volume):
    """Chinh 1 cau TTS ve cung muc to roi nhan volume.
    - Moi giong/dich vu TTS tra ve to nho khac nhau -> dua dinh ve ~92% toi da (bo qua 0,1% mau
      to nhat de 1 tieng "bup" le khong lam ca cau bi thu nho).
    - volume > 1: muon to hon muc toi da -> "nen" dinh song bang tanh (meo nhe, em tai) thay vi
      cat phang (re, rat chua tai)."""
    x = samples.astype(np.float64)
    peak = float(np.percentile(np.abs(x), 99.9)) if len(x) else 0.0
    if peak < 1:
        return samples
    x *= min(30000.0 / peak, 8.0) * volume
    if volume > 1.0:
        x = 32000.0 * np.tanh(x / 32000.0)
    return np.clip(x, -32767, 32767).astype(np.int16)


def arg(name, default=None):
    """Gia tri dung sau 1 co dong lenh: 'chay-demo.bat --vision api' -> arg("--vision") = "api"."""
    if name in sys.argv:
        i = sys.argv.index(name)
        if i + 1 < len(sys.argv) and not sys.argv[i + 1].startswith("--"):
            return sys.argv[i + 1].lower()
    return default


# Cau hoi ve thu robot dang NHIN thay -> chup anh camera gui API truoc khi hoi LLM.
VISUAL_WORDS = ("đây là", "cái này", "con này", "cái gì đây", "con gì đây", "nhìn", "thấy gì",
                "thấy không", "trên tay", "đang cầm", "cầm gì", "màu gì", "ở đâu đây", "ai đây",
                "what is this", "what's this", "what is that", "look", "see", "holding", "what color",
                "これ", "それ", "見て", "見える")


def is_visual_question(text):
    low = unicodedata.normalize("NFC", text or "").lower()
    return any(w in low for w in VISUAL_WORDS)


def pick_port():
    """Cong USB cua board DAU, hoac None neu khong cam day -> dung WiFi."""
    if len(sys.argv) > 1 and not sys.argv[1].startswith("--"):
        return sys.argv[1]
    if "--wifi" in sys.argv:
        return None
    # Board dau: ESP32-S3 cong USB tich hop (VID 303A) hoac cong COM qua chip CH343
    # (VID 1A86, PID 55D3). Board than DevKit C dung CP2102 (10C4) / CH340 (1A86 nhung PID
    # 7523) -> loc ca PID de khong chon nham board than khi chi cam day board than.
    for p in list_ports.comports():
        if p.vid == 0x303A or (p.vid == 0x1A86 and p.pid == 0x55D3):
            return p.device
    return None


class Link:
    """Day USB toi board. Nhieu luong cung GHI (lenh mat, am thanh) -> can khoa de 1 goi
    'pcm <n>' + n byte khong bi 1 dong 'face ...' chen vao giua."""

    def __init__(self, ser):
        self.ser = ser
        self.lock = threading.Lock()

    @property
    def name(self):
        return self.ser.port

    def read(self):
        return self.ser.read(max(1, self.ser.in_waiting))

    def close(self):
        self.ser.close()

    def send(self, data: bytes):
        with self.lock:
            try:
                self.ser.write(data)
            except (serial.SerialException, OSError):
                pass  # cong dang mat (board reset / tuot day): bo goi nay, reader() se tu noi lai

    def reopen(self):
        """Dong roi mo lai cong. Giu khoa de luong khac khong ghi vao giua luc dang mo."""
        with self.lock:
            try:
                self.ser.close()
            except (serial.SerialException, OSError):
                pass
            self.ser.open()


HEAD_BEACON_PORT = 4212  # board dau phat "PANDA-HEAD <cong>" o day khi chua co laptop noi
HEAD_TCP_PORT = 4300     # board dau nghe ket noi TCP o day


class WifiLink:
    """Noi toi board DAU qua WiFi (TCP) — cung giao thuc voi day USB: anh/mic di len,
    lenh face/cam/pcm/mic di xuong. Cung ham send/read/reopen/close/name voi Link
    nen reader() va Voice khong can biet dang dung duong nao.
    Khong can go IP: board phat "PANDA-HEAD" cho ca mang moi giay, nghe thay la biet dia chi
    (giong board than). Hoac chi dinh: head_demo.py --wifi 192.168.137.50"""

    def __init__(self, ip=None, *, udp_mic=False):
        self.fixed_ip = ip
        self.ip = ip
        self.sock = None
        self.lock = threading.Lock()
        self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udp.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.udp.bind(("", HEAD_BEACON_PORT))
        self.udp.settimeout(1.5)
        self.mic_udp = None
        if udp_mic:
            self.mic_udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            self.mic_udp.bind(("", 0))
            self.mic_udp.settimeout(0.25)

    @property
    def live_mic_request(self):
        if self.mic_udp is None:
            return b"mic on\n"
        return b"mic udp %d\n" % self.mic_udp.getsockname()[1]

    @property
    def name(self):
        return f"WiFi {self.ip or '(dang tim board dau)'}"

    BOOT_REASON = {"POWERON": "vua cap nguon", "SW": "vua nap code / tu reset",
                   "BROWNOUT": "SUT AP - nguon 5V bi keo tut (motor than, loa to): xem README muc 4c 'Nguon'",
                   "PANIC": "firmware bi loi (crash)", "WDT": "firmware bi treo", "EXT": "bam nut RESET"}

    def _discover(self):
        try:
            while True:
                data, (ip, _) = self.udp.recvfrom(64)
                if data.startswith(b"PANDA-HEAD"):
                    break
        except socket.timeout:
            raise ConnectionError("chua thay board dau phat tin hieu WiFi (board bat chua? cung hotspot chua?)")
        if ip != self.ip:
            print(f"[WIFI] tim thay board dau: {ip}")
        self.ip = ip
        # Firmware moi: "PANDA-HEAD 4300 <ly do khoi dong> <so giay tu luc bat>"
        parts = data.decode(errors="replace").split()
        if len(parts) >= 4 and parts[3].isdigit():
            reason, up = parts[2], int(parts[3])
            seen = getattr(self, "_seen_boot", None)
            if seen is None or up < 30:
                if seen is not None:
                    print(f"[WIFI] !!! board DAU vua TU KHOI DONG LAI ({up}s truoc): {reason} - "
                          f"{self.BOOT_REASON.get(reason, reason)}")
                else:
                    print(f"[WIFI] board dau chay duoc {up}s, lan khoi dong gan nhat: {reason}")
            self._seen_boot = up

    def reopen(self):
        with self.lock:
            self._drop()
        if not self.fixed_ip:
            self._discover()
        s = socket.create_connection((self.ip, HEAD_TCP_PORT), timeout=3)
        # Gui ngay tung goi (lenh mat / am thanh khong bi gom lai cho); bo dem nhan lon de
        # luong doc lo cham vai chuc ms (GIL, AI) cung khong mat byte anh.
        s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 * 1024 * 1024)
        s.settimeout(3)  # gui bi ket qua 3 giay = coi nhu mat ket noi
        if "--voice-only" in sys.argv:
            s.sendall(b"cam stream off\n")
        with self.lock:
            self.sock = s

    def read(self):
        s = self.sock
        if s is None:
            raise ConnectionError("chua ket noi")
        # Cho toi da 50ms co du lieu (giong timeout cua cong Serial), khong dung recv cho mai.
        if not select.select([s], [], [], 0.05)[0]:
            return b""
        data = s.recv(65536)
        if not data:
            raise ConnectionError("board dau dong ket noi (mat WiFi / board reset)")
        return data

    def send(self, data: bytes):
        with self.lock:
            if self.sock is None:
                return
            try:
                self.sock.sendall(data)
            except OSError:
                # Gui hong giua chung -> goi "pcm" bi cat doi, khong noi tiep duoc nua: dong
                # ket noi de reader() thay loi va noi lai tu dau.
                self._drop()

    def _drop(self):
        if self.sock is not None:
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None

    def close(self):
        with self.lock:
            self._drop()
        self.udp.close()
        if self.mic_udp:
            self.mic_udp.close()

    def retry_connection(self):
        # The reader reopens the TCP connection and rechecks the board beacon.
        with self.lock:
            self._drop()


class Shared:
    def __init__(self):
        self.lock = threading.Lock()
        self.frame, self.frame_id = None, 0
        self.frame_at = 0.0
        self.result = None
        self.cam_fps = 0.0
        self.port_ok = True  # False = cong USB toi board dau dang mat, reader() dang noi lai
        self.stop = False
        # Tieng mic robot: Voice._listen_robot_mic() rut tung khung ra khi dang ghi am.
        # Gioi han kich thuoc de neu khong ai dang nghe (board lo gui du "mic off") thi
        # khong tran bo nho, chi mat vai khung tieng thua chu khong treo chuong trinh.
        self.mic_queue = queue.Queue(maxsize=400)


def reconnect(link, shared, err):
    """Mat duong toi board dau. Qua day USB: cong COM bien mat (board reset — vd vua nap code
    xong — hay tuot day la Windows go cong ra roi gan lai sau ~1-2 giay). Qua WiFi: board ra
    khoi vung song / mat dien / reset. Truoc day luong reader() chet luon o day
    ("GetOverlappedResult failed") -> khong bao gio co anh nua. Gio: cho noi lai roi doc tiep."""
    print(f"[LINK] chua/mat ket noi board dau ({err}). Dang thu noi {link.name}...")
    with shared.lock:
        shared.port_ok, shared.frame, shared.cam_fps = False, None, 0.0
    while not shared.stop:
        try:
            link.reopen()
        except (serial.SerialException, OSError):
            time.sleep(1)
            continue
        print(f"[LINK] da noi {link.name}.")
        link.send(b"cam natural\n")  # board vua reset -> quen che do camera, gui lai
        with shared.lock:
            shared.port_ok = True
        return


def reader(link, shared):
    buf = bytearray()
    frames, t0 = 0, time.time()
    while not shared.stop:
        try:
            buf += link.read()
        except (serial.SerialException, OSError) as e:
            reconnect(link, shared, e)
            buf.clear()  # du lieu cu bi cat ngang giua khung, bo di
            continue
        while True:
            i_cam, i_mic = buf.find(MAGIC), buf.find(MIC_MAGIC)
            candidates = [x for x in (i_cam, i_mic) if x >= 0]
            if not candidates:
                del buf[:-3]
                break
            i = min(candidates)
            is_mic = i == i_mic
            if i > 0:
                for line in bytes(buf[:i]).decode("ascii", "ignore").splitlines():
                    if line.startswith("[cam]"):
                        print(line)
                del buf[:i]
            if len(buf) < 8:
                break
            (n,) = struct.unpack("<I", buf[4:8])
            if n == 0 or n > (64_000 if is_mic else 400_000):
                del buf[:4]
                continue
            if len(buf) < 8 + n:
                break
            payload = bytes(buf[8 : 8 + n])
            del buf[: 8 + n]
            if is_mic:
                try:
                    shared.mic_queue.put_nowait(payload)
                except queue.Full:
                    pass
                continue
            img = cv2.imdecode(np.frombuffer(payload, np.uint8), cv2.IMREAD_COLOR)
            if img is None:
                continue
            if CAM_ROTATE is not None:
                img = cv2.rotate(img, CAM_ROTATE)  # xoay TRUOC khi dua AI: AI chi bat mat dung chieu
            frames += 1
            now = time.time()
            with shared.lock:
                shared.frame = img
                shared.frame_at = time.monotonic()
                shared.frame_id += 1
                if now - t0 >= 1:
                    shared.cam_fps = frames / (now - t0)
                    frames, t0 = 0, now


def udp_mic_reader(link, shared):
    """Read complete PCM datagrams separately from the TCP frame parser."""
    previous, last_frame = None, 0.0
    while not shared.stop:
        try:
            data, address = link.mic_udp.recvfrom(1024)
        except socket.timeout:
            continue
        except OSError:
            return
        if not link.sock or address[0] != link.ip or not data.startswith(b"PNDU"):
            continue
        pcm = data[8:]
        if not (0 < len(pcm) <= 512 and len(pcm) % 2 == 0):
            continue
        sequence, = struct.unpack_from("<I", data, 4)
        now = time.monotonic()
        if previous is not None and now - last_frame < 0.5:
            step = (sequence - previous) & 0xFFFFFFFF
            if step == 0 or step >= 0x80000000:
                continue
            # Keep the sample clock on short gaps without delaying for late packets.
            missing = min(step - 1, 3)
        else:
            missing = 0
        previous, last_frame = sequence, now
        try:
            if missing:
                shared.mic_queue.put_nowait(bytes(512 * missing))
            shared.mic_queue.put_nowait(pcm)
        except queue.Full:
            pass


def ai_worker(shared, eyes=None):
    """Nhan dien mat + cam xuc lien tuc cho mat robot.
    eyes=None: model local cua Thai (nhanh, mien phi, anh khong ra khoi laptop) - mac dinh.
    eyes=ApiVision (--vision api): API thay hoan toan, 1 lan / vai giay. Ca 2 deu co ham
    process(frame) tra cung kieu ket qua -> sau nay thay model cua Thai/Anh vao y nhu vay."""
    if eyes is not None:
        engine = eyes
        print(f"Mat robot: API ({' > '.join(eyes.models)}), toi da 1 lan / {eyes.interval:.0f} giay")
    else:
        engine = VisionEngine()
        print("Mo hinh cam xuc da nap:", ", ".join(m for m in ("face", "emotion", "face_details") if m in engine.models))
        print(f"[VISION] Model: {settings.EMOTION_MODEL}; errors: {engine.errors}", flush=True)
    last_id = -1
    next_vision_log = 0.0
    while not shared.stop:
        with shared.lock:
            frame, fid = shared.frame, shared.frame_id
        if frame is None or fid == last_id:
            time.sleep(0.005)
            continue
        last_id = fid
        began = time.monotonic()
        result = engine.process(frame)
        if "--vision-log" in sys.argv and began >= next_vision_log:
            probs = result.get("emotion_probs", {})
            top = max(probs, key=probs.get) if probs else None
            print(f"[VISION] frame={fid} camera={shared.cam_fps:.1f}fps "
                  f"face={result.get('face_detected')} raw={top} "
                  f"score={probs.get(top)} display={result.get('emotion')}", flush=True)
            next_vision_log = began + 2.0
        with shared.lock:
            shared.result = result
        time.sleep(max(0.0, 1 / settings.VISION_AI_FPS - (time.monotonic() - began)))
    engine.close()


# ============================== GIONG NOI ==============================

def is_moon_wake(text):
    return re.search(r"(?<!\w)moon(?!\w)", text or "", re.IGNORECASE) is not None


def moon_wake_chirp():
    notes = []
    for duration, low, high in ((0.072, 690, 1080), (0.115, 1010, 1580)):
        t = np.arange(round(duration * SAMPLE_RATE)) / SAMPLE_RATE
        phase = 2 * np.pi * (low * t + (high - low) * t**2 / (2 * duration))
        envelope = np.minimum(np.minimum(t / .007, (duration - t) / .025), 1)
        tone = np.sin(phase) + .22 * np.sin(2 * phase) + .08 * np.sin(3 * phase)
        notes.append((5200 * envelope * tone).astype("<i2"))
    gap = np.zeros(round(.024 * SAMPLE_RATE), dtype="<i2")
    return np.concatenate((notes[0], gap, notes[1])).tobytes()


class Voice:
    """Thu mic robot, trao đổi với Gemini và phát câu trả lời qua loa robot."""

    FACE = {"listening": ("hearing", "DANG NGHE..."),
            "thinking": ("thinking", "DANG NGHI..."),
            "speaking": ("speaking", "MOON DANG NOI")}

    # Ghi am tu mic ROBOT (khong phai mic laptop nua, tu khi gan INMP441 that len head-demo).
    # Nguong "the nao la co tieng noi" nam trong mic_clean.py (MIN_VOICE_LEVEL...).
    LIVE_IDLE_SEC = 15.0
    WAIT_SEC = 6.0     # Thời gian chờ người dùng bắt đầu nói sau khi bấm Space.
    PTT_ONSET_SEC = 0.15
    SILENCE_SEC = 0.85  # Khoảng im lặng sau khi nói để chốt lượt.
    MAX_SEC = 10.0     # dai nhat 1 lan ghi, phong khi cho on qua AI tuong la noi mai
    # NGHE TU DONG (khong can SPACE): mic robot mo san luc robot ranh, tu nhan ra luc co nguoi noi.
    ONSET_SEC = 0.22        # tieng noi phai keo dai >= 0,3 giay moi tinh la "bat dau noi"
    AUTO_MIN_SPEECH = 0.28  # Cho phép câu chào ngắn, vẫn bỏ tiếng gõ thoáng qua.
    AUTO_MIN_LEVEL = 40    # to toi thieu (cao hon MIN_VOICE_LEVEL=40 cua SPACE): bot nghe nham on nen
    PRE_ROLL_SEC = 0.8     # Giu phan dau cau, ke ca am tiet dau noi nho.
    ECHO_GUARD_SEC = 0.8   # robot noi xong 0,8 giay moi nghe lai -> khong tu nghe tieng loa minh

    def __init__(self, link, mic_queue):
        self.link = link
        self.mic_queue = mic_queue
        self.state = "loading"
        self.info = "Dang nap AI giong noi..."
        self.caption = ""
        self.question = self.answer = ""
        self.reply_card = None
        self.reply_card_worker = threading.Lock()
        # Am luong: moi cau TTS duoc chinh ve cung 1 muc (dinh ~92% toi da) roi nhan volume.
        # 1.0 = to het muc ma chua meo; > 1.0 (bam '+') to hon nua nhung bat dau "nen" dinh song
        # (hoi meo nhe); bam '-' de nho lai. Doi mac dinh: "--volume 0.8".
        # Neu tieng re/tat giua chung khi to: nguon yeu (cam USB laptop nuoi ca camera + man) ->
        # dung sac du phong / cuc sac 5V 2A cho dau robot.
        self.volume = float(arg("--volume", "1.0"))
        # Nghe tu dong (mac dinh): noi la robot nghe, khong can SPACE. Phim M tat/bat (vd lop on
        # qua robot nghe nham). "--ptt" = chi nghe khi bam SPACE nhu cu.
        self.hands_free = "--ptt" not in sys.argv
        self.gemini_key = GEMINI_API_KEY
        self.shared = None           # khung hinh camera (main() gan vao) de "nhin" khi be hoi
        self.eyes = None             # vision_api.ApiVision, None neu tat gui anh len API
        self.vision_context = ""     # "Camera cua Moon dang thay..." chen vao prompt cau dang hoi
        self.body = None             # phan than (body_link.Body), None neu chua cam
        self.flash = None            # (mat, chu, het_han): mat tam thoi, vd gap vat can
        self.brain = None            # brain.Brain (main() gan vao), None neu chay --brain off
        self.auto = None             # auto_drive.AutoDrive: che do tu di dao (phim X / noi "tu di dao")
        # Khoa "luot noi": phim SPACE (luong chinh) va brain tu noi (luong rieng) co the cung
        # luc thay robot ranh -> chi 1 ben duoc chiem luot, ben kia doi lan sau.
        self._turn_lock = threading.Lock()
        self._wifi_camera_state = None
        self.engine = None
        self.live = None
        self.live_until = 0.0
        self.waiting_after_wake = False
        self.voice_motion = "--voice-motion" in sys.argv
        self.dashboard = "--dashboard" in sys.argv
        self.direct_voice = False
        self.motion_lock = threading.Lock()
        self.continuous_live = "--continuous-live" in sys.argv
        self.voice_motion_armed = False
        self.motion_epoch = 0
        self.stream_epoch = 0
        self.live_connected = False
        self.live_mic_ready = False
        self.live_mic_frames = self.live_speaker_frames = 0
        self.live_latency_ms = None
        self.dashboard_roam = "off"
        self.motion_test = arg("--motion-test", None)
        self.motion_test_used = False
        threading.Thread(target=self._load, daemon=True).start()

    def _load(self):
        if not self.gemini_key:
            self.state = "error"
            self.info = "THIEU GEMINI KEY: dat GEMINI_API_KEY hoac tao file head-demo/gemini-key.txt."
            print(self.info)
            return
        if "--live-conversation" in sys.argv:
            try:
                from gemini_live import ContinuousLive, LiveConversation, MODEL
                if self.continuous_live:
                    self.live = ContinuousLive(self)
                    self.direct_voice = "--ptt" not in sys.argv
                    self.state, self.info = "ready", "Đang chờ bo đầu để kết nối Gemini Live…"
                    asyncio.run(self.live.run())
                    return
                import gemini_stt
                import moon_tts
                self.live = LiveConversation(self.gemini_key)
                self.stt, self.tts = gemini_stt, moon_tts
            except Exception as error:
                self.state, self.info = "error", f"Loi nap Gemini Live: {type(error).__name__}"
                print(self.info)
                return
            self.state, self.info = "ready", 'Dang cho. Goi "Moon oi" de tro chuyen.'
            print(f"Gemini Live ({MODEL}) - {self.info}")
            threading.Thread(target=self._auto_listen, daemon=True).start()
            return
        settings.GEMINI_API_KEY = self.gemini_key
        settings.LLM_PROVIDER = "gemini"
        try:
            import google.genai  # noqa: F401 — kiểm tra SDK trước khi cho phép thu mic.
            from server.llm import engine
            import gemini_stt
            import llm_online
            import moon_tts

            llm_online.add_context(engine, lambda: "\n".join(
                x for x in (self.brain.context() if self.brain else "", self.vision_context) if x))
            llm_online.install(engine, llm_online.build(self.gemini_key))
        except Exception as e:
            self.state = "error"
            self.info = f"Loi nap API Gemini: {type(e).__name__}"
            print(self.info)
            return
        self.engine, self.stt, self.tts = engine, gemini_stt, moon_tts
        self.state = "ready"
        self.info = (f"San sang: Gemini Transcribe | Gemini Flash-Lite | Gemini TTS ({self.tts.GEMINI_VOICE}). "
                     + ("Cu noi, Moon tu nghe." if self.auto_listening() else "Bam SPACE de noi."))
        print(self.info)
        threading.Thread(target=self._auto_listen, daemon=True).start()

    def auto_listening(self):
        return self.direct_voice if self.dashboard and self.live is not None else self.hands_free

    def _auto_listen(self):
        """NGHE TU DONG: robot ranh thi mo mic, doc lien tuc, thay co nguoi noi (to hon on nen
        >= 0,3 giay) thi chiem luot "listening" va ghi tiep toi khi nguoi noi ngung -> tra loi
        nhu khi bam SPACE. Robot dang nghi/noi thi khong nghe (khong tu nghe tieng loa minh)."""
        from collections import deque
        mic_on = False
        wifi_socket = None
        levels, pre = deque(maxlen=250), deque()
        voiced = 0.0
        room_noise = None
        last_mic_packet = 0.0
        while not (self.shared and self.shared.stop):
            self._expire_live()
            if isinstance(self.link, WifiLink):
                current_socket = self.link.sock
                if current_socket is not wifi_socket:
                    mic_on, wifi_socket = False, current_socket
                if wifi_socket is None:
                    time.sleep(0.05)
                    continue
            idle = (not self.auto_listening() or self.state != "ready"
                    or (self.dashboard_roam == "walking" and not (self.direct_voice or self.roam_listening))
                    or time.monotonic() < getattr(self, "_play_end", 0.0) + self.ECHO_GUARD_SEC)
            if idle:
                if mic_on:
                    mic_on = False
                    # Dang co luot SPACE ("listening") thi mic la cua no -> de no tu tat.
                    if self.state != "listening":
                        self.link.send(b"mic off\n")
                time.sleep(0.05)
                continue
            if not mic_on:
                while not self.mic_queue.empty():  # bo tieng cu (vd tieng loa robot vua noi)
                    try:
                        self.mic_queue.get_nowait()
                    except queue.Empty:
                        break
                self.link.send(b"mic on\n")
                mic_on, voiced = True, 0.0
                last_mic_packet = time.monotonic()
                levels.clear()
                quick_listen = self.direct_voice or bool(self.live_until) or self.roam_listening
                warm_start = quick_listen and room_noise is not None
                if warm_start:
                    levels.extend([room_noise] * 10)
                pre.clear()
                skip = 0.0 if warm_start else (0.04 if quick_listen else mic_clean.SKIP_START_SEC)
            try:
                data = self.mic_queue.get(timeout=0.2)
            except queue.Empty:
                if time.monotonic() - last_mic_packet >= 0.6:
                    mic_on = False  # Request mic again after a dropped command or link reset.
                continue
            last_mic_packet = time.monotonic()
            samples = np.frombuffer(data, dtype=np.int16)
            dur = len(samples) / SAMPLE_RATE
            if skip > 0:
                skip -= dur
                continue
            level = mic_clean.voice_level(samples)
            levels.append(level)
            pre.append((data, level))
            while len(pre) > 1 and sum(len(d) for d, _ in pre) / 2 / SAMPLE_RATE > self.PRE_ROLL_SEC:
                pre.popleft()
            if len(levels) < 10:  # can ~vai tram ms dau de biet on nen cua phong
                continue
            lv = list(levels)
            recent_level = float(np.median(lv[-5:]))
            if self.live is not None:
                noise = float(np.percentile(lv, 15))
                loud = recent_level > self._live_voice_threshold(noise)
                if not loud:
                    room_noise = noise
            else:
                loud = mic_clean.is_voice(lv) and recent_level > self.AUTO_MIN_LEVEL
            voiced = voiced + dur if loud else 0.0
            onset = (0.10 if self.direct_voice or self.live_until or self.roam_listening else 0.14) if self.live is not None else self.ONSET_SEC
            if voiced < onset:
                continue
            if (self.direct_voice or self.live_until) and mic_clean.is_steady_noise(lv):
                continue
            if self.dashboard_roam == "walking" and not (self.direct_voice or self.roam_listening):
                continue
            if not self._claim("listening"):
                continue
            print("[NGHE] co nguoi noi -> ghi...")
            mic_on = False  # tu day mic thuoc ve luot nay; _listen_robot_mic tu tat khi xong
            self._conversation(pre=(list(pre), lv[:-len(pre)] if len(lv) > len(pre) else []))
            voiced = 0.0

    def _live_voice_threshold(self, noise):
        if self.direct_voice and self.dashboard_roam != "walking":
            return max(11.0, noise * 1.35)
        # Wake candidates are verified against the name before changing the face or motion.
        if not (self.direct_voice or self.live_until):
            return max(14.0, noise * 1.5)
        return max(16.0, noise * 1.55)

    def _listen(self, pre=None):
        """Gửi từng đoạn PCM qua Gemini trong lúc mic còn đang thu."""
        stream = queue.Queue()
        worker = ThreadPoolExecutor(max_workers=1)
        transcription = None

        def feed(data):
            nonlocal transcription
            samples = np.frombuffer(data, dtype="<i2").astype(np.int32)
            stream.put(np.clip(samples * 3, -32768, 32767).astype("<i2").tobytes())
            if transcription is None:
                transcription = worker.submit(self.stt.transcribe_stream, stream, self.gemini_key)

        try:
            audio = self._listen_robot_mic(pre, feed)
        finally:
            stream.put(None)
            worker.shutdown(wait=False)
        if not audio or transcription is None:
            return ""
        self.info = "Gemini dang chot ban chep..."
        text = transcription.result()
        print(f"[nghe] Gemini tra ve: {text!r}", flush=True)
        return text

    def _listen_robot_mic(self, pre=None, on_audio=None, max_sec=None, *, max_gain=mic_clean.MAX_GAIN):
        """Duong moi: ghi am bang MIC ROBOT (INMP441 tren head-demo, gui PCM qua day USB).
        Tu doc buffer trong luc "mic on", tu nhan ra luc bat dau / ngung noi NGAY TRONG HAM NAY
        (firmware chi lo gui tho), roi lam sach (mic_clean.py) truoc khi tra ve de gui Gemini.
        pre = (cac khung dau cau, muc on truoc do): nghe tu dong da phat hien nguoi noi, mic dang mo."""
        chunks, levels = [], []
        # Thoi gian dem theo SO MAU nhan duoc, khong theo dong ho: khung qua day USB co luc den
        # don cuc, dem theo dong ho se tuong im lang trong khi tieng noi van dang nam tren day.
        pos = 0.0
        voice_start = voice_end = candidate_start = None
        if pre is None:
            # Bo khung cu con sot tu lan ghi truoc (vd mic "on" tre, hoac "off" truoc chua kip
            # don het) de khong lay nham tieng cua lan hoi truoc vao dau lan nay.
            while not self.mic_queue.empty():
                try:
                    self.mic_queue.get_nowait()
                except queue.Empty:
                    break
            self.link.send(b"mic on\n")
            skip = mic_clean.SKIP_START_SEC
        else:
            pre_chunks, history = pre
            levels = list(history)  # muc on nen vai giay truoc -> nguong "con dang noi" dung ngay
            for data, lv in pre_chunks:
                chunks.append(data)
                levels.append(lv)
                pos += len(data) / 2 / SAMPLE_RATE
            voice_start = 0.0 if self.direct_voice else max(0.0, pos - self.ONSET_SEC - 0.1)
            voice_end = pos
            skip = 0
            if on_audio:
                for data in chunks:
                    on_audio(data)
        max_sec = self.MAX_SEC if max_sec is None else max_sec
        deadline = time.time() + max_sec + 2  # phong khi board ngung gui han
        try:
            while pos < max_sec and time.time() < deadline:
                if voice_end is None and pos > self.WAIT_SEC:
                    break  # bam SPACE roi ma khong ai noi
                if voice_end is not None and pos - voice_end > self.SILENCE_SEC:
                    break  # noi xong roi
                try:
                    data = self.mic_queue.get(timeout=0.2)
                except queue.Empty:
                    continue
                samples = np.frombuffer(data, dtype=np.int16)
                if skip > 0:
                    skip -= len(samples) / SAMPLE_RATE
                    continue
                chunks.append(data)
                pos += len(samples) / SAMPLE_RATE
                levels.append(mic_clean.voice_level(samples))
                spoken_frame = (float(np.median(levels[-5:])) >
                                self._live_voice_threshold(float(np.percentile(levels, 15)))
                                if self.live is not None else mic_clean.is_voice(levels))
                if spoken_frame:
                    if voice_start is None:
                        if candidate_start is None:
                            candidate_start = pos - len(samples) / SAMPLE_RATE
                        if pos - candidate_start < self.PTT_ONSET_SEC:
                            continue
                        voice_start = candidate_start
                        if on_audio:
                            on_audio(b"".join(chunks)[int(max(0, voice_start - .25) * SAMPLE_RATE) * 2:])
                            voice_end = pos
                            continue
                    voice_end = pos
                else:
                    candidate_start = None
                if on_audio and voice_start is not None:
                    on_audio(data)
        finally:
            self.link.send(b"mic off\n")
        audio = b"".join(chunks)
        if not audio:
            print("[mic] KHONG nhan duoc khung mic nao: firmware chua co mic, hoac log khoi dong bao mic LOI.")
            return b""
        if "--debug-mic" in sys.argv:
            mic_clean.save_wav(HERE / "debug_mic_last.wav", audio)
        print(f"[mic] ghi {pos:.1f}s | on nen ~{np.percentile(levels, 15):.0f}, nguong "
              f"{mic_clean.voice_threshold(levels):.0f}, to nhat {max(levels):.0f} -> "
              + (f"CO tieng noi {voice_start:.1f}s-{voice_end:.1f}s" if voice_end else "KHONG thay tieng noi"))
        wraps = mic_clean.count_wraps(audio)
        if wraps:
            print(f"[mic] CANH BAO: {wraps} buoc nhay PCM bat thuong. Dung --debug-mic de kiem tra ban ghi.")
        # During direct roaming the motor can hide the trailing silence.
        # Let speech verification decide whether the capped recording contains words.
        requires_silence = self.voice_motion and not self.direct_voice
        if voice_end is None or (requires_silence and pos - voice_end <= self.SILENCE_SEC):
            return b""
        minimum_speech = 0.19 if self.live is not None else self.AUTO_MIN_SPEECH
        if pre is not None and voice_end - voice_start < minimum_speech:
            print(f"[NGHE] tieng qua ngan ({voice_end - voice_start:.1f}s, chac on/go ban) -> bo qua")
            return b""
        audio, gain = mic_clean.clean(audio, voice_start, voice_end, max_gain=max_gain)
        if "--debug-mic" in sys.argv:
            mic_clean.save_wav(HERE / "debug_mic_last_clean.wav", audio)
        print(f"[mic] lam sach: giu {len(audio) / 32000:.1f}s quanh tieng noi, to len x{gain:.1f}")
        return audio

    @property
    def busy(self):
        return self.state in self.FACE

    def face_override(self):
        background_capture = self.live is not None and (self.direct_voice or not self.live_until) and self.state in {
            "listening", "checking_wake"
        }
        if self.live is not None:
            if self.state == "thinking":
                return "thinking", ""
            if self.waiting_after_wake:
                return "wake_cue", ""
            if not self.direct_voice and self.live_until and self.state == "listening":
                return "wake_listening", "DANG NGHE"
            if not self.direct_voice and self.state == "ready" and self.live_until:
                return "neutral", "SAN SANG"
            if self.state == "speaking":
                card = self.reply_card
                if card is not None:
                    return card["display"]
                return "neutral", "MOON DANG NOI"
        if self.flash and time.time() < self.flash[2]:
            return self.flash[0], self.flash[1]
        if background_capture or self.state not in self.FACE:
            if self.auto and self.auto.running:
                return "happy", "MOON DI DAO"
            if self.body and self.body.running:
                caption = {"run": "MOON DANG CHAY", "left": "MOON RE TRAI", "right": "MOON RE PHAI",
                           "fl": "MOON RE TRAI", "fr": "MOON RE PHAI", "back": "MOON LUI",
                           "bl": "MOON LUI", "br": "MOON LUI"}
                return "happy", caption.get(self.body.mode, "MOON DANG CHAY")
            return None
        face, text = self.FACE[self.state]
        if self.state == "speaking" and self.caption:
            text = self.caption
        return face, text

    def _not_ready(self, what):
        """Phim bam luc AI chua san sang: bao ro ly do thay vi im lang."""
        reason = {"loading": "AI giong noi dang nap, doi vai giay",
                  "error": self.info}.get(self.state, f"robot dang ban ({self.state})")
        print(f"[{what}] chua chay duoc: {reason}")
        if self.state not in ("error",):
            self.info = f"{what}: {reason}"

    def _claim(self, state):
        """Chiem luot: robot dang ranh ("ready") thi chuyen sang state, tra True."""
        with self._turn_lock:
            if self.state != "ready":
                return False
            self.state = state
            return True

    def talk(self):
        if not self._claim("listening"):
            return self._not_ready("SPACE")
        print("[SPACE] Bat dau nghe...")
        threading.Thread(target=self._conversation, daemon=True).start()

    def say(self, text):
        if not self._claim("speaking"):
            return self._not_ready("T")
        print("[T] Thu loa robot...")
        threading.Thread(target=self._speak_only, args=(text,), daemon=True).start()

    def speak_proactive(self, text, face, caption):
        """Brain tu noi (chao, do bai) khi robot dang ranh. Tra False neu dang ban."""
        if not self._claim("speaking"):
            return False
        self.question, self.answer = "", text
        self.flash = (face, caption, time.time() + max(3.0, len(text) / 14))
        threading.Thread(target=self._speak_only, args=(text,), daemon=True).start()
        return True

    def _speak_only(self, text):
        self._speak(text)
        self.state = "ready"

    @property
    def roam_listening(self):
        return self.dashboard_roam == "walking" and bool(self.auto and self.auto.listening_window)

    @property
    def wifi_camera_paused(self):
        if not isinstance(self.link, WifiLink):
            return False
        direct_test_pending = self.motion_test is not None and not self.motion_test_used
        return direct_test_pending or self.roam_listening or self.state in {"listening", "speaking"}

    def sync_wifi_camera(self):
        if not isinstance(self.link, WifiLink) or self.link.sock is None:
            return
        enabled = "--voice-only" not in sys.argv and not self.wifi_camera_paused
        target = (self.link.sock, enabled)
        if target != self._wifi_camera_state:
            self.link.send(b"cam stream on\n" if enabled else b"cam stream off\n")
            self._wifi_camera_state = target

    def _conversation(self, pre=None):
        self._run_conversation(pre)

    def _expire_live(self):
        if (self.live is not None and self.live_until and self.state == "ready"
                and time.monotonic() >= self.live_until):
            self.live_until = 0.0
            self.waiting_after_wake = False
            self.live.reset()
            self.info = "San sang nghe truc tiep." if self.direct_voice else 'Dang cho. Goi "Moon oi" de tro chuyen.'
            print("[WAKE] Im lang 15 giay, da dong phien Gemini Live.", flush=True)

    def _listen_for_moon(self, pre, text=None):
        self.info = 'Dang kiem tra ten "Moon"...'
        try:
            if text is None:
                pcm = self._listen_robot_mic(pre, max_sec=2.7, max_gain=20.0)
                if not pcm:
                    return
                self.state = "checking_wake"
                text = self.stt.transcribe(pcm, self.gemini_key, timeout=8.0)
            if is_moon_wake(text):
                self._pause_dashboard_roam()
                self.question = self.answer = ""
                self.waiting_after_wake = True
                self.state, self.info = "speaking", "Moon dang nghe. Ban noi di."
                self.link.send(b"face wake_cue\n")
                self._stream(moon_wake_chirp())
                awake_at = time.monotonic()
                self._play_end = awake_at - self.ECHO_GUARD_SEC  # Tiếng bíp đã phát hết.
                self.live_until = awake_at + self.LIVE_IDLE_SEC
                print("[WAKE] Moon - da mo hoi thoai.", flush=True)
        except Exception as error:
            print(f"[WAKE] Loi nhan dien Moon: {type(error).__name__}", flush=True)
        finally:
            if not self.live_until:
                self.waiting_after_wake = False
                self.info = 'Dang cho. Goi "Moon oi" de tro chuyen.'
            self.state = "ready"

    def _run_live_turn(self, pre, *, question=""):
        from reply_card import fallback_card, summarize_card

        if not question:
            self.state, self.info = "listening", "Dang nghe... noi vao mic robot"
        self.question, self.answer = question, ""
        card = {"display": fallback_card(question, ""), "summary": None}
        self.reply_card = card
        source = queue.Queue()
        reply = None
        summary_started = False
        direct = self.direct_voice

        def update_card():
            nonlocal summary_started
            prompt, answer = question or self.question, self.answer
            display = fallback_card(prompt, answer)
            exact = (display[0] == "reply_clock" and bool(re.fullmatch(r"\d{1,2}:\d{2}(?: [AP]M)?(?: UTC)?", display[1]))
                     or display[0] == "reply_weather" and display[1].endswith(" C"))
            card["display"] = display if exact else card["summary"] or display
            if (exact or summary_started or len(answer.strip()) < 12
                    or not (re.search(r"[.!?](?:\s|$)", answer) or len(answer) >= 85)):
                return
            summary_started = True

            def summarize():
                if not self.reply_card_worker.acquire(blocking=False):
                    return
                try:
                    summary = summarize_card(self.gemini_key, prompt, answer)
                    if summary and self.reply_card is card:
                        card["summary"] = summary
                        update_card()
                finally:
                    self.reply_card_worker.release()

            threading.Thread(target=summarize, daemon=True).start()

        def feed(data):
            nonlocal reply
            samples = np.frombuffer(data, dtype="<i2").astype(np.int32)
            source.put(np.clip(samples * 3, -32768, 32767).astype("<i2").tobytes())
            if reply is None:
                reply = self.live.submit(source, play, transcript)

        def play(pcm, rate):
            if direct and not self.direct_voice:
                return
            self.waiting_after_wake = False
            self.state, self.info = "speaking", "Gemini Live dang noi..."
            samples = self.tts._resample(np.frombuffer(pcm, dtype="<i2"), rate)
            samples = np.clip(samples.astype(np.float32) * self.volume, -32767, 32767)
            self._stream(samples.astype("<i2").tobytes(), wait=False)

        def transcript(field, text):
            if question and field == "input_transcription":
                return
            attr = "question" if field == "input_transcription" else "answer"
            setattr(self, attr, getattr(self, attr) + text)
            update_card()

        try:
            try:
                if question:
                    self.state, self.info = "thinking", "Gemini Live dang phan hoi..."
                    reply = self.live.submit(None, play, transcript, text=question)
                else:
                    self._listen_robot_mic(pre, feed)
                    if reply is not None and self.state == "listening":
                        self.state, self.info = "thinking", "Gemini Live dang phan hoi..."
            finally:
                source.put(None)
            if reply is None:
                self.info = "Khong nghe ro. Ban noi lai nhe."
                return
            if reply.result():
                time.sleep(max(0.0, getattr(self, "_play_end", 0.0) - time.monotonic()))
                print(f"[LIVE] Ban: {self.question}\n[LIVE] Moon: {self.answer}", flush=True)
                self.info = "Moon san sang nghe cau tiep theo."
            else:
                self.info = "Gemini Live khong tra am thanh. Ban noi lai nhe."
        except Exception as error:
            self.info = f"Loi Gemini Live: {type(error).__name__}"
            print(self.info, flush=True)
        finally:
            self.live_until = time.monotonic() + self.LIVE_IDLE_SEC
            self.state = "ready"
            self.reply_card = None

    def _route_motion_or_live(self, pre):
        from voice_motion import movement_command

        try:
            direct = self.direct_voice
            max_sec = (5.0 if direct else 2.7) if self.dashboard_roam == "walking" else None
            pcm = self._listen_robot_mic(
                pre, max_sec=max_sec, max_gain=16.0 if direct else mic_clean.MAX_GAIN,
            )
            if not pcm:
                return
            if self.live_until and not direct:
                self.state = "thinking"
            self.info = "Dang nhan dien lenh giong noi..."
            if direct or self.live_until:
                if direct and self.voice_motion:
                    transcript, command = self.stt.route_speech(pcm, self.gemini_key)
                else:
                    transcript = self.stt.verify_speech(pcm, self.gemini_key)
                if direct and not self.direct_voice:
                    return
                if not transcript:
                    self.info = "Bo qua tieng on hoac ngon ngu khong ho tro."
                    print("[NGHE] Bo qua luot khong co loi noi ro bang Viet, Anh hoac Nhat.", flush=True)
                    return
            else:
                self.state = "checking_wake"
                transcript = self.stt.transcribe(pcm, self.gemini_key, timeout=8.0)
            if not (direct and self.voice_motion):
                command = movement_command(transcript) if self.voice_motion else None
            if self.dashboard and self.motion_test is None and not (direct or self.live_until) and command != "stop":
                command = None
            if command:
                self.question = transcript
                self.answer = ""
                result = self._run_voice_motion(command, direct=direct)
                if direct and result:
                    self.answer = result
                if self.live_until:
                    self.live_until = time.monotonic() + self.LIVE_IDLE_SEC
            elif direct or self.live_until:
                self._run_live_turn(pre, question=transcript)
            else:
                self._listen_for_moon(pre, transcript)
        except Exception as error:
            self.info = f"Loi nhan dien giong noi: {type(error).__name__}"
            print(self.info, flush=True)
        finally:
            self.state = "ready"

    def _run_voice_motion(self, command, *, direct=False):
        with self.motion_lock:
            if direct and not self.direct_voice:
                return
            if self.dashboard and command != "stop":
                test_command = command == self.motion_test and not self.motion_test_used
                authorized = (self.dashboard_roam in {"walking", "paused"} if direct
                              else self.dashboard_roam == "paused" and bool(self.live_until))
                if not self.shared.port_ok or not self.body or not self.body.fresh or not (test_command or authorized):
                    if not self.shared.port_ok or not self.body or not self.body.fresh:
                        return "Chưa kết nối đủ hai bo."
                    return "Chưa cho phép di chuyển trên dashboard."
                if direct and self.dashboard_roam == "walking":
                    if command == "roam":
                        self.info = "Moon dang di dao."
                        return "Moon đang đi dạo."
                    self._pause_dashboard_roam("lenh giong noi")
                    if self.dashboard_roam != "paused":
                        return "Moon đã khóa di chuyển."
            return self._dispatch_voice_motion(command)

    def start_dashboard_roam(self):
        if (not self.voice_motion or self.motion_test is not None or not self.shared.port_ok
                or not self.live or not self.auto or not self.body.fresh):
            return "Cần kết nối cả hai bo và Gemini Live."
        if self.state != "ready" or (self.live_until and not self.direct_voice):
            return "Hãy đợi Moon kết thúc phiên hội thoại."
        if self.dashboard_roam != "off" or self.body.running or self.auto.running:
            return "Moon đang ở chế độ di chuyển."
        error = self.auto.start()
        if not error:
            self.dashboard_roam = "walking"
        return error

    def set_direct_voice(self, enabled):
        if self.direct_voice == enabled:
            return None
        if enabled and (not self.live or not self.shared.port_ok or self.state != "ready"):
            return "Cần kết nối bo đầu và Gemini Live, rồi đợi Moon sẵn sàng."
        self.direct_voice = enabled
        if self.continuous_live:
            self.stream_epoch += 1
            if not enabled:
                self._lock_live_motion()
            self.info = "Đang kết nối Gemini Live…" if enabled else "Mic hội thoại đã tắt."
            return None
        if self.auto and self.motion_test is None:
            self.auto.listen_windows = enabled
        if not enabled and self.live_until:
            self.live_until = time.monotonic()
        self.info = "San sang nghe truc tiep." if enabled else "Hoi thoai da tat."
        return None

    def arm_live_motion(self):
        with self.motion_lock:
            if not self.live_connected or not self.live_mic_ready or not self.direct_voice or not self.shared.port_ok:
                return "Cần mic bo đầu và phiên Gemini Live hoạt động."
            if not self.body or not self.body.fresh or self.body.running or self.body.wheels != (0, 0):
                return "Cần kết nối bo thân và chờ bánh đứng yên."
            self.motion_epoch += 1
            self.voice_motion_armed = True

    def _lock_live_motion(self):
        self.motion_epoch += 1
        self.voice_motion_armed = False
        if self.auto:
            self.auto.stop("khoa di chuyen")
        if self.body:
            self.body.stop()

    def lock_live_motion(self):
        with self.motion_lock:
            self._lock_live_motion()

    def recover_live_mic(self):
        if isinstance(self.link, WifiLink):
            self.link.retry_connection()

    def live_motion(self, action, epoch):
        expected = {"run": (1, 1), "back": (-1, -1), "left": (-1, 1),
                    "right": (1, -1), "stop": (0, 0)}
        with self.motion_lock:
            body = self.body
            if action == "stop":
                self.motion_epoch += 1
                if self.auto:
                    self.auto.stop("lenh dung cua Gemini")
                if body:
                    body.stop()
            if not body or not body.fresh or not self.shared.port_ok:
                return {"status": "body_unavailable"}
            if action != "stop":
                if not (self.live_connected and self.live_mic_ready and self.direct_voice and self.voice_motion_armed
                        and epoch == self.motion_epoch):
                    return {"status": "motion_locked"}
                if action == "roam":
                    if body.running or (self.auto and self.auto.running):
                        return {"status": "already_moving"}
                    if not self.auto or self.auto.start():
                        return {"status": "roam_unavailable"}
                    print("[LIVE MOTOR] roam: toi da 8 giay", flush=True)
                    return {"status": "roam_started", "max_seconds": self.auto.duration}
                if self.auto:
                    self.auto.stop("chuyen sang huong cua Gemini")
                if body.running:
                    return {"status": "already_moving"}
                if action == "run" and body.blocked:
                    return {"status": "obstacle"}
                duration, speed = {"run": (0.55, 125), "back": (0.40, 120),
                                   "left": (0.45, 140), "right": (0.45, 140)}[action]
                if not body.pulse(action, duration, speed):
                    return {"status": "obstacle" if body.blocked else "body_unavailable"}
            commanded_at = time.time()
            epoch = self.motion_epoch
        deadline = time.monotonic() + 0.36
        while time.monotonic() < deadline:
            with self.motion_lock:
                if epoch != self.motion_epoch:
                    return {"status": "cancelled"}
                if not body.fresh:
                    return {"status": "body_unavailable"}
                if action == "run" and body.blocked:
                    return {"status": "obstacle"}
                wheels = body.wheels
                if (body.last_status > commanded_at and
                        tuple((w > 0) - (w < 0) for w in wheels) == expected[action]):
                    print(f"[LIVE MOTOR] {action}: {wheels}", flush=True)
                    return {"status": "confirmed", "action": action}
            time.sleep(0.02)
        return {"status": "unconfirmed", "action": action}

    def _pause_dashboard_roam(self, reason="da nghe goi Moon"):
        with self.motion_lock:
            if self.dashboard_roam == "walking":
                paused = self.auto.stop(reason)
                self.body.stop()
                self.dashboard_roam = "paused" if paused else "off"

    def service_dashboard_motion(self):
        with self.motion_lock:
            if self.dashboard_roam == "off":
                return
            if not self.shared.port_ok or not self.body.fresh:
                self._dispatch_voice_motion("stop")
            elif self.dashboard_roam == "walking" and not self.auto.running:
                self._dispatch_voice_motion("stop")
            elif (self.dashboard_roam == "paused" and self.state == "ready"
                  and (self.dashboard and self.motion_test is None or not self.live_until) and not self.body.running):
                if not self.auto.start():
                    self.dashboard_roam = "walking"

    def _dispatch_voice_motion(self, command):
        if command == "stop":
            self.dashboard_roam = "off"
            if self.motion_test is not None:
                self.motion_test_used = True
        if command != "stop" and self.motion_test is not None:
            if command != self.motion_test or self.motion_test_used:
                return
            if self.body and self.body.fresh:
                self.motion_test_used = True
        if self.auto:
            self.auto.stop("lenh giong noi")
        body = self.body
        if command == "stop":
            if body:
                body.stop()
            result = "DUNG"
        elif not body or not body.fresh:
            result = "CHUA CO TIN HIEU THAN"
        elif command == "roam":
            if self.dashboard_roam == "paused":
                self.live_until = 0.0
                self.waiting_after_wake = False
                self.live.reset()
                result = "TIEP TUC DI DAO"
            else:
                result = self.auto.start() or "TU DI TOI DA 8 GIAY"
        else:
            turn_sec = self.auto.turn_sec
            mode, duration, speed = {
                "run": ("run", 0.45, 135),
                "back": ("back", 0.30, 125),
                "left": ("left", turn_sec, 140),
                "right": ("right", turn_sec, 140),
                "spin": ("right", 6 * turn_sec, 140),
            }[command]
            labels = {"run": "Tiến tới", "back": "Lùi lại", "left": "Rẽ trái",
                      "right": "Rẽ phải", "spin": "Xoay một vòng"}
            result = labels[command] if body.pulse(mode, duration, speed) else "Không thể di chuyển"
        result = {"DUNG": "Đã dừng và khóa di chuyển.", "TIEP TUC DI DAO": "Tiếp tục đi dạo."}.get(result, result)
        self.info = result
        print(f"[LENH GIONG NOI] {command}: {result}", flush=True)
        return result

    def _run_conversation(self, pre):
        if self.live is not None:
            if self.dashboard and not self.direct_voice and self.motion_test is None:
                self.state = "ready"
                return
            if self.direct_voice or self.voice_motion or self.live_until:
                return self._route_motion_or_live(pre)
            if not self.live_until:
                return self._listen_for_moon(pre)
            return self._run_live_turn(pre)
        self.caption = ""
        self.state, self.info = "listening", "Dang nghe... noi vao mic robot (dinh dau)"
        again = "Noi lai nhe." if self.auto_listening() else "Bam SPACE noi lai."
        try:
            text = self._listen(pre)
        except Exception as e:
            print("Loi thu am/Gemini:", repr(e))
            self.state = "ready"
            self.info = f"Loi Gemini ({type(e).__name__}): kiem tra key + internet. {again}"
            return
        if not text:
            self.state, self.info = "ready", f"Khong nghe ro. {again}"
            return
        self.question = text
        print(f"\nBan noi: {text}")
        if self.brain:
            self.brain.on_heard(text)

        # Xet "tu di dao" TRUOC lenh lai: "tu chay" co chu "chay" -> body_command hieu la "run".
        acmd = auto_command(text, self.auto.running) if self.auto else None
        if acmd:
            return self._auto_command(acmd)
        cmd = body_command(text)
        if cmd:
            return self._body_command(cmd)

        self.vision_context = ""
        if self.eyes and self.shared is not None and is_visual_question(text):
            self._look(text)

        self.state, self.info = "thinking", "Dang nghi..."
        try:
            reply = self.engine.chat(text)
        except Exception as e:
            reply = ""
            print("Loi LLM:", e)
        if not reply:
            self.state, self.info = "ready", "LLM khong tra loi (xem cua so den)."
            return

        # Cau hoi tu vung (vd "con meo tieng Nhat la gi") -> hien tu len man robot
        info = None
        try:
            info = self.engine.learning_display_info(text)
        except Exception:
            pass
        if info:
            en = ascii_vi(str(info.get("en") or "")).upper()
            romaji = ascii_vi(str(info.get("ja_romaji") or info.get("romaji") or "")).upper()
            self.caption = " / ".join(x for x in (en, romaji) if x)[:22]
        if self.brain:  # cat the lenh [face:..] [move:..] [word:..] ra va thuc hien
            reply = self.brain.apply(reply)
        self.answer = reply
        print(f"Moon:    {reply}")
        spoken = self._speak(reply)
        if self.brain:
            self.brain.after_reply()
        self.state = "ready"
        if spoken:
            self.info = "Xong. " + ("Cu noi tiep." if self.auto_listening() else "Bam SPACE de noi tiep.")

    def _look(self, question):
        """Be hoi ve thu dang nhin thay ("day la con gi?") -> chup khung hinh hien tai, gui API
        hieu anh (~2 giay), roi de LLM tra loi kem mo ta do."""
        with self.shared.lock:
            frame = None if self.shared.frame is None else self.shared.frame.copy()
        if frame is None:
            return
        self.state, self.info = "thinking", "Moon dang nhin..."
        import vision_api
        result = self.eyes.latest(max_age=2) or self.eyes.look(frame)
        self.vision_context = vision_api.describe(result)
        print("[MAT]", self.vision_context or "API khong nhin duoc -> tra loi khong kem camera")
        if result and result.get("holding"):
            self.caption = ascii_vi(result["holding"]["en"]).upper()[:22]
        # Cung 1 cau hoi nhung vat khac -> khong duoc lay cau tra loi cu trong bo nho dem
        for q in (question, self.engine.normalize_user_question(question)):
            self.engine._semantic_cache.pop(q, None)

    BODY_REPLY = {"run": "Moon chạy đây!", "back": "Moon lùi lại đây!",
                  "left": "Moon rẽ trái đây!", "right": "Moon rẽ phải đây!"}
    BODY_ACTION = {"run": "run", "back": "back", "left": "turn_left", "right": "turn_right"}

    def _body_command(self, cmd):
        """Lenh "run"/"left"/"right"/"stop": khong hoi LLM, ra lenh cho phan than roi noi
        xac nhan ngan."""
        if self.auto:
            self.auto.stop("lenh noi " + cmd)  # be ra lenh lai -> thoi tu di, nghe lenh be
        if not (self.body and self.body.online):
            reply = "Mình chưa nối được phần thân, bạn cắm cáp và nạp body-test giúp mình nhé."
        elif cmd == "stop":
            self.body.stop()
            reply = "Moon dừng lại rồi."
        elif getattr(self.body, self.BODY_ACTION[cmd])():
            reply = self.BODY_REPLY[cmd]
        else:
            reply = "Phía trước có vật cản, Moon không chạy được."
        print(f"[THAN] lenh {cmd.upper()} -> {reply}")
        self.answer = reply
        self._speak(reply)
        self.state = "ready"
        self.info = "Xong. Noi tiep (\"stop\" de dung)."

    def _auto_command(self, cmd):
        """Noi "Moon tu di dao di" / "dung lai": bat / tat che do tu di, khong hoi LLM."""
        if cmd == "start":
            why = self.auto.start()
            minutes = self.auto.duration / 60
            reply = (f"Moon đi dạo {minutes:.0f} phút đây! Bạn nói dừng lại thì Moon dừng nhé." if not why
                     else "Moon đang tự đi rồi mà!" if why == "dang tu di roi"
                     else "Mình chưa nối được phần thân nên chưa đi dạo được.")
        else:
            reply = "Moon dừng đi dạo rồi nè." if self.auto.stop("lenh noi") else "Moon đang đứng yên mà."
        print(f"[TU DI] lenh noi {cmd} -> {reply}")
        self.answer = reply
        self._speak(reply)
        self.state = "ready"
        self.info = "Xong. Noi tiep."

    def toggle_auto(self, source="phim X"):
        if self.motion_test is not None:
            return
        if not self.auto:
            print("[TU DI] chua co phan than.")
        elif not self.auto.stop(source):
            why = self.auto.start()
            if why:
                print(f"[TU DI] khong bat duoc: {why}")

    def on_auto_event(self, kind, info):
        """auto_drive bao: doi mat robot cho de hieu no dang lam gi; vai luc quan trong thi noi."""
        now = time.time()
        if kind == "scan":
            self.flash = ("questioning", "TIM DUONG...", now + 3)
        elif kind == "go":
            self.flash = ("happy", "DI BEN TRAI" if info == "left" else "DI BEN PHAI", now + 1.5)
        elif kind in ("back", "stuck"):
            self.flash = ("surprised", "BI CHAN - LUI", now + 2)
        elif kind == "end":
            self.speak_proactive("Hết giờ đi dạo rồi, Moon nghỉ một chút nhé!", "sleepy", "NGHI CHUT")
        elif kind == "trapped":
            self.speak_proactive("Ôi, Moon bị kẹt rồi, bạn giúp Moon ra với!", "dizzy", "MOON BI KET")
        elif kind == "lost":
            self.flash = ("dizzy", "MAT KET NOI THAN", now + 3)

    def body_key(self, cmd, hold=False):
        """Phim lai than (body_link.MODES: run/back/left/right/fl/fr/bl/br, hoac stop).
        hold=True (giu phim tren Windows): chi chay khi con duoc goi lai lien tuc.
        hold=False (may khong doc duoc phim dang giu): bam 1 lan chay toi khi bam phim khac / L."""
        if self.motion_test is not None and cmd != "stop":
            return
        if self.auto:
            self.auto.stop("lai bang phim")  # nguoi cam lai -> thoi tu di (khong dang tu di: bo qua)
        if not self.body:
            if not getattr(self, "_warned_no_body", False):
                self._warned_no_body = True
                print("[THAN] chua cam board than (body-test).")
            return
        moving = self.body.drive(cmd, hold=hold)
        if not moving and getattr(self, "_key_log", (None,))[0] != cmd:
            print("[THAN] dang co vat can phia truoc, khong tien duoc (lui / xoay de thoat).")
        # Goi lien tuc khi giu phim: chi in khi doi lenh, hoac 1 lan/2 giay
        last_cmd, last_t = getattr(self, "_key_log", (None, 0.0))
        if cmd != last_cmd or time.time() - last_t > 2:
            self._key_log = (cmd, time.time())
            print(f"[THAN] phim {cmd.upper()} -> {self.body.status_text()}")

    def on_obstacle(self):
        """Goi tu body_link khi dang chay ma gap vat can (board da tu dung banh)."""
        if self.auto and self.auto.running:
            return  # dang tu di: auto_drive tu tim duong, khong noi "co vat can" moi lan
        print("[THAN] VAT CAN -> dung")
        self.flash = ("surprised", "VAT CAN!", time.time() + 2.5)
        if self.continuous_live:
            return
        if self._claim("speaking"):
            self._speak("Có vật cản phía trước, Moon dừng lại nhé!")
            self.state = "ready"

    def _synth(self, sentence):
        self._tts_rate_limited = False
        for attempt in range(3):
            try:
                return self.tts.gemini_synth(sentence, self.gemini_key)
            except Exception as error:
                status = getattr(getattr(error, "response", None), "status_code", None)
                print(f"[TTS Gemini] Loi ({attempt + 1}/3): {status or type(error).__name__}")
                if status == 429:
                    self._tts_rate_limited = True
                    break
                if attempt < 2:
                    time.sleep(0.4 * (attempt + 1))
        return None

    def _speak(self, text):
        return self._play_reply(text)

    def _play_reply(self, text):
        """Cat cau tra loi thanh tung cau ngan, tao giong va phat lan luot: cau dai de bi dich vu TTS
        tu choi hon, va robot bat dau noi som hon (khong doi tao giong ca doan)."""
        self.state, self.info = "speaking", "Dang tao giong noi (Gemini TTS)..."
        # LLM hay chen emoji (🐼✨) -> bo di, khong thi TTS doc ten emoji hoac im lang la.
        text = re.sub(r"[\U0001F000-\U0001FFFF☀-➿️‍*#_`]", "", text)
        spoken_text = " ".join(text.split())
        if not spoken_text:
            return False
        samples = self._synth(spoken_text)
        if samples is None or not len(samples):
            self.info = ("Gemini TTS het han muc (HTTP 429)." if self._tts_rate_limited
                         else "TTS loi - Gemini TTS khong tra am thanh.")
            return False
        loud = np.flatnonzero(np.abs(samples.astype(np.int32)) > 500)
        if len(loud):
            samples = samples[max(0, loud[0] - 800):loud[-1] + 800]
        self.info = "Robot dang noi..."
        self._stream(loudness(samples, self.volume).astype("<i2").tobytes())
        return True

    def _stream(self, data: bytes, wait=True):
        """Gui am thanh vua bang toc do loa phat (32KB/giay), chi di truoc ~0,35 giay.
        Gui 1 lan het thi be chua 32KB tren board tran, mat tieng.
        self._play_end = luc loa phat xong phan da gui -> cau sau noi tiep dung nhip, khong chong."""
        chunk = 2048
        bytes_per_sec = SAMPLE_RATE * 2
        t0 = max(time.monotonic(), getattr(self, "_play_end", 0.0))
        self._play_end = t0 + len(data) / bytes_per_sec
        sent = 0
        while sent < len(data):
            ahead = sent / bytes_per_sec - (time.monotonic() - t0)
            if ahead > 0.35:
                time.sleep(ahead - 0.35)
                continue
            part = data[sent : sent + chunk]
            self.link.send(b"pcm %d\n" % len(part) + part)
            sent += len(part)
        if wait:
            # cho loa phat not phan con lai truoc khi doi mat
            time.sleep(max(0.0, self._play_end - time.monotonic()) + 0.15)


# ============================== VE CUA SO ==============================

def bar(panel, y, label, value, color):
    cv2.putText(panel, label, (10, y + 12), cv2.FONT_HERSHEY_SIMPLEX, 0.45, (220, 220, 220), 1)
    x0, w = 130, PANEL_W - 190
    cv2.rectangle(panel, (x0, y), (x0 + w, y + 14), (60, 60, 60), -1)
    cv2.rectangle(panel, (x0, y), (x0 + int(w * max(0.0, min(1.0, value))), y + 14), color, -1)
    cv2.putText(panel, f"{value * 100:4.0f}%", (x0 + w + 6, y + 12), cv2.FONT_HERSHEY_SIMPLEX, 0.45, (220, 220, 220), 1)


def wrap(text, width):
    words, lines, cur = ascii_vi(text).split(), [], ""
    for w in words:
        if len(cur) + len(w) + 1 > width:
            lines.append(cur)
            cur = w
        else:
            cur = f"{cur} {w}".strip()
    if cur:
        lines.append(cur)
    return lines


def draw(frame, result, cam_fps, sent, voice):
    view = frame.copy()
    panel = np.full((view.shape[0], PANEL_W, 3), 30, np.uint8)
    if result and result.get("face_box"):
        x, y, w, h = map(int, result["face_box"])
        cv2.rectangle(view, (x, y), (x + w, y + h), (0, 255, 0), 2)
        label = NAME_VI.get(result["emotion"], "Chua ro")
        cv2.putText(view, label, (x, max(20, y - 8)), cv2.FONT_HERSHEY_SIMPLEX, 0.8, (0, 0, 0), 4)
        cv2.putText(view, label, (x, max(20, y - 8)), cv2.FONT_HERSHEY_SIMPLEX, 0.8, (0, 255, 0), 2)

    y = 24
    cv2.putText(panel, f"Camera {cam_fps:4.1f} khung/s", (10, y), cv2.FONT_HERSHEY_SIMPLEX, 0.5, (150, 200, 150), 1)
    y += 24
    cv2.putText(panel, f"-> Man hinh: {sent[0]}", (10, y), cv2.FONT_HERSHEY_SIMPLEX, 0.55, (0, 220, 255), 1)
    if REMOTE_URL:
        cv2.putText(panel, f"Tay cam: {REMOTE_URL}", (10, view.shape[0] - 22 * 8), cv2.FONT_HERSHEY_SIMPLEX,
                    0.45, (200, 160, 255), 1)
    if result and result.get("face_detected"):
        y += 30
        cv2.putText(panel, f"CAM XUC: {NAME_VI.get(result['emotion'], 'Chua ro')}", (10, y),
                    cv2.FONT_HERSHEY_SIMPLEX, 0.6, (0, 255, 0), 2)
        scores = result.get("emotion_scores") or {}
        y += 8
        for name in EMOTIONS:
            y += 20
            bar(panel, y, NAME_VI[name], scores.get(name, 0.0), (80, 200, 80))
    else:
        cv2.putText(panel, "Khong thay mat nao", (10, y + 34), cv2.FONT_HERSHEY_SIMPLEX, 0.6, (0, 0, 255), 2)
        y += 34
    if result and result.get("scene"):  # chi co khi chay --vision api: API mo ta canh
        for ln in wrap("Thay: " + result["scene"], 38)[:3]:
            y += 20
            cv2.putText(panel, ln, (10, y), cv2.FONT_HERSHEY_SIMPLEX, 0.45, (255, 200, 120), 1)
    if voice.body:
        body = voice.body
        col = (60, 60, 255) if body.blocked or not body.online else ((0, 255, 255) if body.running else (180, 180, 180))
        parts = body.status_text().split(" | ")
        if voice.auto and voice.auto.running:
            parts = [voice.auto.status_text()[:46]] + parts
        for i, part in enumerate(parts):
            c = (0, 215, 255) if part.startswith("TU DI") else col
            cv2.putText(panel, part, (10, view.shape[0] - 22 * len(parts) + 14 + i * 22),
                        cv2.FONT_HERSHEY_SIMPLEX, 0.5, c, 1)

    top = np.hstack([view, panel])
    strip = np.full((VOICE_H, top.shape[1], 3), 18, np.uint8)
    color = {"ready": (120, 220, 120), "error": (60, 60, 255)}.get(voice.state, (0, 200, 255))
    cv2.putText(strip, f"GIONG NOI [{voice.state}]  am luong x{voice.volume:.2f}:  {ascii_vi(voice.info)}",
                (10, 22), cv2.FONT_HERSHEY_SIMPLEX, 0.5, color, 1)
    lines = [("Ban:  ", voice.question), ("Moon: ", voice.answer)]
    yy = 46
    for prefix, text in lines:
        for i, ln in enumerate(wrap(text, 130)[:2]):
            cv2.putText(strip, (prefix if i == 0 else "      ") + ln, (10, yy), cv2.FONT_HERSHEY_SIMPLEX, 0.45, (230, 230, 230), 1)
            yy += 18
    return np.vstack([top, strip])


def main():
    port = pick_port()
    camera_enabled = "--voice-only" not in sys.argv
    shared = Shared()
    if port:
        ser = serial.Serial()
        ser.port, ser.baudrate, ser.timeout = port, BAUD, 0.05
        ser.dtr = ser.rts = False  # khong lam board tu reset khi mo cong
        try:
            ser.open()
        except serial.SerialException as e:
            print("KHONG MO DUOC CONG", port, "-", e)
            print("-> Dong Serial Monitor / chuong trinh khac dang giu cong roi chay lai.")
            return
        ser.set_buffer_size(rx_size=4 * 1024 * 1024)  # luong doc lo cham vai chuc ms cung khong mat byte
        link = Link(ser)
        print(f"Da mo USB cua bo dau o {port}.")
    else:
        # Khong cam day board dau -> qua WiFi. Board dau + laptop phai cung mang (hotspot).
        i = sys.argv.index("--wifi") if "--wifi" in sys.argv else -1
        ip = sys.argv[i + 1] if 0 <= i < len(sys.argv) - 1 and not sys.argv[i + 1].startswith("--") else None
        link = WifiLink(ip, udp_mic="--continuous-live" in sys.argv)
        shared.port_ok = False  # chua noi: reader() se tu tim board roi noi
        print("Khong thay day USB toi board dau -> dung WiFi (board dau phai bat + vao cung hotspot).")
        print("Dang nap AI (lan dau mat vai chuc giay)...")
    ser = link  # cac cho cu goi ser.close() luc thoat
    # Mat robot (xem vision_api.py):
    #   --vision local (mac dinh): mat + cam xuc bang model local cua Thai; API chi "nhin" khi
    #                              be hoi ve do vat ("day la con gi?").
    #   --vision api:              bo model local, API phan tich ca mat + cam xuc (cham, ton quota).
    #   --vision-cloud off:        KHONG BAO GIO gui anh camera len mang (rieng tu cho tre).
    eyes = None
    if camera_enabled and arg("--vision-cloud", "on") != "off" and GEMINI_API_KEY:
        import vision_api
        eyes = vision_api.ApiVision(GEMINI_API_KEY)
    elif camera_enabled and arg("--vision-cloud") == "off":
        print("Mat robot: KHONG gui anh len mang (--vision-cloud off), chi dung model local.")
    use_api_eyes = arg("--vision", "local") == "api" and eyes is not None
    threading.Thread(target=reader, args=(link, shared), daemon=True).start()
    if isinstance(link, WifiLink) and link.mic_udp:
        threading.Thread(target=udp_mic_reader, args=(link, shared), daemon=True).start()
    if camera_enabled:
        threading.Thread(target=ai_worker, args=(shared, eyes if use_api_eyes else None), daemon=True).start()
    voice = Voice(link, shared.mic_queue)
    voice.shared, voice.eyes = shared, eyes
    # Brain (tools/moon_brain.py): the lenh trong cau tra loi + tu chao / tu do bai. "--brain off" = tat.
    if arg("--brain", "on") != "off":
        import moon_brain as brain
        words = brain.load_quiz_words(TEAM_REPO / "server" / "llm" / "data.json")
        voice.brain = brain.Brain(voice, shared, words).start()
        print(f"Brain: BAT (tu chao, tu do {len(words)} tu vung; bam B de bat/tat tu noi)")

    # Phan THAN (tuy chon): board DevKit C chay body-test.
    #   - cam day USB vao laptop  -> dieu khien qua day
    #   - cam sac du phong        -> dieu khien qua WiFi (board phai vao cung mang voi laptop)
    from body_link import SPEED_STEP, Body, find_body_port
    if "--no-body" not in sys.argv:
        body_port = find_body_port(exclude=port)  # (find_body_port bo qua board dau CH343 nho exclude)
        try:
            voice.body = Body(body_port, on_obstacle=voice.on_obstacle)
            # mat lien lac voi than -> in kem "MOON dang noi?" (loa keo dien manh -> sut ap?)
            voice.body.activity = lambda: voice.state
            import auto_drive
            if voice.continuous_live:
                voice.auto = auto_drive.AutoDrive(
                    voice.body, minutes=8 / 60, speed=125, bounded_roam=True,
                    listen_windows=True)
            else:
                voice.auto = auto_drive.AutoDrive(
                    voice.body, minutes=(8 / 60 if voice.voice_motion and not voice.dashboard else
                                         float(arg("--auto-minutes", str(auto_drive.AUTO_MINUTES)))),
                    turn_sec=float(arg("--auto-turn", str(auto_drive.SCAN_TURN_SEC))),
                    on_event=None if voice.voice_motion else voice.on_auto_event,
                    listen_windows=voice.dashboard and voice.voice_motion and voice.motion_test is not None,
                    bounded_roam=voice.voice_motion)
            where = body_port or "WiFi (cho board than phat tin hieu...)"
            print(f"Phan than: {where}.")
            if voice.continuous_live:
                print("Banh xe da khoa. Dung dashboard de cho phep lenh di chuyen.")
            else:
                print('Noi "run" de chay, "stop" de dung (phim W / L).')
        except (serial.SerialException, OSError) as e:
            print(f"Khong mo duoc ket noi phan than: {e} (dong Serial Monitor / chay-test.bat).")

    # Tay cam dien thoai: trang web do laptop phat (xem tools/remote.py).
    global REMOTE_URL
    if "--no-remote" not in sys.argv and not voice.dashboard and voice.motion_test is None:
        import remote
        try:
            urls = remote.start(shared, voice)
            REMOTE_URL = urls[0] if urls else f"http://<IP laptop>:{remote.PORT}"
            print(f"TAY CAM DIEN THOAI: dien thoai vao cung hotspot, mo {REMOTE_URL}"
                  + (f"  (hoac {', '.join(urls[1:])})" if len(urls) > 1 else ""))
            print("  Lan dau Windows hoi tuong lua cho python -> tick CA Private lan Public roi Allow.")
        except OSError as e:
            print(f"Khong mo duoc tay cam dien thoai (cong {remote.PORT} dang ban?): {e}")

    if "--tone" in sys.argv:
        # Chan doan tieng re: phat tieng "tut" 440Hz sach 100% qua DUNG duong USB cua giong noi,
        # o 3 muc to 20% / 50% / 90%. Tut sach -> duong truyen OK; tut cung re -> dây/nguon.
        t = np.arange(SAMPLE_RATE * 2) / SAMPLE_RATE
        for level in (0.2, 0.5, 0.9):
            print(f"Tut 440Hz, muc {int(level * 100)}%...")
            voice._stream((np.sin(2 * np.pi * 440 * t) * 32767 * level).astype(np.int16).tobytes())
            time.sleep(0.5)
        shared.stop = True
        ser.close()
        return

    if "--say" in sys.argv:  # chay thu loa khong can camera: head_demo.py --say "cau noi"
        text = sys.argv[sys.argv.index("--say") + 1]
        while voice.state == "loading":
            time.sleep(0.2)
        try:
            if voice.state != "ready" or not voice._speak(text):
                raise SystemExit(1)
        finally:
            shared.stop = True
            ser.close()
        return

    if voice.dashboard:
        from demo_dashboard import run_dashboard

        try:
            run_dashboard(shared, voice, settings.EMOTION_MODEL, port,
                          camera_enabled=camera_enabled)
        except KeyboardInterrupt:
            pass
        finally:
            shared.stop = True
            if voice.continuous_live:
                voice.lock_live_motion()
            else:
                voice._run_voice_motion("stop")
            if voice.body:
                voice.body.close()
            if voice.live:
                voice.live.close()
            ser.close()
        return

    cv2.namedWindow(WINDOW, cv2.WINDOW_AUTOSIZE)
    link.send(b"cam natural\n")
    sent, last_send, last_shown, last_draw = ("", ""), 0.0, -1, 0.0
    key_mode = None  # che do lai dang giu phim (held_drive_mode)
    started, last_placeholder, warned = time.time(), 0.0, False
    print("\nNGHE TU DONG: " + ("BAT - cu noi la Moon nghe (phim M de tat/bat)" if voice.auto_listening()
                                 else "TAT - bam SPACE roi noi"))
    print("PHIM (bam o cua so camera HOAC o cua so den nay): SPACE noi | M bat/tat nghe tu dong | T thu loa"
          " | B bat/tat tu chao-do bai | +/- am luong | Q thoat")
    print("LAI THAN: W tien / S lui / A xoay trai / D xoay phai / L phanh | E tang toc / R giam toc"
          " | , . chinh lech khi di thang bi lech (, = keo sang trai, . = keo sang phai)")
    if voice.auto:
        print(f"TU DI DAO: phim X (hoac noi \"Moon tu di dao di\") -> tu chay {voice.auto.duration / 60:.0f} phut, "
              "tu ne vat can. Tat: X lan nua / noi \"dung lai\" / bam phim lai bat ky. CHI CHAY DUOI SAN.")
    print("Lenh noi (bam SPACE roi noi): \"run\"/\"chay\" -> tien | \"back\"/\"lùi\" -> lui |"
          " \"left\"/\"trái\" -> re trai | \"right\"/\"phải\" -> re phai | \"stop\"/\"dừng\" -> dung\n")
    while True:
        with shared.lock:
            frame, fid, result, fps = shared.frame, shared.frame_id, shared.result, shared.cam_fps
        now = time.time()
        if shared.port_ok:
            voice.sync_wifi_camera()
            cmd = voice.face_override() or ("idle", "GOI MOON")
            if cmd != sent or now - last_send > 2:
                link.send(f"face {cmd[0]} {cmd[1]}\n".encode("ascii"))
                sent, last_send = cmd, now
        if frame is not None:
            if fid != last_shown or now - last_draw >= 0.1:
                last_shown, last_draw = fid, now
                cv2.imshow(WINDOW, draw(frame, result, fps, sent, voice))
        elif frame is None and now - last_placeholder > 0.3:
            # Chua co anh nao tu board: van hien cua so (de bam phim + doc trang thai) kem loi nhan.
            last_placeholder = now
            blank = np.zeros((480, 640, 3), np.uint8)
            if "--voice-only" in sys.argv and shared.port_ok:
                msg = ["MOON - TRO CHUYEN", ascii_vi(voice.info)]
            elif not shared.port_ok and isinstance(link, WifiLink):
                msg = ["CHUA NOI DUOC BOARD DAU QUA WIFI", "Dang tu tim + noi lai...",
                       "-> Board dau da bat nguon chua? Hotspot laptop bat chua?",
                       "   KHONG can tat chuong trinh nay."]
            elif not shared.port_ok:
                msg = ["MAT KET NOI USB VOI BOARD DAU", "Dang tu noi lai...",
                       "-> Kiem tra day USB. Board vua nap code thi doi vai giay.",
                       "   KHONG can tat chuong trinh nay."]
            else:
                msg = ["CHUA NHAN DUOC ANH TU BOARD", "Board dang chay firmware khac?",
                       "-> Dong cua so nay, mo thu muc head-demo trong VS Code,",
                       "   bam Upload, roi chay lai chay-demo.bat"]
            for i, line in enumerate(msg):
                cv2.putText(blank, line, (20, 200 + i * 30), cv2.FONT_HERSHEY_SIMPLEX, 0.6, (0, 200, 255), 1)
            cv2.imshow(WINDOW, draw(blank, None, 0.0, sent, voice))
            if "--voice-only" not in sys.argv and not warned and shared.port_ok and now - started > 5:
                warned = True
                print("!! 5 giay chua nhan duoc anh camera: board chua nap firmware head-demo "
                      "(hoac camera loi). Loa cung se KHONG phat vi firmware cu khong nhan am thanh.")
        key = cv2.waitKey(1) & 0xFF
        # chr(...).lower(): bat Caps Lock / giu Shift van nhan phim (T hoa = t thuong)
        ch = chr(key).lower() if key != 255 else ""
        # Phim go o cua so den (cmd) cung duoc nhan, khong bat buoc chon cua so camera.
        while msvcrt and msvcrt.kbhit():
            c = msvcrt.getwch()
            if c == "\x1b":
                key = 27
            elif c not in ("\x00", "\xe0"):
                ch = c.lower()
        if key == 27 or ch == "q" or cv2.getWindowProperty(WINDOW, cv2.WND_PROP_VISIBLE) < 1:
            break
        # Lai bang GIU PHIM (Windows): con giu thi moi vong goi lai drive(hold=True) de "gia han",
        # tha het phim -> phanh ngay. Giu W roi bam them A = cua vong trai, xe khong dung lai.
        if voice.body and _user32 is not None:
            km = held_drive_mode()
            if km:
                voice.body_key(km, hold=True)
            elif key_mode:
                voice.body.stop()
            key_mode = km
        if ch == " ":
            voice.talk()
        elif ch == "t":
            voice.say("Xin chào, mình là Moon. Loa của mình đã hoạt động rồi nhé!")
        elif ch == "m":
            voice.hands_free = not voice.hands_free
            print(f"[M] Nghe tu dong: {'BAT - cu noi la Moon nghe' if voice.hands_free else 'TAT - bam SPACE de noi'}")
        elif ch == "x":
            voice.toggle_auto()
        elif ch == "b" and voice.brain:
            voice.brain.proactive = not voice.brain.proactive
            print(f"[B] Brain tu chao / tu do bai: {'BAT' if voice.brain.proactive else 'TAT'}")
        # Lai than kieu game: W tien, S LUI, A/D xoay trai/phai, L dung.
        # Tren Windows da lai bang GIU PHIM (held_drive_mode, ngay duoi vong lap nay) -> bo qua
        # cac phim nay o day, khong thi 2 cach lai danh nhau.
        # "ư": bo go tieng Viet (Telex) dang bat thi phim W ra chu "ư".
        elif ch in ("w", "ư", "s", "a", "d") and _user32 is not None:
            pass
        elif ch in ("w", "ư"):
            voice.body_key("run")
        elif ch == "s":
            voice.body_key("back")
        elif ch == "a":
            voice.body_key("left")
        elif ch == "d":
            voice.body_key("right")
        elif ch == "l":
            voice.body_key("stop")  # phanh: firmware noi tat motor -> banh dung ngay
        elif ch in ("e", "r", ",", ".") and voice.body:
            # E/R: tang/giam toc do (+-25). ","/".": xe di thang ma lech -> keo sang trai/phai
            # (moi lan 2%, tu luu vao body-trim.txt).
            b = voice.body
            if ch == "e":
                print(f"[THAN] tang toc -> {b.faster()}")
            elif ch == "r":
                print(f"[THAN] giam toc -> {b.faster(-SPEED_STEP)}")
            else:
                b.nudge(0.02 if ch == "," else -0.02)
                print(f"[THAN] chinh lech -> {b.trim_text()}")
        elif ch in ("+", "="):  # 1.0 = to het muc chua meo; toi 2.0 = to hon nua (meo nhe)
            voice.volume = min(2.0, voice.volume + 0.25)
            print(f"[+] am luong x{voice.volume:.2f}")
        elif ch == "-":
            voice.volume = max(0.25, voice.volume - 0.25)
            print(f"[-] am luong x{voice.volume:.2f}")
    shared.stop = True
    if voice.body:
        voice.body.close()  # gui "m 0 0": banh dung truoc khi thoat
    if voice.live is not None:
        try:
            voice.live.close()
        except Exception as error:
            print(f"Loi dong Gemini Live: {type(error).__name__}")
    time.sleep(0.2)
    ser.close()
    cv2.destroyAllWindows()


if __name__ == "__main__":
    main()
