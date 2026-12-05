import socket, struct, subprocess, time, os, sys, hashlib, plistlib, ctypes, threading
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey, Ed25519PublicKey
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives import serialization as ser
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
raw = dict(encoding=ser.Encoding.Raw, format=ser.PublicFormat.Raw)
PORT = 17000
env = dict(os.environ, AIRPLAY_MIRROR_STDERR="1")
subprocess.run("rm -rf /tmp/mirrortest; mkdir -p /tmp/mirrortest", shell=True)
srv = subprocess.Popen([os.environ.get("BIN","./mirror_test_server"), str(PORT), "/tmp/mirrortest", "25"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env, text=True, bufsize=1)
events = []
def pump(stream, tag):
    for line in stream: events.append((tag, line.rstrip()))
threading.Thread(target=pump, args=(srv.stdout, "out"), daemon=True).start()
threading.Thread(target=pump, args=(srv.stderr, "log"), daemon=True).start()
for _ in range(50):
    if any("READY" in e[1] for e in events): break
    time.sleep(0.1)
assert any("READY" in e[1] for e in events), events
fails = []
def check(name, cond, extra=""):
    print(("PASS " if cond else "FAIL ") + name + (" " + str(extra) if (extra and not cond) else ""))
    if not cond: fails.append(name)

cseq = [0]
def rtsp(sock, method, uri, body=b"", headers=None, expect_body=True):
    cseq[0] += 1
    h = {"CSeq": cseq[0], "User-Agent": "AirPlay/845.5.1", "Content-Length": len(body)}
    h.update(headers or {})
    msg = f"{method} {uri} RTSP/1.0\r\n" + "".join(f"{k}: {v}\r\n" for k, v in h.items()) + "\r\n"
    sock.sendall(msg.encode() + body)
    buf = b""
    while b"\r\n\r\n" not in buf: 
        d = sock.recv(4096)
        if not d: break
        buf += d
    head, _, rest = buf.partition(b"\r\n\r\n")
    lines = head.decode().split("\r\n"); status = lines[0]
    hd = {l.split(":",1)[0].lower(): l.split(":",1)[1].strip() for l in lines[1:] if ":" in l}
    n = int(hd.get("content-length", 0))
    while len(rest) < n: rest += sock.recv(4096)
    return status, hd, rest[:n]

# ---- 1. /info
s = socket.create_connection(("127.0.0.1", PORT))
st, hd, body = rtsp(s, "GET", "/info")
info = plistlib.loads(body)
check("info status", st.startswith("RTSP/1.0 200"), st)
check("info content-type", hd.get("content-type") == "application/x-apple-binary-plist")
check("info keys", all(k in info for k in ["deviceID","features","pk","name","displays","statusFlags","model"]), list(info))
check("info name", info["name"] == "Notch Video")
check("info features", info["features"] == 0x5A7FFEE6, hex(info["features"]))
check("info cseq echoed", hd.get("cseq") == str(cseq[0]))
srv_pk = info["pk"]; check("info pk is 32 bytes", len(srv_pk) == 32)
# identity persisted
seed = open("/tmp/mirrortest/mirror_identity.bin","rb").read()
check("identity file", len(seed) == 32 and Ed25519PrivateKey.from_private_bytes(seed).public_key().public_bytes(**raw) == srv_pk)
st, hd, body = rtsp(s, "POST", "/pair-setup")
check("pair-setup returns pk", body == srv_pk)

# ---- 2. pair-verify (real X25519/Ed25519/AES-CTR on this side)
cx = X25519PrivateKey.generate(); ce = Ed25519PrivateKey.generate()
cxp = cx.public_key().public_bytes(**raw); cep = ce.public_key().public_bytes(**raw)
st, hd, body = rtsp(s, "POST", "/pair-verify", b"\x01\x00\x00\x00" + cxp + cep)
check("pair-verify r1 status", st.startswith("RTSP/1.0 200"), st); check("pair-verify r1 size", len(body) == 96, len(body))
sx = body[:32]; shared = cx.exchange(X25519PublicKey.from_public_bytes(sx))
key = hashlib.sha512(b"Pair-Verify-AES-Key" + shared).digest()[:16]; iv = hashlib.sha512(b"Pair-Verify-AES-IV" + shared).digest()[:16]
ctr = Cipher(algorithms.AES(key), modes.CTR(iv)).encryptor()
srv_sig = ctr.update(body[32:])
try: Ed25519PublicKey.from_public_bytes(srv_pk).verify(srv_sig, sx + cxp); ok = True
except Exception as e: ok = False
check("server signature valid", ok)
csig = ctr.update(ce.sign(cxp + sx))
st, hd, body = rtsp(s, "POST", "/pair-verify", b"\x00\x00\x00\x00" + csig)
check("pair-verify r2 accepted", st.startswith("RTSP/1.0 200"), st)
# a forged signature must be refused (on a fresh connection)
s2 = socket.create_connection(("127.0.0.1", PORT))
st, hd, b2 = rtsp(s2, "POST", "/pair-verify", b"\x01\x00\x00\x00" + cxp + cep)
st, hd, _ = rtsp(s2, "POST", "/pair-verify", b"\x00\x00\x00\x00" + os.urandom(64))
check("forged signature rejected (470)", st.startswith("RTSP/1.0 470"), st); s2.close()

# ---- 3. fp-setup
FP = ctypes.CDLL("./libplayfair.so")
for mode in range(4):
    sx_ = socket.create_connection(("127.0.0.1", PORT))
    m1 = b"FPLY\x03\x01\x01\x00\x00\x00\x00\x04\x02\x00" + bytes([mode]) + b"\xbb"
    st, hd, body = rtsp(sx_, "POST", "/fp-setup", m1)
    check(f"fp-setup msg1 mode {mode}", len(body) == 142 and body[:4] == b"FPLY" and body[13] == mode, (len(body), body[:14].hex()))
    sx_.close()
m1 = b"FPLY\x03\x01\x01\x00\x00\x00\x00\x04\x02\x00\x03\xbb"
st, hd, body = rtsp(s, "POST", "/fp-setup", m1); check("fp msg1 on main conn", len(body) == 142)
msg3 = b"FPLY\x03\x01\x03\x00\x00\x00\x00\x98\x03" + os.urandom(151)   # byte 12 = mode, as in a real msg3
st, hd, body = rtsp(s, "POST", "/fp-setup", msg3)
check("fp msg3 reply", len(body) == 32 and body[:4] == b"FPLY" and body[12:] == msg3[144:164], body.hex())
s3 = socket.create_connection(("127.0.0.1", PORT))
st, hd, body = rtsp(s3, "POST", "/fp-setup", msg3); check("fp msg3 without msg1 refused", st.startswith("RTSP/1.0 400"), st)
st, hd, body = rtsp(s3, "POST", "/fp-setup", b"FPLY\x03\x01\x01\x00\x00\x00\x00\x04\x02\x00\x03\xbb")
bad = msg3[:12] + b"\x98" + msg3[13:]
st, hd, body = rtsp(s3, "POST", "/fp-setup", bad); check("fp msg3 with a hostile mode byte refused (would crash playfair)", st.startswith("RTSP/1.0 400"), st); s3.close()

# ---- 4. SETUP (session) + clock sync
tsock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); tsock.bind(("127.0.0.1", 0)); tport = tsock.getsockname()[1]
ekey = os.urandom(72); eiv = os.urandom(16)
setup1 = plistlib.dumps({"deviceID":"11:22:33:44:55:66","model":"iPhone14,5","name":"Test iPhone","ekey":ekey,"eiv":eiv,
                         "timingProtocol":"NTP","timingPort":tport,"isRemoteControlOnly":False}, fmt=plistlib.FMT_BINARY)
st, hd, body = rtsp(s, "SETUP", "rtsp://127.0.0.1/1234", setup1, {"Content-Type":"application/x-apple-binary-plist"})
check("SETUP session status", st.startswith("RTSP/1.0 200"), st)
r1 = plistlib.loads(body); check("SETUP session reply", r1.get("eventPort") == 0 and r1.get("timingPort", 0) > 0, r1)
tsock.settimeout(4)
try: pkt, _ = tsock.recvfrom(128); check("server asks us for the time (32-byte NTP packet)", len(pkt) == 32 and pkt[0] == 0x80 and pkt[1] == 0xd2, pkt.hex())
except Exception as e: check("server asks us for the time", False, e)

# ---- 5. SETUP (streams)
sid = 17218493625302716837   # > 2^63: must round-trip as unsigned
setup2 = plistlib.dumps({"streams":[{"type":110,"streamConnectionID":sid},{"type":96,"ct":2,"spf":352,"audioFormat":0x40000,"controlPort":55001}]}, fmt=plistlib.FMT_BINARY) if sid < 2**63 else None
if setup2 is None:   # plistlib refuses uint64 > int64 in binary: build the bplist by hand for this one stream id
    def bp_int8(v): return b"\x13" + struct.pack(">Q", v)
    # tiny hand-made bplist: {streams:[{type:110, streamConnectionID:sid},{type:96}]}
    objs = []
    def add(b): objs.append(b); return len(objs) - 1
    # ids: 0 root dict, 1 "streams", 2 array, 3 dict a, 4 "type", 5 110, 6 "streamConnectionID", 7 sid, 8 dict b, 9 96
    def s_(t): return (bytes([0x50 | len(t)]) if len(t) < 15 else bytes([0x5F, 0x10, len(t)])) + t.encode()
    def d_(keys, vals): return bytes([0xD0 | len(keys)]) + bytes(keys) + bytes(vals)
    objs = [d_([1],[2]), s_("streams"), bytes([0xA2,3,8]), d_([4,6],[5,7]), s_("type"), b"\x10\x6e", s_("streamConnectionID"), bp_int8(sid), d_([4],[9]), b"\x10\x60"]
    out = b"bplist00"; offs = []
    for o in objs: offs.append(len(out)); out += o
    tab = len(out); out += bytes(offs)
    out += b"\x00"*6 + bytes([1,1]) + struct.pack(">QQQ", len(objs), 0, tab)
    setup2 = out
st, hd, body = rtsp(s, "SETUP", "rtsp://127.0.0.1/1234", setup2, {"Content-Type":"application/x-apple-binary-plist"})
check("SETUP streams status", st.startswith("RTSP/1.0 200"), st)
r2 = plistlib.loads(body); streams = r2["streams"]
check("SETUP streams reply", streams[0]["type"] == 110 and streams[0]["dataPort"] > 0 and streams[1]["type"] == 96 and streams[1]["dataPort"] > 0 and streams[1]["controlPort"] > 0, r2)
vport = streams[0]["dataPort"]

# ---- 6. video: encrypt like the iPhone would (key from playfair + ECDH, then per-stream hash) and send
km = ctypes.create_string_buffer(msg3, 164); ek = ctypes.create_string_buffer(ekey, 72); out16 = ctypes.create_string_buffer(16)
FP.playfair_decrypt(km, ek, out16)
aes = hashlib.sha512(out16.raw + shared).digest()[:16]
vk = hashlib.sha512(b"AirPlayStreamKey" + str(sid).encode() + aes).digest()[:16]; vi = hashlib.sha512(b"AirPlayStreamIV" + str(sid).encode() + aes).digest()[:16]
venc = Cipher(algorithms.AES(vk), modes.CTR(vi)).encryptor()
v = socket.create_connection(("127.0.0.1", vport))
def pkt(kind, payload, ts=0x1122334455667788):
    return struct.pack("<I", len(payload)) + bytes([kind, 0, 0, 0]) + struct.pack("<Q", ts) + b"\x00"*112 + payload
avcc = bytes([1,0x64,0,0x28,0xFF,0xE1,0,4,0x67,1,2,3,1,0,2,0x68,9])
v.sendall(pkt(1, avcc))
idr_nal = bytes([0x65]) + os.urandom(1999); p_nal = bytes([0x41]) + os.urandom(499); sei = bytes([0x06,1,2,3])
idr = struct.pack(">I", len(sei)) + sei + struct.pack(">I", len(idr_nal)) + idr_nal
pf = struct.pack(">I", len(p_nal)) + p_nal
v.sendall(pkt(0, venc.update(idr))); v.sendall(pkt(0, venc.update(pf)))
v.sendall(pkt(2, b"")); v.sendall(pkt(0, venc.update(pf)))      # heartbeat in between; continues the keystream
# ---- 6b. sound: AES-CBC (session key + eiv, IV restarts every packet) over RTP, ALAC "escape" frames
aport = streams[1]["dataPort"]; asock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
def alac_escape(left, right):
    bits = "001" + "0000" + "0"*12 + "1" + "00" + "1" + format(len(left), "032b")      # CPE, instance, unused, hasSize, extra=0, not compressed
    for l, r in zip(left, right): bits += format(l & 0xFFFF, "016b") + format(r & 0xFFFF, "016b")
    bits += "111"; bits += "0" * (-len(bits) % 8)
    return int(bits, 2).to_bytes(len(bits)//8, "big")
def audio_pkt(seq, payload):
    enc = Cipher(algorithms.AES(aes), modes.CBC(eiv)).encryptor(); full = len(payload) & ~15
    body = enc.update(payload[:full]) + payload[full:]
    return bytes([0x80, 0x60]) + struct.pack(">HII", seq, seq*352, 0xCAFE) + body
L = [i for i in range(352)]; R = [-i for i in range(352)]
asock.sendto(audio_pkt(100, alac_escape(L, R)), ("127.0.0.1", aport))
asock.sendto(audio_pkt(101, alac_escape(L, R)), ("127.0.0.1", aport))
asock.sendto(audio_pkt(99, alac_escape(L, R)), ("127.0.0.1", aport))                 # late: must be ignored
asock.sendto(bytes([0x80, 0xd4]) + b"\x00"*20, ("127.0.0.1", streams[1]["controlPort"]))   # a sync packet on the control port: ignored
st, hd, body = rtsp(s, "SET_PARAMETER", "rtsp://127.0.0.1/1234", b"volume: -12.500000\r\n", {"Content-Type":"text/parameters"}); check("SET_PARAMETER volume", st.startswith("RTSP/1.0 200"), st)
st, hd, body = rtsp(s, "FLUSH", "rtsp://127.0.0.1/1234", headers={"RTP-Info": "seq=200;rtptime=1"}); check("FLUSH", st.startswith("RTSP/1.0 200"), st)
time.sleep(1.0)
txt = "\n".join(e[1] for e in events)
check("event: connected", "EVENT connected Test iPhone" in txt)
check("event: config", "EVENT config 17 first=01" in txt, txt[-600:])
check("event: IDR frame decrypted + Annex B", f"EVENT frame {len(idr)} idr=1 ts=1234605616436508552 start=00000001 nal=06" in txt, txt[-800:])
check("event: P frame decrypted", f"EVENT frame {len(pf)} idr=0" in txt)
check("event: 3 frames total", txt.count("EVENT frame") == 3, txt.count("EVENT frame"))
check("event: phone model reported (before connected)", "EVENT model iPhone14,5" in txt and txt.index("EVENT model") < txt.index("EVENT connected"), txt[-400:])
check("audio: 2 packets decrypted + decoded (late one dropped)", txt.count("EVENT audio frames=") == 2, txt.count("EVENT audio frames="))
check("audio: samples are exactly what was sent", "EVENT audio frames=352 rate=44100 first=0,0 sum=%d" % (sum(L)+sum(R)) in txt, [l for l in txt.split("\n") if "audio" in l])
check("audio: phone volume delivered", "EVENT volume -12.50" in txt)
check("audio: flush delivered", "EVENT audio-flush" in txt)

# ---- 6c. AAC-ELD sound, what a real iPhone sends for a mirrored screen (ct 8, 480 samples/packet): replace the ALAC stream
# and send 8 encrypted packets made with the Fraunhofer encoder; expected output = the Fraunhofer decoder's own PCM.
td0 = plistlib.dumps({"streams":[{"type":96}]}, fmt=plistlib.FMT_BINARY)
st, hd, body = rtsp(s, "TEARDOWN", "rtsp://127.0.0.1/1234", td0); check("ELD: ALAC stream torn down", st.startswith("RTSP/1.0 200"), st)
setup3 = plistlib.dumps({"streams":[{"type":96,"ct":8,"spf":480,"audioFormat":0x1000000,"controlPort":55003}]}, fmt=plistlib.FMT_BINARY)
st, hd, body = rtsp(s, "SETUP", "rtsp://127.0.0.1/1234", setup3, {"Content-Type":"application/x-apple-binary-plist"}); check("ELD: SETUP ct 8 accepted", st.startswith("RTSP/1.0 200"), st)
eport = plistlib.loads(body)["streams"][0]["dataPort"]
here = os.path.dirname(os.path.abspath(__file__))
eld_raw = open(os.path.join(here, "eld_test.frames"), "rb").read(); eld_ref = open(os.path.join(here, "eld_test.ref.pcm"), "rb").read()
eld_frames = []; o = 0
while o < len(eld_raw):
    n = struct.unpack("<H", eld_raw[o:o+2])[0]; eld_frames.append(eld_raw[o+2:o+2+n]); o += 2 + n
esock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
for i, fr in enumerate(eld_frames):
    esock.sendto(audio_pkt(500 + i, fr), ("127.0.0.1", eport)); time.sleep(0.02)
time.sleep(0.6)
txt = "\n".join(e[1] for e in events)
exp = [sum(struct.unpack("<%dh" % 960, eld_ref[i*1920:(i+1)*1920])) for i in range(len(eld_frames))]
got = [int(l.split("sum=")[1]) for l in txt.split("\n") if "EVENT audio frames=480 rate=44100" in l]
check("ELD: %d packets decrypted + decoded" % len(eld_frames), len(got) == len(eld_frames), got)
check("ELD: every packet gives 480 stereo frames at 44100 Hz", all("frames=480 rate=44100" in l for l in txt.split("\n") if "EVENT audio frames=480" in l))
check("ELD: decoded sound matches the Fraunhofer decoder (sums within rounding)", len(got) == len(exp) and all(abs(g - e) <= 400 for g, e in zip(got, exp)), list(zip(got, exp)))
check("ELD: no decode errors logged", "could not be decoded" not in txt and "not supported" not in txt)
check("no undecodable frames", "did not decrypt" not in txt)

# ---- 7. misc RTSP + teardown
st, hd, body = rtsp(s, "RECORD", "rtsp://127.0.0.1/1234"); check("RECORD", st.startswith("RTSP/1.0 200") and hd.get("session") == "1")
st, hd, body = rtsp(s, "GET_PARAMETER", "rtsp://127.0.0.1/1234", b"volume\r\n", {"Content-Type":"text/parameters"}); check("GET_PARAMETER volume", body == b"volume: 0.000000\r\n", body)
st, hd, body = rtsp(s, "OPTIONS", "*"); check("OPTIONS", "SETUP" in hd.get("public",""))
st, hd, body = rtsp(s, "POST", "/feedback"); check("feedback", st.startswith("RTSP/1.0 200"))
st, hd, body = rtsp(s, "GET", "/nonsense"); check("unknown route is 501 not a crash", st.startswith("RTSP/1.0 501"), st)
td = plistlib.dumps({"streams":[{"type":96}]}, fmt=plistlib.FMT_BINARY)
st, hd, body = rtsp(s, "TEARDOWN", "rtsp://127.0.0.1/1234", td); check("partial TEARDOWN keeps video up", st.startswith("RTSP/1.0 200") and "EVENT disconnected" not in "\n".join(e[1] for e in events))
st, hd, body = rtsp(s, "TEARDOWN", "rtsp://127.0.0.1/1234"); check("full TEARDOWN", st.startswith("RTSP/1.0 200") and hd.get("connection") == "close")
time.sleep(0.7)
txt = "\n".join(e[1] for e in events)
check("event: disconnected", "EVENT disconnected" in txt)
# server must still accept a new phone afterwards
s4 = socket.create_connection(("127.0.0.1", PORT)); st, hd, body = rtsp(s4, "GET", "/info"); check("still serving after teardown", st.startswith("RTSP/1.0 200")); s4.close()
# garbage / abuse
for junk in [b"\x00\x01\x02garbage\r\n\r\n", b"GET\r\n\r\n", b"POST /fp-setup RTSP/1.0\r\nContent-Length: 99999999999\r\n\r\n"]:
    g = socket.create_connection(("127.0.0.1", PORT)); g.sendall(junk); time.sleep(0.2); g.close()
s5 = socket.create_connection(("127.0.0.1", PORT)); st, hd, body = rtsp(s5, "GET", "/info"); check("survives junk connections", st.startswith("RTSP/1.0 200")); s5.close()
srv.terminate(); time.sleep(0.3)
print("\n=== server log tail ===")
for e in events[-0:]:
    if e[0] == "log": print(e[1])
print("\nALL PASS" if not fails else f"\n{len(fails)} FAILED: {fails}")
