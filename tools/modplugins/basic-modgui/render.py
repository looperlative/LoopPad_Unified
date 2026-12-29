#!/usr/bin/env python3
"""Take the plugin browser pictures for the basic pedal UIs, into art/.

    render.py <looppad-host> [slug...]

Each pedal is drawn by mod-ui's own modgui.js and stylesheets in a headless
Chromium, so the picture is what the pedalboard shows. The plugin's ports are
read from a running LoopPad that has the plugin installed (only read: nothing on
it is changed). Needs Python Playwright, Pillow and a built mod-ui tree.

Only needed after changing spec.json or apply.py; the build uses what is in art/.
"""

import glob
import io
import json
import mimetypes
import os
import re
import sys
import urllib.parse
import urllib.request

from PIL import Image
from playwright.sync_api import sync_playwright

import apply

ROOT = os.path.abspath(os.path.join(apply.HERE, "..", "..", ".."))
MARGIN = 20             # room for the jacks, which stick out of the pedal
THUMBNAIL = (64, 64)

PAGE = """<!DOCTYPE html><html><head><meta charset="utf-8">
%s
<style>body { background: transparent; overflow: visible }
#pedalboard-dashboard { background: transparent; left: 60px; position: absolute; top: 60px }
#pedalboard-dashboard > .mod-pedal > div:first-child { box-shadow: none !important }</style>
%s
<script>var desktop = null, SAMPLERATE = 48000, VERSION = 'render', isSDK = false</script>
<script src="/js/common.js"></script><script src="/js/modgui.js"></script></head>
<body><div id="pedalboard"><div id="pedalboard-dashboard"></div></div></body></html>""" % (
    "\n".join('<link rel="stylesheet" href="/%s">' % c for c in (
        "css/bootstrap.min.css", "css/main.css", "css/dashboard.css", "css/fonts.css",
        "css/pedals.css", "resources/pedals/default.css")),
    "\n".join('<script src="/js/lib/%s"></script>' % j for j in (
        "jquery-1.9.1.min.js", "jquery-ui-1.10.1.custom.min.js",
        "jquery.ui.touch-punch.min.js", "mustache.js", "jquery.svg.js",
        "sprintf-0.6.js", "jquery.mousewheel.min.js")))

DRAW = """effect => new Promise(done => {
    $('#pedalboard-dashboard').empty();
    window.changes = [];
    window.gui = new GUI(effect, {change: (s, v) => window.changes.push([s, v]), click: () => {}});
    window.gui.render(null, icon => {
        $('#pedalboard-dashboard').append(icon);
        window.gui.setPortWidgetsValue(':bypass', 0, null, true);
        setTimeout(() => document.fonts.ready.then(done), 60);
    });
})"""


def html_dir():
    hits = sorted(glob.glob(os.path.join(
        ROOT, "Buildroot", "build", "output", "build", "mod-ui-*", "html")))
    if not hits:
        raise SystemExit("no built mod-ui found - build the image first")
    return hits[0]


def fetch(host, uri):
    url = "http://%s:8888/effect/get?uri=%s" % (host, urllib.parse.quote(uri, safe=""))
    with urllib.request.urlopen(url, timeout=20) as reply:
        effect = json.load(reply)
    # What mod-ui will report once the generated bundle is installed.
    plugin = SPEC[uri]
    effect["gui"].update(iconTemplate="icon", stylesheet="css", settingsTemplate="",
                         javascript="", brand=plugin["brand"], label=plugin["name"])
    effect.setdefault("renderedVersion", "1")
    return effect


def serve(route):
    url = urllib.parse.urlparse(route.request.url)
    query = urllib.parse.parse_qs(url.query)
    if url.path == "/":
        return route.fulfill(body=PAGE, content_type="text/html")
    if url.path.startswith("/effect/file/"):
        make = apply.icon if url.path.endswith("iconTemplate") else apply.stylesheet
        return route.fulfill(body=make(SPEC[query["uri"][0]]),
                             content_type="text/plain; charset=UTF-8")
    path = os.path.join(HTML, urllib.parse.unquote(url.path).lstrip("/"))
    if not os.path.isfile(path):
        return route.fulfill(status=404, body="")
    with open(path, "rb") as fh:
        route.fulfill(body=fh.read(),
                      content_type=mimetypes.guess_type(path)[0] or "application/octet-stream")


def open_page(playwright):
    browser = playwright.chromium.launch()
    page = browser.new_page(viewport={"width": 1400, "height": 1000})
    page.route("**/*", serve)
    page.on("pageerror", lambda e: print("page error:", e))
    page.goto("http://looppad.invalid/")
    return browser, page


SPEC = json.loads(apply.read(os.path.join(apply.HERE, "spec.json")))
HTML = html_dir()


def main(argv):
    if len(argv) < 2:
        raise SystemExit(__doc__.strip())
    host, only = argv[1], set(argv[2:])
    art = os.path.join(apply.HERE, "art")
    os.makedirs(art, exist_ok=True)
    count = 0
    with sync_playwright() as playwright:
        browser, page = open_page(playwright)
        for uri, plugin in SPEC.items():
            slug = plugin["slug"]
            if only and slug not in only:
                continue
            page.evaluate(DRAW, fetch(host, uri))
            box = page.locator(
                               "#pedalboard-dashboard > .mod-pedal > .mod-pedal").bounding_box()
            shot = Image.open(io.BytesIO(page.screenshot(omit_background=True, clip={
                "x": box["x"] - MARGIN, "y": box["y"],
                "width": box["width"] + 2 * MARGIN, "height": box["height"]})))
            thumb = shot.copy()
            thumb.thumbnail(THUMBNAIL, Image.LANCZOS)
            thumb.save(os.path.join(art, "thumbnail-%s.png" % slug), optimize=True)
            shot.save(os.path.join(art, "screenshot-%s.png" % slug), optimize=True)
            count += 1
        browser.close()
    print("rendered %d pedals into %s" % (count, art))


if __name__ == "__main__":
    main(sys.argv)
