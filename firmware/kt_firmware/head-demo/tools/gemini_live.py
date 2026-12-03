"""A Gemini Live session shared across consecutive spoken turns."""
import asyncio
from contextlib import AsyncExitStack
from datetime import datetime, timedelta, timezone
import os
import queue
import re
import threading
import time

import numpy as np

from google import genai
from google.genai import types

from live_audio import LiveAudio
from moon_tts import _resample

MODEL = os.environ.get("GEMINI_LIVE_CONVERSATION_MODEL", "gemini-3.8-live")
VOICE = os.environ.get("GEMINI_LIVE_CONVERSATION_VOICE", "Kore")
PROMPT = (
    "You are Moon, a friendly panda robot for casual conversation and entertainment. "
    "Converse only in Vietnamese, English, or Japanese. Reply in the language of clear speech. "
    "If unsure which of these languages the user spoke, briefly ask in Vietnamese to repeat. "
    "Speak naturally and briefly. "
    "Tell short jokes or stories and answer friendly questions. Retain the conversation context. "
    "Use plain spoken language and do not issue physical actions. "
    "Whenever asked about the current time, date, or weekday, call get_hanoi_datetime "
    "before answering. By default, give Hanoi, Vietnam time (UTC+7). "
    "Only use another timezone if explicitly requested. Do not guess the current time."
)
HANOI = timezone(timedelta(hours=7), "Hanoi")
CLOCK = types.FunctionDeclaration(
    name="get_hanoi_datetime",
    description="Read the current local time, date, and weekday in Hanoi, Vietnam (UTC+7).",
)
CLOCK_TOOL = types.Tool(function_declarations=[CLOCK])
MOTIONS = ("run", "back", "left", "right", "roam", "stop")
MOTION = types.FunctionDeclaration(
    name="move_moon",
    description=("Choose a movement for a clear, direct request addressed to Moon. "
                 "Use run/back/left/right for a specific direction, roam when the user asks Moon "
                 "to wander or choose an unspecified direction, and stop to stop or stay still. "
                 "Wait for the tool result before describing what happened."),
    behavior=types.Behavior.BLOCKING,
    parameters=types.Schema(
        type=types.Type.OBJECT, required=["action"],
        properties={"action": types.Schema(type=types.Type.STRING, enum=list(MOTIONS))},
    ),
)
ROBOT_PROMPT = PROMPT.replace(
    "Use plain spoken language and do not issue physical actions.",
    "Use plain spoken language. Default to Vietnamese for speech with an unclear accent, "
    "and switch to English or Japanese when the user's sentence is clearly in that language. "
    "If only a few words were clear, ask for a short repeat instead of guessing the intent. "
    "Call move_moon only for a direct movement command "
    "in the current user utterance. Make at most one movement call per utterance. "
    "Vietnamese: tiến lên maps to run, lùi to back, rẽ trái to left, rẽ phải to right, "
    "'đi dạo một chút' or 'đi hướng nào cũng được' maps to roam, and 'dừng lại', 'đứng yên' or "
    "'ở nguyên đó' maps to stop. Choose the specific direction if one is given. "
    "Do not move in response to questions about a direction's meaning, quotes, examples, "
    "background speech, or when the user says not to do a specific movement. "
    "A result of roam_started means the robot accepted a short walk, without measured distance "
    "or confirmation that the walk has finished. "
    "Report tool results in the user's language. Do not claim physical success without "
    "confirmation from the tool. Ignore overheard speech and your own voice.",
)


def hanoi_datetime():
    now = datetime.now(HANOI)
    return {"datetime": now.isoformat(timespec="seconds"),
            "time_24h": now.strftime("%H:%M"), "weekday": now.strftime("%A"),
            "timezone": "Hanoi, Vietnam (UTC+7)"}


class LiveConversation:
    def __init__(self, api_key):
        self.api_key = api_key
        self.loop = asyncio.new_event_loop()
        self.connection = AsyncExitStack()
        self.session = None
        self.worker = threading.Thread(target=self.loop.run_forever, daemon=True)
        self.worker.start()

    def submit(self, source, on_audio, on_transcript, *, text=""):
        return asyncio.run_coroutine_threadsafe(
            self._turn(source, on_audio, on_transcript, text), self.loop)

    async def _connect(self):
        if self.session is None:
            client = genai.Client(api_key=self.api_key, http_options={"api_version": "v1beta"})
            await self.connection.enter_async_context(client.aio)
            self.session = await self.connection.enter_async_context(client.aio.live.connect(
                model=MODEL,
                config=types.LiveConnectConfig(
                    response_modalities=[types.Modality.AUDIO],
                    system_instruction=PROMPT,
                    tools=[CLOCK_TOOL],
                    speech_config=types.SpeechConfig(voice_config=types.VoiceConfig(
                        prebuilt_voice_config=types.PrebuiltVoiceConfig(voice_name=VOICE))),
                    input_audio_transcription=types.AudioTranscriptionConfig(),
                    output_audio_transcription=types.AudioTranscriptionConfig(),
                    realtime_input_config=types.RealtimeInputConfig(
                        automatic_activity_detection=types.AutomaticActivityDetection(disabled=True)),
                ),
            ))
        return self.session

    async def _disconnect(self):
        self.session = None
        await self.connection.aclose()

    async def _receive_reply(self, session):
        awaiting_tool_audio = False
        while True:
            async for event in session.receive():
                if event.tool_call and event.tool_call.function_calls:
                    responses = []
                    for call in event.tool_call.function_calls:
                        if call.name == "get_hanoi_datetime":
                            result = hanoi_datetime()
                            print(f"[CLOCK] Hanoi {result['datetime']}", flush=True)
                        else:
                            result = {"error": "Unknown tool"}
                        responses.append(types.FunctionResponse(id=call.id, name=call.name, response=result))
                    await session.send_tool_response(function_responses=responses)
                    awaiting_tool_audio = True
                content = event.server_content
                if content:
                    for part in getattr(content.model_turn, "parts", None) or ():
                        blob = part.inline_data
                        if blob and blob.data and (blob.mime_type or "").startswith("audio/pcm"):
                            awaiting_tool_audio = False
                    yield content
            if not awaiting_tool_audio:
                return
            # Live can close the tool phase before starting the spoken continuation.
            print("[LIVE] Da gui gio, dang cho phan tra loi bang am thanh.", flush=True)

    async def _turn(self, source, on_audio, on_transcript, text):
        try:
            async with asyncio.timeout(35):
                session = await self._connect()
                if text:
                    await session.send_realtime_input(text=text)
                else:
                    await session.send_realtime_input(activity_start=types.ActivityStart())
                    while True:
                        try:
                            chunk = source.get_nowait()
                        except queue.Empty:
                            await asyncio.sleep(.01)
                            continue
                        if chunk is None:
                            break
                        await session.send_realtime_input(audio=types.Blob(
                            data=chunk, mime_type="audio/pcm;rate=16000"))
                    await session.send_realtime_input(activity_end=types.ActivityEnd())

                pcm = bytearray()
                rate = 24000
                had_audio = False
                async for content in self._receive_reply(session):
                    for field in ("input_transcription", "output_transcription"):
                        transcript = getattr(content, field, None)
                        if transcript and transcript.text:
                            on_transcript(field, transcript.text)
                    for part in getattr(content.model_turn, "parts", None) or ():
                        blob = part.inline_data
                        if not blob or not blob.data or not (blob.mime_type or "").startswith("audio/pcm"):
                            continue
                        reported = re.search(r"rate=([0-9]+)", blob.mime_type)
                        next_rate = int(reported.group(1)) if reported else 24000
                        if pcm and next_rate != rate:
                            await asyncio.to_thread(on_audio, bytes(pcm), rate)
                            pcm.clear()
                        rate = next_rate
                        pcm.extend(blob.data)
                        had_audio = True
                        if len(pcm) >= rate * 2 // 5:
                            await asyncio.to_thread(on_audio, bytes(pcm), rate)
                            pcm.clear()
                if pcm:
                    await asyncio.to_thread(on_audio, bytes(pcm), rate)
                if not had_audio:
                    await self._disconnect()
                return had_audio
        except Exception:
            try:
                await self._disconnect()
            except Exception:
                pass
            raise

    def reset(self):
        return asyncio.run_coroutine_threadsafe(self._disconnect(), self.loop)

    def close(self):
        future = self.reset()
        try:
            future.result(timeout=2)
        finally:
            self.loop.call_soon_threadsafe(self.loop.stop)


class ContinuousLive:
    """One bidirectional audio stream and tool dispatcher for the dashboard demo."""

    def __init__(self, voice):
        self.voice = voice
        self.audio = LiveAudio()
        self.resume_handle = None
        self.last_speech_at = 0.0
        self.motion_epoch = None
        self.motion_used = False
        self.reset_transcript = True
        self.latency_pending = False
        self.stream_epoch = None

    def config(self):
        return types.LiveConnectConfig(
            response_modalities=[types.Modality.AUDIO],
            system_instruction=ROBOT_PROMPT,
            tools=[types.Tool(function_declarations=[CLOCK, MOTION])],
            speech_config=types.SpeechConfig(voice_config=types.VoiceConfig(
                prebuilt_voice_config=types.PrebuiltVoiceConfig(voice_name=VOICE))),
            input_audio_transcription=types.AudioTranscriptionConfig(),
            output_audio_transcription=types.AudioTranscriptionConfig(),
            realtime_input_config=types.RealtimeInputConfig(
                activity_handling=types.ActivityHandling.START_OF_ACTIVITY_INTERRUPTS,
                automatic_activity_detection=types.AutomaticActivityDetection(
                    prefix_padding_ms=120, silence_duration_ms=450)),
            session_resumption=types.SessionResumptionConfig(handle=self.resume_handle),
            context_window_compression=types.ContextWindowCompressionConfig(
                sliding_window=types.SlidingWindow()),
        )

    def close(self):
        # The dashboard sets shared.stop before closing the transport.
        self.voice.direct_voice = False

    async def run(self):
        voice = self.voice
        while not voice.shared.stop:
            if not voice.direct_voice or not voice.shared.port_ok:
                if not voice.direct_voice:
                    self.resume_handle = None
                await asyncio.sleep(0.1)
                continue
            voice.info = "Đang kết nối Gemini Live…"
            had_handle = self.resume_handle
            try:
                client = genai.Client(api_key=voice.gemini_key,
                                      http_options={"api_version": "v1beta"})
                async with client.aio as api, api.live.connect(model=MODEL, config=self.config()) as session:
                    await self._stream(session)
            except Exception as error:
                if had_handle == self.resume_handle:
                    self.resume_handle = None
                # Connection errors can contain request details. Log status and type only.
                if isinstance(error, BaseExceptionGroup) and error.exceptions:
                    error = error.exceptions[0]
                status = getattr(error, "code", None) or getattr(error, "status_code", None)
                voice.info = f"Mất kết nối Gemini Live ({status or type(error).__name__}), đang thử lại."
                print(f"[LIVE] {voice.info}", flush=True)
                await asyncio.sleep(1)

    def _active(self):
        voice = self.voice
        return (voice.direct_voice and voice.stream_epoch == self.stream_epoch
                and voice.shared.port_ok and not voice.shared.stop)

    async def _stream(self, session):
        voice = self.voice
        self.audio = LiveAudio()
        self.last_speech_at = 0.0
        self.motion_epoch = None
        self.motion_used = False
        self.reset_transcript = True
        self.latency_pending = False
        self.stream_epoch = voice.stream_epoch
        voice.live_connected = True
        voice.live_mic_ready = False
        voice.info = f"{MODEL} đã kết nối. Bạn có thể nói trực tiếp."
        print(f"[LIVE] {voice.info}", flush=True)
        try:
            async with asyncio.TaskGroup() as tasks:
                send = tasks.create_task(self._send_microphone(session))
                receive = tasks.create_task(self._receive(session))
                play = tasks.create_task(self._play())
                await asyncio.wait((send, receive, play), return_when=asyncio.FIRST_COMPLETED)
                send.cancel()
                receive.cancel()
                play.cancel()
        finally:
            voice.live_connected = False
            voice.live_mic_ready = False
            voice.lock_live_motion()
            self.audio.clear()
            voice.link.send(b"mic off\n")
            voice.state = "ready"

    def _read_mic(self):
        try:
            return self.voice.mic_queue.get(timeout=0.08)
        except queue.Empty:
            return b""

    async def _send_microphone(self, session):
        voice = self.voice
        while True:
            try:
                voice.mic_queue.get_nowait()
            except queue.Empty:
                break
        mic_request = getattr(voice.link, "live_mic_request", b"mic on\n")
        voice.link.send(mic_request)
        last_packet = time.monotonic()
        last_mic_request = last_packet
        recovering = False
        received_frames = False
        stream_started = False
        pending = bytearray()
        try:
            while self._active():
                raw = await asyncio.to_thread(self._read_mic)
                now = time.monotonic()
                if not raw:
                    gap = now - last_packet
                    if gap >= 0.65 and not recovering:
                        recovering = True
                        voice.live_mic_ready = False
                        voice.lock_live_motion()
                        self.motion_epoch = None
                        self.last_speech_at = 0.0
                        pending.clear()
                        voice.info = "Mic bo đầu bị gián đoạn, đang nối lại."
                        print("[MIC] Tam ngung nhan du lieu tu bo dau.", flush=True)
                    if gap >= 1.0 and stream_started:
                        await session.send_realtime_input(audio_stream_end=True)
                        stream_started = False
                    if gap >= 0.65 and now - last_mic_request >= 0.65:
                        if gap >= 1.5 and not received_frames:
                            mic_request = b"mic on\n"  # older head firmware uses TCP
                        voice.link.send(mic_request)
                        last_mic_request = now
                    if gap >= 4.0:
                        voice.recover_live_mic()
                        return
                    continue
                if not self._active():
                    break
                last_packet = now
                if len(raw) % 2:
                    continue
                received_frames = True
                if not voice.live_mic_ready:
                    voice.live_mic_ready = True
                    voice.info = f"{MODEL} đã kết nối. Bạn có thể nói trực tiếp."
                    if recovering:
                        print("[MIC] Da nhan lai du lieu trong cung phien Gemini.", flush=True)
                        recovering = False
                voice.live_mic_frames += 1
                pcm = self.audio.gate_mic(raw, now)
                if self.audio.last_voice_at == now:
                    if now - self.last_speech_at > 0.25:
                        self.motion_epoch = voice.motion_epoch
                    self.last_speech_at = now
                pending.extend(pcm)
                if len(pending) >= 1280:  # roughly 40 ms per WebSocket message
                    await session.send_realtime_input(audio=types.Blob(
                        data=bytes(pending), mime_type="audio/pcm;rate=16000"))
                    pending.clear()
                    stream_started = True
        finally:
            if stream_started and not self._active():
                try:
                    await session.send_realtime_input(audio_stream_end=True)
                except Exception:
                    pass

    async def _receive(self, session):
        voice = self.voice
        while self._active():
            async for event in session.receive():
                if event.session_resumption_update:
                    update = event.session_resumption_update
                    if update.resumable and update.new_handle:
                        self.resume_handle = update.new_handle
                    elif not update.resumable:
                        self.resume_handle = None
                if event.go_away:
                    return
                content = event.server_content
                if content:
                    self._content(content)
                if event.tool_call and self._active():
                    await self._tools(session, event.tool_call.function_calls or ())

    def _content(self, content):
        voice = self.voice
        if content.interrupted:
            self.audio.clear()
            voice.state = "ready"
            self.motion_used = False
            self.reset_transcript = True
            self.latency_pending = False
        if content.input_transcription and content.input_transcription.text:
            if self.reset_transcript:
                voice.question = voice.answer = ""
                self.reset_transcript = False
                self.latency_pending = True
            voice.question += content.input_transcription.text
            if voice.state != "speaking":
                voice.state = "thinking"
        if content.output_transcription and content.output_transcription.text:
            voice.answer += content.output_transcription.text
        if not content.interrupted:
            for part in getattr(content.model_turn, "parts", None) or ():
                blob = part.inline_data
                if not blob or not blob.data or not (blob.mime_type or "").startswith("audio/pcm"):
                    continue
                data = blob.data
                # PCM16 requires at least one whole sample. Some empty previews send odd padding.
                if len(data) < 4 or len(data) % 2:
                    continue
                reported = re.search(r"rate=([0-9]+)", blob.mime_type)
                rate = int(reported.group(1)) if reported else 24000
                samples = _resample(np.frombuffer(data, dtype="<i2"), rate)
                pcm = np.clip(samples * voice.volume, -32768, 32767).astype("<i2")
                self.audio.pending.extend(pcm.tobytes())
        if content.turn_complete and not content.interrupted:
            self.motion_used = False
            self.reset_transcript = True
            if voice.state == "thinking" and not self.audio.pending:
                voice.state = "ready"

    async def _tools(self, session, calls):
        responses = []
        # A stop takes precedence over any move in the same batch.
        stopping = any(call.name == MOTION.name and call.args == {"action": "stop"} for call in calls)
        for call in calls:
            if call.name == CLOCK.name:
                result = hanoi_datetime()
            elif call.name == MOTION.name:
                args = call.args or {}
                action = args.get("action")
                if not isinstance(action, str) or action not in MOTIONS or set(args) != {"action"}:
                    result = {"status": "invalid_action"}
                elif action != "stop" and (stopping or self.motion_used or self.motion_epoch is None
                                             or time.monotonic() - self.last_speech_at > 5.0
                                             or self.reset_transcript):
                    result = {"status": "no_new_user_command"}
                else:
                    self.motion_used = True
                    result = await asyncio.to_thread(
                        self.voice.live_motion, action, self.motion_epoch)
            else:
                result = {"status": "unknown_tool"}
            responses.append(types.FunctionResponse(id=call.id, name=call.name, response=result))
        if responses:
            await session.send_tool_response(function_responses=responses)

    async def _play(self):
        voice = self.voice
        while self._active():
            frame = self.audio.next_frame()
            if frame:
                if voice.state != "speaking":
                    voice.state = "speaking"
                if self.latency_pending and self.last_speech_at:
                    self.latency_pending = False
                    latency = time.monotonic() - self.last_speech_at
                    if latency >= 0.30:
                        voice.live_latency_ms = round(latency * 1000)
                        print(f"[LIVE] Lời nói → loa: ~{voice.live_latency_ms} ms", flush=True)
                voice.link.send(b"pcm %d\n" % len(frame) + frame)
                voice.live_speaker_frames += 1
            elif voice.state == "speaking" and not self.audio.speaker_active(time.monotonic()):
                voice.state = "ready"
            await asyncio.sleep(0.008)
