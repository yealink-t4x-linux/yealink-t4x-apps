#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""As CCTV's page saves: one camera's key changed in cameras.json, written beside it and renamed over.
    edit.py FILE N KEY VALUE      (N from 1, 0 for the file's own; VALUE as JSON if it is JSON, else a
                                   string, with @PICTURES@ for tests/pictures)
    edit.py FILE wait-scan N      wait up to 10 s for found.json beside it to have answered scan N"""
import json, os, sys, time

if sys.argv[2] == "wait-scan":
    found = os.path.join(os.path.dirname(sys.argv[1]), "found.json")
    for _ in range(50):
        try:
            if json.load(open(found)).get("scan") == int(sys.argv[3]):
                sys.exit(0)
        except (OSError, ValueError):
            pass
        time.sleep(0.2)
    sys.exit(1)

path, n, key, value = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
d = json.load(open(path))
value = value.replace("@PICTURES@", os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "pictures")))
try:
    value = json.loads(value)
except ValueError:
    pass
if n:
    d["cameras"][n - 1][key] = value
else:
    d[key] = value
open(path + ".new", "w").write(json.dumps(d, indent=2) + "\n")
os.rename(path + ".new", path)
