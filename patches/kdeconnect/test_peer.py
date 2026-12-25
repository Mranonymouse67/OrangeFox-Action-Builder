"""Stand-in for KDE Connect on a PC, over loopback."""
import datetime, hashlib, json, os, queue, shutil, socket, ssl, subprocess, sys, tempfile, threading, time
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization as ser
from cryptography.hazmat.primitives.asymmetric import rsa

BIN = os.path.abspath(sys.argv[1])
work = tempfile.mkdtemp()
state, down = work + "/state", work + "/down"

def identity(name):
    ident = os.urandom(16).hex()
    key = rsa.generate_private_key(65537, 2048)
    n = x509.Name([x509.NameAttribute(x509.NameOID.COMMON_NAME, ident)])
    now = datetime.datetime.now(datetime.timezone.utc)
    cert = x509.CertificateBuilder().subject_name(n).issuer_name(n).public_key(key.public_key()) \
        .serial_number(1).not_valid_before(now - datetime.timedelta(1)).not_valid_after(now + datetime.timedelta(1)) \
        .sign(key, hashes.SHA512())
    path = f"{work}/{name}.pem"
    open(path, "wb").write(key.private_bytes(ser.Encoding.PEM, ser.PrivateFormat.PKCS8, ser.NoEncryption())
                           + cert.public_bytes(ser.Encoding.PEM))
    return ident, cert, path

def context(server, path):
    c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER if server else ssl.PROTOCOL_TLS_CLIENT)
    c.check_hostname = False
    c.load_cert_chain(path)
    c.verify_mode = ssl.CERT_REQUIRED
    c.load_verify_locations(state + "/certificate.pem")
    return c

def packet(kind, body, **extra):
    return (json.dumps({"id": int(time.time() * 1000), "type": kind, "body": body, **extra}) + "\n").encode()

events = queue.Queue()
proc = subprocess.Popen([BIN, "--state", state, "--downloads", down, "--broadcast", "127.0.0.2"],
                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
threading.Thread(target=lambda: [events.put(l.rstrip("\n").split("\t")) for l in proc.stdout], daemon=True).start()

def expect(kind, timeout=8):  # skips other events
    end = time.time() + timeout
    while True:
        e = events.get(timeout=max(0.1, end - time.time()))
        if e[0] == kind:
            return e
        assert e[0] != "error" or kind == "error", e

def command(c):
    proc.stdin.write(c + "\n")

def readline(s):
    data = b""
    while not data.endswith(b"\n"):
        c = s.recv(1)
        if not c:
            raise ConnectionError("closed")
        data += c
    return json.loads(data)

def full(ident):
    return packet("kdeconnect.identity", {"deviceId": ident, "deviceName": "Test PC", "deviceType": "desktop",
                  "protocolVersion": 8, "incomingCapabilities": ["kdeconnect.share.request"],
                  "outgoingCapabilities": ["kdeconnect.share.request"]})

_, my_id, port = expect("ready")
me, cert, pem = identity("pc")

def connect():  # PC heard the phone's broadcast and dials in; PC is TLS server
    time.sleep(0.6)
    raw = socket.create_connection(("127.0.0.1", int(port)), 5)
    raw.sendall(packet("kdeconnect.identity", {"deviceId": me, "deviceName": "Test PC", "protocolVersion": 8,
                       "targetDeviceId": my_id, "targetProtocolVersion": 8}))
    s = context(True, pem).wrap_socket(raw, server_side=True)
    s.settimeout(8)
    s.sendall(full(me))
    assert readline(s)["body"]["deviceId"] == my_id
    return s

s = connect()
assert expect("device")[2] == "new"

# files from an unpaired PC are ignored
s.sendall(packet("kdeconnect.share.request", {"filename": "nope"}, payloadSize=0))
assert readline(s)["body"] == {"pair": False}  # told that we are not paired
expect("error")
stamp = int(time.time())
s.sendall(packet("kdeconnect.pair", {"pair": True, "timestamp": stamp}))
code = expect("pair-request")[2]
ders = sorted([x509.load_pem_x509_certificate(open(p, "rb").read()).public_key().public_bytes(
    ser.Encoding.DER, ser.PublicFormat.SubjectPublicKeyInfo) for p in (pem, state + "/certificate.pem")], reverse=True)
assert code == hashlib.sha256(ders[0] + ders[1] + str(stamp).encode()).hexdigest()[:8].upper()
command("accept")
assert readline(s)["body"] == {"pair": True}
expect("paired")
assert not os.path.exists(down + "/nope")
print("ok pairing and verification code")

# pairing started by foxkdc
command("unpair")
assert readline(s)["body"] == {"pair": False}
expect("unpaired")
command("pair")
asked = readline(s)["body"]
assert asked["pair"] is True and abs(asked["timestamp"] - time.time()) < 60
assert len(expect("pairing")[2]) == 8
# the PC reconnects (it heard an announcement) before answering
old, s = s, connect()
old.close()
assert expect("device")[2] == "new"
s.sendall(packet("kdeconnect.pair", {"pair": True}))
expect("paired")
print("ok pairing started from the phone")

def give(name, data, wire_size=None):
    srv = socket.create_server(("127.0.0.1", 0))
    def serve():
        c, _ = srv.accept()
        with context(True, pem).wrap_socket(c, server_side=True) as t:
            t.sendall(data)
            try: t.unwrap()
            except OSError: pass
    threading.Thread(target=serve, daemon=True).start()
    s.sendall(packet("kdeconnect.share.request", {"filename": name}, payloadSize=wire_size or len(data),
                     payloadTransferInfo={"port": srv.getsockname()[1]}))

blob = os.urandom(20_000_000)
give("big.zip", blob)
path = expect("received", 30)[1]
assert open(path, "rb").read() == blob and path == down + "/big.zip"
print("ok receive 20 MB")
give("big.zip", b"second")
assert expect("received")[1] == down + "/big (1).zip"
print("ok no overwrite")
give("../../escape ü.txt", b"x")
assert expect("received")[1] == down + "/escape ü.txt" and not os.path.exists(work + "/escape ü.txt")
print("ok path traversal blocked, unicode kept")
give("short.bin", b"abc", wire_size=10)
expect("error")
assert not os.path.exists(down + "/short.bin") and not [f for f in os.listdir(down) if f.startswith(".foxkdc")]
print("ok truncated file discarded")
s.sendall(packet("kdeconnect.share.request", {"filename": "empty"}, payloadSize=0))
assert expect("received")[1].endswith("/empty")
print("ok empty file")

out = work + "/to pc.bin"
open(out, "wb").write(blob)
command("send " + out)
p = readline(s)
assert p["body"]["filename"] == "to pc.bin" and p["payloadSize"] == len(blob)
raw = socket.create_connection(("127.0.0.1", p["payloadTransferInfo"]["port"]), 5)
with context(False, pem).wrap_socket(raw) as t:
    got = bytearray()
    while len(got) < len(blob):
        chunk = t.recv(65536)
        assert chunk
        got += chunk
assert got == blob
expect("sent", 30)
print("ok send 20 MB")

# reconnect stays paired
s.close(); expect("gone")
s = connect()
assert expect("device")[2] == "paired"
print("ok stays paired after reconnect")

# same device id, different certificate
s.close(); expect("gone")
_, _, other = identity("evil")
k = x509.load_pem_x509_certificate(open(pem, "rb").read())
key = rsa.generate_private_key(65537, 2048)
forged = x509.CertificateBuilder().subject_name(k.subject).issuer_name(k.issuer).public_key(key.public_key()) \
    .serial_number(2).not_valid_before(k.not_valid_before_utc).not_valid_after(k.not_valid_after_utc).sign(key, hashes.SHA256())
pem = work + "/forged.pem"
open(pem, "wb").write(key.private_bytes(ser.Encoding.PEM, ser.PrivateFormat.PKCS8, ser.NoEncryption())
                      + forged.public_bytes(ser.Encoding.PEM))
try: connect()
except (OSError, ValueError): pass
assert "does not match" in expect("error")[1]
print("ok impostor refused")

# discovery the other way round: PC broadcasts, phone dials in
me, cert, pem = identity("pc2")
srv = socket.create_server(("127.0.0.1", 1755))
srv.settimeout(8)
u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
u.sendto(packet("kdeconnect.identity", {"deviceId": me, "deviceName": "PC2", "protocolVersion": 8, "tcpPort": 1755}),
         ("127.0.0.1", 1716))
c, _ = srv.accept()
line = b""
while not line.endswith(b"\n"): line += c.recv(1)
assert json.loads(line)["body"]["targetDeviceId"] == me
t = context(False, pem).wrap_socket(c)
t.settimeout(8)
t.sendall(full(me)); readline(t)
ev = expect("device"); assert ev[1] == me, ev
print("ok PC-initiated discovery")

# junk must not crash it
for junk in (b"{" * 5000 + b"\n", b"\xff\x00\n", b'{"type":"kdeconnect.identity","body":{}}\n'):
    j = socket.create_connection(("127.0.0.1", int(port)), 5); j.sendall(junk); j.close()
    u.sendto(junk, ("127.0.0.1", 1716))
time.sleep(1)
assert proc.poll() is None
command("quit")
assert proc.wait(10) == 0
print("ok junk ignored, clean exit")
shutil.rmtree(work)
