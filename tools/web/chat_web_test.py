#!/usr/bin/env python3
"""The voice chat in real browsers: macro_relay (UDP + ws://), tools/web/serve_https.py in front, and two headless
Chrome tabs of zig-out/web/voice_chat.html with Chrome's fake microphone (a beep). Both join room "lobby" through
the relay; tab B types "hi". Passes when tab A shows tab B joining and its message, and the relay forwarded voice.

    python3 tools/web/chat_web_test.py zig-out/web zig-out/bin/macro_relay

Needs Chrome and `pip install websocket-client`. Prints `chat-web:` metric lines; exit 1 on failure.
"""
import argparse, json, os, re, shutil, socket, subprocess, sys, tempfile, time, urllib.request
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import browserfind, minews as websocket  # (stdlib-only: no pip install)
from proctree import kill_tree


def find_chrome():
    """Chrome, else Chromium / Edge / Brave (browserfind.py: PATH and the usual install folders, Windows included)."""
    return browserfind.find_chromium() or "google-chrome"


def profile_dir():
    """A fresh browser profile under the home folder: Snap's Chromium cannot read /tmp."""
    # Snap's Chromium can't use /tmp or hidden folders in the home folder (~/.cache: SingletonLock "Permission
    # denied"); its own ~/snap/chromium/common is always writable for it.
    snap = os.path.join(os.path.expanduser("~"), "snap", "chromium")
    base = os.path.join(snap, "common", "macro-browser-profiles") if os.path.isdir(snap) else \
        os.path.join(os.path.expanduser("~"), ".cache", "macro-browser-profiles")
    os.makedirs(base, exist_ok=True)
    return tempfile.mkdtemp(dir=base)

HERE = os.path.dirname(os.path.abspath(__file__))


def scrub(text):
    """CI publishes this output: no machine addresses."""
    return re.sub(r"\[[0-9a-fA-F:.]+\](:\d+)?|\b\d{1,3}(\.\d{1,3}){3}(:\d+)?|\b[0-9a-fA-F]{1,4}(:[0-9a-fA-F]{0,4}){3,7}(%\w+)?", "<addr>", text)


def free_port(kind=socket.SOCK_STREAM):
    s = socket.socket(socket.AF_INET, kind)
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


class Tab:
    def __init__(self, ws_url, name):
        self.ws, self.name, self.id, self.lines = websocket.create_connection(ws_url, max_size=None), name, 0, []

    def _take(self, m):
        if m.get("method") == "Runtime.consoleAPICalled":
            self.lines.append(" ".join(str(a.get("value", a.get("description", ""))) for a in m["params"]["args"]))
        elif m.get("method") == "Runtime.exceptionThrown":
            d = m["params"]["exceptionDetails"]
            self.lines.append("[exception] " + d.get("exception", {}).get("description", d["text"]))

    def call(self, method, params=None):
        self.id += 1
        self.ws.settimeout(60)
        self.ws.send(json.dumps({"id": self.id, "method": method, "params": params or {}}))
        while True:
            m = json.loads(self.ws.recv())
            self._take(m)
            if m.get("id") == self.id:
                return m

    def pump(self, seconds):
        end = time.time() + seconds
        self.ws.settimeout(0.1)
        while time.time() < end:
            try:
                self._take(json.loads(self.ws.recv()))
            except Exception:
                pass

    def key(self, code, keyname, vk, text=None):
        p = {"type": "keyDown", "code": code, "key": keyname, "windowsVirtualKeyCode": vk}
        if text:
            p["text"] = text
        self.call("Input.dispatchKeyEvent", p)
        self.call("Input.dispatchKeyEvent", {"type": "keyUp", "code": code, "key": keyname, "windowsVirtualKeyCode": vk})
        self.pump(0.15)

    def shift_tab(self, n=1):
        shift = {"code": "ShiftLeft", "key": "Shift", "windowsVirtualKeyCode": 16, "modifiers": 8}
        self.call("Input.dispatchKeyEvent", dict(shift, type="rawKeyDown"))
        for _ in range(n):
            for kind in ("rawKeyDown", "keyUp"):
                self.call("Input.dispatchKeyEvent", {"type": kind, "code": "Tab", "key": "Tab", "windowsVirtualKeyCode": 9, "modifiers": 8})
            self.pump(0.15)
        self.call("Input.dispatchKeyEvent", dict(shift, type="keyUp", modifiers=0))
        self.pump(0.15)

    def tab(self, n=1):
        for _ in range(n):
            self.key("Tab", "Tab", 9)

    def type(self, s):
        for ch in s:
            self.key("Key" + ch.upper(), ch, ord(ch.upper()), ch)

    def wait_until(self, test, seconds):
        end = time.time() + seconds
        while time.time() < end:
            if any(test(l) for l in self.lines):
                return True
            self.pump(0.3)
        return False

    def wait_for(self, needle, seconds):
        end = time.time() + seconds
        while time.time() < end:
            if any(needle in l for l in self.lines):
                return True
            self.pump(0.3)
        return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("web"), ap.add_argument("relay")
    ap.add_argument("--chrome", default=find_chrome())
    ap.add_argument("--seconds", type=float, default=90)
    ap.add_argument("--same-browser", action="store_true", help="both pages as tabs of one Chrome: A sits in the background "
                    "(checks runInBackground: a hidden tab gets no animation frames)")
    args = ap.parse_args()
    udp, wsp, http = free_port(socket.SOCK_DGRAM), free_port(), free_port()
    procs, profile = [], profile_dir()
    relay_log = tempfile.TemporaryFile(mode="w+")
    ok = False
    try:
        procs.append(subprocess.Popen([args.relay, "--port", str(udp), "--ws-port", str(wsp), "--stats", "2"], stdout=relay_log, stderr=subprocess.STDOUT))
        procs.append(subprocess.Popen([sys.executable, os.path.join(HERE, "serve_https.py"), args.web, "--plain", "--port", str(http), "--backend", f"127.0.0.1:{wsp}"],
                                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        # one Chrome per page: a background tab gets no animation frames, so its engine would stand still
        url = f"http://127.0.0.1:{http}/voice_chat.html" + (f"?renderer={os.environ['CHAT_RENDERER']}" if os.environ.get("CHAT_RENDERER") else "")
        tabs = []
        shared = None
        for name in ("A", "B"):
            if args.same_browser and shared:
                req = urllib.request.Request(f"http://127.0.0.1:{shared}/json/new?about:blank", method="PUT")
                t = Tab(json.load(urllib.request.urlopen(req))["webSocketDebuggerUrl"], name)
                t.call("Runtime.enable"), t.call("Page.enable"), t.call("Page.navigate", {"url": url})
                t.call("Page.bringToFront")
                tabs.append(t)
                continue
            dbg, prof = free_port(), tempfile.mkdtemp(dir=profile)
            shared = dbg
            procs.append(subprocess.Popen(stdin=subprocess.DEVNULL, args=[args.chrome, "--headless=new", f"--remote-debugging-port={dbg}", f"--user-data-dir={prof}", "--no-sandbox",
                                           "--use-fake-ui-for-media-stream", "--use-fake-device-for-media-stream", "--autoplay-policy=no-user-gesture-required",
                                           "--enable-unsafe-webgpu", "--use-webgpu-adapter=swiftshader", "--use-angle=swiftshader", "--window-size=1280,720", "about:blank"],
                                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
            pages = None
            for _ in range(100):
                try:
                    pages = [p for p in json.load(urllib.request.urlopen(f"http://127.0.0.1:{dbg}/json")) if p["type"] == "page"]
                    if pages:
                        break
                except Exception:
                    pass
                time.sleep(0.2)
            t = Tab(pages[0]["webSocketDebuggerUrl"], name)
            t.call("Runtime.enable"), t.call("Page.enable"), t.call("Page.navigate", {"url": url})
            tabs.append(t)
        a, b = tabs
        ready = all(t.wait_for("[Chat] ready", 60) for t in tabs)
        print(f"chat-web: pages ready {int(ready)}", flush=True)
        if ready:
            b.tab(1), b.type("b")      # name "player" -> "playerb"
            for t in tabs:
                if args.same_browser:
                    t.call("Page.bringToFront")
                t.tab(5 if t is a else 4), t.key("Enter", "Enter", 13)  # Join (name, room, key, server, Join)
            if args.same_browser: # from here on A is a background tab
                b.call("Page.bringToFront")
                hidden = a.call("Runtime.evaluate", {"expression": "document.hidden", "returnByValue": True})["result"].get("result", {}).get("value")
                print(f"chat-web: tab A hidden {hidden}", flush=True)
            joined = a.wait_for("[Chat] joined lobby", 30) and b.wait_for("[Chat] joined lobby", 30)
            # (any other member: the typed name "playerb" depends on one keystroke landing, which headless Chrome
            # very occasionally drops - the network is what this checks)
            saw = a.wait_until(lambda l: l.endswith(" is here") or (l.endswith(" joined") and "joined lobby" not in l), 30)
            # the message box, counted from the end of the focus order (it wraps): from Join, back over server, key,
            # room and name, then Send, then the box - 6 x Shift+Tab, whatever member buttons joining added in between
            # (counting forwards, those made the count differ between machines: Windows Edge missed the box)
            b.shift_tab(6), b.type("hi"), b.key("Enter", "Enter", 13)
            text = a.wait_for(": hi", 30)
            if not text: # (the older forward count, as a second try)
                b.tab(4), b.type("hi"), b.key("Enter", "Enter", 13)
                text = a.wait_for(": hi", 20)
            for t in tabs:
                t.pump(4)
            relay_log.seek(0)
            stats = [l for l in relay_log.read().splitlines() if "relayed" in l]
            relayed = 0
            if stats:
                try:
                    relayed = int(stats[-1].split("relayed ")[1].split(" ")[0])
                except (IndexError, ValueError):
                    pass
            mic = any("microphone" in l and "starting" in l for l in a.lines)
            drew = "WebGPU" if any("drawing with WebGPU" in l for l in a.lines) else "WebGL2" if any("drawing with WebGL2" in l for l in a.lines) else "?"
            print(f"chat-web: renderer {drew}", flush=True)
            print(f"chat-web: joined {int(joined)}, A saw B join {int(saw)}, A got B's text {int(text)}, mic {int(mic)}, relay forwarded {relayed} messages", flush=True)
            ok = joined and saw and text and relayed > 20
        if not ok:
            for t in tabs:
                print(f"--- tab {t.name} console (last 30)")
                print(scrub("\n".join(t.lines[-30:])))
            relay_log.seek(0)
            print("--- relay\n" + scrub(relay_log.read()[-2000:]))
    finally:
        for p in procs: # (whole trees: on Windows a browser's helpers outlive terminate and hold the job's pipes)
            kill_tree(p, grace=15)
        shutil.rmtree(profile, ignore_errors=True)
    print("chat-web: " + ("PASS" if ok else "FAIL"), flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
