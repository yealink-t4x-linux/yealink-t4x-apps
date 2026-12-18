#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""A stub UberSDR receiver for the simulator tests.

It answers the four things the app asks for, on 127.0.0.1:18080:

  GET  /api/instances        the directory, from tests/fixtures/instances.json
  POST /connection           a session, always allowed
  WS   /ws                   status JSON, then Opus audio every 20 ms
  WS   /ws/user-spectrum     a gzipped config, then binary8 SPEC rows every 100 ms

Only the Python standard library is used. The WebSocket handshake and framing
are done here, by hand: client frames are masked, server frames are not.
Every JSON message a client sends is appended to tests/messages.log so a
simulator script can check what the app asked for.

Run it before make check, from the app folder:

    rm -f tests/messages.log
    python3 tests/stub.py &

The audio payload is tests/fixtures/opus.pkt, a real Opus packet captured from
a live receiver. The waterfall is synthesised: a noise floor and three carriers
that move across the band, sent as full frames and then as deltas.
"""

import argparse
import base64
import hashlib
import json
import math
import socket
import struct
import sys
import threading
import time
import urllib.parse
import zlib
from pathlib import Path

HOST = "127.0.0.1"
PORT = 18080
WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

TESTS_DIR = Path(__file__).resolve().parent
FIXTURES_DIR = TESTS_DIR / "fixtures"
MESSAGES_LOG = TESTS_DIR / "messages.log"

AUDIO_RATE = 12000
AUDIO_CHANNELS = 1
AUDIO_INTERVAL = 0.02

DEFAULT_CENTRE = 15000000
DEFAULT_BIN_BW = 29296.875
BIN_COUNT = 1024
SPECTRUM_INTERVAL = 0.1
FULL_ROW_EVERY = 40
DELTA_LIMIT = 800

LOG_LOCK = threading.Lock()


def log_event(socket_name, message, **extra):
    """Append one line to tests/messages.log. Never write the password."""
    entry = {"time": round(time.time(), 3), "socket": socket_name}
    if isinstance(message, dict):
        entry.update(message)
    else:
        entry["message"] = message
    entry.update(extra)
    line = json.dumps(entry, separators=(",", ":"), ensure_ascii=True)
    with LOG_LOCK:
        with open(MESSAGES_LOG, "a", encoding="utf-8") as handle:
            handle.write(line + "\n")


def load_fixtures():
    instances = (FIXTURES_DIR / "instances.json").read_bytes()
    try:
        opus = (FIXTURES_DIR / "opus.pkt").read_bytes()
    except OSError:
        # A valid 20 ms Opus silence frame, used only if the fixture is missing.
        opus = b"\xf8\xff\xfe"
        print("warning: tests/fixtures/opus.pkt is missing; using silence",
              file=sys.stderr, flush=True)
    return instances, opus


INSTANCES_JSON, OPUS_PACKET = load_fixtures()


def gzip_json(value):
    """The live config message is a gzip stream in a binary WebSocket frame."""
    raw = json.dumps(value, separators=(",", ":")).encode("utf-8")
    compressor = zlib.compressobj(9, zlib.DEFLATED, 31)
    return compressor.compress(raw) + compressor.flush()


class WebSocket:
    """A minimal WebSocket connection: text, binary, close and ping."""

    def __init__(self, conn):
        self.conn = conn
        self.send_lock = threading.Lock()
        self.closed = False
        self.stop = threading.Event()

    def _send_frame(self, opcode, payload):
        header = bytes([0x80 | opcode])
        length = len(payload)
        if length < 126:
            header += bytes([length])
        elif length < 65536:
            header += bytes([126]) + struct.pack(">H", length)
        else:
            header += bytes([127]) + struct.pack(">Q", length)
        with self.send_lock:
            if self.closed:
                raise ConnectionError("websocket closed")
            self.conn.sendall(header + payload)

    def send_text(self, text):
        self._send_frame(0x1, text.encode("utf-8"))

    def send_binary(self, data):
        self._send_frame(0x2, data)

    def send_pong(self, data):
        self._send_frame(0xA, data)

    def send_close(self, code=1000, reason=b""):
        try:
            self._send_frame(0x8, struct.pack(">H", code) + reason)
        except (ConnectionError, OSError):
            pass
        with self.send_lock:
            self.closed = True

    def _recv_exact(self, count):
        chunks = []
        needed = count
        while needed:
            try:
                chunk = self.conn.recv(needed)
            except socket.timeout:
                if self.stop.is_set():
                    return None
                continue
            if not chunk:
                return None
            chunks.append(chunk)
            needed -= len(chunk)
        return b"".join(chunks)

    def _recv_frame(self):
        head = self._recv_exact(2)
        if head is None:
            return None
        first, second = head[0], head[1]
        fin = bool(first & 0x80)
        opcode = first & 0x0F
        masked = bool(second & 0x80)
        length = second & 0x7F
        if length == 126:
            ext = self._recv_exact(2)
            if ext is None:
                return None
            length = struct.unpack(">H", ext)[0]
        elif length == 127:
            ext = self._recv_exact(8)
            if ext is None:
                return None
            length = struct.unpack(">Q", ext)[0]
        mask = self._recv_exact(4) if masked else None
        if masked and mask is None:
            return None
        data = b""
        if length:
            data = self._recv_exact(length)
            if data is None:
                return None
        if masked:
            data = bytes(byte ^ mask[i % 4] for i, byte in enumerate(data))
        return fin, opcode, data

    def recv_message(self):
        """Return ("text"|"binary"|"close", payload) or None."""
        message = b""
        message_opcode = None
        while True:
            frame = self._recv_frame()
            if frame is None:
                return None
            fin, opcode, data = frame
            if opcode == 0x8:
                code = 1000
                if len(data) >= 2:
                    code = struct.unpack(">H", data[:2])[0]
                self.send_close(code)
                return ("close", None)
            if opcode == 0x9:
                self.send_pong(data)
                continue
            if opcode == 0xA:
                continue
            if opcode == 0x0:
                message += data
            elif opcode in (0x1, 0x2):
                message_opcode = opcode
                message = data
            else:
                continue
            if fin:
                kind = "text" if message_opcode == 0x1 else "binary"
                return (kind, message)


def websocket_upgrade(conn, headers):
    key = headers.get("sec-websocket-key")
    if not key:
        http_response(conn, 400, b'{"error":"missing Sec-WebSocket-Key"}')
        return None
    accept = base64.b64encode(
        hashlib.sha1((key + WS_GUID).encode("ascii")).digest()).decode("ascii")
    response = (
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " + accept + "\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "\r\n"
    )
    conn.sendall(response.encode("ascii"))
    conn.settimeout(0.5)
    return WebSocket(conn)


def http_response(conn, status, body, content_type="application/json"):
    reasons = {
        200: "OK",
        400: "Bad Request",
        404: "Not Found",
        405: "Method Not Allowed",
    }
    if not isinstance(body, bytes):
        body = body.encode("utf-8")
    head = (
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %d\r\n"
        "Cache-Control: no-store\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Connection: close\r\n"
        "\r\n"
    ) % (status, reasons.get(status, "Error"), content_type, len(body))
    conn.sendall(head.encode("ascii") + body)


def read_request(conn):
    conn.settimeout(10.0)
    buf = b""
    while b"\r\n\r\n" not in buf:
        chunk = conn.recv(4096)
        if not chunk:
            return None
        buf += chunk
        if len(buf) > 65536:
            return None
    head, rest = buf.split(b"\r\n\r\n", 1)
    lines = head.decode("iso-8859-1").split("\r\n")
    request = lines[0].split()
    if len(request) < 2:
        return None
    method, target = request[0], request[1]
    headers = {}
    for line in lines[1:]:
        if ":" in line:
            name, value = line.split(":", 1)
            headers[name.strip().lower()] = value.strip()
    try:
        length = int(headers.get("content-length", "0") or "0")
    except ValueError:
        length = 0
    body = rest
    while len(body) < length:
        chunk = conn.recv(length - len(body))
        if not chunk:
            break
        body += chunk
    return method, target, headers, body[:length]


def query_int(query, name, default):
    try:
        return int(float(query.get(name, [str(default)])[0]))
    except (TypeError, ValueError):
        return default


def query_float(query, name, default):
    try:
        return float(query.get(name, [str(default)])[0])
    except (TypeError, ValueError):
        return default


def status_message(frequency, mode):
    return {
        "type": "status",
        "sessionId": "test",
        "frequency": frequency,
        "mode": mode,
        "sampleRate": AUDIO_RATE,
        "channels": AUDIO_CHANNELS,
        "audioFormat": "opus",
        "info": {"stub": True},
    }


def audio_sender(ws):
    """21-byte little-endian header, then the Opus packet, every 20 ms."""
    sequence = 0
    next_at = time.monotonic()
    while not ws.stop.is_set():
        power = -48.0 + 2.0 * math.sin(sequence * 0.09)
        noise = -92.0
        header = struct.pack("<QIBff", time.time_ns(), AUDIO_RATE,
                            AUDIO_CHANNELS, power, noise)
        try:
            ws.send_binary(header + OPUS_PACKET)
        except (ConnectionError, OSError):
            ws.stop.set()
            break
        sequence += 1
        next_at += AUDIO_INTERVAL
        delay = next_at - time.monotonic()
        if delay > 0:
            time.sleep(delay)
        else:
            next_at = time.monotonic()


def serve_audio(ws, query):
    frequency = query_int(query, "frequency", 14074000)
    mode = query.get("mode", ["usb"])[0]
    version = query.get("version", ["2"])[0]
    log_event("audio", {
        "type": "connect",
        "frequency": frequency,
        "mode": mode,
        "bandwidthLow": query_int(query, "bandwidthLow", 50),
        "bandwidthHigh": query_int(query, "bandwidthHigh", 3000),
        "format": query.get("format", ["opus"])[0],
        "version": version,
        "user_session_id": query.get("user_session_id", [""])[0],
    })
    ws.send_text(json.dumps(status_message(frequency, mode)))
    sender = threading.Thread(target=audio_sender, args=(ws,), daemon=True)
    sender.start()
    try:
        while True:
            item = ws.recv_message()
            if item is None or item[0] == "close":
                break
            kind, payload = item
            if kind != "text":
                log_event("audio", {"type": "binary", "length": len(payload)})
                continue
            try:
                message = json.loads(payload.decode("utf-8"))
            except (UnicodeDecodeError, ValueError):
                log_event("audio", {"type": "unparsed",
                                    "text": payload.decode("iso-8859-1")})
                continue
            log_event("audio", message)
            message_type = message.get("type")
            if message_type == "set_mute":
                muted = bool(message.get("muted", False))
                ws.send_text(json.dumps(
                    {"type": "mute_updated", "info": {"muted": muted}}))
            elif message_type == "tune":
                if "frequency" in message:
                    frequency = int(message["frequency"])
                if "mode" in message:
                    mode = str(message["mode"])
                ws.send_text(json.dumps(status_message(frequency, mode)))
            elif message_type == "ping":
                ws.send_text(json.dumps({"type": "pong"}))
    finally:
        ws.stop.set()


class SpectrumState:
    def __init__(self, centre=DEFAULT_CENTRE, bin_bw=DEFAULT_BIN_BW):
        self.lock = threading.Lock()
        self.centre = centre
        self.bin_bw = bin_bw
        self.force_full = True

    def snapshot(self):
        with self.lock:
            return self.centre, self.bin_bw

    def row_parameters(self):
        with self.lock:
            force_full = self.force_full
            self.force_full = False
            return self.centre, self.bin_bw, force_full

    def set(self, centre=None, bin_bw=None):
        with self.lock:
            if centre is not None:
                self.centre = int(centre)
            if bin_bw is not None:
                self.bin_bw = max(0.5, min(float(bin_bw), DEFAULT_BIN_BW))
            self.force_full = True


def config_message(centre, bin_bw):
    total = BIN_COUNT * bin_bw
    if total == int(total):
        total = int(total)
    return {
        "binBandwidth": bin_bw,
        "binCount": BIN_COUNT,
        "centerFreq": int(centre),
        "defaultBinBandwidth": DEFAULT_BIN_BW,
        "defaultBinCount": BIN_COUNT,
        "sessionId": "test",
        "totalBandwidth": total,
        "type": "config",
    }


CARRIERS = (
    (-200, 95.0, 6, 2.0),
    (150, 70.0, 4, -1.0),
    (380, 110.0, 8, 0.5),
)


def spectrum_bins(row):
    """1024 uint8 bins, a noise floor in dBFS plus three moving carriers."""
    values = []
    for i in range(BIN_COUNT):
        db = -110.0
        db += 5.0 * math.sin(i * 0.021 + row * 0.05)
        db += 3.0 * math.sin(i * 0.071 - row * 0.03)
        values.append(db)
    for offset, amplitude, width, speed in CARRIERS:
        position = (offset + int(row * speed)) % BIN_COUNT
        for step in range(-width, width + 1):
            index = (position + step) % BIN_COUNT
            weight = math.exp(-2.0 * (step / float(width)) ** 2)
            values[index] += amplitude * weight
    packed = bytearray(BIN_COUNT)
    for i, db in enumerate(values):
        if db < -256.0:
            db = -256.0
        elif db > -1.0:
            db = -1.0
        packed[i] = int(round(db + 256.0))
    return packed


def fft_order(values):
    """The wire order radiod uses: positive half, then negative half."""
    half = len(values) // 2
    return values[half:] + values[:half]


def spec_frame(centre, values, previous, row):
    """A full frame (flags 3) or a delta (flags 4), both version 1 binary8."""
    timestamp = time.time_ns()
    if previous is None or row % FULL_ROW_EVERY == 0:
        header = struct.pack("<4sBBQQ", b"SPEC", 1, 3, timestamp, int(centre))
        return header + bytes(values)
    changes = [(i, value) for i, (old, value)
               in enumerate(zip(previous, values)) if old != value]
    if len(changes) > DELTA_LIMIT:
        header = struct.pack("<4sBBQQ", b"SPEC", 1, 3, timestamp, int(centre))
        return header + bytes(values)
    header = struct.pack("<4sBBQQ", b"SPEC", 1, 4, timestamp, int(centre))
    body = [struct.pack("<H", len(changes))]
    for index, value in changes:
        body.append(struct.pack("<HB", index, value))
    return header + b"".join(body)


def spectrum_sender(ws, state):
    row = 0
    previous = None
    next_at = time.monotonic()
    while not ws.stop.is_set():
        centre, _bin_bw, _force_full = state.row_parameters()
        values = fft_order(spectrum_bins(row))
        try:
            ws.send_binary(spec_frame(centre, values, previous, row))
        except (ConnectionError, OSError):
            ws.stop.set()
            break
        previous = bytes(values)
        row += 1
        next_at += SPECTRUM_INTERVAL
        delay = next_at - time.monotonic()
        if delay > 0:
            time.sleep(delay)
        else:
            next_at = time.monotonic()


def serve_spectrum(ws, query):
    state = SpectrumState(
        query_int(query, "frequency", DEFAULT_CENTRE),
        query_float(query, "bin_bandwidth", DEFAULT_BIN_BW))
    log_event("spectrum", {
        "type": "connect",
        "mode": query.get("mode", ["binary8"])[0],
        "frequency": query_int(query, "frequency", DEFAULT_CENTRE),
        "bin_bandwidth": query_float(query, "bin_bandwidth", DEFAULT_BIN_BW),
        "user_session_id": query.get("user_session_id", [""])[0],
    })
    centre, bin_bw = state.snapshot()
    ws.send_binary(gzip_json(config_message(centre, bin_bw)))
    sender = threading.Thread(target=spectrum_sender, args=(ws, state),
                              daemon=True)
    sender.start()
    try:
        while True:
            item = ws.recv_message()
            if item is None or item[0] == "close":
                break
            kind, payload = item
            if kind != "text":
                log_event("spectrum", {"type": "binary", "length": len(payload)})
                continue
            try:
                message = json.loads(payload.decode("utf-8"))
            except (UnicodeDecodeError, ValueError):
                log_event("spectrum", {"type": "unparsed",
                                       "text": payload.decode("iso-8859-1")})
                continue
            log_event("spectrum", message)
            message_type = message.get("type")
            if message_type == "zoom":
                bin_bw = message.get("binBandwidth",
                                     message.get("bin_bandwidth",
                                                 message.get("bin_bw")))
                frequency = message.get("frequency",
                                        message.get("centerFreq"))
                state.set(centre=frequency, bin_bw=bin_bw)
            elif message_type == "pan":
                frequency = message.get("frequency",
                                        message.get("centerFreq"))
                state.set(centre=frequency)
            elif message_type == "reset":
                state.set(centre=DEFAULT_CENTRE, bin_bw=DEFAULT_BIN_BW)
            elif message_type == "ping":
                ws.send_text(json.dumps({"type": "pong"}))
                continue
            else:
                continue
            centre, bin_bw = state.snapshot()
            ws.send_binary(gzip_json(config_message(centre, bin_bw)))
    finally:
        ws.stop.set()


def serve_http(conn, method, path, body):
    if path == "/api/instances" and method == "GET":
        http_response(conn, 200, INSTANCES_JSON)
        return
    if path == "/connection" and method == "POST":
        try:
            request = json.loads(body.decode("utf-8") or "{}")
        except (UnicodeDecodeError, ValueError):
            http_response(conn, 400, b'{"error":"invalid json"}')
            return
        log_event("connection", {
            "type": "connection",
            "user_session_id": request.get("user_session_id", ""),
            "password_set": bool(request.get("password")),
        })
        reply = {
            "client_ip": "127.0.0.1",
            "allowed": True,
            "session_timeout": 3600,
            "max_session_time": 3600,
            "bypassed": False,
            "vfos": 2,
        }
        http_response(conn, 200, json.dumps(reply).encode("utf-8"))
        return
    if path == "/" and method == "GET":
        http_response(conn, 200, b"ubersdr stub\n", "text/plain; charset=utf-8")
        return
    http_response(conn, 404, b'{"error":"not found"}')


def handle_connection(conn, address):
    try:
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        request = read_request(conn)
        if request is None:
            return
        method, target, headers, body = request
        path, _, query_string = target.partition("?")
        query = urllib.parse.parse_qs(query_string, keep_blank_values=True)
        if headers.get("upgrade", "").lower() == "websocket":
            ws = websocket_upgrade(conn, headers)
            if ws is None:
                return
            if path == "/ws":
                serve_audio(ws, query)
            elif path == "/ws/user-spectrum":
                serve_spectrum(ws, query)
            else:
                ws.send_close(1008, b"unknown websocket path")
            return
        serve_http(conn, method, path, body)
    except (ConnectionError, OSError):
        pass
    except Exception as error:
        print("connection error from %s: %s" % (address, error),
              file=sys.stderr, flush=True)
    finally:
        try:
            conn.close()
        except OSError:
            pass


def main(argv=None):
    parser = argparse.ArgumentParser(description="UberSDR simulator stub")
    parser.add_argument("--host", default=HOST)
    parser.add_argument("--port", type=int, default=PORT)
    parser.add_argument("--log", help="where the messages go (default tests/messages.log)")
    args = parser.parse_args(argv)
    if args.log:
        global MESSAGES_LOG
        MESSAGES_LOG = Path(args.log)

    server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        server.bind((args.host, args.port))
    except OSError as error:
        print("cannot listen on %s:%d: %s" % (args.host, args.port, error),
              file=sys.stderr, flush=True)
        return 1
    server.listen(32)
    print("ubersdr stub listening on http://%s:%d/" % (args.host, args.port),
          flush=True)
    print("messages go to %s" % MESSAGES_LOG, flush=True)
    try:
        while True:
            conn, address = server.accept()
            thread = threading.Thread(target=handle_connection,
                                      args=(conn, address), daemon=True)
            thread.start()
    except KeyboardInterrupt:
        print("stopping", flush=True)
    finally:
        server.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
