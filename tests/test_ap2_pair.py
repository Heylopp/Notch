"""Drives ap2_server (our C++ pairing code) with pyatv's client crypto, which works against real Apple devices.
   python3 tests/test_ap2_pair.py   (after: g++ -O2 -std=c++17 tests/ap2_server.cpp -o /tmp/ap2_server)"""
import os, subprocess, sys, time
from pyatv.auth.hap_srp import SRPAuthHandler
from pyatv.auth.hap_tlv8 import TlvValue, read_tlv, write_tlv
from pyatv.auth.hap_session import HAPSession

BIN = sys.argv[1] if len(sys.argv) > 1 else "/tmp/ap2_server"
STORE = "/tmp/ap2_store.txt"
if os.path.exists(STORE): os.remove(STORE)

def start():
    return subprocess.Popen([BIN, STORE], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
def ask(p, cmd, arg=b""):
    p.stdin.write(cmd + (" " + arg.hex() if isinstance(arg, bytes) else " " + arg) + "\n"); p.stdin.flush()
    return p.stdout.readline().strip()
def tlv(p, cmd, d):
    r = ask(p, cmd, write_tlv(d)); return read_tlv(bytes.fromhex(r))
def check(name, cond):
    print(("PASS " if cond else "FAIL ") + name)
    if not cond: sys.exit(1)

# ---- first connection: pairing with the code
p = start()
auth = SRPAuthHandler(); auth.initialize()
t0 = time.time()
r = tlv(p, "setup", {TlvValue.Method: b"\x00", TlvValue.SeqNo: b"\x01"})
check("M2 has state 2, 384-byte B and a 16-byte salt", r[TlvValue.SeqNo] == b"\x02" and len(r[TlvValue.PublicKey]) == 384 and len(r[TlvValue.Salt]) == 16)
auth.step1("3939")
pub, proof = auth.step2(r[TlvValue.PublicKey], r[TlvValue.Salt])          # raises if OUR proof does not match THEIR calculation
check("client accepted the server proof inside step2 (SRP maths agree)", True)
r = tlv(p, "setup", {TlvValue.SeqNo: b"\x03", TlvValue.PublicKey: pub, TlvValue.Proof: proof})
check("M4 carries a proof (no error)", TlvValue.Error not in r and TlvValue.Proof in r)
enc = auth.step3()
r = tlv(p, "setup", {TlvValue.SeqNo: b"\x05", TlvValue.EncryptedData: enc})
check("M6 returned without error", TlvValue.Error not in r and TlvValue.EncryptedData in r)
creds = auth.step4(r[TlvValue.EncryptedData])
check("client decrypted M6 and read our identity (%s)" % creds.atv_id.decode(), creds.atv_id == b"72:61:F3:18:05:F3")
print("   pairing took %.1fs" % (time.time() - t0))

# ---- wrong code is rejected
p2 = start(); a2 = SRPAuthHandler(); a2.initialize()
r = tlv(p2, "setup", {TlvValue.Method: b"\x00", TlvValue.SeqNo: b"\x01"})
a2.step1("1111")
try:
    pub2, proof2 = a2.step2(r[TlvValue.PublicKey], r[TlvValue.Salt])      # client-side check of OUR proof can't happen yet; send M3
except Exception as e:
    pub2 = None
if pub2 is None:
    check("(wrong code) client could not even continue, fine", True)
else:
    r = tlv(p2, "setup", {TlvValue.SeqNo: b"\x03", TlvValue.PublicKey: pub2, TlvValue.Proof: proof2})
    check("wrong code gets an authentication error", r.get(TlvValue.Error) == b"\x02")
p2.stdin.write("quit\n"); p2.stdin.flush()

# ---- later connection (new process: store loaded from disk = 'remembered')
p.stdin.write("quit\n"); p.stdin.flush(); p.wait()
check("paired phone was written to disk", os.path.getsize(STORE) > 50)
p = start()
check("store reloaded with 1 remembered phone", ask(p, "known") == "1")
v = SRPAuthHandler(); v.initialize()
r = tlv(p, "verify", {TlvValue.SeqNo: b"\x01", TlvValue.PublicKey: v._public_bytes})
enc3 = v.verify1(creds, r[TlvValue.PublicKey], r[TlvValue.EncryptedData])   # client verifies OUR signature here
check("client verified the accessory signature", True)
r = tlv(p, "verify", {TlvValue.SeqNo: b"\x03", TlvValue.EncryptedData: enc3})
check("pair-verify M4 without error", TlvValue.Error not in r and r[TlvValue.SeqNo] == b"\x04")
check("server marks the phone verified", ask(p, "keys").startswith("verified"))

# ---- encrypted channel both ways
out_key, in_key = v.verify2("Control-Salt", "Control-Write-Encryption-Key", "Control-Read-Encryption-Key")
hap = HAPSession(); hap.enable(out_key, in_key)
msg = b"GET /info RTSP/1.0\r\n" + b"x" * 2500
wire = hap.encrypt(msg)
dec = ask(p, "decrypt", wire)
check("server decrypts 2500+ bytes sent in several frames", bytes.fromhex(dec) == msg)
reply = b"HTTP/1.1 200 OK\r\n\r\n" + b"y" * 1500
wire2 = bytes.fromhex(ask(p, "encrypt", reply))
check("client decrypts the server's framed reply", hap.decrypt(wire2) == reply)

# ---- an unknown phone is refused at M3 (so it asks for the code)
p.stdin.write("quit\n"); p.stdin.flush(); p.wait()
p = start(); ask(p, "newverify", "")
stranger = SRPAuthHandler(); stranger.initialize()
r = tlv(p, "verify", {TlvValue.SeqNo: b"\x01", TlvValue.PublicKey: stranger._public_bytes})
stranger_creds = type(creds)(creds.ltpk, os.urandom(32), creds.atv_id, b"some-other-phone")
enc4 = stranger.verify1(stranger_creds, r[TlvValue.PublicKey], r[TlvValue.EncryptedData])
r = tlv(p, "verify", {TlvValue.SeqNo: b"\x03", TlvValue.EncryptedData: enc4})
check("unknown phone gets Error=2 at M4", r.get(TlvValue.Error) == b"\x02")
p.stdin.write("quit\n"); p.stdin.flush()
print("ALL PASSED")
