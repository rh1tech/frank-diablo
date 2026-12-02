#!/usr/bin/env python3
#
# frank-diablo — a run's report: the log of tools/play.py and its media
# folder (record / snap steps, flicker checks) as one HTML page: per scene
# the FPS of its window, the HDMI video, the HDMI and exact screenshots.
#   tools/report.py LOG MEDIA_DIR [OUT.html]     (default MEDIA_DIR/index.html)
# The page refers to the media by name, next to it.
#
# SPDX-License-Identifier: GPL-3.0-or-later
import html, os, re, sys

log, media = sys.argv[1], sys.argv[2]
out = sys.argv[3] if len(sys.argv) > 3 else os.path.join(media, "index.html")
text = open(log, errors="replace").read()

# scenes in the order they were recorded; each one's FPS is the first full
# window ("PERF n frames: ...") printed after its record step
scenes, order = {}, []
lines = text.splitlines()
for i, line in enumerate(lines):
    m = re.search(r"\] record (\S+) (\d+)", line)
    if not m:
        continue
    name = m.group(1)
    # the window: the first "perf" command after the record step, and the
    # first full PERF line after that (the answer can lag a step)
    fps = flick = None
    start = None
    for j in range(i + 1, min(i + 80, len(lines))):
        if re.search(r"\] perf$", lines[j]):
            start = j
            break
    for later in lines[start + 1:start + 40] if start else []:
        p = re.search(r"PERF (\d+) frames: (\d+) us/frame \(([\d.]+) fps\).*worst (\d+) us", later)
        if p and fps is None and int(p.group(1)) > 30:
            fps = (float(p.group(3)), int(p.group(4)) // 1000)
        f = re.search(r"FLICK (\d+) of (\d+) frames", later)
        if f and fps is not None:
            flick = (int(f.group(1)), int(f.group(2)))
            break
    scenes[name] = {"fps": fps, "flick": flick}
    order.append(name)
flicker = re.findall(r"FLICKER (\d+) of (\d+) frames", text)

rows = []
for name in order:
    s = scenes[name]
    fps = "%.1f fps (worst frame %d ms)" % s["fps"] if s["fps"] else "–"
    if s.get("flick"):
        fps += "; flicker: %d of %d frames" % s["flick"]
    parts = ['<section><h2>%s</h2><p class="fps">%s</p><div class="media">' % (html.escape(name), fps)]
    if os.path.exists(os.path.join(media, name + ".mp4")):
        parts.append('<video controls preload="metadata" src="%s.mp4"></video>' % name)
    for suffix, label in (("_hdmi.png", "HDMI"), ("_exact.png", "exact frame")):
        if os.path.exists(os.path.join(media, name + suffix)):
            parts.append('<figure><img src="%s%s" alt="%s %s"><figcaption>%s</figcaption></figure>'
                         % (name, suffix, name, label, label))
    parts.append("</div></section>")
    rows.append("".join(parts))

summary = "".join("<li>%s of %s frames differed from the still picture</li>" % f for f in flicker) or "<li>none run</li>"
page = """<!doctype html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>frank-diablo run</title>
<style>
:root { --bg: #fafaf7; --fg: #1d1d1b; --muted: #6b6b66; --card: #ffffff; --line: #e3e2dc; --accent: #9b2c1f; }
@media (prefers-color-scheme: dark) { :root:not([data-theme="light"]) { --bg: #161614; --fg: #ecebe6; --muted: #a3a29b; --card: #20201d; --line: #33322e; --accent: #e0705f; } }
:root[data-theme="dark"] { --bg: #161614; --fg: #ecebe6; --muted: #a3a29b; --card: #20201d; --line: #33322e; --accent: #e0705f; }
body { margin: 0; background: var(--bg); color: var(--fg); font: 15px/1.5 system-ui, sans-serif; }
main { max-width: 1100px; margin: 0 auto; padding: 24px 16px 64px; }
h1 { font-size: 22px; margin: 0 0 4px; } h2 { font-size: 17px; margin: 0 0 4px; }
.sub { color: var(--muted); margin: 0 0 20px; }
section { background: var(--card); border: 1px solid var(--line); border-radius: 10px; padding: 16px; margin: 14px 0; }
.fps { color: var(--accent); font-weight: 600; margin: 0 0 10px; }
.media { display: grid; grid-template-columns: repeat(auto-fit, minmax(280px, 1fr)); gap: 12px; }
video, img { width: 100%%; height: auto; border-radius: 6px; background: #000; display: block; }
figure { margin: 0; } figcaption { color: var(--muted); font-size: 13px; margin-top: 4px; }
</style></head><body><main>
<h1>frank-diablo run</h1>
<p class="sub">%s — %d scenes. Videos and HDMI screenshots are from the capture card; the exact frames are the board's own 8-bit frame.</p>
<section><h2>Flicker checks (game paused)</h2><ul>%s</ul></section>
%s
</main></body></html>""" % (html.escape(os.path.basename(log)), len(order), summary, "\n".join(rows))
open(out, "w").write(page)
print(out)
