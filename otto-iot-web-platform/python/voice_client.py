#!/usr/bin/env python3
"""
ไคลเอนต์เสียงของออตโต้บอท: พูด -> แปลงเป็นข้อความ (STT) -> ส่งให้เว็บทาง MQTT
-> เว็บให้ AI ตอบ -> รับคำตอบจาก topic speech -> อ่านออกเสียง (TTS)

    [ไมค์] --arecord--> STT (Google, th-TH) --MQTT--> ottobot/chat/in --> เว็บ + AI
    [ลำโพง] <--aplay-- TTS (/api/tts ของเว็บ) <--MQTT-- ottobot/speech <-- เว็บ

ค่าการเชื่อมต่อทั้งหมดอ่านจาก config/mqtt.txt (และ config/mqtt.local.txt ถ้ามี)
เสียงพูดขอจาก /api/tts ของเว็บ จึงใช้ผู้ให้บริการและเสียงตาม config/tts.txt
ถ้าเรียกเว็บไม่ได้ จะเรียก Edge ตรงจาก Python ด้วย VOICE ใน config/tts.txt แทน

ข้อสำคัญ: เว็บเป็นคนส่งข้อความให้ AI ตอบ ในหน้าเว็บ ต้องเปิดเว็บไว้อย่างน้อย 1 แท็บ
และเปิดสวิตช์ "ตอบหุ่นอัตโนมัติ" ไว้ ไม่งั้นจะไม่มีคำตอบกลับมา

ติดตั้ง (ครั้งแรก) ต้องมี arecord / aplay (แพ็กเกจ alsa-utils) ในเครื่อง:
    cd python
    python3 -m venv .venv
    .venv/bin/pip install -r requirements.txt

วิธีใช้ (รันด้วย .venv/bin/python หรือ source .venv/bin/activate ก่อน):
    python voice_client.py            ฟังต่อเนื่อง พูดได้เลยไม่ต้องกดปุ่ม (เงียบ 0.8 วินาที = จบประโยค)
    python voice_client.py --text     พิมพ์ข้อความแทนการพูด (ไว้ทดสอบเมื่อไม่มีไมค์)
    python voice_client.py --device plughw:1,0   เลือกไมค์ (ดูรายการด้วย arecord -l)
    python voice_client.py --threshold 800       ห้องเสียงดัง / ไมค์จับเสียงรบกวนบ่อย ให้เพิ่มค่านี้
    python voice_client.py --web http://192.168.1.10:3000   เว็บอยู่คนละเครื่อง
"""

from __future__ import annotations

import argparse
import asyncio
from array import array
from collections import deque
import json
import math
import os
import queue
import re
import ssl
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
import uuid
from pathlib import Path
from urllib.parse import urlparse

# ถ้าถูกรันด้วย Python ของระบบ (เช่นกดปุ่ม ▶ ใน VS Code) ให้สลับไปใช้ python/.venv เอง
_VENV_PY = Path(__file__).resolve().parent / ".venv" / "bin" / "python"
if _VENV_PY.exists() and Path(sys.prefix).resolve() != _VENV_PY.parent.parent.resolve():
    os.execv(str(_VENV_PY), [str(_VENV_PY), str(Path(__file__).resolve()), *sys.argv[1:]])

import edge_tts
import miniaudio
import paho.mqtt.client as mqtt
import speech_recognition as sr

CONFIG_DIR = Path(__file__).resolve().parent.parent / "config"


# --------------------------------------------------------------------------- #
#  อ่านไฟล์ตั้งค่า (รูปแบบเดียวกับฝั่งเว็บ: KEY = VALUE, # คือคอมเมนต์)
# --------------------------------------------------------------------------- #

def read_config(name: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for file in (CONFIG_DIR / f"{name}.txt", CONFIG_DIR / f"{name}.local.txt"):
        if not file.exists():
            continue
        for line in file.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if not line or line.startswith(("#", ";")) or "=" not in line:
                continue
            key, value = line.split("=", 1)
            key = re.sub(r"[\s-]+", "_", key.strip().upper())
            value = value.strip()
            if len(value) > 1 and value[0] == value[-1] and value[0] in "\"'":
                value = value[1:-1]
            if key:
                out[key] = value
    return out


# --------------------------------------------------------------------------- #
#  MQTT
# --------------------------------------------------------------------------- #

class Bridge:
    """เชื่อมต่อ broker ส่งข้อความเข้าแชท และรับคำพูดตอบกลับจาก topic speech"""

    def __init__(self, cfg: dict[str, str]):
        url = urlparse(cfg.get("BROKER_URL") or "mqtt://localhost:1883")
        scheme = url.scheme.lower()
        self.host = url.hostname or "localhost"
        secure = scheme in ("mqtts", "ssl", "tls", "wss")
        websockets = scheme in ("ws", "wss")
        default_port = {"mqtt": 1883, "mqtts": 8883, "ws": 80, "wss": 443}.get(scheme, 1883)
        self.port = url.port or default_port

        self.topic_chat_in = cfg.get("TOPIC_CHAT_IN") or "ottobot/chat/in"
        self.topic_speech = cfg.get("TOPIC_SPEECH") or "ottobot/speech"
        self.qos = int(cfg.get("QOS") or 0)
        self.topic_weather_req = cfg.get("TOPIC_WEATHER_REQUEST") or "ottobot/weather/request"
        self.topic_motion_start = cfg.get("TOPIC_MOTION_START") or "ottobot/motion/start"
        self.replies: "queue.Queue[tuple[str, str]]" = queue.Queue()  # (ข้อความ, id ของท่าทางที่มาคู่กัน)
        self._started: deque[str] = deque(maxlen=50)  # id ของท่าที่มอเตอร์เริ่มขยับแล้ว
        self._started_cv = threading.Condition()
        self.weather_pending = threading.Event()  # มีคนขอพยากรณ์อากาศ รายงานจะตามมาอีกข้อความ
        self.connected = threading.Event()

        # clientId ต้องไม่ซ้ำกับเว็บและหุ่น ไม่งั้น broker จะเตะกันหลุด
        self.client = mqtt.Client(
            mqtt.CallbackAPIVersion.VERSION2,
            client_id=f"ottobot-voice-{uuid.uuid4().hex[:6]}",
            transport="websockets" if websockets else "tcp",
            protocol=mqtt.MQTTv5 if cfg.get("PROTOCOL_VERSION") == "5" else mqtt.MQTTv311,
        )
        if websockets:
            self.client.ws_set_options(path=url.path or "/mqtt")
        if cfg.get("USERNAME"):
            self.client.username_pw_set(cfg["USERNAME"], cfg.get("PASSWORD") or None)
        if secure:
            ca = cfg.get("CA_FILE") or None
            if ca and not os.path.isabs(ca):
                ca = str(CONFIG_DIR.parent / ca)
            verify = (cfg.get("REJECT_UNAUTHORIZED") or "true").lower() not in ("0", "false", "no", "off")
            self.client.tls_set(ca_certs=ca, cert_reqs=ssl.CERT_REQUIRED if verify else ssl.CERT_NONE)
            self.client.tls_insecure_set(not verify)

        self.client.on_connect = self._on_connect
        self.client.on_disconnect = self._on_disconnect
        self.client.on_message = self._on_message
        self.keepalive = int(cfg.get("KEEPALIVE") or 60)

    def start(self) -> None:
        print(f"[MQTT] กำลังเชื่อมต่อ {self.host}:{self.port} ...")
        self.client.connect_async(self.host, self.port, keepalive=self.keepalive)
        self.client.loop_start()
        if not self.connected.wait(15):
            raise SystemExit("[MQTT] เชื่อมต่อไม่ได้ภายใน 15 วินาที — ตรวจ BROKER_URL / USERNAME / PASSWORD ใน config/mqtt.txt")

    def stop(self) -> None:
        self.client.loop_stop()
        self.client.disconnect()

    def _on_connect(self, client, _userdata, _flags, reason_code, _props=None):
        if reason_code.is_failure:
            print(f"[MQTT] เชื่อมต่อถูกปฏิเสธ: {reason_code}")
            return
        client.subscribe(self.topic_speech, qos=self.qos)
        client.subscribe(self.topic_weather_req, qos=self.qos)
        client.subscribe(self.topic_motion_start, qos=self.qos)
        print(f"[MQTT] เชื่อมต่อแล้ว  ส่งไป: {self.topic_chat_in}  รับคำตอบจาก: {self.topic_speech}")
        self.connected.set()

    def _on_disconnect(self, _client, _userdata, _flags, reason_code, _props=None):
        self.connected.clear()
        if reason_code != 0:
            print(f"[MQTT] หลุดการเชื่อมต่อ ({reason_code}) กำลังต่อใหม่...")

    def _on_message(self, _client, _userdata, msg):
        if msg.topic == self.topic_weather_req:
            self.weather_pending.set()
            return
        raw = msg.payload.decode("utf-8", errors="replace").strip()
        text, motion_id = raw, ""
        try:
            data = json.loads(raw)
            if isinstance(data, dict):
                if msg.topic == self.topic_motion_start:
                    with self._started_cv:
                        self._started.append(str(data.get("id") or ""))
                        self._started_cv.notify_all()
                    return
                motion_id = str(data.get("motionId") or "")
                text = str(data.get("text") or data.get("speech") or data.get("message") or "")
        except json.JSONDecodeError:
            pass
        if text.strip():
            self.replies.put((text.strip(), motion_id))

    def wait_motion_start(self, motion_id: str, timeout: float = 4.0) -> None:
        """รอให้หุ่นแจ้งว่ามอเตอร์เริ่มขยับ ถ้าไม่มีท่าทางหรือหุ่นไม่ตอบก็พูดเลย"""
        if not motion_id:
            return
        with self._started_cv:
            if not self._started_cv.wait_for(lambda: motion_id in self._started, timeout):
                print("[หุ่น] ไม่ได้รับสัญญาณเริ่มขยับ — พูดเลย")

    def send_chat(self, text: str) -> None:
        payload = json.dumps({"text": text, "source": "voice-client"}, ensure_ascii=False)
        self.client.publish(self.topic_chat_in, payload, qos=self.qos).wait_for_publish(10)


# --------------------------------------------------------------------------- #
#  STT: ฟังไมค์ต่อเนื่องด้วย arecord ตัดช่วงที่พูด แล้วส่งให้ Google แปลงเป็นข้อความไทย
# --------------------------------------------------------------------------- #

SAMPLE_RATE = 16000
FRAME_MS = 30
FRAME_BYTES = SAMPLE_RATE * 2 * FRAME_MS // 1000  # 16-bit mono


def frame_rms(frame: bytes) -> float:
    samples = array("h", frame)
    if not samples:
        return 0.0
    return math.sqrt(sum(x * x for x in samples) / len(samples))


METER_WIDTH = 30
METER_FLOOR_DB = -60.0


def _db(rms: float) -> float:
    return 20 * math.log10(max(rms, 1.0) / 32768)


def _meter_pos(rms: float) -> int:
    """แปลงความดังเป็นตำแหน่งบนแถบ (สเกล dB ให้เสียงเบา ๆ ก็ยังเห็นขยับ)"""
    ratio = (_db(rms) - METER_FLOOR_DB) / -METER_FLOOR_DB
    return max(0, min(METER_WIDTH, round(ratio * METER_WIDTH)))


class Listener:
    """
    ฟังไมค์ต่อเนื่องด้วย arecord แล้วตัดช่วงที่มีคนพูดออกมาเอง (ไม่ต้องกดปุ่ม)
    - เริ่มอัดเมื่อเสียงดังกว่าเกณฑ์ติดกันสั้น ๆ
    - จบประโยคเมื่อเงียบต่อเนื่องตามเวลาที่ตั้งไว้
    - ระหว่างรอคำตอบและตอนลำโพงพูด จะปิดไมค์ไว้ ไม่ให้หุ่นได้ยินเสียงตัวเอง
    """

    def __init__(self, device: str | None, threshold: float | None, silence_s: float, max_s: float):
        self.device = device
        self.threshold = threshold
        self.silence_frames = max(1, int(silence_s * 1000 / FRAME_MS))
        self.max_frames = int(max_s * 1000 / FRAME_MS)
        self.start_frames = 3                         # ดังติดกัน ~90 มิลลิวินาทีถึงนับว่าเริ่มพูด
        self.preroll_frames = int(300 / FRAME_MS)     # เก็บเสียงก่อนเริ่มพูดไว้ ~0.3 วินาที ไม่ให้คำแรกขาด
        self.min_speech_frames = int(400 / FRAME_MS)  # สั้นกว่า 0.4 วินาทีถือเป็นเสียงรบกวน
        self.proc: subprocess.Popen | None = None
        self.show_meter = sys.stdout.isatty()
        self._peak = 0.0
        self._meter_tick = 0

    def _meter(self, rms: float, recording: bool, force: bool = False) -> None:
        """วาดแถบระดับเสียงบรรทัดเดียว ทับที่เดิม (~10 ครั้ง/วินาที)"""
        if not self.show_meter:
            return
        self._peak = max(rms, self._peak * 0.85)  # ค่าสูงสุดค่อย ๆ ลดลง ให้อ่านง่าย
        self._meter_tick += 1
        if not force and self._meter_tick % 3:
            return
        level = _meter_pos(self._peak)
        mark = _meter_pos(self.threshold or 0)
        color = "\033[91m" if recording else ("\033[93m" if self._peak > (self.threshold or 0) else "\033[92m")
        cells = []
        for i in range(METER_WIDTH):
            if i == mark:
                cells.append("\033[0m|")
            elif i < level:
                cells.append(f"{color}█")
            else:
                cells.append("\033[90m·")
        state = "\033[91m● กำลังอัด\033[0m" if recording else "\033[92m○ รอเสียง \033[0m"
        sys.stdout.write(f"\r  {state} [{''.join(cells)}\033[0m] {_db(self._peak):6.1f} dB\033[K")
        sys.stdout.flush()

    def clear_meter(self) -> None:
        if self.show_meter:
            sys.stdout.write("\r\033[K")
            sys.stdout.flush()

    def _open(self) -> subprocess.Popen:
        cmd = ["arecord", "-q", "-f", "S16_LE", "-r", str(SAMPLE_RATE), "-c", "1", "-t", "raw"]
        if self.device:
            cmd += ["-D", self.device]
        return subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def _read(self) -> bytes:
        assert self.proc and self.proc.stdout
        frame = self.proc.stdout.read(FRAME_BYTES)
        if len(frame) < FRAME_BYTES:
            err = self.proc.stderr.read().decode(errors="replace").strip() if self.proc.stderr else ""
            raise RuntimeError(f"ไมค์หยุดส่งเสียง: {err or 'ไม่ทราบสาเหตุ'} — ลองเลือกไมค์ด้วย --device")
        return frame

    def pause(self) -> None:
        self.clear_meter()
        if self.proc:
            self.proc.terminate()
            self.proc.wait()
            self.proc = None

    def calibrate(self) -> None:
        if self.threshold:
            print(f"[ไมค์] เกณฑ์ความดัง {self.threshold:.0f} (ตั้งเอง)")
            return
        print("[ไมค์] กำลังวัดเสียงรบกวนในห้อง 1 วินาที อย่าเพิ่งพูด...")
        self.proc = self._open()
        levels = sorted(frame_rms(self._read()) for _ in range(1000 // FRAME_MS))
        self.pause()
        noise = levels[len(levels) // 2]
        self.threshold = max(noise * 3, 300.0)
        print(f"[ไมค์] เสียงรบกวน {noise:.0f} → เกณฑ์เริ่มพูด {self.threshold:.0f} (ปรับเองได้ด้วย --threshold)")

    def listen(self) -> bytes:
        """รอจนมีคนพูดจบหนึ่งประโยค แล้วคืนเสียง PCM 16 kHz"""
        assert self.threshold
        self.proc = self._open()
        preroll: deque[bytes] = deque(maxlen=self.preroll_frames)
        loud_run = 0
        while True:
            frame = self._read()
            preroll.append(frame)
            rms = frame_rms(frame)
            self._meter(rms, recording=False)
            loud_run = loud_run + 1 if rms > self.threshold else 0
            if loud_run < self.start_frames:
                continue

            # เริ่มพูดแล้ว เก็บไปจนกว่าจะเงียบนานพอหรือยาวเกินกำหนด
            voiced = list(preroll)
            quiet_run = 0
            speech_frames = loud_run
            while quiet_run < self.silence_frames and len(voiced) < self.max_frames:
                frame = self._read()
                voiced.append(frame)
                rms = frame_rms(frame)
                self._meter(rms, recording=True)
                if rms > self.threshold * 0.6:
                    quiet_run = 0
                    speech_frames += 1
                else:
                    quiet_run += 1

            if speech_frames >= self.min_speech_frames:
                self.pause()
                self.clear_meter()
                return b"".join(voiced)
            preroll.clear()
            loud_run = 0


def transcribe(pcm: bytes, lang: str) -> str:
    try:
        audio = sr.AudioData(pcm, SAMPLE_RATE, 2)
        return sr.Recognizer().recognize_google(audio, language=lang).strip()
    except sr.UnknownValueError:
        return ""
    except sr.RequestError as e:
        print(f"[STT] เรียกบริการแปลงเสียงไม่สำเร็จ: {e}")
        return ""


# --------------------------------------------------------------------------- #
#  TTS: ขอเสียงจากเว็บ (/api/tts) ถ้าไม่ได้ค่อยเรียก Edge ตรง
#       -> ถอดไฟล์เสียงด้วย miniaudio -> เล่นผ่าน aplay
# --------------------------------------------------------------------------- #

def synthesize_via_web(text: str, web_url: str) -> bytes:
    """ให้เว็บสร้างเสียง (/api/tts) ตามผู้ให้บริการที่ตั้งไว้ใน config/tts.txt"""
    req = urllib.request.Request(
        f"{web_url.rstrip('/')}/api/tts",
        data=json.dumps({"text": text}, ensure_ascii=False).encode("utf-8"),
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=30) as res:
            if not res.headers.get("Content-Type", "").startswith("audio/"):
                raise RuntimeError("เว็บไม่ได้ส่งไฟล์เสียงกลับมา")
            return res.read()
    except urllib.error.HTTPError as e:
        try:
            detail = json.loads(e.read().decode("utf-8")).get("error", "")
        except Exception:
            detail = ""
        raise RuntimeError(f"HTTP {e.code} {detail}".strip()) from None


async def _synthesize_edge(text: str, voice: str, rate: str) -> bytes:
    chunks: list[bytes] = []
    async for chunk in edge_tts.Communicate(text, voice, rate=rate).stream():
        if chunk["type"] == "audio":
            chunks.append(chunk["data"])
    return b"".join(chunks)


def synthesize_via_edge(text: str, voice: str, rate: str) -> bytes:
    """สำรอง: เรียก Edge ตรงจาก Python (บางครั้งบริการตัดการเชื่อมต่อทิ้ง จึงลองซ้ำ)"""
    for attempt in range(3):
        try:
            return asyncio.run(_synthesize_edge(text, voice, rate))
        except Exception as e:
            if attempt == 2 or "429" in str(e):
                raise
            time.sleep(1)
    return b""


def speak(text: str, voice: str, rate: str, web_url: str | None, before_play=None) -> None:
    audio = b""
    if web_url:
        try:
            audio = synthesize_via_web(text, web_url)
        except Exception as e:
            if "429" in str(e):  # โดนจำกัดคำขออยู่ ยิงซ้ำไปที่เดิมจะยิ่งโดนนานขึ้น
                print(f"[TTS] ข้ามเสียงประโยคนี้: {e}")
                return
            print(f"[TTS] สร้างเสียงผ่านเว็บไม่สำเร็จ ({e}) — ลองเรียก Edge ตรง")
    if not audio:
        try:
            audio = synthesize_via_edge(text, voice, rate)
        except Exception as e:
            print(f"[TTS] สร้างเสียงไม่สำเร็จ: {e}")
            return
    if not audio:
        print("[TTS] ได้ไฟล์เสียงเปล่ากลับมา — ตรวจ VOICE ใน config/tts.txt")
        return
    try:
        pcm = miniaudio.decode(audio, output_format=miniaudio.SampleFormat.SIGNED16)
    except miniaudio.DecodeError as e:
        print(f"[TTS] ถอดไฟล์เสียงไม่ได้: {e}")
        return
    if before_play:  # เตรียมเสียงเสร็จแล้ว รอจังหวะก่อนเล่น
        before_play()
    subprocess.run(
        ["aplay", "-q", "-f", "S16_LE", "-r", str(pcm.sample_rate), "-c", str(pcm.nchannels)],
        input=pcm.samples.tobytes(),
        check=False,
    )


def speed_to_rate(speed: str | None) -> str:
    try:
        pct = round((float(speed or 1.0) - 1.0) * 100)
    except ValueError:
        pct = 0
    return f"{pct:+d}%"


# --------------------------------------------------------------------------- #
#  วนรับคำสั่ง
# --------------------------------------------------------------------------- #

def main() -> None:
    parser = argparse.ArgumentParser(description="ไคลเอนต์เสียง STT/TTS ของออตโต้บอท")
    parser.add_argument("--text", action="store_true", help="พิมพ์ข้อความแทนการพูด")
    parser.add_argument("--device", help="อุปกรณ์ไมค์ของ arecord เช่น plughw:1,0")
    parser.add_argument("--threshold", type=float, help="เกณฑ์ความดังที่นับว่าเริ่มพูด (ค่าเริ่มต้น: วัดจากเสียงในห้องเอง)")
    parser.add_argument("--silence", type=float, default=0.8, help="เงียบกี่วินาทีถึงนับว่าพูดจบ (ค่าเริ่มต้น 0.8)")
    parser.add_argument("--max", type=float, default=15, help="ความยาวสูงสุดต่อประโยค วินาที (ค่าเริ่มต้น 15)")
    parser.add_argument(
        "--web",
        default=os.environ.get("OTTO_WEB_URL", "http://localhost:3000"),
        help="ที่อยู่เว็บสำหรับขอเสียง TTS (ค่าเริ่มต้น http://localhost:3000, ใส่ none เพื่อเรียก Edge ตรง)",
    )
    parser.add_argument("--timeout", type=float, default=60, help="วินาทีที่รอคำตอบจากเว็บ (ค่าเริ่มต้น 60)")
    args = parser.parse_args()

    tts_cfg = read_config("tts")
    voice = tts_cfg.get("VOICE") or "th-TH-PremwadeeNeural"
    lang = tts_cfg.get("LANG") or "th-TH"
    rate = speed_to_rate(tts_cfg.get("SPEED"))

    bridge = Bridge(read_config("mqtt"))
    bridge.start()
    print(f"[TTS] เสียง {voice}   [STT] ภาษา {lang}")
    print("กด Ctrl+C เพื่อออก\n")

    listener = None
    if not args.text:
        listener = Listener(args.device, args.threshold, args.silence, args.max)
        listener.calibrate()

    try:
        while True:
            if args.text:
                text = input("⌨  พิมพ์ข้อความ: ").strip()
            else:
                print("🎙  กำลังฟัง... พูดได้เลย")
                pcm = listener.listen()
                print("… กำลังแปลงเสียงเป็นข้อความ")
                text = transcribe(pcm, lang)
                if not text:
                    print("[STT] ฟังไม่ออก ลองพูดใหม่อีกครั้ง\n")
                    continue
            if not text:
                continue

            # ทิ้งคำพูดเก่าที่ค้างอยู่ จะได้ไม่เอาคำตอบของรอบก่อนมาอ่าน
            while not bridge.replies.empty():
                bridge.replies.get_nowait()
            bridge.weather_pending.clear()

            print(f"👤 คุณ: {text}")
            bridge.send_chat(text)
            started = time.monotonic()

            try:
                reply, motion_id = bridge.replies.get(timeout=args.timeout)
            except queue.Empty:
                print(
                    f"[!] ไม่มีคำตอบภายใน {args.timeout:.0f} วินาที — ตรวจว่าเปิดหน้าเว็บไว้ "
                    "และเปิดสวิตช์ \"ตอบหุ่นอัตโนมัติ\" แล้ว\n"
                )
                continue

            print(f"🤖 ออตโต้ ({time.monotonic() - started:.1f} วิ): {reply}")
            speak(
                reply, voice, rate, None if args.web.lower() == "none" else args.web,
                before_play=lambda: bridge.wait_motion_start(motion_id),
            )
            if bridge.weather_pending.is_set():
                try:
                    report, _ = bridge.replies.get(timeout=15)
                    print(f"🌤 {report}")
                    speak(report, voice, rate, None if args.web.lower() == "none" else args.web)
                except queue.Empty:
                    print("[!] ไม่ได้รับพยากรณ์อากาศ — ตรวจว่า Node-RED ทำงานอยู่")
            print()
    except (KeyboardInterrupt, EOFError):
        print("\nออกจากโปรแกรม")
    except RuntimeError as e:
        print(f"[ไมค์] {e}")
    finally:
        if listener:
            listener.pause()
        bridge.stop()


if __name__ == "__main__":
    sys.exit(main())
