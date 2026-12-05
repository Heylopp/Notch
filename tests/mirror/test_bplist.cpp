#include "Bplist.h"
#include <cstdio>
#include <fstream>
#include <iterator>
#include <iostream>
static void dump(const bplist::Value& v, int ind = 0) {
    std::string pad(ind, ' ');
    switch (v.type) {
    case bplist::Value::Null: printf("null"); break;
    case bplist::Value::Bool: printf(v.b ? "true" : "false"); break;
    case bplist::Value::Int: printf("%llu", (unsigned long long)v.i); break;
    case bplist::Value::Real: printf("%g", v.r); break;
    case bplist::Value::Str: printf("\"%s\"", v.s.c_str()); break;
    case bplist::Value::Data: printf("data:"); for (auto b : v.d) printf("%02x", b); break;
    case bplist::Value::Array: printf("["); for (size_t i = 0; i < v.a.size(); ++i) { if (i) printf(", "); dump(v.a[i], ind); } printf("]"); break;
    case bplist::Value::Dict: printf("{"); for (size_t i = 0; i < v.m.size(); ++i) { if (i) printf(", "); printf("\"%s\": ", v.m[i].first.c_str()); dump(v.m[i].second, ind); } printf("}"); break;
    }
}
int main(int argc, char** argv) {
    std::string mode = argv[1];
    if (mode == "read") {            // read bplist from stdin, print
        std::vector<uint8_t> b((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
        bplist::Value v; if (!bplist::parse(b.data(), b.size(), v)) { printf("PARSE FAIL\n"); return 1; }
        dump(v); printf("\n");
    } else {                          // write a sample to stdout
        using bplist::Value;
        Value root = Value::dict();
        root.set("name", Value::string("Notch Video")).set("uni", Value::string(std::string("caf\xC3\xA9 \xF0\x9F\x8E\xAC")))
            .set("small", Value::integer(7)).set("mid", Value::integer(300)).set("big", Value::integer(70000)).set("huge", Value::integer(0x1122334455667788ULL))
            .set("yes", Value::boolean(true)).set("no", Value::boolean(false)).set("pi", Value::real(3.5));
        uint8_t k[32]; for (int i = 0; i < 32; ++i) k[i] = (uint8_t)i;
        root.set("pk", Value::data(k, 32));
        Value disp = Value::dict(); disp.set("width", Value::integer(1920)).set("uuid", Value::string("e5f7a168-f1f9-4f51-9f9e-6a9cc0c8cc9f"));
        Value arr = Value::array(); arr.push(disp); Value two = Value::dict(); two.set("type", Value::integer(100)); arr.push(two);
        root.set("displays", arr);
        std::string longS(300, 'x'); root.set("long", Value::string(longS));
        auto out = bplist::serialize(root);
        fwrite(out.data(), 1, out.size(), stdout);
    }
}
