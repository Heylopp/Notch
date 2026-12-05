// Line protocol for tests/test_ap2_pair.py:  setup <hex> | verify <hex> | keys | decrypt <hex> | encrypt <hex> | known | quit
#include <iostream>
#include <sstream>
#include <memory>
#include "../AirPlay2Pair.h"
int main(int argc, char** argv) {
    const std::string storePath = argc > 1 ? argv[1] : "";
    ap2::PairStore store(storePath, "72:61:F3:18:05:F3");
    std::unique_ptr<ap2::PairSetup> setup; std::unique_ptr<ap2::PairVerify> verify; ap2::Channel ch;
    std::unique_ptr<ap2::LegacyPinSetup> legacy;
    std::string line;
    while (std::getline(std::cin, line)) {
        const size_t sp = line.find(' '); const std::string cmd = line.substr(0, sp), arg = sp == std::string::npos ? "" : line.substr(sp + 1);
        if (cmd == "setup") { if (!setup) setup.reset(new ap2::PairSetup(store, "3939")); std::cout << ap2::hexOf(setup->step(ap2::fromHex(arg))) << "\n"; }
        else if (cmd == "verify") { if (!verify) verify.reset(new ap2::PairVerify(store)); std::cout << ap2::hexOf(verify->step(ap2::fromHex(arg))) << "\n"; }
        else if (cmd == "newverify") { verify.reset(new ap2::PairVerify(store)); std::cout << "ok\n"; }
        else if (cmd == "keys") { ch.enable(verify->readKey(), verify->writeKey()); std::cout << (verify->verified() ? "verified " : "NOT-verified ") << verify->peerId() << "\n"; }
        else if (cmd == "decrypt") { auto in = ap2::fromHex(arg); ap2::Bytes out; bool ok = ch.decrypt(in.data(), in.size(), out); std::cout << (ok ? ap2::hexOf(out) : std::string("BAD")) << "\n"; }
        else if (cmd == "encrypt") { auto in = ap2::fromHex(arg); std::cout << ap2::hexOf(ch.encrypt(in.data(), in.size())) << "\n"; }
        else if (cmd == "known") { std::cout << store.count() << "\n"; }
        else if (cmd == "l1") {          // l1 <user as text>
            legacy.reset(new ap2::LegacyPinSetup(store, "3939"));
            ap2::Bytes B, salt; legacy->step1(arg, B, salt); std::cout << ap2::hexOf(B) << " " << ap2::hexOf(salt) << "\n";
        }
        else if (cmd == "l2") { size_t p = arg.find(' '); ap2::Bytes M2; bool ok = legacy->step2(ap2::fromHex(arg.substr(0, p)), ap2::fromHex(arg.substr(p + 1)), M2); std::cout << (ok ? ap2::hexOf(M2) : std::string("FAIL ") + ap2::hexOf(legacy->srp().key()) + " " + ap2::hexOf(legacy->srp().dbgWant_)) << "\n"; }
        else if (cmd == "l3") { size_t p = arg.find(' '); ap2::Bytes e, t; bool ok = legacy->step3(ap2::fromHex(arg.substr(0, p)), ap2::fromHex(arg.substr(p + 1)), e, t); std::cout << (ok ? ap2::hexOf(e) + " " + ap2::hexOf(t) + " " + ap2::hexOf(legacy->clientKey()) : std::string("FAIL")) << "\n"; }
        else if (cmd == "gcm") {         // gcm <key> <iv> <plaintext>  -> ciphertext tag
            std::istringstream is(arg); std::string k, iv, pt; is >> k >> iv >> pt;
            ap2::Gcm g(ap2::fromHex(k).data()); ap2::Bytes out; uint8_t tag[16]; g.crypt(true, ap2::fromHex(iv), ap2::fromHex(pt), out, tag);
            std::cout << ap2::hexOf(out) << " " << ap2::hexOf(tag, 16) << "\n";
        }
        else if (cmd == "sha1") { std::cout << ap2::hexOf(ap2::sha1(ap2::fromHex(arg))) << "\n"; }
        else if (cmd == "quit") break;
        std::cout.flush();
    }
}
