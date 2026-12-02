#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""check-codeplug.py FILE...: check code plugs against the schemas in ../schema.

Needs the jsonschema package (4.18 or later). Checks what a schema can: types,
ranges, required keys. Then what it cannot: channel ids and numbers unique across
the file, and the servers and contacts channels refer to. Exit status 1 if any
file fails; 2 if jsonschema is missing or too old.

The app's word is final: it reads the file again, and a file this passes but the
app refuses changes nothing on the phone (schema/README.md)."""
import json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SCHEMA = os.path.join(HERE, "..", "schema")


def validator():
    try:
        from jsonschema import Draft202012Validator
        from referencing import Registry, Resource
        docs = [json.load(open(os.path.join(SCHEMA, n))) for n in ("codeplug-2.json", "dmr-1.json")]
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
    for d in cp.get("devices") or []:
        if isinstance(d, dict) and "server" in d and d["server"] not in servers:
            out.append("device %r: no server %r" % (d.get("id"), d["server"]))
    channel = (cp.get("settings") or {}).get("channel")
    if channel is not None and channel not in ids:
        out.append("settings.channel: no channel %r" % channel)
    return out


def main(paths):
    if not paths:
        sys.exit(__doc__)
    v, bad = validator(), 0
    for p in paths:
        try:
            cp = json.load(open(p, encoding="utf-8"))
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
