#!/usr/bin/env python3
"""Throw-away TLS 1.2 server for test_tls_ws: HTTPS (chunked + content-length) and a fake Discord-style gateway
(WebSocket, zlib-stream). Usage: tls_ws_server.py <workdir>   -- writes <workdir>/ca.pem and <workdir>/port, then serves."""
import base64, hashlib, json, os, re, socket, socketserver, ssl, struct, subprocess, sys, threading, time, zlib
try:
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import padding
except ImportError:
    serialization = None
RA_KEYS = {}

work = sys.argv[1]
os.makedirs(work, exist_ok=True)

def sh(*a):
    subprocess.run(a, check=True, cwd=work, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

# CA + an ECDSA P-256 server certificate for gateway.test (what Cloudflare-fronted hosts present).
sh("openssl", "ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", "ca.key")
sh("openssl", "req", "-x509", "-new", "-key", "ca.key", "-sha256", "-days", "30", "-subj", "/CN=Test CA", "-out", "ca.pem",
   "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign")
sh("openssl", "ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", "srv.key")
sh("openssl", "req", "-new", "-key", "srv.key", "-subj", "/CN=gateway.test", "-out", "srv.csr")
with open(os.path.join(work, "ext.cnf"), "w") as f:
    f.write("subjectAltName=DNS:gateway.test,DNS:alt.test\nbasicConstraints=CA:FALSE\nkeyUsage=digitalSignature\nextendedKeyUsage=serverAuth\n")
sh("openssl", "x509", "-req", "-in", "srv.csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-CAcreateserial", "-days", "30",
   "-sha256", "-extfile", "ext.cnf", "-out", "srv.pem")

ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.minimum_version = ssl.TLSVersion.TLSv1_2
ctx.maximum_version = ssl.TLSVersion.TLSv1_2   # our client is a TLS 1.2 client, like the console build
ctx.load_cert_chain(os.path.join(work, "srv.pem"), os.path.join(work, "srv.key"))

def read_headers(f):
    head = b""
    while not head.endswith(b"\r\n\r\n"):
        c = f.read(1)
        if not c:
            return None
        head += c
    return head.decode()

def ws_send(sock, op, payload, fin=True):
    b0 = (0x80 if fin else 0) | op
    n = len(payload)
    if n < 126: hdr = struct.pack("!BB", b0, n)
    elif n < 65536: hdr = struct.pack("!BBH", b0, 126, n)
    else: hdr = struct.pack("!BBQ", b0, 127, n)
    sock.sendall(hdr + payload)

def ws_recv(f):
    h = f.read(2)
    if len(h) < 2: return None, None
    op = h[0] & 0xF
    ln = h[1] & 0x7F
    if ln == 126: ln = struct.unpack("!H", f.read(2))[0]
    elif ln == 127: ln = struct.unpack("!Q", f.read(8))[0]
    mask = f.read(4) if h[1] & 0x80 else b"\0\0\0\0"
    data = bytearray(f.read(ln))
    for i in range(len(data)): data[i] ^= mask[i % 4]
    return op, bytes(data)

CONNS = [0]
HITS = {}
REACTIONS = []      # ("PUT"|"DELETE", message id, emoji as decoded from the URL)
EDITED = []
DELETED = []
TYPING = [0]
PRESENCE = {"identify": None, "identifies": [], "updates": []}

def png(w, h, row_fn):
    """A truecolour+alpha PNG built with zlib alone (no imaging library needed)."""
    def chunk(t, d):
        c = struct.pack("!I", len(d)) + t + d
        return c + struct.pack("!I", zlib.crc32(t + d) & 0xFFFFFFFF)
    raw = b"".join(b"\0" + row_fn(y) for y in range(h))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack("!IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")

def gradient_row(w, red):
    return lambda y: b"".join(bytes((red, (x * 255) // max(1, w - 1), (y * 5) % 256, 255)) for x in range(w))

ASSETS = {"/cdn/ok.png": ("image/png", png(64, 48, gradient_row(64, 200)))}
# a large one with a constant row (compresses to almost nothing): must be shrunk by the decoder
_big_row = bytes((x % 256 if i == 0 else 90 if i == 1 else 40 if i == 2 else 255) for x in range(3000) for i in range(4))
ASSETS["/cdn/huge.png"] = ("image/png", png(3000, 2000, lambda y: _big_row))
ASSETS["/cdn/bad.png"] = ("image/png", b"this is not a picture at all, just text pretending to be one")
try:
    from PIL import Image
    import io
    im = Image.new("RGB", (300, 200))
    im.putdata([(x * 255 // 300, y * 255 // 200, 128) for y in range(200) for x in range(300)])
    buf = io.BytesIO(); im.save(buf, "JPEG", quality=85)
    ASSETS["/cdn/photo.jpg"] = ("image/jpeg", buf.getvalue())
    open(os.path.join(work, "jpeg_ok"), "w").write("1")
except ImportError:
    pass

class Handler(socketserver.StreamRequestHandler):
    def handle(self):
        CONNS[0] += 1
        while self.serve_one():
            pass

    def serve_one(self):
        head = read_headers(self.rfile)
        if not head: return False
        line, *hdrs = head.split("\r\n")
        method, path, _ = line.split(" ")
        h = {x.split(":", 1)[0].lower(): x.split(":", 1)[1].strip() for x in hdrs if ":" in x}
        if h.get("upgrade", "").lower() == "websocket":
            if path.startswith("/ra"): self.remote_auth(h, path)
            else: self.gateway(h)
            return False
        body = b""
        if "content-length" in h: body = self.rfile.read(int(h["content-length"]))
        if path.split("?")[0] in ASSETS:
            key = path.split("?")[0]
            HITS[key] = HITS.get(key, 0) + 1
            ctype, data = ASSETS[key]
            self.wfile.write(b"HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %d\r\n\r\n" % (ctype.encode(), len(data)) + data)
        elif path.startswith("/cdn/"):
            HITS[path.split("?")[0]] = HITS.get(path.split("?")[0], 0) + 1
            self.wfile.write(b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n")
        elif path == "/stats":
            self.reply(200, {"conns": CONNS[0], "hits": HITS, "reactions": REACTIONS, "edited": EDITED, "deleted": DELETED,
                             "typing": TYPING[0], "presence": PRESENCE})
        elif path == "/chunked":
            payload = b'{"hello":"chunked world","n":' + b"1" * 40000 + b"}"
            self.wfile.write(b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n")
            for i in range(0, len(payload), 7000):
                c = payload[i:i + 7000]
                self.wfile.write(b"%x\r\n" % len(c) + c + b"\r\n")
            self.wfile.write(b"0\r\n\r\n")
        elif path == "/echo":
            self.wfile.write(b"HTTP/1.1 200 OK\r\nContent-Length: %d\r\nX-Method: %s\r\nX-Auth: %s\r\n\r\n" %
                             (len(body), method.encode(), h.get("authorization", "").encode()) + body)
        elif path.startswith("/api/v10/"):
            self.api(method, path[len("/api/v10"):], h, body)
        elif path == "/limited":
            self.wfile.write(b"HTTP/1.1 429 Too Many Requests\r\nRetry-After: 3\r\nContent-Length: 2\r\n\r\n{}")
        elif path == "/redirect":
            self.wfile.write(b"HTTP/1.1 302 Found\r\nLocation: /echo\r\nContent-Length: 0\r\n\r\n")
        else:
            self.wfile.write(b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n")
        return h.get("connection", "").lower() != "close"

    def reply(self, status, obj):
        raw = json.dumps(obj).encode()
        self.wfile.write(b"HTTP/1.1 %d X\r\nContent-Type: application/json\r\nContent-Length: %d\r\n\r\n" % (status, len(raw)) + raw)

    sent_once = {"limited": False}

    @staticmethod
    def oaep(pub, data):
        return base64.b64encode(pub.encrypt(data, padding.OAEP(mgf=padding.MGF1(hashes.SHA256()), algorithm=hashes.SHA256(), label=None))).decode()

    def ws_handshake(self, h):
        key = h["sec-websocket-key"]
        accept = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        self.wfile.write(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                          "Sec-WebSocket-Accept: " + accept + "\r\n\r\n").encode())

    def remote_auth(self, h, path):
        """Discord's QR login service, as documented: hello, init(public key), nonce_proof, a fingerprint for the QR,
        pending_ticket (who scanned), pending_login (the ticket). ?mode=expire stops after the QR so the client times out."""
        if serialization is None or h.get("origin") != "https://discord.com":
            self.wfile.write(b"HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n"); return
        self.ws_handshake(h)
        expire = "mode=expire" in path
        def send(obj): ws_send(self.request, 1, json.dumps(obj).encode())
        send({"op": "hello", "heartbeat_interval": 300, "timeout_ms": 1500 if expire else 20000})
        pub = None; nonce = None
        while True:
            op, data = ws_recv(self.rfile)
            if op is None: return
            if op == 8: ws_send(self.request, 8, data[:2]); return
            if op != 1: continue
            msg = json.loads(data)
            if msg["op"] == "init":
                pub = serialization.load_der_public_key(base64.b64decode(msg["encoded_public_key"]))
                nonce = os.urandom(32)
                send({"op": "nonce_proof", "encrypted_nonce": self.oaep(pub, nonce)})
            elif msg["op"] == "nonce_proof":
                # The proof is the decrypted nonce itself, base64url without padding. (NOT its hash: that is what Discord
                # rejects with close code 4002, and what an earlier version of this fake wrongly demanded.)
                want = base64.urlsafe_b64encode(nonce).decode().rstrip("=")
                if msg["nonce"] != want:
                    ws_send(self.request, 8, struct.pack("!H", 4002) + b"bad proof"); return
                # The fingerprint Discord derives from the key it was given: base64url(sha256(SubjectPublicKeyInfo DER)).
                der = pub.public_bytes(serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo)
                fp = base64.urlsafe_b64encode(hashlib.sha256(der).digest()).decode().rstrip("=")
                if "mode=badfp" in path: fp = "AAAA" + fp[4:]
                send({"op": "pending_remote_init", "fingerprint": fp})
                if expire: continue
                time.sleep(0.4)
                send({"op": "pending_ticket", "encrypted_user_payload": self.oaep(pub, b"42:0:abcdef:Test Alt")})
                time.sleep(0.4)
                RA_KEYS["TICKET1"] = pub
                send({"op": "pending_login", "ticket": "TICKET1"})
            elif msg["op"] == "heartbeat":
                send({"op": "heartbeat_ack"})


    def api(self, method, path, h, body):
        good = h.get("authorization") == "user-token-abc-0123456789"
        if path == "/users/@me/remote-auth/login" and method == "POST":
            pub = RA_KEYS.get(json.loads(body).get("ticket"))
            if pub is None or h.get("authorization"): return self.reply(400, {"message": "Invalid ticket"})
            return self.reply(200, {"encrypted_token": self.oaep(pub, b"user-token-abc-0123456789")})
        if path == "/auth/login" and method == "POST":
            b = json.loads(body)
            if h.get("authorization"): return self.reply(400, {"message": "login must not send Authorization"})
            if b["login"] == "mfa@x": return self.reply(200, {"mfa": True, "ticket": "T1", "totp": True, "sms": False})
            if b["password"] == "bad":
                return self.reply(400, {"errors": {"login": {"_errors": [{"code": "INVALID_LOGIN", "message": "Login or password is invalid."}]}}})
            return self.reply(200, {"token": "user-token-abc-0123456789", "user_id": "42"})
        if path == "/auth/mfa/totp" and method == "POST":
            b = json.loads(body)
            if b["ticket"] == "T1" and b["code"] == "123456": return self.reply(200, {"token": "user-token-abc-0123456789"})
            return self.reply(400, {"message": "Invalid two-factor code", "code": 60008})
        if not good: return self.reply(401, {"message": "401: Unauthorized", "code": 0})
        if path == "/users/@me/channels":
            return self.reply(200, [{"id": "901", "type": 1, "last_message_id": "900", "recipients": [{"id": "7", "username": "ann", "global_name": "Ann"}]}])
        if path == "/users/@me": return self.reply(200, {"id": "42", "username": "tester", "global_name": "Test Alt"})
        m = re.match(r"^/channels/(\d+)/messages/(\d+)/reactions/(.+)/@me$", path)
        if m and method in ("PUT", "DELETE"):
            if m.group(1) == "403": return self.reply(403, {"message": "Missing Access", "code": 50001})
            from urllib.parse import unquote
            REACTIONS.append([method, m.group(2), unquote(m.group(3))])
            self.wfile.write(b"HTTP/1.1 204 No Content\r\n\r\n"); return
        m = re.match(r"^/channels/(\d+)/messages/(\d+)$", path)
        if m and method == "PATCH":
            b = json.loads(body)
            EDITED.append([m.group(2), b["content"]])
            return self.reply(200, {"id": m.group(2), "channel_id": m.group(1), "content": b["content"], "timestamp": "2026-11-06T10:01:00Z",
                                    "edited_timestamp": "2026-11-06T10:09:00Z", "type": 0, "author": {"id": "42", "username": "me"}})
        if m and method == "DELETE":
            if m.group(2) == "666": return self.reply(403, {"message": "Missing Permissions", "code": 50013})
            DELETED.append(m.group(2))
            self.wfile.write(b"HTTP/1.1 204 No Content\r\n\r\n"); return
        if path == "/channels/9/typing" and method == "POST":
            TYPING[0] += 1
            self.wfile.write(b"HTTP/1.1 204 No Content\r\n\r\n"); return
        if path.startswith("/channels/9/messages") and method == "GET":
            return self.reply(200, [
                {"id": "1002", "channel_id": "9", "content": "second", "timestamp": "2026-11-06T10:01:00Z", "type": 0,
                 "author": {"id": "4", "username": "bob"}, "mentions": []},
                {"id": "1001", "channel_id": "9", "content": "first", "timestamp": "2026-11-06T10:00:00Z", "type": 0,
                 "author": {"id": "5", "username": "cat"}, "mentions": []}])
        if path == "/channels/9/messages" and method == "POST":
            if not Handler.sent_once["limited"]:
                Handler.sent_once["limited"] = True
                return self.reply(429, {"message": "You are being rate limited.", "retry_after": 0.2, "global": False})
            b = json.loads(body)
            return self.reply(200, {"id": "2000", "channel_id": "9", "content": b["content"], "timestamp": "2026-11-06T10:02:00Z",
                                    "type": 0, "author": {"id": "42", "username": "me"}, "nonce": b.get("nonce", "")})
        if path.split("?")[0] == "/channels/403/messages": return self.reply(403, {"message": "Missing Access", "code": 50001})
        self.reply(404, {"message": "Unknown Channel", "code": 10003})

    def gateway(self, h):
        key = h["sec-websocket-key"]
        accept = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        self.wfile.write(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                          "Sec-WebSocket-Accept: " + accept + "\r\n\r\n").encode())
        comp = zlib.compressobj()
        def zsend(obj):
            raw = json.dumps(obj).encode()
            ws_send(self.request, 2, comp.compress(raw) + comp.flush(zlib.Z_SYNC_FLUSH))
        zsend({"op": 10, "d": {"heartbeat_interval": 400}})
        ws_send(self.request, 9, b"are-you-there")  # a ping the client must answer
        seq = 0
        while True:
            op, data = ws_recv(self.rfile)
            if op is None: return
            if op == 10: continue  # pong
            if op == 8:
                ws_send(self.request, 8, data[:2]); return
            msg = json.loads(data)
            if msg["op"] == 3: PRESENCE["updates"].append(msg["d"])
            if msg["op"] == 2:  # IDENTIFY -> a big READY, in a few TCP/TLS pieces
                PRESENCE["identify"] = msg["d"].get("presence")
                PRESENCE["identifies"].append({"properties": msg["d"].get("properties"), "presence": msg["d"].get("presence")})
                seq += 1
                guilds = [{"id": str(1000 + i), "name": "Guild %d" % i, "channels": [{"id": str(5000 + i), "type": 0, "name": "general"}]}
                          for i in range(1500)]
                zsend({"op": 0, "s": seq, "t": "READY",
                       "d": {"session_id": "sess123", "resume_gateway_url": "wss://gateway.test:%d" % PORT,
                             "user": {"id": "42", "username": "tester"}, "guilds": guilds, "token_seen": msg["d"]["token"]}})
            elif msg["op"] == 1:
                zsend({"op": 11})
            elif msg["op"] == 99:
                ws_send(self.request, 8, struct.pack("!H", 4004) + b"auth failed"); return

class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True
    def get_request(self):
        sock, addr = super().get_request()
        return ctx.wrap_socket(sock, server_side=True), addr

srv = Server(("127.0.0.1", 0), Handler)
PORT = srv.server_address[1]
with open(os.path.join(work, "port"), "w") as f: f.write(str(PORT))
srv.serve_forever()
