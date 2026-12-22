#!/usr/bin/env python3
"""https + wss front for the engine's web builds on a home network (Python standard library only).

Browsers only allow the microphone on https pages, and an https page may only open wss:// sockets. This serves a web
build folder over https and forwards WebSocket requests on /ws to a plain ws:// server (a voice_chat host's web port,
or macro_relay --ws-port), byte for byte after adding X-Forwarded-For.

    python3 tools/web/serve_https.py zig-out/web --backend 127.0.0.1:47811
    -> open https://<this machine's address>:8443/voice_chat.html on each device

Without --cert / --key it makes a self-signed certificate (needs the `openssl` command) in ~/.macro-web-cert/; each
device shows a warning once ("Advanced -> Proceed"). A port below 1024 needs root.
"""
import argparse, asyncio, mimetypes, os, pathlib, socket, ssl, subprocess, sys

TYPES = {".wasm": "application/wasm", ".js": "text/javascript", ".html": "text/html; charset=utf-8", ".json": "application/json"}


def local_addresses():
    out = set()
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("10.255.255.255", 1))  # no packet is sent: picks the LAN interface
        out.add(s.getsockname()[0])
        s.close()
    except OSError:
        pass
    return sorted(out) or ["127.0.0.1"]


def ensure_cert(folder):
    folder.mkdir(parents=True, exist_ok=True)
    cert, key = folder / "cert.pem", folder / "key.pem"
    if not cert.exists() or not key.exists():
        names = ",".join(["DNS:localhost", "IP:127.0.0.1"] + [f"IP:{a}" for a in local_addresses()])
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "825", "-subj", "/CN=MacroEngine local",
                        "-addext", f"subjectAltName={names}", "-keyout", str(key), "-out", str(cert)], check=True, capture_output=True)
    return cert, key


async def pipe(reader, writer):
    try:
        while data := await reader.read(65536):
            writer.write(data)
            await writer.drain()
    except (ConnectionError, OSError, asyncio.IncompleteReadError):
        pass
    finally:
        try:
            writer.close()
        except OSError:
            pass


async def handle(reader, writer, root, backend, verbose):
    peer = writer.get_extra_info("peername")
    try:
        head = await reader.readuntil(b"\r\n\r\n")
    except (asyncio.IncompleteReadError, asyncio.LimitOverrunError, ConnectionError, OSError):
        writer.close()
        return
    first = head.split(b"\r\n", 1)[0].decode("latin-1")
    parts = first.split(" ")
    path = parts[1] if len(parts) > 1 else "/"
    if path.split("?")[0] == "/ws" and b"upgrade: websocket" in head.lower():
        host, port = backend.rsplit(":", 1)
        try:
            br, bw = await asyncio.open_connection(host, int(port))
        except OSError as e:
            writer.write(b"HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n")
            await writer.drain()
            writer.close()
            print(f"ws: backend {backend} not reachable ({e})", flush=True)
            return
        line_end = head.index(b"\r\n") + 2
        bw.write(head[:line_end] + f"X-Forwarded-For: {peer[0]}\r\n".encode() + head[line_end:])
        await bw.drain()
        if verbose:
            print(f"ws: {peer[0]} -> {backend}", flush=True)
        await asyncio.gather(pipe(reader, bw), pipe(br, writer))
        return
    rel = path.split("?")[0].lstrip("/") or "index.html"
    file = (root / rel).resolve()
    if root not in file.parents and file != root or not file.is_file():
        body, status, ctype = b"not found", "404 Not Found", "text/plain"
    else:
        body, status = file.read_bytes(), "200 OK"
        ctype = TYPES.get(file.suffix) or mimetypes.guess_type(file.name)[0] or "application/octet-stream"
    writer.write(f"HTTP/1.1 {status}\r\nContent-Type: {ctype}\r\nContent-Length: {len(body)}\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n".encode() + body)
    try:
        await writer.drain()
    except (ConnectionError, OSError):
        pass
    writer.close()


async def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folder", help="the web build folder (zig-out/web)")
    ap.add_argument("--backend", default="127.0.0.1:47811", help="the ws:// server /ws goes to (host:port)")
    ap.add_argument("--port", type=int, default=8443)
    ap.add_argument("--cert"), ap.add_argument("--key")
    ap.add_argument("--plain", action="store_true", help="http instead of https (localhost only: no microphone elsewhere)")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()
    root = pathlib.Path(args.folder).resolve()
    if not root.is_dir():
        sys.exit(f"serve_https: no folder {root}")
    context = None
    if not args.plain:
        cert, key = (args.cert, args.key) if args.cert and args.key else ensure_cert(pathlib.Path.home() / ".macro-web-cert")
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
    server = await asyncio.start_server(lambda r, w: handle(r, w, root, args.backend, args.verbose), host=None, port=args.port, ssl=context)
    scheme = "http" if args.plain else "https"
    for a in local_addresses():
        print(f"serving {root} - open {scheme}://{a}:{args.port}/voice_chat.html (WebSocket /ws -> {args.backend})", flush=True)
    async with server:
        await server.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
