"""The smallest WebSocket client (RFC 6455, client side, no TLS) on the standard library alone: enough for the
browsers' debugging protocols (Chrome / Edge DevTools, Firefox WebDriver BiDi) on 127.0.0.1. Same calls as the
websocket-client package where the tools use it, so no pip install is needed on any CI machine:

    import minews as websocket
    ws = websocket.create_connection("ws://127.0.0.1:9222/devtools/page/...")
    ws.send(text); ws.settimeout(0.5); text = ws.recv()   # recv raises WebSocketTimeoutException on a timeout
"""
import base64, os, socket, struct, urllib.parse


class WebSocketTimeoutException(TimeoutError):
    pass


class WebSocketConnectionClosedException(ConnectionError):
    pass


class _Connection:
    def __init__(self, url, timeout=60):
        u = urllib.parse.urlparse(url)
        if u.scheme != "ws":
            raise ValueError("minews: only ws:// (local debugging ports)")
        self.sock = socket.create_connection((u.hostname, u.port or 80), timeout=timeout)
        key = base64.b64encode(os.urandom(16)).decode()
        path = (u.path or "/") + (("?" + u.query) if u.query else "")
        self.sock.sendall((f"GET {path} HTTP/1.1\r\nHost: {u.hostname}:{u.port or 80}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                           f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
        head = b""
        while b"\r\n\r\n" not in head:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise WebSocketConnectionClosedException("minews: closed during the handshake")
            head += chunk
        head, self.buf = head.split(b"\r\n\r\n", 1)
        if b" 101 " not in head.split(b"\r\n", 1)[0]:
            raise ConnectionError("minews: handshake refused: " + head.split(b"\r\n", 1)[0].decode(errors="replace"))

    def settimeout(self, seconds):
        self.sock.settimeout(seconds)

    def _read(self, n):
        while len(self.buf) < n:
            try:
                chunk = self.sock.recv(max(65536, n - len(self.buf)))
            except socket.timeout:
                raise WebSocketTimeoutException("minews: timed out")
            if not chunk:
                raise WebSocketConnectionClosedException("minews: connection closed")
            self.buf += chunk
        out, self.buf = self.buf[:n], self.buf[n:]
        return out

    def _frame(self, opcode, payload):
        mask = os.urandom(4)
        n = len(payload)
        head = bytes([0x80 | opcode]) + (bytes([0x80 | n]) if n < 126 else bytes([0x80 | 126]) + struct.pack(">H", n) if n < 65536 else bytes([0x80 | 127]) + struct.pack(">Q", n))
        self.sock.sendall(head + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(payload)))

    def send(self, text):
        self._frame(0x1, text.encode() if isinstance(text, str) else text)

    def recv(self):
        message, kind = b"", None
        while True:
            # (a partial frame read before a timeout would desynchronise the stream: the whole frame is read once
            # its first byte has arrived, with the socket's timeout only on that first byte)
            first = self._read(1)[0]
            saved = self.sock.gettimeout()
            self.sock.settimeout(30)
            try:
                second = self._read(1)[0]
                n = second & 0x7F
                if n == 126:
                    n = struct.unpack(">H", self._read(2))[0]
                elif n == 127:
                    n = struct.unpack(">Q", self._read(8))[0]
                mask = self._read(4) if second & 0x80 else None
                payload = self._read(n)
            finally:
                self.sock.settimeout(saved)
            if mask:
                payload = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
            opcode = first & 0x0F
            if opcode == 0x8:
                raise WebSocketConnectionClosedException("minews: closed by the server")
            if opcode == 0x9:
                self._frame(0xA, payload)
                continue
            if opcode == 0xA:
                continue
            if opcode in (0x1, 0x2):
                kind = opcode
            message += payload
            if first & 0x80:
                return message.decode(errors="replace") if kind == 0x1 else message

    def close(self):
        try:
            self._frame(0x8, b"")
        except OSError:
            pass
        self.sock.close()


def create_connection(url, max_size=None, timeout=60):
    return _Connection(url, timeout)
