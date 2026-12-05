"""Legacy 'pair-setup-pin' (SRP-2048/SHA-1 + AES-GCM) against pyatv's legacy client. python3 tests/test_ap2_legacy.py [/tmp/ap2_server]"""
import binascii, hashlib, os, subprocess, sys
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from pyatv.protocols.airplay.srp import LegacySRPAuthHandler, new_credentials
BIN = sys.argv[1] if len(sys.argv) > 1 else "/tmp/ap2_server"
def start(*a): return subprocess.Popen([BIN, "", *a], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)
def ask(p, line): p.stdin.write(line + "\n"); p.stdin.flush(); return p.stdout.readline().strip()
def check(n, c):
    print(("PASS " if c else "FAIL ") + n)
    if not c: sys.exit(1)

# primitives
r = ask(start(), "sha1 " + b"abc".hex()); check("SHA-1 matches hashlib", r == hashlib.sha1(b"abc").hexdigest())
key, iv, pt = os.urandom(16), os.urandom(16), os.urandom(32)
p = start(); out, tag = ask(p, f"gcm {key.hex()} {iv.hex()} {pt.hex()}").split()
ref = AESGCM(key).encrypt(iv, pt, None)
check("AES-GCM (16-byte IV) matches OpenSSL", bytes.fromhex(out) + bytes.fromhex(tag) == ref)
for n in (12, 16):
    iv2 = os.urandom(n); out, tag = ask(p, f"gcm {key.hex()} {iv2.hex()} {pt[:20].hex()}").split()
    check(f"AES-GCM {n}-byte IV, 20-byte message", bytes.fromhex(out) + bytes.fromhex(tag) == AESGCM(key).encrypt(iv2, pt[:20], None))

for plus in (True,):
    p = start()
    creds = new_credentials(); h = LegacySRPAuthHandler(creds); h.initialize()
    user = binascii.hexlify(creds.client_id).decode().upper()
    B, salt = ask(p, "l1 " + user).split()
    h.step1(user, 3939)
    pub, proof = h.step2(bytes.fromhex(B), bytes.fromhex(salt))
    pub, proof = binascii.unhexlify(pub).hex(), binascii.unhexlify(proof).hex()          # the real client sends them as raw bytes
    m2 = ask(p, f"l2 {pub} {proof}")
    check("server accepted the client's proof (right code)", not m2.startswith("FAIL"))
    epk, tg = h.step3()
    r = ask(p, f"l3 {epk.hex()} {tg.hex()}")
    check("server decrypted the phone's key (GCM tag ok)", r != "FAIL")
    e_out, t_out, client_pk = r.split()
    check("it is exactly the client's Ed25519 public key", client_pk == h._auth_public.hex())
    # what the phone would do with our answer: decrypt with the base IV (+1 when 'plus')
    sk = binascii.unhexlify(h.session.key)
    k = hashlib.sha512(b"Pair-Setup-AES-Key" + sk).digest()[:16]
    ivb = bytearray(hashlib.sha512(b"Pair-Setup-AES-IV" + sk).digest()[:16])
    ivb[15] = (ivb[15] + 2) & 255                                   # Apple's server answers with the IV + 2 (UxPlay wiki)
    dec = AESGCM(k).decrypt(bytes(ivb), bytes.fromhex(e_out) + bytes.fromhex(t_out), None)
    check(f"our answer decrypts to a 32-byte key (reply IV +2, as Apple does)", len(dec) == 32)
    # wrong code
    p3 = start(); c2 = new_credentials(); h2 = LegacySRPAuthHandler(c2); h2.initialize()
    u2 = binascii.hexlify(c2.client_id).decode().upper(); B2, s2 = ask(p3, "l1 " + u2).split(); h2.step1(u2, 1111)
    try:
        pub2, proof2 = h2.step2(bytes.fromhex(B2), bytes.fromhex(s2)); res = ask(p3, f"l2 {binascii.unhexlify(pub2).hex()} {binascii.unhexlify(proof2).hex()}")
    except Exception: res = "FAIL"
    check("wrong code is refused", res.startswith("FAIL"))
print("ALL PASSED")
