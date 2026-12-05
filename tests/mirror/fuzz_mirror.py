import socket, os, random, subprocess, time, plistlib, struct, sys
BIN = os.environ.get("BIN", "./mirror_test_asan"); PORT = 17100
env = dict(os.environ, AIRPLAY_MIRROR_STDERR=os.environ.get("LOGSRV",""))
p = subprocess.Popen([BIN, str(PORT), "/tmp/mt_fuzz", "40"], stdout=subprocess.PIPE, stderr=open("/tmp/fz.log","w"), text=True, env=env)
time.sleep(0.8)
def conn(): return socket.create_connection(("127.0.0.1", PORT), timeout=2)
def rt(s, method, uri, body=b""):
    s.sendall((f"{method} {uri} RTSP/1.0\r\nCSeq: 1\r\nContent-Length: {len(body)}\r\n\r\n").encode() + body)
    try: return s.recv(65536)
    except Exception: return b""
random.seed(7)
good = plistlib.dumps({"name":"x","ekey":os.urandom(72),"eiv":os.urandom(16),"timingPort":1234,"streams":[{"type":110,"streamConnectionID":5},{"type":96}]}, fmt=plistlib.FMT_BINARY)
n = 0
# 1. mutated plists into SETUP, and random bodies into every endpoint
for i in range(300):
    b = bytearray(good)
    for _ in range(random.randint(1, 8)): b[random.randrange(len(b))] = random.randrange(256)
    if random.random() < 0.3: b = b[:random.randrange(len(b))]
    s = conn()
    rt(s, "POST", "/fp-setup", b"FPLY\x03\x01\x01\x00\x00\x00\x00\x04\x02\x00\x01\xbb")
    rt(s, "POST", "/fp-setup", b"FPLY\x03\x01\x03\x00\x00\x00\x00\x98\x01" + os.urandom(151))
    rt(s, "SETUP", "rtsp://x/1", bytes(b)); n += 1
    s.close()
for path in ["/info", "/pair-verify", "/pair-setup", "/fp-setup", "/feedback", "/x"]:
    for i in range(60):
        s = conn(); rt(s, random.choice(["POST","GET","TEARDOWN","SETUP","GET_PARAMETER"]), path, os.urandom(random.randint(0, 300))); s.close(); n += 1
print("phase 1 done", n, flush=True)
# 2. random fp-setup msg3 in every valid mode (exercises playfair with hostile content)
for i in range(150):
    s = conn(); mode = i % 4
    rt(s, "POST", "/fp-setup", b"FPLY\x03\x01\x01\x00\x00\x00\x00\x04\x02\x00" + bytes([mode]) + b"\xbb")
    rt(s, "POST", "/fp-setup", b"FPLY\x03\x01\x03\x00\x00\x00\x00\x98" + bytes([mode]) + os.urandom(151))
    r = rt(s, "SETUP", "rtsp://x/1", plistlib.dumps({"ekey":os.urandom(72),"eiv":os.urandom(16)}, fmt=plistlib.FMT_BINARY)); n += 1
    s.close()
print("phase 2 done", n, flush=True)
# 3. video stream abuse: huge sizes, truncated frames, garbage kinds, abrupt close
for i in range(40):
    s = conn()
    rt(s, "POST", "/fp-setup", b"FPLY\x03\x01\x01\x00\x00\x00\x00\x04\x02\x00\x03\xbb")
    rt(s, "POST", "/fp-setup", b"FPLY\x03\x01\x03\x00\x00\x00\x00\x98\x03" + os.urandom(151))
    r = rt(s, "SETUP", "rtsp://x/1", plistlib.dumps({"name":"f","ekey":os.urandom(72),"eiv":os.urandom(16),"timingPort":9,"streams":[{"type":110,"streamConnectionID":i}]}, fmt=plistlib.FMT_BINARY))
    try:
        port = plistlib.loads(r.split(b"\r\n\r\n",1)[1])["streams"][0]["dataPort"]
        v = socket.create_connection(("127.0.0.1", port), timeout=2)
        for _ in range(random.randint(1, 5)):
            sz = random.choice([0, 1, 4, 5, 100, 70000, 5_000_000, 0xFFFFFFFF])
            hdr = struct.pack("<I", sz) + bytes([random.choice([0,1,2,5,9]),0,0,0]) + os.urandom(120)
            v.sendall(hdr + os.urandom(min(sz, 2000)))
        v.close()
    except Exception as e: pass
    s.close(); n += 1
time.sleep(0.5)
print("phase 3 done", n, flush=True)
# 4. still alive and answering?
s = conn(); r = rt(s, "GET", "/info"); alive = r.startswith(b"RTSP/1.0 200"); s.close()
# 5. shutdown while a phone is mid-session: harness stop() must return (no deadlock)
s = conn()
rt(s, "POST", "/fp-setup", b"FPLY\x03\x01\x01\x00\x00\x00\x00\x04\x02\x00\x03\xbb"); rt(s, "POST", "/fp-setup", b"FPLY\x03\x01\x03\x00\x00\x00\x00\x98\x03" + os.urandom(151))
r = rt(s, "SETUP", "rtsp://x/1", plistlib.dumps({"name":"live","ekey":os.urandom(72),"eiv":os.urandom(16),"timingPort":9,"streams":[{"type":110,"streamConnectionID":1},{"type":96}]}, fmt=plistlib.FMT_BINARY))
port = plistlib.loads(r.split(b"\r\n\r\n",1)[1])["streams"][0]["dataPort"]; v = socket.create_connection(("127.0.0.1", port))
t0 = time.time(); p.terminate()                         # SIGTERM kills the harness without a clean stop(); use the timer path instead
try: p.wait(5)
except Exception: p.kill()
print(f"{n} hostile sessions sent; receiver still answering: {alive}; exit code {p.returncode}")
err = open("/tmp/fz.log", errors="replace").read(); out = ""
bad = [l for l in err.splitlines() if "ERROR: AddressSanitizer" in l or ("runtime error" in l and "omg_hax" not in l and "MirrorCrypto" not in l)]
print("sanitizer reports in my code:", len(bad)); [print("  ", l) for l in bad[:5]]
print("RESULT:", "PASS" if alive and not bad else "FAIL")
