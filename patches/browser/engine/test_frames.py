#!/usr/bin/env python3
"""Run the browser worker as the recovery does and count frames. usage: test_frames.py <worker>
Software rendering on a server: this checks the engine and its frame clock, not the phone's GPU."""
import http.server, mmap, os, socket, struct, subprocess, sys, threading, time

MAGIC, OPEN, DOWN, MOVE, UP, ACK, FRAME = 0x41525032, 1, 6, 7, 8, 10, 32
SIZE = 720 * 1400 * 4
ANIM = b"""<!doctype html><meta name=viewport content="width=device-width"><body style="margin:0;background:#fff">
<div id=b style="width:80px;height:80px;background:red;will-change:transform"></div><script>
let n=0;(function f(){b.style.transform=`translateX(${n++%250}px)`;requestAnimationFrame(f)})()</script>"""
LONG = b"""<!doctype html><meta name=viewport content="width=device-width"><body>""" + b"".join(
    b"<h2>Section %d</h2><p>%s</p>" % (i, b"Some text to scroll past. " * 20) for i in range(200))


class Page(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = LONG if "long" in self.path else ANIM
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *a): pass


def msg(kind, seq=0, x=0, y=0, value=0, text=b""):
    return struct.pack("<IIIiiI2048s", MAGIC, kind, seq, x, y, value, text)


server = http.server.ThreadingHTTPServer(("127.0.0.1", 8123), Page)
threading.Thread(target=server.serve_forever, daemon=True).start()
fd = os.memfd_create("frames")
os.ftruncate(fd, SIZE * 2)
pixels = mmap.mmap(fd, SIZE * 2)
ours, theirs = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
a, b = os.dup2(fd, 50), os.dup2(theirs.fileno(), 51)
proc = subprocess.Popen([sys.executable, "-c",
                        "import os,sys;os.dup2(50,3);os.dup2(51,4);os.execv(sys.argv[1],[sys.argv[1],'--isolated-ipc-v1'])",
                        sys.argv[1]], pass_fds=(50, 51))
theirs.close(); os.close(51)
ours.settimeout(0.005)
last = 0


def pump(seconds, each=None):
    """Acknowledge frames for a while. Returns the times they arrived."""
    global last
    times, end = [], time.time() + seconds
    while time.time() < end:
        if each: each()
        try:
            m = ours.recv(4096)
        except TimeoutError:
            if proc.poll() is not None: sys.exit(f"::error::the worker stopped ({proc.returncode})")
            continue
        if not m: sys.exit("::error::the worker closed the channel")
        _, kind, seq, *_ = struct.unpack("<IIIiiI", m[:24])
        if kind == FRAME:
            last = seq
            times.append(time.time())
            ours.send(msg(ACK, seq))
    return times


def rate(t): return (len(t) - 1) / (t[-1] - t[0]) if len(t) > 2 else 0


pump(5)
ours.send(msg(OPEN, text=b"http://127.0.0.1:8123/anim"))
pump(4)
anim = pump(8)
slot = last % 2 * SIZE
frame = pixels[slot:slot + SIZE]
red = frame.count(b"\x00\x00\xff\xff")
ours.send(msg(OPEN, text=b"http://127.0.0.1:8123/long"))
pump(4)
state = {"t": 0.0, "y": 600, "down": False}


def drag():
    if time.time() - state["t"] < 1 / 120: return
    state["t"] = time.time()
    if not state["down"]:
        state.update(down=True, y=600); ours.send(msg(DOWN, x=180, y=600)); return
    state["y"] -= 6
    if state["y"] < 100: ours.send(msg(UP, x=180, y=state["y"])); state["down"] = False
    else: ours.send(msg(MOVE, x=180, y=state["y"]))


scroll = pump(8, drag)
proc.kill()
text = f"animation {rate(anim):.1f} fps, scrolling {rate(scroll):.1f} fps, red pixels {red}"
print(text)
if "GITHUB_STEP_SUMMARY" in os.environ:
    open(os.environ["GITHUB_STEP_SUMMARY"], "a").write(f"- Frame test (software rendering): {text}\n")
if red < 10000: sys.exit("::error::the page was not drawn")
if rate(anim) < 65: print("::warning::animation is not above 60 fps")
if len(scroll) < 20: sys.exit("::error::scrolling produced no frames")
