#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""check-codeplug.py FILE...: check code plugs against the schemas in ../schema.

Needs the jsonschema package (4.18 or later). Checks what a schema can: types,
ranges, required keys. Then what it cannot: channel ids and numbers unique across
the file, the servers and contacts channels refer to, M17 channels' servers
being M17 reflectors and EchoLink channels' EchoLink servers, and a callsign M17 can carry when there is an M17 section. Exit status 1 if any
file fails; 2 if jsonschema is missing or too old.

The app's word is final: it reads the file again, and a file this passes but the
app refuses changes nothing on the phone (schema/README.md)."""
import json, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SCHEMA = os.path.join(HERE, "..", "schema")


def validator():
    try:
        from jsonschema import Draft202012Validator
        from referencing import Registry, Resource
        docs = [json.load(open(os.path.join(SCHEMA, n))) for n in ("codeplug-2.json", "dmr-1.json", "ysf-1.json", "dstar-1.json", "sdr-1.json", "m17-1.json", "echolink-1.json", "allstar-1.json")]
        reg = Registry().with_resources([(d["$id"], Resource.from_contents(d)) for d in docs])
        return Draft202012Validator(docs[0], registry=reg)
    except (ImportError, TypeError):
        # no jsonschema, or one before 4.18, whose resolver cannot follow the urn: ids
        print("check-codeplug.py: needs python3's jsonschema 4.18 or later", file=sys.stderr)
        sys.exit(2)


def references(cp):
    """what the schema cannot say"""
    out = []
    modes = cp.get("modes") or {}
    servers = {s.get("id") for s in cp.get("servers") or [] if isinstance(s, dict)}
    ids, numbers = {}, {}
    for mode, section in modes.items():
        for ch in (section or {}).get("channels") or []:
            if not isinstance(ch, dict):
                continue
            where = "modes.%s channel %r" % (mode, ch.get("id"))
            if ch.get("id") in ids:
                out.append("%s: id also used by a channel in modes.%s" % (where, ids[ch["id"]]))
            ids[ch.get("id")] = mode
            if ch.get("number") in numbers:
                out.append("%s: number %s also used in modes.%s" % (where, ch["number"], numbers[ch["number"]]))
            numbers[ch.get("number")] = mode
            if "server" in ch and ch["server"] not in servers:
                out.append("%s: no server %r" % (where, ch["server"]))
    dmr = modes.get("dmr") or {}
    if dmr.get("version") == 1:
        contacts = [c.get("id") for c in dmr.get("contacts") or [] if isinstance(c, dict)]
        dup = {c for c in contacts if contacts.count(c) > 1}
        out += ["modes.dmr: contact id %r used twice" % c for c in sorted(dup, key=str)]
        for ch in dmr.get("channels") or []:
            if isinstance(ch, dict) and ch.get("contact") not in contacts:
                out.append("modes.dmr channel %r: no contact %r" % (ch.get("id"), ch.get("contact")))
    m17 = modes.get("m17") or {}
    if m17.get("version") == 1:
        contacts = [c.get("id") for c in m17.get("contacts") or [] if isinstance(c, dict)]
        dup = {c for c in contacts if contacts.count(c) > 1}
        out += ["modes.m17: contact id %r used twice" % c for c in sorted(dup, key=str)]
        kinds = {s.get("id"): s.get("module") for s in cp.get("servers") or [] if isinstance(s, dict)}
        for ch in m17.get("channels") or []:
            if not isinstance(ch, dict):
                continue
            if ch.get("contact") not in contacts:
                out.append("modes.m17 channel %r: no contact %r" % (ch.get("id"), ch.get("contact")))
            if ch.get("server") in kinds and kinds[ch["server"]] != "m17-net":
                out.append("modes.m17 channel %r: server %r is not an M17 reflector (m17-net)" % (ch.get("id"), ch["server"]))
        call = (cp.get("station") or {}).get("callsign", "")
        if not re.match(r"^[A-Za-z0-9/.-][A-Za-z0-9 /.-]{0,8}$", call or "") or call.upper() in ("ALL", "@ALL"):
            out.append("station.callsign: %r cannot be an M17 source address (up to 9 of A-Z 0-9 - / .)" % call)
    ysf = modes.get("ysf") or {}
    if ysf.get("version") == 1:
        kinds = {s.get("id"): s.get("module") for s in cp.get("servers") or [] if isinstance(s, dict)}
        for ch in ysf.get("channels") or []:
            if isinstance(ch, dict) and ch.get("server") in kinds and kinds[ch["server"]] != "ysf-net":
                out.append("modes.ysf channel %r: server %r is not a YSF reflector (ysf-net)" % (ch.get("id"), ch["server"]))
        call = (cp.get("station") or {}).get("callsign", "")
        if not 1 <= len(call or "") <= 10:
            out.append("station.callsign: %r does not fit YSF's ten characters" % call)
    ds = modes.get("dstar") or {}
    if ds.get("version") == 1:
        kinds = {s.get("id"): s.get("module") for s in cp.get("servers") or [] if isinstance(s, dict)}
        for ch in ds.get("channels") or []:
            if isinstance(ch, dict) and ch.get("server") in kinds and kinds[ch["server"]] != "dstar-net":
                out.append("modes.dstar channel %r: server %r is not a D-STAR reflector (dstar-net)" % (ch.get("id"), ch["server"]))
        call = (cp.get("station") or {}).get("callsign", "")
        if not 1 <= len(call or "") <= 7:
            out.append("station.callsign: %r does not fit D-STAR's seven characters (the eighth is the module)" % call)
        for s in cp.get("servers") or []:
            if isinstance(s, dict) and s.get("module") == "dstar-net" and not s.get("designator"):
                out.append("server %r: a D-STAR reflector needs its callsign in designator, as XLX123" % s.get("id"))
    sdr = modes.get("sdr") or {}
    if sdr.get("version") == 1:
        kinds = {s.get("id"): s.get("module") for s in cp.get("servers") or [] if isinstance(s, dict)}
        for ch in sdr.get("channels") or []:
            if isinstance(ch, dict) and ch.get("server") in kinds and kinds[ch["server"]] not in ("ubersdr",):
                out.append("modes.sdr channel %r: server %r is not an SDR receiver (ubersdr)" % (ch.get("id"), ch["server"]))
        for s in cp.get("servers") or []:
            if isinstance(s, dict) and s.get("module") == "ubersdr" and not s.get("url") and not s.get("host"):
                out.append("server %r: an SDR receiver needs its url" % s.get("id"))
    el = modes.get("echolink") or {}
    if el.get("version") == 1:
        contacts = [c.get("id") for c in el.get("contacts") or [] if isinstance(c, dict)]
        dup = {c for c in contacts if contacts.count(c) > 1}
        out += ["modes.echolink: contact id %r used twice" % c for c in sorted(dup, key=str)]
        kinds = {s.get("id"): s.get("module") for s in cp.get("servers") or [] if isinstance(s, dict)}
        for ch in el.get("channels") or []:
            if not isinstance(ch, dict):
                continue
            if ch.get("contact") not in contacts:
                out.append("modes.echolink channel %r: no contact %r" % (ch.get("id"), ch.get("contact")))
            if ch.get("server") in kinds and kinds[ch["server"]] != "echolink-net":
                out.append("modes.echolink channel %r: server %r is not an EchoLink server (echolink-net)" % (ch.get("id"), ch["server"]))
    asl = modes.get("allstar") or {}
    if asl.get("version") == 1:
        contacts = [c.get("id") for c in asl.get("contacts") or [] if isinstance(c, dict)]
        dup = {c for c in contacts if contacts.count(c) > 1}
        out += ["modes.allstar: contact id %r used twice" % c for c in sorted(dup, key=str)]
        kinds = {s.get("id"): s.get("module") for s in cp.get("servers") or [] if isinstance(s, dict)}
        for ch in asl.get("channels") or []:
            if not isinstance(ch, dict):
                continue
            if ch.get("contact") not in contacts:
                out.append("modes.allstar channel %r: no contact %r" % (ch.get("id"), ch.get("contact")))
            if ch.get("server") in kinds and kinds[ch["server"]] != "allstar-net":
                out.append("modes.allstar channel %r: server %r is not an AllStarLink one (allstar-net)" % (ch.get("id"), ch["server"]))
    for d in cp.get("devices") or []:
        if isinstance(d, dict) and "server" in d and d["server"] not in servers:
            out.append("device %r: no server %r" % (d.get("id"), d["server"]))
    channel = (cp.get("settings") or {}).get("channel")
    if channel is not None and channel not in ids:
        out.append("settings.channel: no channel %r" % channel)
    zones = [z for z in cp.get("zones") or [] if isinstance(z, dict)]
    zids = [z.get("id") for z in zones]
    out += ["zones: id %r used twice" % z for z in sorted({z for z in zids if zids.count(z) > 1}, key=str)]
    for z in zones:
        chans = [c for c in z.get("channels") or []]
        for c in sorted({c for c in chans if chans.count(c) > 1}, key=str):
            out.append("zone %r: channel %r twice" % (z.get("id"), c))
        for c in chans:
            if c not in ids:
                out.append("zone %r: no channel %r" % (z.get("id"), c))
    zone = (cp.get("settings") or {}).get("zone")
    if zone is not None and zone not in zids:
        out.append("settings.zone: no zone %r" % zone)
    return out


def strict(name):
    # NaN, Infinity and -Infinity: Python takes them, JSON and the app do not
    raise ValueError("%s is not JSON" % name)


def main(paths):
    if not paths:
        sys.exit(__doc__)
    v, bad = validator(), 0
    for p in paths:
        try:
            cp = json.load(open(p, encoding="utf-8"), parse_constant=strict)
        except (OSError, ValueError) as e:
            print("%s: %s" % (p, e)); bad = 1; continue
        errs = ["%s: %s" % (".".join(str(x) for x in e.absolute_path) or "(top)", e.message) for e in v.iter_errors(cp)]
        errs += references(cp) if not errs else []
        for e in errs:
            print("%s: %s" % (p, e))
        if errs:
            bad = 1
        else:
            print("%s: good" % p)
    sys.exit(bad)


if __name__ == "__main__":
    main(sys.argv[1:])
