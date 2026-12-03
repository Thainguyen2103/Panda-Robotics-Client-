"""Local presentation dashboard for the existing robot demo runtime."""

import json
import secrets
import threading
import time
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import cv2


def run_dashboard(shared, voice, model, port, camera_enabled=True):
    token = secrets.token_urlsafe(24)
    page = Path(__file__).with_suffix(".html").read_text(encoding="utf-8")
    page = page.replace("__CONTROL_TOKEN__", token).replace(
        "__CAMERA_ENABLED__", "true" if camera_enabled else "false",
    ).encode("utf-8")
    screen = ("neutral", "")

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_args):
            pass

        def send_data(self, status, kind, data=b""):
            self.send_response(status)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            try:
                self.wfile.write(data)
            except (BrokenPipeError, ConnectionResetError):
                pass

        def json(self, payload, status=200):
            self.send_data(status, "application/json", json.dumps(payload, allow_nan=False).encode())

        def do_GET(self):
            if self.path == "/":
                return self.send_data(200, "text/html; charset=utf-8", page)
            with shared.lock:
                frame = shared.frame
                camera_live = camera_enabled and shared.port_ok and frame is not None and time.monotonic() - shared.frame_at < 1.5
                result = (shared.result or {}) if camera_live else {}
                fps = shared.cam_fps if camera_live else 0
            if self.path == "/camera":
                if not camera_live:
                    return self.send_data(503, "text/plain")
                ok, jpeg = cv2.imencode(".jpg", frame, [cv2.IMWRITE_JPEG_QUALITY, 78])
                return self.send_data(200 if ok else 503, "image/jpeg", jpeg.tobytes() if ok else b"")
            if self.path != "/status":
                return self.send_data(404, "text/plain")
            body = voice.body
            body_online = bool(body and body.fresh)
            box = result.get("face_box")
            if box is not None:
                height, width = frame.shape[:2]
                box = [float(value) / dimension for value, dimension in zip(box, (width, height, width, height))]
            self.json({
                "head": shared.port_ok, "transport": port or "Wi-Fi",
                "camera": camera_live, "cameraPaused": camera_enabled and voice.wifi_camera_paused,
                "fps": round(fps, 1), "model": Path(model).name,
                "face": bool(result.get("face_detected")), "box": box,
                "emotion": result.get("emotion"), "probabilities": result.get("emotion_probs", {}),
                "voice": voice.state, "awake": bool(voice.live_until), "info": voice.info,
                "directVoice": voice.direct_voice, "liveAvailable": voice.live is not None,
                "continuousLive": voice.continuous_live, "liveConnected": voice.live_connected,
                "micReady": voice.live_mic_ready,
                "micFrames": voice.live_mic_frames, "speakerFrames": voice.live_speaker_frames,
                "latencyMs": voice.live_latency_ms, "motionArmed": voice.voice_motion_armed,
                "question": voice.question, "answer": voice.answer, "screen": screen[0],
                "screenCaption": screen[1],
                "body": body_online, "distance": body.dist if body_online else None,
                "blocked": bool(body_online and body.blocked),
                "wheels": body.wheels if body_online else None,
                "drive": "roam" if voice.auto and voice.auto.running else body.mode if body_online else "stop",
                "roam": voice.dashboard_roam,
                "roamListening": voice.roam_listening,
                "motionTest": voice.motion_test, "motionTestUsed": voice.motion_test_used,
            })

        def do_POST(self):
            if self.headers.get("X-Moon-Control") != token:
                return self.json({"error": "Phiên điều khiển không hợp lệ."}, 403)
            if self.path == "/motion/arm" and voice.continuous_live:
                error = voice.arm_live_motion()
                return self.json({"error": error}, 409) if error else self.json({"ok": True})
            with voice.motion_lock:
                if self.path == "/stop":
                    if voice.continuous_live:
                        voice._lock_live_motion()
                    else:
                        voice._dispatch_voice_motion("stop")
                elif self.path == "/roam" and not voice.continuous_live:
                    error = voice.start_dashboard_roam()
                    if error:
                        return self.json({"error": error}, 409)
                elif self.path in {"/voice/on", "/voice/off"}:
                    error = voice.set_direct_voice(self.path == "/voice/on")
                    if error:
                        return self.json({"error": error}, 409)
                else:
                    return self.send_data(404, "text/plain")
            self.json({"ok": True})

    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        url = f"http://127.0.0.1:{server.server_port}/"
        print(f"[DASHBOARD] {url}", flush=True)
        threading.Thread(target=webbrowser.open, args=(url,), daemon=True).start()
        last_send = 0.0
        was_connected = False
        try:
            while not shared.stop:
                now = time.monotonic()
                if voice.continuous_live:
                    if voice.voice_motion_armed and (not shared.port_ok or not voice.body or not voice.body.fresh):
                        voice.lock_live_motion()
                else:
                    voice.service_dashboard_motion()
                if not voice.continuous_live and not shared.port_ok and was_connected:
                    with voice.motion_lock:
                        voice._dispatch_voice_motion("stop")
                if shared.port_ok:
                    if not was_connected:
                        if camera_enabled:
                            if port:
                                voice.link.send(b"cam stream on\n")
                            voice.link.send(b"cam natural\n")
                        else:
                            voice.link.send(b"cam stream off\n")
                    voice.sync_wifi_camera()
                    target = voice.face_override() or ("idle", "")
                    if target != screen or now - last_send > 2:
                        voice.link.send(f"face {target[0]} {target[1]}\n".encode("ascii"))
                        screen, last_send = target, now
                was_connected = shared.port_ok
                time.sleep(0.05)
        finally:
            server.shutdown()
