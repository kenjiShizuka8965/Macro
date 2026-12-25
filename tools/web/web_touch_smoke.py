import json, os, subprocess, sys, time, urllib.request
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import browserfind, minews as websocket  # (stdlib-only)
url = sys.argv[1]; port = 9336
chrome = subprocess.Popen([browserfind.find_chromium() or "google-chrome", "--headless=new", f"--remote-debugging-port={port}", "--no-sandbox", "--use-angle=swiftshader", "--enable-unsafe-swiftshader",
                           "--window-size=1280,720", "about:blank"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
logs = []
try:
    for _ in range(50):
        try: tabs = json.load(urllib.request.urlopen(f"http://127.0.0.1:{port}/json")); break
        except Exception: time.sleep(0.2)
    ws = websocket.create_connection([t for t in tabs if t["type"] == "page"][0]["webSocketDebuggerUrl"], max_size=None)
    n = [0]
    def call(method, params):
        n[0] += 1; ws.send(json.dumps({"id": n[0], "method": method, "params": params}))
        while True:
            m = json.loads(ws.recv())
            if m.get("method") == "Runtime.consoleAPICalled": logs.append(" ".join(str(a.get("value", "")) for a in m["params"]["args"]))
            if m.get("id") == n[0]: return m
    call("Runtime.enable", {}); call("Page.enable", {})
    call("Emulation.setTouchEmulationEnabled", {"enabled": True, "maxTouchPoints": 5})
    call("Page.navigate", {"url": url}); time.sleep(8)
    ys = [float(a) for a in sys.argv[2:]] or [360]
    for y in ys:
        call("Input.dispatchTouchEvent", {"type": "touchStart", "touchPoints": [{"x": 640, "y": y}]}); time.sleep(0.3)
        call("Input.dispatchTouchEvent", {"type": "touchEnd", "touchPoints": []}); time.sleep(1.5)
    call("Runtime.evaluate", {"expression": "1"}); time.sleep(0.5)
    call("Runtime.evaluate", {"expression": "1"})
finally:
    chrome.terminate()
print(len(logs)); print("\n".join(logs[-12:])[:3000])
