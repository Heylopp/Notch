#include "MirrorCrypto.h"
#include <cstdio>
#include <cstdlib>
#include <string>
using namespace mcrypto;
static void hex(const uint8_t* p, size_t n) { for (size_t i = 0; i < n; ++i) printf("%02x", p[i]); printf("\n"); }
static std::vector<uint8_t> unhex(const char* s) { std::vector<uint8_t> v; for (; s[0] && s[1]; s += 2) { char b[3] = { s[0], s[1], 0 }; v.push_back((uint8_t)strtoul(b, 0, 16)); } return v; }
int main(int argc, char** argv) {
    std::string cmd = argv[1];
    if (cmd == "sha") { std::string m = argv[2]; uint8_t d[64]; Sha512::hash(m.data(), m.size(), d); hex(d, 64); }
    if (cmd == "x") { auto s = unhex(argv[2]); auto p = unhex(argv[3]); uint8_t o[32]; x25519(o, s.data(), p.data()); hex(o, 32); }
    if (cmd == "xpub") { auto s = unhex(argv[2]); uint8_t o[32]; x25519Public(o, s.data()); hex(o, 32); }
    if (cmd == "edpub") { auto s = unhex(argv[2]); uint8_t o[32]; ed25519Public(o, s.data()); hex(o, 32); }
    if (cmd == "sign") { auto s = unhex(argv[2]); auto m = unhex(argv[3]); uint8_t o[64]; ed25519Sign(o, m.data(), m.size(), s.data()); hex(o, 64); }
    if (cmd == "verify") { auto sig = unhex(argv[2]); auto m = unhex(argv[3]); auto p = unhex(argv[4]); printf("%d\n", ed25519Verify(sig.data(), m.data(), m.size(), p.data())); }
    if (cmd == "ctr") { auto k = unhex(argv[2]); auto iv = unhex(argv[3]); auto d = unhex(argv[4]); AesCtr c; c.init(k.data(), iv.data()); c.crypt(d.data(), d.size()); hex(d.data(), d.size()); }
}
