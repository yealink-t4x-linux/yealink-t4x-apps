#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""A stand-in camera's RTSP stream for the simulator tests:
    rtsp-server.py PORT FILE.h264
Answers OPTIONS, DESCRIBE, SETUP, PLAY, GET_PARAMETER and TEARDOWN, wants
Digest login admin:secret, describes an audio track too (the app must skip
it), and sends the raw H.264 file round and round at 7 pictures a second as
RTP interleaved in the RTSP connection: single NAL units and FU-A."""
import base64, hashlib, os, re, socket, struct, sys, threading, time

PORT, FILE = int(sys.argv[1]), sys.argv[2]
REALM, NONCE = "camera", hashlib.md5(os.urandom(8)).hexdigest()
FPS, MTU = 7, 1400

data = open(FILE, "rb").read()
nals = [n for n in re.split(rb"\x00\x00\x00\x01|\x00\x00\x01", data) if n]
sps = next(n for n in nals if n[0] & 0x1F == 7)
pps = next(n for n in nals if n[0] & 0x1F == 8)
pictures, pending = [], []
for n in nals:   # one picture: the parameter sets and SEI before a slice, and the slice
    pending.append(n)
    if n[0] & 0x1F in (1, 5):
        pictures.append(pending)
        pending = []


def md5(s):
    return hashlib.md5(s.encode()).hexdigest()


def serve(conn):
    lock, playing, stop = threading.Lock(), threading.Event(), threading.Event()

    def send(b):
        with lock:
            conn.sendall(b)

    def stream():
        seq, ts = 0, 0
        while not stop.is_set():
            for pic in pictures:
                if stop.is_set():
                    return
                packets = []
                for n in pic:
                    if len(n) <= MTU:
                        packets.append(n)
                    else:
                        head, body = n[0], n[1:]
                        for i in range(0, len(body), MTU):
                            s, e = i == 0, i + MTU >= len(body)
                            packets.append(bytes([(head & 0xE0) | 28, (0x80 if s else 0) | (0x40 if e else 0) | (head & 0x1F)]) + body[i:i + MTU])
                for i, p in enumerate(packets):
                    rtp = struct.pack(">BBHII", 0x80, (0x80 if i == len(packets) - 1 else 0) | 96, seq & 0xFFFF, ts & 0xFFFFFFFF, 0x1234) + p
                    seq += 1
                    try:
                        send(b"$\x00" + struct.pack(">H", len(rtp)) + rtp)
                    except OSError:
                        return
                ts += 90000 // FPS
                time.sleep(1 / FPS)

    f = conn.makefile("rb")
    while True:
        line = f.readline()
        if not line:
            break
        if not line.strip():
            continue
        method, uri = line.decode().split()[:2]
        h = {}
        while True:
            l = f.readline().decode().strip()
            if not l:
                break
            k, _, v = l.partition(":")
            h[k.strip().lower()] = v.strip()
        cseq = h.get("cseq", "0")

        def answer(status, extra="", body=""):
            msg = f"RTSP/1.0 {status}\r\nCSeq: {cseq}\r\n{extra}"
            if body:
                msg += f"Content-Length: {len(body)}\r\n"
            send((msg + "\r\n" + body).encode())

        if method in ("DESCRIBE", "SETUP", "PLAY"):
            a = h.get("authorization", "")
            p = dict(re.findall(r'(\w+)="?([^",]*)"?', a[7:])) if a.startswith("Digest ") else {}
            ha1, ha2 = md5(f"admin:{REALM}:secret"), md5(f"{method}:{p.get('uri', '')}")
            want = md5(f"{ha1}:{p.get('nonce')}:{ha2}") if "qop" not in p else md5(f"{ha1}:{p.get('nonce')}:{p.get('nc')}:{p.get('cnonce')}:{p.get('qop')}:{ha2}")
            if p.get("username") != "admin" or p.get("nonce") != NONCE or p.get("response") != want:
                answer("401 Unauthorized", f'WWW-Authenticate: Digest realm="{REALM}", nonce="{NONCE}"\r\n')
                continue
        if method == "OPTIONS":
            answer("200 OK", "Public: OPTIONS, DESCRIBE, SETUP, PLAY, GET_PARAMETER, TEARDOWN\r\n")
        elif method == "DESCRIBE":
            sp = base64.b64encode(sps).decode() + "," + base64.b64encode(pps).decode()
            sdp = ("v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=test\r\nt=0 0\r\n"
                   "m=video 0 RTP/AVP 96\r\na=rtpmap:96 H264/90000\r\n"
                   f"a=fmtp:96 packetization-mode=1;sprop-parameter-sets={sp}\r\na=control:trackID=0\r\n"
                   "m=audio 0 RTP/AVP 97\r\na=rtpmap:97 MPEG4-GENERIC/16000\r\na=control:trackID=1\r\n")
            answer("200 OK", f"Content-Base: {uri.rstrip('/')}/\r\nContent-Type: application/sdp\r\n", sdp)
        elif method == "SETUP":
            answer("200 OK", f"Transport: {h.get('transport', '')}\r\nSession: 1A2B3C4D;timeout=60\r\n")
        elif method == "PLAY":
            answer("200 OK", "Session: 1A2B3C4D\r\n")
            if not playing.is_set():
                playing.set()
                threading.Thread(target=stream, daemon=True).start()
        elif method in ("GET_PARAMETER", "TEARDOWN"):
            answer("200 OK", "Session: 1A2B3C4D\r\n")
            if method == "TEARDOWN":
                break
        else:
            answer("405 Method Not Allowed")
    stop.set()
    conn.close()


srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", PORT))
srv.listen(4)
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
