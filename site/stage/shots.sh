#!/bin/sh
# Take every picture on the site again, dark and light, into docs/img. The window
# draws itself to files and the terminal is a private one: nothing opens on screen.
# Needs build/gui/rb, unshare, magick, google-chrome and python's pyte.
#   site/stage/shots.sh [dark|light]
set -e
here=$(cd "$(dirname "$0")" && pwd)
img=$here/../../docs/img
work=$(mktemp -d /tmp/rb-shots.XXXXXX)
trap 'rm -rf "$work"' EXIT INT TERM
mkdir -p "$img" "$work/home"
chmod 755 "$work"
export HOME="$work/home" XDG_CONFIG_HOME="$work/home"
cd "$work"

term() {   # name, COLSxROWS, seconds, keys, rb's arguments
    quiet
    name=$1 at=$2 secs=$3 keys=$4; shift 4
    sh "$here/stage.sh" python3 "$here/capture.py" "$at" "$secs" "$keys" "$name.html" -- rb --tui --no-config "--theme=$theme" "$@"
    cols=${at%x*} rows=${at#*x}
    google-chrome-stable --headless=new --user-data-dir="$work/chrome" --disable-gpu --hide-scrollbars --force-device-scale-factor=2 \
        --window-size=$((cols * 9 + 32)),$((rows * 19 + 28)) --screenshot="$work/$name.png" "file://$work/$name.html" >/dev/null 2>&1
    magick "$name.png" -quality 88 -define webp:method=6 "$img/$name-$mode.webp"
}

quiet() {   # rb reads the whole machine's CPU: wait, up to five minutes, until nothing else uses much
    python3 - <<'PY'
import time
def read(): v = list(map(int, open("/proc/stat").readline().split()[1:9])); return sum(v), v[3] + v[4]
for _ in range(150):
    a = read(); time.sleep(2); b = read()
    if (b[1] - a[1]) / (b[0] - a[0]) > 0.75: break
else: raise SystemExit("the machine is busy; the pictures would show it")
PY
}

for mode in ${1:-dark light}; do
    quiet
    case $mode in dark) theme="Flexoki Dark" BG=100f0f FG=cecdc3 ;; *) theme="Flexoki Light" BG=fffcf0 FG=100f0f ;; esac
    export BG FG
    mkdir -p "$mode"
    sh "$here/stage.sh" rb --png "$mode" --size 1280 800 --samples 40 --demo --theme "$theme" >/dev/null
    sh "$here/stage.sh" rb --tray-panel --png "$mode" --samples 40 --demo --theme "$theme" >/dev/null
    for p in overview tree cpu window about processes ask several panel gallery fonts; do
        magick "$mode/rb-gui-$p.png" -quality 86 -define webp:method=6 "$img/window-$p-$mode.webp"
    done
    term term-main 120x36 9 ""
    term term-cpu 120x36 9 "1"
    term term-gpu 120x36 9 "4"
    term term-process 120x36 9 "6"
    term term-themes 150x36 9 "T"
done
# what a link to the site looks like elsewhere
magick "$img/window-overview-dark.webp" -resize 1200x -gravity north -crop 1200x630+0+0 +repage "$img/share.png"
ls -la "$img"
