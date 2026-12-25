#!/usr/bin/env python3
"""Runs a game's web build (zig-out/web/index.html) in headless Chrome, starts the race with Enter, holds W, and saves
the canvas. Prints the page's console.

    python3 tools/web/run_game_web.py ../TurboRacers/zig-out/web --query "seed=7&renderer=webgpu" --out shot.png

Chrome draws WebGPU on SwiftShader (CPU) here. Needs `pip install websocket-client`.
"""
import argparse, os, base64, functools, http.server, json, shutil, socketserver, subprocess, sys, tempfile, threading, time, urllib.request
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import browserfind, minews as websocket  # (stdlib-only: no pip install)
from proctree import kill_tree
import os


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

CAPTURE = """(async () => {
  const c = document.querySelector('canvas');
  let img;
  if (typeof MacroWebGpu !== 'undefined' && MacroWebGpu.device && c.getContext('webgpu')) img = await MacroWebGpu.capture();
  if (!img) return 'webgl'; // WebGL canvases read back blank outside their frame: the caller takes a page screenshot
  const o = document.createElement('canvas'); o.width = img.width; o.height = img.height;
  o.getContext('2d').putImageData(img, 0, 0);
  return o.toDataURL('image/png');
})()"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("folder")
    ap.add_argument("--query", default="seed=7")
    ap.add_argument("--out", default="game_web.png")
    ap.add_argument("--seconds", type=float, default=25)
    ap.add_argument("--eval", help="JavaScript expression to evaluate (awaited) at the end and print")
    ap.add_argument("--overlay", action="store_true", help="press Ctrl+Shift+O (frame-time overlay) before the capture")
    ap.add_argument("--chrome", default=find_chrome())
    args = ap.parse_args()

    handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=args.folder)
    handler.log_message = lambda *a: None
    server = socketserver.TCPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{server.server_address[1]}/index.html?{args.query}"
    port, profile = 9341, profile_dir()
    chrome = subprocess.Popen(stdin=subprocess.DEVNULL, args=[args.chrome, "--headless=new", f"--remote-debugging-port={port}", f"--user-data-dir={profile}", "--no-sandbox",
                               "--enable-unsafe-webgpu", "--use-webgpu-adapter=swiftshader", "--enable-features=Vulkan",
                               "--use-angle=swiftshader", "--window-size=960,540", "--autoplay-policy=no-user-gesture-required", "about:blank"],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(100):
            try:
                tabs = json.load(urllib.request.urlopen(f"http://127.0.0.1:{port}/json")); break
            except Exception: time.sleep(0.2)
        ws = websocket.create_connection([t for t in tabs if t["type"] == "page"][0]["webSocketDebuggerUrl"], max_size=None)
        ids = [0]

        def show(m):
            if m.get("method") == "Runtime.consoleAPICalled":
                print(" ".join(str(a.get("value", a.get("description", ""))) for a in m["params"]["args"]), flush=True)
            elif m.get("method") == "Runtime.exceptionThrown":
                d = m["params"]["exceptionDetails"]; print("[exception]", d.get("exception", {}).get("description", d["text"]), flush=True)

        def call(method, params=None):
            ids[0] += 1; i = ids[0]
            ws.send(json.dumps({"id": i, "method": method, "params": params or {}}))
            while True:
                m = json.loads(ws.recv()); show(m)
                if m.get("id") == i: return m

        def key(kind, code, keyname, vk):
            call("Input.dispatchKeyEvent", {"type": kind, "code": code, "key": keyname, "windowsVirtualKeyCode": vk})

        def pump(seconds):
            end = time.time() + seconds
            ws.settimeout(0.2)
            while time.time() < end:
                try: show(json.loads(ws.recv()))
                except Exception: pass
            ws.settimeout(60)

        call("Runtime.enable"); call("Page.enable")
        call("Page.navigate", {"url": url})
        pump(args.seconds * 0.4)
        for _ in range(2):
            key("keyDown", "Enter", "Enter", 13); key("keyUp", "Enter", "Enter", 13); pump(1.5)
        key("keyDown", "KeyW", "w", 87); pump(args.seconds * 0.3); key("keyUp", "KeyW", "w", 87)
        if args.overlay:
            call("Input.dispatchKeyEvent", {"type": "rawKeyDown", "code": "ControlLeft", "key": "Control", "windowsVirtualKeyCode": 17, "modifiers": 2})
            call("Input.dispatchKeyEvent", {"type": "rawKeyDown", "code": "ShiftLeft", "key": "Shift", "windowsVirtualKeyCode": 16, "modifiers": 10})
            call("Input.dispatchKeyEvent", {"type": "rawKeyDown", "code": "KeyO", "key": "O", "windowsVirtualKeyCode": 79, "modifiers": 10})
            call("Input.dispatchKeyEvent", {"type": "keyUp", "code": "KeyO", "key": "O", "windowsVirtualKeyCode": 79, "modifiers": 10})
            call("Input.dispatchKeyEvent", {"type": "keyUp", "code": "ShiftLeft", "key": "Shift", "windowsVirtualKeyCode": 16})
            call("Input.dispatchKeyEvent", {"type": "keyUp", "code": "ControlLeft", "key": "Control", "windowsVirtualKeyCode": 17})
            pump(6)
        pump(1)
        if args.eval:
            print("eval:", call("Runtime.evaluate", {"expression": args.eval, "awaitPromise": True, "returnByValue": True})["result"].get("result", {}).get("value"))
        r = call("Runtime.evaluate", {"expression": CAPTURE, "awaitPromise": True})
        data = r.get("result", {}).get("result", {}).get("value", "")
        if data == "webgl":
            data = "data:image/png;base64," + call("Page.captureScreenshot", {"format": "png"})["result"]["data"]
        if data.startswith("data:image/png;base64,"):
            open(args.out, "wb").write(base64.b64decode(data.split(",", 1)[1]))
            print("canvas ->", args.out)
        else:
            print("no capture:", r)
    finally:
        kill_tree(chrome); server.shutdown()
        shutil.rmtree(profile, ignore_errors=True)


if __name__ == "__main__":
    main()
