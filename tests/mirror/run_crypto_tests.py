import os, subprocess, hashlib
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey, Ed25519PublicKey
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives import serialization as ser
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
def run(*a): return subprocess.check_output(["./test_crypto", *a]).decode().strip()
raw = dict(encoding=ser.Encoding.Raw, format=ser.PublicFormat.Raw)
fails = 0
def check(name, got, want):
    global fails
    if got != want: fails += 1; print("FAIL", name, got, want)
# SHA-512 at several lengths (block-boundary cases)
for n in [0,1,3,111,112,113,127,128,129,255,256,1000]:
    m = os.urandom(n); 
    got = subprocess.check_output(["./test_crypto","sha", m.hex()]) if False else None
    # test binary takes text; use ASCII only
    t = ("a"*n)
    check(f"sha{n}", run("sha", t), hashlib.sha512(t.encode()).hexdigest())
# RFC 7748 X25519 vectors
check("rfc7748-1", run("x","a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4","e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c"), "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552")
check("rfc7748-2", run("x","4b66e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba0d","e5210f12786811d3f4b7959d0538ae2c31dbe7106fc03c3efc4cd549c715a493"), "95cbde9476e8907d7aade45cb4b873f88b595a68799fa152e6f8f7647aac7957")
for i in range(30):
    a = X25519PrivateKey.generate(); b = X25519PrivateKey.generate()
    sa = a.private_bytes(ser.Encoding.Raw, ser.PrivateFormat.Raw, ser.NoEncryption())
    pb = b.public_key().public_bytes(**raw)
    check("x-dh", run("x", sa.hex(), pb.hex()), a.exchange(b.public_key()).hex())
    check("x-pub", run("xpub", sa.hex()), a.public_key().public_bytes(**raw).hex())
# RFC 8032 test 1
check("rfc8032-pub", run("edpub","9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"), "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a")
check("rfc8032-sig", run("sign","9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",""), "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b")
for i in range(40):
    k = Ed25519PrivateKey.generate()
    seed = k.private_bytes(ser.Encoding.Raw, ser.PrivateFormat.Raw, ser.NoEncryption())
    pub = k.public_key().public_bytes(**raw)
    msg = os.urandom(i*3)
    check("ed-pub", run("edpub", seed.hex()), pub.hex())
    sig = k.sign(msg)
    check("ed-sign", run("sign", seed.hex(), msg.hex()), sig.hex())
    check("ed-verify-ok", run("verify", sig.hex(), msg.hex(), pub.hex()), "1")
    bad = bytearray(sig); bad[5] ^= 1
    check("ed-verify-bad", run("verify", bytes(bad).hex(), msg.hex(), pub.hex()), "0")
# AES-CTR incl. odd chunking across calls is covered by single call; compare lengths 1..70
for n in [1,15,16,17,31,32,33,64,70,1000]:
    key, iv, data = os.urandom(16), os.urandom(16), os.urandom(n)
    enc = Cipher(algorithms.AES(key), modes.CTR(iv)).encryptor().update(data)
    check(f"ctr{n}", run("ctr", key.hex(), iv.hex(), data.hex()), enc.hex())
# counter wrap
key = os.urandom(16); iv = b"\xff"*16; data = os.urandom(48)
check("ctr-wrap", run("ctr", key.hex(), iv.hex(), data.hex()), Cipher(algorithms.AES(key), modes.CTR(iv)).encryptor().update(data).hex())
print("ALL PASS" if fails == 0 else f"{fails} FAILURES")
