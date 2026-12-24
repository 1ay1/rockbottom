#!/bin/sh
# Run a command where only the cast (cast.txt) exists: its own processes, network,
# hostname and users. rb then reads those for real, and no picture on the site
# shows anything of the machine it was taken on but its hardware.
#   site/stage/stage.sh COMMAND...
set -e
here=$(cd "$(dirname "$0")" && pwd)
if [ "$1" != --inside ]; then
    BIN=$(mktemp -d /tmp/rb-stage.XXXXXX)
    export BIN
    chmod 755 "$BIN"
    trap 'rm -rf "$BIN"' EXIT INT TERM
    cc -O1 -o "$BIN/actor" "$here/actor.c" -lm
    cut -d'|' -f2 "$here/cast.txt" | sort -u | while read -r name; do cp "$BIN/actor" "$BIN/$name"; done
    unshare --user --map-root-user --map-auto --pid --fork --kill-child --mount-proc --net --uts sh "$here/stage.sh" --inside "$@"
    exit $?
fi
shift
hostname desk
cat > "$BIN/passwd" <<'EOF'
root:x:0:0:root:/root:/bin/sh
http:x:33:33:Web:/srv/http:/usr/bin/nologin
postgres:x:88:88:PostgreSQL:/var/lib/postgres:/usr/bin/nologin
redis:x:977:977:Redis:/var/lib/redis:/usr/bin/nologin
sam:x:1000:1000:Sam:/home/sam:/bin/zsh
ana:x:1001:1001:Ana:/home/ana:/bin/zsh
EOF
mount --bind "$BIN/passwd" /etc/passwd
ip link set lo up
ip link add eth0 type veth peer name far
ip addr add 10.0.0.12/24 dev eth0
ip link set eth0 up
ip link set far up
CAST=$(cat "$here/cast.txt")
export CAST
PATH=$here/../../build/gui:$PATH
exec "$BIN/systemd" "$@"
