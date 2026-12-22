#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""feed-page.py SITE [stable|testing ROOT yes|no]: a small index.html for people, from SITE/index.json.
Apps are grouped by category as on the phone (issue 30): the fixed order, General for
an app without one, and no headings when there is only one group. With a channel the
page says which one it is and links to the other (tools/channels.sh): ROOT is the way
from SITE to the top of the published site ("" or "../"), and yes when there is a
Testing channel to link to. An app's website, when its manifest has one, is a link
under its description. Without, it is the page of a feed on its own, as
`make feed` writes it."""
import html
import json
import os
import sys

CATEGORIES = ["General", "Games", "Radio", "Tools", "Media"]

d = sys.argv[1]
channel = sys.argv[2] if len(sys.argv) > 2 else None
root = sys.argv[3] if len(sys.argv) > 3 else ""
has_testing = len(sys.argv) > 4 and sys.argv[4] == "yes"
with open(os.path.join(d, "index.json")) as f:
    feed = json.load(f)
shots = sorted(os.listdir(os.path.join(d, "screenshots")))


def category(a):
    c = a.get("category")
    return c if c in CATEGORIES else "General"


def entry(a, h):
    e = {k: html.escape(str(v)) for k, v in a.items()}
    pics = "".join(f'<img src="screenshots/{html.escape(s)}" width="400" alt="">'
                   for s in shots if s.startswith(a["id"] + "-"))
    site = a.get("website")
    site = (f'<p>Website: <a href="{e["website"]}">{e["website"]}</a></p>'
            if isinstance(site, str) and site.startswith(("https://", "http://")) else "")
    return (f'<{h}>{e["name"]} <small>{e["version"]}</small></{h}><p>{e["description"]}</p>{site}'
            f'<p><a href="{e["url"]}">{e["url"]}</a>, {a["size"]} bytes, SHA-256 <code>{e["sha256"]}</code></p>{pics}')


groups = [c for c in CATEGORIES if any(category(a) == c for a in feed["apps"])]
rows = []
for c in groups:
    if len(groups) > 1:
        rows.append(f"<h2>{c}</h2>")
    rows += [entry(a, "h3" if len(groups) > 1 else "h2") for a in feed["apps"] if category(a) == c]
if channel == "testing":
    title = "Apps for the open T48S firmware: Testing"
    about = (f"""<p>The <b>Testing</b> channel: new versions of apps, for people who want to try them before
everyone gets them. To use it, add the address of this page's <a href="index.json">index.json</a>
on the phone under Settings, Apps, Feeds. An app installed from this feed takes its updates from
this feed. The stable feed is <a href="{root}main/">here</a>.</p>""")
elif channel == "stable":
    title = "Apps for the open T48S firmware"
    about = (f"""<p>New versions are tried first in the <a href="{root}testing/">Testing</a> channel.</p>"""
             if has_testing else "")
else:
    title, about = "Apps for the open T48S firmware", ""
print(f"""<!doctype html><meta charset="utf-8"><title>T48 apps{": Testing" if channel == "testing" else ""}</title>
<style>body{{font-family:sans-serif;max-width:860px;margin:2em auto;padding:0 1em}}img{{margin:4px;border:1px solid #ccc}}code{{font-size:80%}}h2{{margin-top:1.6em;border-bottom:1px solid #ccc}}</style>
<h1>{html.escape(title)}</h1>
<p>The phone's app feed is <a href="index.json">index.json</a> at this address. Source:
<a href="https://github.com/yealink-t4x-linux/yealink-t4x-apps">yealink-t4x-linux/yealink-t4x-apps</a>. Updated {html.escape(feed["generated"])}.</p>
{about}
{"".join(rows)}""")
