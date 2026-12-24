#!/usr/bin/env python3
"""What a monitor costs to run, measured the same way for each.

    tests/cost.py [SECONDS] NAME=COMMAND ...
    tests/cost.py 60 "rb=build/rb --tui" btop "htop=htop -d 10" "top=top -d 1"

Every command runs at once, each in a 120x30 terminal of its own, so they see
the same machine doing the same things. After a warm-up their CPU time is read
from the kernel's own clocks (exact, and counting threads that have ended),
with whatever helper processes they started; memory is as the kernel reports
it at the end. Give every tool the same refresh: htop's -d is in tenths of a
second, btop reads update_ms from its config.
"""
import fcntl, os, pty, select, signal, struct, sys, termios, time

WARM = 8.0
TICK = os.sysconf("SC_CLK_TCK")


def cpu_clock(pid):
    """Seconds of CPU the process has used, all its threads."""
    try:
        return time.clock_gettime((~pid << 3) | 2)
    except OSError:
        return 0.0


def children(pid):
    found = []
    try:
        for task in os.listdir(f"/proc/{pid}/task"):
            for kid in open(f"/proc/{pid}/task/{task}/children").read().split():
                found += [int(kid)] + children(int(kid))
    except OSError:
        pass
    return found


def reaped(pid):
    """CPU of children that have ended and been waited for."""
    fields = open(f"/proc/{pid}/stat").read().rsplit(")", 1)[1].split()
    return (int(fields[13]) + int(fields[14])) / TICK


def memory(pid):
    """Resident kB: all of it, and the part that is the process's own data."""
    got = {}
    for line in open(f"/proc/{pid}/status"):
        key, _, rest = line.partition(":")
        if key in ("VmRSS", "RssAnon"):
            got[key] = int(rest.split()[0])
    return got.get("VmRSS", 0), got.get("RssAnon", 0)


def main():
    args = sys.argv[1:]
    seconds = 30.0
    if args and args[0].replace(".", "", 1).isdigit():
        seconds = float(args.pop(0))
    if not args:
        sys.exit(__doc__)
    runs = []
    for arg in args:
        name, _, command = arg.partition("=")
        command = command or name
        pid, fd = pty.fork()
        if pid == 0:
            os.environ.update(TERM="xterm-256color", COLORTERM="truecolor")
            os.execvp("sh", ["sh", "-c", "exec " + command])
        fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 30, 120, 0, 0))
        os.set_blocking(fd, False)
        runs.append({"name": name.split()[0], "pid": pid, "fd": fd, "out": 0})

    def pump(span):
        until = time.time() + span
        while (left := until - time.time()) > 0:
            ready, _, _ = select.select([r["fd"] for r in runs], [], [], left)
            for r in runs:
                if r["fd"] in ready:
                    try:
                        data = os.read(r["fd"], 1 << 20)
                        r["out"] += len(data)
                        if b"\x1b[c" in data:  # asked what terminal this is
                            os.write(r["fd"], b"\x1b[?62;22c")
                    except OSError:
                        pass

    def mark():
        return [(time.time(), cpu_clock(r["pid"]), reaped(r["pid"]) + sum(cpu_clock(k) for k in children(r["pid"])), r["out"]) for r in runs]

    pump(WARM)
    before = mark()
    pump(seconds)
    after = mark()
    print(f"{'':10}{'CPU':>8}{'with helpers':>14}{'memory':>9}{'its own':>9}{'output':>10}")
    for r, a, b in zip(runs, before, after):
        span = b[0] - a[0]
        own = (b[1] - a[1]) / span * 100
        helpers = (b[2] - a[2]) / span * 100
        rss, anon = memory(r["pid"])
        print(f"{r['name']:10}{own:7.2f}%{own + helpers:13.2f}%{rss / 1024:8.1f}M{anon / 1024:8.1f}M{(b[3] - a[3]) / span / 1024:8.1f}K/s")
    print(f"\nCPU is of one core, over {seconds:.0f} s; {len([p for p in os.listdir('/proc') if p.isdigit()])} processes on the machine.")
    for r in runs:
        for pid in children(r["pid"]) + [r["pid"]]:
            try:
                os.kill(pid, signal.SIGTERM)
            except OSError:
                pass


if __name__ == "__main__":
    main()
