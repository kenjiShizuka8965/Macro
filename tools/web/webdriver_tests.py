#!/usr/bin/env python3
"""Runs the web test pages in every browser installed here, through W3C WebDriver (no Python packages needed).

    zig build -Dtarget=wasm32-wasi -Doptimize=fast        # builds zig-out/web (test pages + wasm)
    python3 tools/web/webdriver_tests.py [zig-out/web] [--browsers chrome,firefox] [--json out.json] [--headed]

Browsers and the driver each needs on PATH (each found one runs; missing ones are reported, not failed):
    chrome / chromium         chromedriver       (matching the browser's major version)
    edge                      msedgedriver
    firefox, librewolf, floorp, waterfox, zen     geckodriver   (any Gecko browser: its binary is passed to the driver)
    safari                    safaridriver       (macOS; once: `sudo safaridriver --enable`; always headed)
Pages: gfx_web_tests.html (WebGPU backend vs software: SKIPPED where the browser has no WebGPU), fs_web_tests.html
(save:// storage through IndexedDB) and the same with ?noidb=1 (the localStorage fallback).
Exit code 0 when every page that ran PASSED or was SKIPPED in every browser found.
"""
import argparse, functools, http.server, json, os, platform, shutil, socket, socketserver, subprocess, sys, tempfile, threading, time, urllib.request

PAGES = [("gfx", "gfx_web_tests.html"), ("fs", "fs_web_tests.html"), ("fs-localstorage", "fs_web_tests.html?noidb=1")]
GECKO = ["firefox", "librewolf", "floorp", "waterfox", "zen", "zen-browser"]


def find(*names):
    for n in names:
        p = shutil.which(n)
        if p:
            return p
    extra = {  # common install places that are not on PATH
        "Darwin": {"chrome": "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome", "firefox": "/Applications/Firefox.app/Contents/MacOS/firefox",
                   "librewolf": "/Applications/LibreWolf.app/Contents/MacOS/librewolf", "msedge": "/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge",
                   "floorp": "/Applications/Floorp.app/Contents/MacOS/floorp", "zen": "/Applications/Zen.app/Contents/MacOS/zen"},
        "Windows": {"chrome": r"C:\Program Files\Google\Chrome\Application\chrome.exe", "firefox": r"C:\Program Files\Mozilla Firefox\firefox.exe",
                    "librewolf": r"C:\Program Files\LibreWolf\librewolf.exe", "msedge": r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
                    "floorp": r"C:\Program Files\Ablaze Floorp\floorp.exe"},
    }.get(platform.system(), {})
    for n in names:
        p = extra.get(n)
        if p and os.path.exists(p):
            return p
    return None


def real_binary(path):
    """Ubuntu's /usr/bin/firefox is a snap launcher script; geckodriver needs the real executable."""
    if path and platform.system() == "Linux":
        try:
            with open(path, "rb") as f:
                if f.read(2) == b"#!":
                    name = os.path.basename(path)
                    for cand in (f"/snap/{name}/current/usr/lib/{name}/{name}", f"/usr/lib/{name}/{name}", f"/opt/{name}/{name}"):
                        if os.path.exists(cand):
                            return cand
        except OSError:
            pass
    return path


def browsers(headed):
    """(name, driver command, capabilities, why-not) for every browser this machine could run."""
    out = []
    gpu_args = ["--enable-unsafe-webgpu", "--enable-features=Vulkan"] + ([] if headed else ["--use-webgpu-adapter=swiftshader", "--use-angle=swiftshader"])
    headless = [] if headed else ["--headless=new"]
    chrome = find("google-chrome", "chromium", "chromium-browser", "chrome")
    out.append(("chrome", find("chromedriver"), {"browserName": "chrome", "goog:chromeOptions": {
        "binary": chrome or "", "args": headless + ["--no-sandbox", "--window-size=800,700"] + gpu_args}}, None if chrome else "no Chrome / Chromium"))
    edge = find("microsoft-edge", "microsoft-edge-stable", "msedge")
    out.append(("edge", find("msedgedriver"), {"browserName": "MicrosoftEdge", "ms:edgeOptions": {
        "binary": edge or "", "args": headless + ["--window-size=800,700"] + gpu_args}}, None if edge else "no Edge"))
    for name in GECKO:
        binary = real_binary(find(name))
        if not binary and name != "firefox":
            continue  # only report the plain Firefox as missing
        out.append((name, find("geckodriver") or ("/snap/bin/geckodriver" if os.path.exists("/snap/bin/geckodriver") else None), {"browserName": "firefox", "moz:firefoxOptions": {
            "binary": binary or "", "args": [] if headed else ["-headless"],
            "prefs": {"dom.webgpu.enabled": True, "gfx.webgpu.ignore-blocklist": True}}}, None if binary else "no Firefox"))
    if platform.system() == "Darwin":
        out.append(("safari", find("safaridriver"), {"browserName": "safari"}, None))
    return out


class Driver:
    """The smallest W3C WebDriver client: a session, navigate, execute a script."""

    def __init__(self, cmd, caps):
        s = socket.socket(); s.bind(("127.0.0.1", 0)); self.port = s.getsockname()[1]; s.close()
        args = [cmd, f"--port={self.port}"] if not cmd.endswith(("safaridriver",)) else [cmd, "-p", str(self.port)]
        self.proc = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(100):
            try:
                self.call("GET", "/status"); break
            except Exception:
                time.sleep(0.2)
        r = self.call("POST", "/session", {"capabilities": {"alwaysMatch": caps}})
        self.session = r["value"]["sessionId"]
        self.info = r["value"].get("capabilities", {})

    def call(self, method, path, body=None, timeout=60):
        data = json.dumps(body).encode() if body is not None else None
        req = urllib.request.Request(f"http://127.0.0.1:{self.port}{path}", data=data, method=method, headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=timeout) as r:
                return json.load(r)
        except urllib.error.HTTPError as e:
            raise RuntimeError(e.read().decode(errors="replace")[:400])

    def go(self, url):
        self.call("POST", f"/session/{self.session}/url", {"url": url}, timeout=120)

    def js(self, script):
        return self.call("POST", f"/session/{self.session}/execute/sync", {"script": script, "args": []})["value"]

    def close(self):
        try:
            self.call("DELETE", f"/session/{self.session}")
        except Exception:
            pass
        self.proc.terminate()


def run_page(driver, base, page, timeout):
    driver.go(f"{base}/{page}")
    end, title = time.time() + timeout, ""
    while time.time() < end:
        try:
            title = driver.js("return document.title") or ""
        except Exception:  # the fs page reloads itself mid-run
            title = ""
        if title in ("PASSED", "FAILED", "SKIPPED"):
            break
        time.sleep(0.5)
    try:
        log = driver.js("const l = document.getElementById('log'); return l ? l.textContent : ''") or ""
    except Exception:
        log = ""
    return (title if title in ("PASSED", "FAILED", "SKIPPED") else "TIMEOUT"), log


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("folder", nargs="?", default="zig-out/web")
    ap.add_argument("--browsers", default="", help="comma-separated names (default: every one found)")
    ap.add_argument("--timeout", type=float, default=240)
    ap.add_argument("--json", default=None, help="write the results here")
    ap.add_argument("--headed", action="store_true", help="real windows and the real GPU (default: headless; Chrome on SwiftShader)")
    args = ap.parse_args()
    handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=args.folder)
    handler.log_message = lambda *a: None
    handler.extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map, ".wasm": "application/wasm", ".js": "text/javascript"}
    server = socketserver.ThreadingTCPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base = f"http://127.0.0.1:{server.server_address[1]}"
    wanted = {b.strip() for b in args.browsers.split(",") if b.strip()}
    results, ok = {}, True
    for name, driver_cmd, caps, missing in browsers(args.headed):
        if wanted and name not in wanted:
            continue
        if missing or not driver_cmd:
            why = missing or f"no {'chromedriver' if name == 'chrome' else 'msedgedriver' if name == 'edge' else 'safaridriver' if name == 'safari' else 'geckodriver'} on PATH"
            print(f"{name}: not run ({why})", flush=True)
            results[name] = {"skipped": why}
            continue
        try:
            d = Driver(driver_cmd, caps)
        except Exception as e:
            text = str(e)
            if "Allow remote automation" in text:  # Safari: a one-time switch only the machine's owner can flip
                print(f"{name}: not run (Safari > Settings > Developer > Allow remote automation is off)", flush=True)
                results[name] = {"skipped": "Allow remote automation is off"}
                continue
            print(f"{name}: could not start: {text}", flush=True)
            results[name] = {"error": text[:300]}
            ok = False
            continue
        version = d.info.get("browserVersion", "?")
        results[name] = {"version": version, "pages": {}}
        try:
            for label, page in PAGES:
                t0 = time.time()
                verdict, log = run_page(d, base, page, args.timeout)
                secs = time.time() - t0
                results[name]["pages"][label] = {"result": verdict, "seconds": round(secs, 1), "log_tail": log[-2000:]}
                print(f"{name} {version}: {label}: {verdict} in {secs:.1f} s", flush=True)
                if verdict not in ("PASSED", "SKIPPED"):
                    ok = False
                    print("  " + "\n  ".join(log.strip().splitlines()[-15:]), flush=True)
        finally:
            d.close()
    server.shutdown()
    if args.json:
        with open(args.json, "w") as f:
            json.dump(results, f, indent=1)
    print("web browsers:", "all passed" if ok else "FAILURES")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
