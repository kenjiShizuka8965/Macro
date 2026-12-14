#!/usr/bin/env python3
"""Runs the gfx WebGPU tests (zig-out/web/gfx_web_tests.html) in headless Chrome and reports the result.

    zig build -Dtarget=wasm32-wasi -Doptimize=fast
    python3 tools/web/run_gfx_web_tests.py [zig-out/web] [--screenshot out.png] [--timeout 120]

Chrome runs WebGPU on SwiftShader (a CPU Vulkan) here, so no GPU is needed. Needs `pip install websocket-client`.
Exit code 0 when the page reports PASSED.
"""
import argparse, base64, functools, http.server, json, os, shutil, socketserver, subprocess, sys, tempfile, threading, time, urllib.request

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("folder", nargs="?", default="zig-out/web")
    ap.add_argument("--screenshot", default=None)
    ap.add_argument("--timeout", type=float, default=180)
    ap.add_argument("--chrome", default=shutil.which("google-chrome") or shutil.which("chromium") or "google-chrome")
    args = ap.parse_args()
    import websocket  # pip install websocket-client

    handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=args.folder)
    handler.log_message = lambda *a: None
    server = socketserver.TCPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{server.server_address[1]}/gfx_web_tests.html"

    port = 9340
    profile = tempfile.mkdtemp()
    chrome = subprocess.Popen([args.chrome, "--headless=new", f"--remote-debugging-port={port}", f"--user-data-dir={profile}", "--no-sandbox",
                               "--enable-unsafe-webgpu", "--use-webgpu-adapter=swiftshader", "--enable-features=Vulkan",
                               "--use-angle=swiftshader", "--window-size=800,700", "about:blank"],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    result = "TIMEOUT"
    try:
        for _ in range(100):
            try:
                tabs = json.load(urllib.request.urlopen(f"http://127.0.0.1:{port}/json")); break
            except Exception: time.sleep(0.2)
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
        while time.time() < end:
            try: show(json.loads(ws.recv()))
            except Exception: pass
            ws.settimeout(30)
            r = call("Runtime.evaluate", {"expression": "document.title"})
            ws.settimeout(0.5)
            title = r.get("result", {}).get("result", {}).get("value", "")
            if title in ("PASSED", "FAILED"):
                result = title; break
        ws.settimeout(30)
        if args.screenshot: # the canvas as the test left it (a page screenshot misses WebGPU canvases when headless)
            r = call("Runtime.evaluate", {"expression": "window.lastFrame || ''"})
            data = r.get("result", {}).get("result", {}).get("value", "")
            if data.startswith("data:image/png;base64,"):
                open(args.screenshot, "wb").write(base64.b64decode(data.split(",", 1)[1]))
                print("canvas ->", args.screenshot)
    finally:
        chrome.terminate(); server.shutdown()
        shutil.rmtree(profile, ignore_errors=True)
    print("result:", result)
    return 0 if result == "PASSED" else 1

if __name__ == "__main__":
    sys.exit(main())
