#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""A stand-in ONVIF camera for make check-alerts and check-discover: GetSystemDateAndTime,
GetServices, GetDeviceInformation, GetProfiles, GetStreamUri, GetSnapshotUri,
CreatePullPointSubscription, PullMessages, Renew and Unsubscribe, answered as a
Reolink doorbell answers them (pull-reolink.xml is one of its replies); its
pictures; and WS-Discovery.

    fakeonvif.py PORT EVENTS_FILE [PICTURES_DIR WSD_PORT]

- Who it is depends on the login: user "door" is a Reolink doorbell, whose
  GetSnapshotUri is plain http:// and gets a web page, as the real one's does;
  its own cgi-bin Snap gives door.jpg, with user= and password= in the query, and
  GetDevName its name, Doorstep.
  Any other user is an "Acme" camera whose snapshot is /snap/USER.jpg
  (garden.jpg) with an HTTP Basic login.
- WS-Discovery on UDP WSD_PORT (unicast: the tests point CCTV_WSD_TO at it): it
  answers a Probe as this camera, and again as a Reolink NVR, which CCTV leaves out.

- Its clock runs an hour ahead of the PC's, so a login is accepted only from a
  client that took the camera's time into account.
- Logins: any user, password "secret", as a WS-Security PasswordDigest; a wrong
  one is HTTP 401.
- Two pull points at most, as the doorbell has (MaxPullPoints="2").
- Each line added to EVENTS_FILE, "USER KIND true|false" (KIND: visitor, people,
  vehicle, animal, motion), goes to that user's subscriptions as a Changed
  event; the first pull of a subscription has every state as Initialized.
- It says what it does on stdout: the test reads that."""
import base64, datetime, hashlib, http.server, os, re, socket, socketserver, sys, threading, time, urllib.parse

PORT, EVENTS = int(sys.argv[1]), sys.argv[2]
PICTURES = sys.argv[3] if len(sys.argv) > 3 else None
WSD_PORT = int(sys.argv[4]) if len(sys.argv) > 4 else 0
PASSWORD = "secret"
AHEAD = datetime.timedelta(hours=1)
MAX_PULLPOINTS = 2
TOPICS = {
    "visitor": ("tns1:RuleEngine/MyRuleDetector/Visitor", "State"),
    "people": ("tns1:RuleEngine/MyRuleDetector/PeopleDetect", "State"),
    "vehicle": ("tns1:RuleEngine/MyRuleDetector/VehicleDetect", "State"),
    "animal": ("tns1:RuleEngine/MyRuleDetector/DogCatDetect", "State"),
    "motion": ("tns1:RuleEngine/CellMotionDetector/Motion", "IsMotion"),
}
lock = threading.Lock()
subs = {}          # idx: {"user", "queue", "first"}
next_idx = [1000]
events_at = [0]


def say(*a):
    print("fake:", *a, flush=True)


def now_cam():
    return datetime.datetime.now(datetime.timezone.utc) + AHEAD


def iso(t):
    return t.strftime("%Y-%m-%dT%H:%M:%SZ")


def envelope(body, header=""):
    return ('<?xml version="1.0" encoding="UTF-8"?>\n<SOAP-ENV:Envelope xmlns:SOAP-ENV="http://www.w3.org/2003/05/soap-envelope" '
            'xmlns:wsa5="http://www.w3.org/2005/08/addressing" xmlns:tt="http://www.onvif.org/ver10/schema" '
            'xmlns:tds="http://www.onvif.org/ver10/device/wsdl" xmlns:tev="http://www.onvif.org/ver10/events/wsdl" '
            'xmlns:trt="http://www.onvif.org/ver10/media/wsdl" '
            'xmlns:wsnt="http://docs.oasis-open.org/wsn/b-2" xmlns:tns1="http://www.onvif.org/ver10/topics">'
            f'<SOAP-ENV:Header>{header}</SOAP-ENV:Header><SOAP-ENV:Body>{body}</SOAP-ENV:Body></SOAP-ENV:Envelope>')


def fault(text):
    return envelope(f'<SOAP-ENV:Fault><SOAP-ENV:Code><SOAP-ENV:Value>SOAP-ENV:Receiver</SOAP-ENV:Value></SOAP-ENV:Code>'
                    f'<SOAP-ENV:Reason><SOAP-ENV:Text xml:lang="en">{text}</SOAP-ENV:Text></SOAP-ENV:Reason></SOAP-ENV:Fault>')


def message(kind, op, value):
    topic, name = TOPICS[kind]
    return (f'<wsnt:NotificationMessage><wsnt:Topic Dialect="http://www.onvif.org/ver10/tev/topicExpression/ConcreteSet">{topic}'
            f'</wsnt:Topic><wsnt:Message><tt:Message UtcTime="{iso(now_cam())}" PropertyOperation="{op}"><tt:Source>'
            f'<tt:SimpleItem Name="Source" Value="000" /></tt:Source><tt:Data><tt:SimpleItem Name="{name}" Value="{value}" />'
            f'</tt:Data></tt:Message></wsnt:Message></wsnt:NotificationMessage>')


def login(body):
    """the user, if the digest is right and made with the camera's time; else None"""
    m = {k: re.search(rf"<[^>/]*:{k}\b[^>]*>([^<]*)<", body) for k in ("Username", "Password", "Nonce", "Created")}
    if not all(m.values()):
        return None
    user, digest, nonce, created = (m[k].group(1) for k in ("Username", "Password", "Nonce", "Created"))
    want = base64.b64encode(hashlib.sha1(base64.b64decode(nonce) + created.encode() + PASSWORD.encode()).digest()).decode()
    try:
        t = datetime.datetime.strptime(created, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=datetime.timezone.utc)
    except ValueError:
        return None
    if digest != want:
        say("bad login: wrong password for", user)
        return None
    if abs((t - now_cam()).total_seconds()) > 300:
        say("bad login: Created is not the camera's time", created)
        return None
    return user


def read_events():
    """new lines of the events file, to the subscriptions of their user"""
    try:
        with open(EVENTS) as f:
            f.seek(events_at[0])
            text = f.read()
            events_at[0] = f.tell()
    except FileNotFoundError:
        return
    for line in text.splitlines():
        parts = line.split()
        if len(parts) != 3 or parts[1] not in TOPICS:
            continue
        for s in subs.values():
            if s["user"] == parts[0]:
                s["queue"].append(message(parts[1], "Changed", parts[2]))


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def reply(self, code, text):
        b = text.encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/soap+xml; charset=utf-8")
        self.send_header("Content-Length", str(len(b)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(b)

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0))).decode(errors="replace")
        path = self.path
        if path == "/onvif/device_service" and "GetSystemDateAndTime" in body:
            t = now_cam()
            return self.reply(200, envelope(
                '<tds:GetSystemDateAndTimeResponse><tds:SystemDateAndTime><tt:DateTimeType>NTP</tt:DateTimeType><tt:UTCDateTime>'
                f'<tt:Time><tt:Hour>{t.hour}</tt:Hour><tt:Minute>{t.minute}</tt:Minute><tt:Second>{t.second}</tt:Second></tt:Time>'
                f'<tt:Date><tt:Year>{t.year}</tt:Year><tt:Month>{t.month}</tt:Month><tt:Day>{t.day}</tt:Day></tt:Date></tt:UTCDateTime>'
                '<tt:LocalDateTime><tt:Time><tt:Hour>1</tt:Hour><tt:Minute>2</tt:Minute><tt:Second>3</tt:Second></tt:Time><tt:Date>'
                '<tt:Year>2001</tt:Year><tt:Month>1</tt:Month><tt:Day>1</tt:Day></tt:Date></tt:LocalDateTime>'
                '</tds:SystemDateAndTime></tds:GetSystemDateAndTimeResponse>'))
        if path == "/onvif/device_service" and "GetServices" in body:
            # an address the phone cannot reach, as a camera behind NAT gives: only its path is used
            return self.reply(200, envelope(
                '<tds:GetServicesResponse><tds:Service><tds:Namespace>http://www.onvif.org/ver10/device/wsdl</tds:Namespace>'
                '<tds:XAddr>http://192.0.2.10:8000/onvif/device_service</tds:XAddr></tds:Service><tds:Service><tds:Namespace>'
                'http://www.onvif.org/ver10/events/wsdl</tds:Namespace><tds:XAddr>http://192.0.2.10:8000/onvif/event_service'
                '</tds:XAddr></tds:Service><tds:Service><tds:Namespace>http://www.onvif.org/ver10/media/wsdl</tds:Namespace>'
                '<tds:XAddr>http://192.0.2.10:8000/onvif/media_service</tds:XAddr></tds:Service></tds:GetServicesResponse>'))
        user = login(body)
        if user is None:
            return self.reply(401, fault("Sender not Authorized"))
        door = user == "door"
        if path == "/onvif/device_service" and "GetDeviceInformation" in body:
            say("device information for", user)
            maker, model = ("Reolink", "Reolink Video Doorbell PoE") if door else ("Acme", "PC-1")
            return self.reply(200, envelope(f'<tds:GetDeviceInformationResponse><tds:Manufacturer>{maker}</tds:Manufacturer>'
                                            f'<tds:Model>{model}</tds:Model><tds:FirmwareVersion>v1</tds:FirmwareVersion>'
                                            '</tds:GetDeviceInformationResponse>'))
        if path == "/onvif/media_service" and "GetProfiles" in body:
            sizes = [("000", 2560, 1920), ("001", 640, 480)] if door else [("000", 1280, 720), ("001", 640, 360), ("002", 160, 90)]
            profiles = "".join(f'<trt:Profiles token="{t}" fixed="true"><tt:Name>p{t}</tt:Name><tt:VideoEncoderConfiguration token="{t}">'
                               f'<tt:Name>v{t}</tt:Name><tt:UseCount>1</tt:UseCount><tt:Encoding>H264</tt:Encoding><tt:Resolution>'
                               f'<tt:Width>{w}</tt:Width><tt:Height>{h}</tt:Height></tt:Resolution></tt:VideoEncoderConfiguration>'
                               '</trt:Profiles>' for t, w, h in sizes)
            return self.reply(200, envelope(f'<trt:GetProfilesResponse>{profiles}</trt:GetProfilesResponse>'))
        if path == "/onvif/media_service" and "GetStreamUri" in body:
            tok = (re.search(r"<ProfileToken>([^<]*)<", body) or [0, "?"])[1]
            say("stream asked for profile", tok)
            if not door:
                return self.reply(500, fault("No stream"))
            return self.reply(200, envelope('<trt:GetStreamUriResponse><trt:MediaUri><tt:Uri>rtsp://127.0.0.1:9/Preview_01_sub</tt:Uri>'
                                            '</trt:MediaUri></trt:GetStreamUriResponse>'))
        if path == "/onvif/media_service" and "GetSnapshotUri" in body:
            uri = (f"http://127.0.0.1:{PORT}/cgi-bin/api.cgi?cmd=onvifSnapPic&amp;channel=0" if door
                   else f"http://127.0.0.1:{PORT}/snap/{user}.jpg")
            return self.reply(200, envelope(f'<trt:GetSnapshotUriResponse><trt:MediaUri><tt:Uri>{uri}</tt:Uri></trt:MediaUri>'
                                            '</trt:GetSnapshotUriResponse>'))
        if path == "/onvif/event_service" and "CreatePullPointSubscription" in body:
            with lock:
                if len(subs) >= MAX_PULLPOINTS:
                    say("subscribe refused for", user, "(no pull point left)")
                    return self.reply(500, fault("Too many subscriptions"))
                next_idx[0] += 1
                idx = next_idx[0]
                subs[idx] = {"user": user, "queue": [], "first": True}
            say("subscribe", user, idx)
            t = now_cam()
            return self.reply(200, envelope(
                f'<tev:CreatePullPointSubscriptionResponse><tev:SubscriptionReference><wsa5:Address>'
                f'http://192.0.2.10:8000/onvif/PullSubManager?Idx={idx}</wsa5:Address></tev:SubscriptionReference>'
                f'<wsnt:CurrentTime>{iso(t)}</wsnt:CurrentTime><wsnt:TerminationTime>{iso(t + datetime.timedelta(seconds=120))}'
                '</wsnt:TerminationTime></tev:CreatePullPointSubscriptionResponse>'))
        m = re.match(r"/onvif/PullSubManager\?Idx=(\d+)$", path)
        idx = int(m.group(1)) if m else -1
        if idx not in subs:
            return self.reply(500, fault("No such subscription"))
        if "PullMessages" in body:
            timeout = int((re.search(r"<Timeout>PT(\d+)S</Timeout>", body) or [0, "10"])[1])
            end = time.time() + timeout
            while True:
                with lock:
                    read_events()
                    s = subs.get(idx)
                    if s is None:
                        return self.reply(500, fault("Unsubscribed"))
                    if s["first"]:
                        s["first"] = False
                        out = "".join(message(k, "Initialized", "false") for k in TOPICS)
                        break
                    if s["queue"]:
                        out, s["queue"] = "".join(s["queue"]), []
                        say("events to", s["user"], idx)
                        break
                if time.time() >= end:
                    out = ""
                    break
                time.sleep(0.05)
            t = now_cam()
            return self.reply(200, envelope(f'<tev:PullMessagesResponse><tev:CurrentTime>{iso(t)}</tev:CurrentTime>'
                                            f'<tev:TerminationTime>{iso(t)}</tev:TerminationTime>{out}</tev:PullMessagesResponse>'))
        if "Renew" in body:
            say("renew", user, idx)
            return self.reply(200, envelope('<wsnt:RenewResponse><wsnt:TerminationTime>x</wsnt:TerminationTime></wsnt:RenewResponse>'))
        if "Unsubscribe" in body:
            with lock:
                subs.pop(idx, None)
            say("unsubscribe", user, idx)
            return self.reply(200, envelope("<wsnt:UnsubscribeResponse></wsnt:UnsubscribeResponse>"))
        return self.reply(500, fault("Unknown request"))


    def send(self, code, ctype, b, extra=()):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(b)))
        for k, v in extra:
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(b)

    def do_GET(self):
        u = urllib.parse.urlparse(self.path)
        q = dict(urllib.parse.parse_qsl(u.query))
        if u.path == "/cgi-bin/api.cgi" and q.get("cmd") == "onvifSnapPic":
            say("onvifSnapPic over http: the web page, as a Reolink sends")
            return self.send(200, "text/html", b"<!DOCTYPE html><html><body>Reolink</body></html>")
        if u.path == "/cgi-bin/api.cgi" and q.get("cmd") == "GetDevName":
            ok = q.get("user") == "door" and q.get("password") == PASSWORD
            body = ('[{"cmd":"GetDevName","code":0,"value":{"DevName":{"name":"Doorstep"}}}]' if ok else
                    '[{"cmd":"GetDevName","code":1,"error":{"detail":"please login first"}}]')
            return self.send(200, "application/json", body.encode())
        if u.path == "/cgi-bin/api.cgi" and q.get("cmd") == "Snap":
            if q.get("user") != "door" or q.get("password") != PASSWORD:
                say("Snap without its login")
                return self.send(200, "text/html", b'[{"cmd":"Snap","code":1,"error":{"detail":"please login first"}}]')
            say(f"Snap {q.get('width')} x {q.get('height')}")
            return self.send(200, "image/jpeg", open(os.path.join(PICTURES, "door.jpg"), "rb").read())
        m = re.match(r"/snap/(\w+)\.jpg$", u.path)
        if m:
            want = "Basic " + base64.b64encode(f"{m.group(1)}:{PASSWORD}".encode()).decode()
            if self.headers.get("Authorization") != want:
                return self.send(401, "text/plain", b"login", [("WWW-Authenticate", 'Basic realm="camera"')])
            return self.send(200, "image/jpeg", open(os.path.join(PICTURES, "garden.jpg"), "rb").read())
        self.send(404, "text/plain", b"not here")


def match(relates, uuid, model, name, scopes_extra=""):
    return ('<?xml version="1.0" encoding="UTF-8"?><SOAP-ENV:Envelope xmlns:SOAP-ENV="http://www.w3.org/2003/05/soap-envelope" '
            'xmlns:wsa="http://schemas.xmlsoap.org/ws/2004/08/addressing" xmlns:d="http://schemas.xmlsoap.org/ws/2005/04/discovery" '
            'xmlns:dn="http://www.onvif.org/ver10/network/wsdl" xmlns:tds="http://www.onvif.org/ver10/device/wsdl"><SOAP-ENV:Header>'
            '<wsa:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery/ProbeMatches</wsa:Action>'
            f'<wsa:RelatesTo>{relates}</wsa:RelatesTo></SOAP-ENV:Header><SOAP-ENV:Body><d:ProbeMatches><d:ProbeMatch>'
            f'<wsa:EndpointReference><wsa:Address>urn:uuid:{uuid}</wsa:Address></wsa:EndpointReference>'
            '<d:Types>tds:Device tdn:NetworkVideoTransmitter</d:Types><d:Scopes>onvif://www.onvif.org/type/video_encoder '
            f'onvif://www.onvif.org/type/network_video_transmitter onvif://www.onvif.org/name/{name} '
            f'onvif://www.onvif.org/hardware/{model} onvif://www.onvif.org/location/Home{scopes_extra}</d:Scopes>'
            f'<d:XAddrs>http://127.0.0.1:{PORT}/onvif/device_service</d:XAddrs><d:MetadataVersion>1</d:MetadataVersion>'
            '</d:ProbeMatch></d:ProbeMatches></SOAP-ENV:Body></SOAP-ENV:Envelope>')


def wsd():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", WSD_PORT))
    while True:
        data, peer = s.recvfrom(16384)
        text = data.decode(errors="replace")
        if "Probe" not in text or "NetworkVideoTransmitter" not in text:
            continue
        mid = (re.search(r"MessageID>([^<]+)<", text) or [0, ""])[1]
        say("WS-Discovery probe")
        s.sendto(match(mid, "11111111-2222-3333-4444-555555555555", "ReolinkVideoDoorbellPoE", "Front%20door").encode(), peer)
        s.sendto(match(mid, "66666666-7777-8888-9999-000000000000", "RLN8-410", "NVR").encode(), peer)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


if WSD_PORT:
    threading.Thread(target=wsd, daemon=True).start()
say("listening on", PORT)
Server(("127.0.0.1", PORT), Handler).serve_forever()
