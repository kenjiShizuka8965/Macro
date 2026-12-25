#!/usr/bin/env python3
"""Runs the gfx WebGPU tests (zig-out/web/gfx_web_tests.html) in headless Chrome and reports the result.

    zig build -Dtarget=wasm32-wasi -Doptimize=fast
    python3 tools/web/run_gfx_web_tests.py [zig-out/web] [--screenshot out.png] [--timeout 120]
    python3 tools/web/run_gfx_web_tests.py --net  # net::HttpClient over fetch()
    python3 tools/web/run_gfx_web_tests.py --fs   # the save:// storage tests (also try --fs with &noidb=1 appended in the page URL: edit url)

Chrome runs WebGPU on SwiftShader (a CPU Vulkan) here, so no GPU is needed. Needs `pip install websocket-client`.
Exit code 0 when the page reports PASSED.
"""
import argparse, base64, functools, http.server, json, os, shutil, socketserver, subprocess, sys, tempfile, threading, time, urllib.request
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

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("folder", nargs="?", default="zig-out/web")
    ap.add_argument("--screenshot", default=None)
    ap.add_argument("--timeout", type=float, default=180)
    ap.add_argument("--chrome", default=find_chrome())
    ap.add_argument("--fs", action="store_true", help="run fs_web_tests.html instead (save:// storage: write, reload, verify)")
    ap.add_argument("--fs-noidb", action="store_true", help="--fs with ?noidb=1: the localStorage fallback path")
    ap.add_argument("--mods", action="store_true", help="run mods_web_tests.html instead (mods in the browser's WebAssembly engine)")
    ap.add_argument("--net", action="store_true", help="run net_web_tests.html instead (net::HttpClient over fetch)")
    ap.add_argument("--media", action="store_true", help="run media_web_tests.html instead (WebP / AVIF through the browser's ImageDecoder)")
    args = ap.parse_args()

    handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=args.folder)
    handler.log_message = lambda *a: None
    server = socketserver.TCPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{server.server_address[1]}/{'fs_web_tests' if args.fs or args.fs_noidb else 'mods_web_tests' if args.mods else 'net_web_tests' if args.net else 'media_web_tests' if args.media else 'gfx_web_tests'}.html" + ("?noidb=1" if args.fs_noidb else "")

    import socket
    with socket.socket() as probe: # a free port (a fixed one clashed with another job's browser on a CI machine)
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    profile = profile_dir()
    gpu = () if args.fs or args.mods or args.net or args.media else ("--enable-unsafe-webgpu", "--use-webgpu-adapter=swiftshader", "--enable-features=Vulkan", "--use-angle=swiftshader")
    chrome = subprocess.Popen(stdin=subprocess.DEVNULL, args=[args.chrome, "--headless=new", f"--remote-debugging-port={port}", f"--user-data-dir={profile}", "--no-sandbox",
                               *gpu, "--window-size=800,700", "about:blank"],
                              stdout=subprocess.DEVNULL, stderr=open(os.path.join(profile, "browser-stderr.txt"), "wb")) # (a file: a pipe could fill and stall it)
    result = "TIMEOUT"
    try:
        tabs = None
        for _ in range(300): # (60 s: a loaded CI machine starts the browser slowly)
            try:
                tabs = json.load(urllib.request.urlopen(f"http://127.0.0.1:{port}/json")); break
            except Exception:
                if chrome.poll() is not None: break
                time.sleep(0.2)
        if tabs is None:
            try:
                err = open(os.path.join(profile, "browser-stderr.txt"), "rb").read()
            except OSError:
                err = b""
            print(f"the browser did not open its debugging port {port} (exit {chrome.poll()}): {err.decode(errors='replace')[-800:]}")
            return 1
        ws = websocket.create_connection([t for t in tabs if t["type"] == "page"][0]["webSocketDebuggerUrl"], max_size=None)
        ids = [0]
        def send(method, params=None):
            ids[0] += 1; ws.send(json.dumps({"id": ids[0], "method": method, "params": params or {}})); return ids[0]
        def show(m):
            if m.get("method") == "Runtime.consoleAPICalled":
                print(" ".join(str(a.get("value", a.get("description", ""))) for a in m["params"]["args"]), flush=True)
            elif m.get("method") == "Runtime.exceptionThrown":
                d = m["params"]["exceptionDetails"]; print("[exception]", d.get("exception", {}).get("description", d["text"]), flush=True)
        def call(method, params=None):
            i = send(method, params)
            while True:
                m = json.loads(ws.recv()); show(m)
                if m.get("id") == i: return m
        call("Runtime.enable"); call("Page.enable")
        call("Page.navigate", {"url": url})
        end = time.time() + args.timeout
        ws.settimeout(0.5)
        while time.time() < end and result == "TIMEOUT":
            try: show(json.loads(ws.recv()))
            except (websocket.WebSocketTimeoutException, TimeoutError): pass
            except Exception:
                # fs_web_tests reloads itself mid-run, which detaches this socket: reconnect and keep watching
                # the same page (no navigate: that would restart the test)
                time.sleep(0.3)
                try:
                    tabs = json.load(urllib.request.urlopen(f"http://127.0.0.1:{port}/json"))
                    pages = [x for x in tabs if x["type"] == "page"]
                    if pages:
                        ws = websocket.create_connection(pages[0]["webSocketDebuggerUrl"], max_size=None)
                        ids[0] += 1000
                        call("Runtime.enable")
                except Exception: pass
                continue
            ws.settimeout(30)
            r = call("Runtime.evaluate", {"expression": "document.title"})
            ws.settimeout(0.5)
            title = r.get("result", {}).get("result", {}).get("value", "")
            if title in ("PASSED", "FAILED", "SKIPPED"):
                result = title; break
        ws.settimeout(30)
        if args.screenshot: # the canvas as the test left it (a page screenshot misses WebGPU canvases when headless)
            r = call("Runtime.evaluate", {"expression": "window.lastFrame || ''"})
            data = r.get("result", {}).get("result", {}).get("value", "")
            if data.startswith("data:image/png;base64,"):
                open(args.screenshot, "wb").write(base64.b64decode(data.split(",", 1)[1]))
                print("canvas ->", args.screenshot)
    finally:
        kill_tree(chrome); server.shutdown()
        shutil.rmtree(profile, ignore_errors=True)
    print("result:", result)
    return 0 if result in ("PASSED", "SKIPPED") else 1

if __name__ == "__main__":
    sys.exit(main())
