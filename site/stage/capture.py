#!/usr/bin/env python3
"""Run a program in a terminal of its own and draw its screen as HTML.

    capture.py COLSxROWS SECONDS KEYS OUT.html -- COMMAND...

KEYS are typed once it has settled, one every half second ("" for none). Needs
pyte. shots.sh turns the HTML into a picture.
"""
import fcntl, html, os, pty, select, struct, sys, termios, time
import pyte

size, seconds, keys, out = sys.argv[1:5]
command = sys.argv[sys.argv.index("--") + 1:]
cols, rows = map(int, size.split("x"))
BG, FG = os.environ.get("BG", "100f0f"), os.environ.get("FG", "cecdc3")

screen = pyte.Screen(cols, rows)
stream = pyte.ByteStream(screen)
pid, fd = pty.fork()
if pid == 0:
    os.environ.pop("NO_COLOR", None)
    os.environ.update(TERM="xterm-256color", COLORTERM="truecolor", LANG="C.UTF-8")
    os.execvp(command[0], command)
fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
start, typed = time.time(), 0
while time.time() - start < float(seconds):
    if typed < len(keys) and time.time() - start > float(seconds) * 0.6 + typed * 0.5:
        os.write(fd, {"\\": b"\r"}.get(keys[typed], keys[typed].encode()))
        typed += 1
    if select.select([fd], [], [], 0.05)[0]:
        try:
            stream.feed(os.read(fd, 1 << 16))
        except OSError:
            break
os.kill(pid, 15)

NAMED = dict(black="100f0f", red="d14d41", green="879a39", brown="d0a215", blue="4385be", magenta="ce5d97", cyan="3aa99f", white="cecdc3")
colour = lambda c, other: other if c == "default" else NAMED.get(c, c)
# what the font may lack comes from another, of another width: hold it to its cell
cell = lambda ch: f"<i>{html.escape(ch)}</i>" if ord(ch) > 0x2000 else html.escape(ch)
lines = []
for y in range(rows):
    line, run, style = "", "", None
    for x in range(cols):
        c = screen.buffer[y][x]
        fg, bg = colour(c.fg, FG), colour(c.bg, BG)
        if c.reverse:
            fg, bg = bg, fg
        now = f"color:#{fg}" + (f";background:#{bg}" if bg != BG else "") + (";font-weight:700" if c.bold else "") + (";font-style:italic" if c.italics else "")
        if now != style:
            line += f'<span style="{style}">{run}</span>' if run else ""
            run, style = "", now
        run += "".join(map(cell, c.data))
    lines.append(line + f'<span style="{style}">{run}</span>')
open(out, "w").write(f"""<!doctype html><meta charset="utf-8"><style>
body {{ margin: 0; background: #{BG}; }}
pre {{ margin: 0; padding: 14px 16px; font: 15px/19px "JetBrains Mono", "DejaVu Sans Mono", monospace; font-variant-ligatures: none; width: max-content; }}
span {{ display: inline-block; height: 19px; vertical-align: top; white-space: pre; }}
i {{ display: inline-block; width: 9px; height: 19px; vertical-align: top; overflow: hidden; font-style: normal; }}
</style><pre>""" + "\n".join(lines) + "</pre>")
