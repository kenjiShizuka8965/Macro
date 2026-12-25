"""Driving browsers without their WebDriver binaries (chromedriver / msedgedriver / geckodriver), for
webdriver_tests.py: Chromium browsers over their own DevTools protocol, Firefox over its built-in WebDriver BiDi.
Both offer the same small surface as webdriver_tests.Driver: go(url), js(script) -> value, close(), info.
Standard library only (minews.py for the WebSocket).
"""
import json, os, shutil, socket, subprocess, tempfile, time, urllib.request

import minews
from proctree import kill_tree


def _free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def _stop(proc, profile):
    kill_tree(proc)  # (the whole tree: on Windows a browser's helper processes outlive a plain terminate)
    shutil.rmtree(profile, ignore_errors=True)


STARTUP_SECONDS = 60


class CdpDriver:
    """Chrome / Edge / Brave over the DevTools protocol."""

    def __init__(self, binary, args):
        self.port, self.profile = _free_port(), tempfile.mkdtemp(prefix="macro-cdp-")
        self.proc = subprocess.Popen([binary, f"--remote-debugging-port={self.port}", f"--user-data-dir={self.profile}", "--no-first-run",
                                      "--no-default-browser-check", *args, "about:blank"], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.ws, self.id, self.info = None, 0, {}
        deadline = time.monotonic() + STARTUP_SECONDS
        while True:
            if time.monotonic() > deadline:
                _stop(self.proc, self.profile)
                raise RuntimeError(f"no debugging port after {STARTUP_SECONDS} s")
            try:
                version = json.load(urllib.request.urlopen(f"http://127.0.0.1:{self.port}/json/version", timeout=2))
                self.info = {"browserVersion": version.get("Browser", "?").split("/")[-1]}
                break
            except Exception:
                if self.proc.poll() is not None:
                    raise RuntimeError(f"the browser exited ({self.proc.returncode}) before opening its debugging port")
                time.sleep(0.2)
        self._connect()

    def _connect(self):
        pages = [t for t in json.load(urllib.request.urlopen(f"http://127.0.0.1:{self.port}/json", timeout=5)) if t.get("type") == "page"]
        if self.ws:
            try:
                self.ws.close()
            except Exception:
                pass
        if not pages:
            raise RuntimeError("the browser has no page target")
        self.ws = minews.create_connection(pages[0]["webSocketDebuggerUrl"], timeout=10)
        self.ws.settimeout(60)

    def _call(self, method, params):
        for attempt in range(2):
            try:
                self.id += 1
                self.ws.send(json.dumps({"id": self.id, "method": method, "params": params}))
                while True:
                    m = json.loads(self.ws.recv())
                    if m.get("id") == self.id:
                        return m
            except (minews.WebSocketConnectionClosedException, OSError):
                if attempt:
                    raise
                time.sleep(0.3)
                self._connect()  # (a page that reloads itself can drop the socket)

    def go(self, url):
        self._call("Page.navigate", {"url": url})

    def js(self, script):
        res = self._call("Runtime.evaluate", {"expression": f"(() => {{ {script} }})()", "returnByValue": True}).get("result", {})
        if "exceptionDetails" in res:
            raise RuntimeError(res["exceptionDetails"].get("text", "script error"))
        return res.get("result", {}).get("value")

    def close(self):
        try:
            self.ws.close()
        except Exception:
            pass
        _stop(self.proc, self.profile)


class BidiDriver:
    """Firefox (and Gecko forks) over the WebDriver BiDi endpoint built into the browser (Firefox 129+)."""

    PREFS = {"dom.webgpu.enabled": "true", "gfx.webgpu.ignore-blocklist": "true", "browser.shell.checkDefaultBrowser": "false",
             "datareporting.policy.dataSubmissionEnabled": "false", "browser.aboutwelcome.enabled": "false"}

    def __init__(self, binary, headed):
        self.port, self.profile = _free_port(), tempfile.mkdtemp(prefix="macro-bidi-")
        with open(os.path.join(self.profile, "user.js"), "w") as f:
            for k, v in self.PREFS.items():
                f.write(f'user_pref("{k}", {v});\n')
        self.proc = subprocess.Popen([binary, "--remote-debugging-port", str(self.port), "--profile", self.profile, "--no-remote",
                                      *([] if headed else ["-headless"]), "about:blank"], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.id = 0
        deadline = time.monotonic() + STARTUP_SECONDS
        while True:
            if time.monotonic() > deadline:
                _stop(self.proc, self.profile)
                raise RuntimeError(f"no BiDi port after {STARTUP_SECONDS} s")
            try:
                self.ws = minews.create_connection(f"ws://127.0.0.1:{self.port}/session", timeout=5)
                break
            except Exception:
                if self.proc.poll() is not None:
                    raise RuntimeError(f"the browser exited ({self.proc.returncode}) before opening its BiDi port")
                time.sleep(0.2)
        self.ws.settimeout(60)
        r = self._call("session.new", {"capabilities": {}})
        self.info = {"browserVersion": r.get("capabilities", {}).get("browserVersion", "?")}
        self.context = self._call("browsingContext.getTree", {})["contexts"][0]["context"]

    def _call(self, method, params):
        self.id += 1
        self.ws.send(json.dumps({"id": self.id, "method": method, "params": params}))
        while True:
            m = json.loads(self.ws.recv())
            if m.get("id") == self.id:
                if m.get("type") == "error":
                    raise RuntimeError(f"{method}: {m.get('error')}: {str(m.get('message', ''))[:200]}")
                return m.get("result", {})

    def go(self, url):
        self._call("browsingContext.navigate", {"context": self.context, "url": url, "wait": "complete"})

    def js(self, script):
        r = self._call("script.evaluate", {"expression": f"(() => {{ {script} }})()", "target": {"context": self.context},
                                           "awaitPromise": False, "resultOwnership": "none"})
        if r.get("type") == "exception":
            raise RuntimeError(r.get("exceptionDetails", {}).get("text", "script error"))
        return r.get("result", {}).get("value")

    def close(self):
        for step in (lambda: self._call("session.end", {}), self.ws.close):
            try:
                step()
            except Exception:
                pass
        _stop(self.proc, self.profile)
