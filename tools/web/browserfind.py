"""Where the browsers are, on Linux, macOS and Windows (not only on PATH: Windows installs them under Program Files
and the user's AppData). Chromium-based ones (Chrome, Chromium, Edge, Brave) all speak the DevTools protocol, so a
tool that drives "Chrome" can drive whichever of them is installed.
"""
import os, platform, shutil


def _windows_places(*parts):
    roots = [os.environ.get(v) for v in ("ProgramFiles", "ProgramFiles(x86)", "LOCALAPPDATA", "ProgramW6432")]
    return [os.path.join(r, *parts) for r in roots if r]


CANDIDATES = {
    "chrome": {"path": ["google-chrome", "google-chrome-stable", "chromium", "chromium-browser", "chrome"],
               "Darwin": ["/Applications/Google Chrome.app/Contents/MacOS/Google Chrome", "/Applications/Chromium.app/Contents/MacOS/Chromium"],
               "Windows": _windows_places("Google", "Chrome", "Application", "chrome.exe") + _windows_places("Chromium", "Application", "chrome.exe")},
    "edge": {"path": ["microsoft-edge", "microsoft-edge-stable", "msedge"],
             "Darwin": ["/Applications/Microsoft Edge.app/Contents/MacOS/Microsoft Edge"],
             "Windows": _windows_places("Microsoft", "Edge", "Application", "msedge.exe")},
    "brave": {"path": ["brave-browser", "brave"],
              "Darwin": ["/Applications/Brave Browser.app/Contents/MacOS/Brave Browser"],
              "Windows": _windows_places("BraveSoftware", "Brave-Browser", "Application", "brave.exe")},
    "firefox": {"path": ["firefox"],
                "Darwin": ["/Applications/Firefox.app/Contents/MacOS/firefox"],
                "Windows": _windows_places("Mozilla Firefox", "firefox.exe")},
}


def find(name):
    """The browser's executable, or None."""
    c = CANDIDATES.get(name, {"path": [name]})
    for n in c["path"]:
        p = shutil.which(n)
        if p:
            return p
    for p in c.get(platform.system(), []):
        if os.path.exists(p):
            return p
    return None


def find_chromium():
    """Chrome, else Chromium / Edge / Brave (all DevTools-protocol browsers); None when there is none."""
    for name in ("chrome", "edge", "brave"):
        p = find(name)
        if p:
            return p
    return None
