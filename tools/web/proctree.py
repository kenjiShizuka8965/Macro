"""Stopping a browser (or any helper) with everything it started. On Windows, terminate() ends only the top process:
a browser's GPU / renderer / crash-handler processes live on, keep files locked and can keep a CI job's output pipe
open so the job never finishes. taskkill /T ends the whole tree.
"""
import os, subprocess


def kill_tree(proc, grace=5.0):
    if proc is None or proc.poll() is not None and os.name != "nt":
        return
    if os.name == "nt":
        subprocess.run(["taskkill", "/PID", str(proc.pid), "/T", "/F"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=30)
        try:
            proc.wait(grace)
        except subprocess.TimeoutExpired:
            pass
        return
    proc.terminate()
    try:
        proc.wait(grace)
    except subprocess.TimeoutExpired:
        proc.kill()
        try:
            proc.wait(grace)
        except subprocess.TimeoutExpired:
            pass
