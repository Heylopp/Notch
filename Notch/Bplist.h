#pragma once
// Bplist.h -- a small reader/writer for Apple's binary property lists ("bplist00"). AirPlay speaks them
// in /info and SETUP. Supports what AirPlay uses: dict, array, string, integer, real, bool, data.
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace bplist {

struct Value {
    enum Type { Null, Bool, Int, Real, Str, Data, Array, Dict } type = Null;
    bool b = false;
    uint64_t i = 0;                     // Int (unsigned view)
    double r = 0;
    std::string s;                      // Str (UTF-8)
    std::vector<uint8_t> d;             // Data
    std::vector<Value> a;               // Array
    std::vector<std::pair<std::string, Value>> m;   // Dict, in insertion order

    static Value boolean(bool v) { Value x; x.type = Bool; x.b = v; return x; }
    static Value integer(uint64_t v) { Value x; x.type = Int; x.i = v; return x; }
    static Value real(double v) { Value x; x.type = Real; x.r = v; return x; }
    static Value string(const std::string& v) { Value x; x.type = Str; x.s = v; return x; }
    static Value data(const uint8_t* p, size_t n) { Value x; x.type = Data; x.d.assign(p, p + n); return x; }
    static Value data(const std::vector<uint8_t>& v) { return data(v.data(), v.size()); }
    static Value array() { Value x; x.type = Array; return x; }
    static Value dict() { Value x; x.type = Dict; return x; }

    Value& set(const std::string& key, Value v) { m.emplace_back(key, std::move(v)); return *this; }
    Value& push(Value v) { a.push_back(std::move(v)); return *this; }
    const Value* get(const char* key) const {
        if (type != Dict) return nullptr;
        for (auto& kv : m) if (kv.first == key) return &kv.second;
        return nullptr;
    }
    uint64_t uintOr(const char* key, uint64_t def = 0) const { auto* v = get(key); return v && v->type == Int ? v->i : def; }
    std::string strOr(const char* key, const std::string& def = {}) const { auto* v = get(key); return v && v->type == Str ? v->s : def; }
    bool boolOr(const char* key, bool def = false) const { auto* v = get(key); return v && v->type == Bool ? v->b : def; }
    const std::vector<uint8_t>* dataOf(const char* key) const { auto* v = get(key); return v && v->type == Data ? &v->d : nullptr; }
};

// ------------------------------------------------------------------------------------------- writer
namespace detail {
inline void utf8ToUtf16(const std::string& s, std::vector<uint16_t>& out) {
    for (size_t i = 0; i < s.size();) {
        uint32_t c = (uint8_t)s[i]; int extra = 0;
        if (c >= 0xF0) { c &= 0x07; extra = 3; } else if (c >= 0xE0) { c &= 0x0F; extra = 2; } else if (c >= 0xC0) { c &= 0x1F; extra = 1; }
        ++i;
        for (int k = 0; k < extra && i < s.size(); ++k, ++i) c = (c << 6) | ((uint8_t)s[i] & 0x3F);
        if (c >= 0x10000) { c -= 0x10000; out.push_back((uint16_t)(0xD800 + (c >> 10))); out.push_back((uint16_t)(0xDC00 + (c & 0x3FF))); }
        else out.push_back((uint16_t)c);
    }
}
inline void utf16ToUtf8(const std::vector<uint16_t>& in, std::string& out) {
    for (size_t i = 0; i < in.size(); ++i) {
        uint32_t c = in[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < in.size()) { c = 0x10000 + ((c - 0xD800) << 10) + (in[i + 1] - 0xDC00); ++i; }
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) { out += (char)(0xC0 | (c >> 6)); out += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { out += (char)(0xE0 | (c >> 12)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
        else { out += (char)(0xF0 | (c >> 18)); out += (char)(0x80 | ((c >> 12) & 0x3F)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
    }
}
struct Writer {
    std::vector<uint8_t> out;
    std::vector<uint32_t> offsets;
    static constexpr int kRef = 2;                       // bytes per object reference
    void be(uint64_t v, int n) { for (int k = n - 1; k >= 0; --k) out.push_back((uint8_t)(v >> (8 * k))); }
    void head(uint8_t marker, size_t len) {
        if (len < 15) { out.push_back((uint8_t)(marker | len)); return; }
        out.push_back((uint8_t)(marker | 0x0F));
        if (len < 0x100) { out.push_back(0x10); be(len, 1); } else if (len < 0x10000) { out.push_back(0x11); be(len, 2); }
        else { out.push_back(0x12); be(len, 4); }
    }
    // Objects are laid out breadth-first by assigning ids as containers are written: we first count ids.
    static size_t count(const Value& v) {
        size_t n = 1;
        if (v.type == Value::Array) for (auto& e : v.a) n += count(e);
        if (v.type == Value::Dict) for (auto& kv : v.m) n += 1 + count(kv.second);
        return n;
    }
    // Writes `v` (and its children) with ids starting at `id`; returns the next free id. Container children are
    // written right after the container, so each container needs its children's ids up front.
    size_t write(const Value& v, size_t id) {
        offsets.push_back((uint32_t)out.size());
        size_t next = id + 1;
        switch (v.type) {
        case Value::Null: out.push_back(0x00); break;
        case Value::Bool: out.push_back(v.b ? 0x09 : 0x08); break;
        case Value::Int:
            if (v.i < 0x100) { out.push_back(0x10); be(v.i, 1); } else if (v.i < 0x10000) { out.push_back(0x11); be(v.i, 2); }
            else if (v.i < 0x100000000ULL) { out.push_back(0x12); be(v.i, 4); } else { out.push_back(0x13); be(v.i, 8); }
            break;
        case Value::Real: { out.push_back(0x23); uint64_t bits; std::memcpy(&bits, &v.r, 8); be(bits, 8); break; }
        case Value::Data: head(0x40, v.d.size()); out.insert(out.end(), v.d.begin(), v.d.end()); break;
        case Value::Str: {
            bool ascii = true; for (unsigned char c : v.s) if (c >= 0x80) { ascii = false; break; }
            if (ascii) { head(0x50, v.s.size()); out.insert(out.end(), v.s.begin(), v.s.end()); }
            else { std::vector<uint16_t> u; utf8ToUtf16(v.s, u); head(0x60, u.size()); for (auto c : u) be(c, 2); }
            break; }
        case Value::Array: {
            head(0xA0, v.a.size());
            size_t refAt = out.size(); out.resize(out.size() + v.a.size() * kRef);
            std::vector<size_t> ids;
            for (auto& e : v.a) { ids.push_back(next); next = write(e, next); }
            for (size_t k = 0; k < ids.size(); ++k) { out[refAt + k * kRef] = (uint8_t)(ids[k] >> 8); out[refAt + k * kRef + 1] = (uint8_t)ids[k]; }
            break; }
        case Value::Dict: {
            head(0xD0, v.m.size());
            size_t refAt = out.size(); out.resize(out.size() + v.m.size() * 2 * kRef);
            std::vector<size_t> kids, vids;
            for (auto& kv : v.m) { kids.push_back(next); next = write(Value::string(kv.first), next); }
            for (auto& kv : v.m) { vids.push_back(next); next = write(kv.second, next); }
            for (size_t k = 0; k < kids.size(); ++k) {
                out[refAt + k * kRef] = (uint8_t)(kids[k] >> 8); out[refAt + k * kRef + 1] = (uint8_t)kids[k];
                size_t o = refAt + (kids.size() + k) * kRef;
                out[o] = (uint8_t)(vids[k] >> 8); out[o + 1] = (uint8_t)vids[k];
            }
            break; }
        }
        return next;
    }
};
} // namespace detail

inline std::vector<uint8_t> serialize(const Value& root) {
    detail::Writer w;
    const char magic[] = "bplist00"; w.out.insert(w.out.end(), magic, magic + 8);
    size_t total = detail::Writer::count(root);
    w.write(root, 0);
    uint64_t tableOff = w.out.size();
    // The offsets were pushed in write order, which is the id order (ids are assigned in the same sequence).
    for (auto o : w.offsets) w.be(o, 4);
    for (int k = 0; k < 6; ++k) w.out.push_back(0);
    w.out.push_back(4); w.out.push_back(detail::Writer::kRef);
    w.be(total, 8); w.be(0, 8); w.be(tableOff, 8);
    return w.out;
}

// ------------------------------------------------------------------------------------------- reader
namespace detail {
struct Reader {
    const uint8_t* p; size_t n; size_t offSize = 0, refSize = 0, numObj = 0, tableOff = 0;
    int depth = 0;
    uint64_t rd(size_t pos, size_t sz) const { uint64_t v = 0; for (size_t k = 0; k < sz; ++k) v = (v << 8) | p[pos + k]; return v; }
    bool readLen(size_t& pos, uint8_t low, size_t& len) {
        if (low != 0x0F) { len = low; return true; }
        if (pos >= n) return false;
        uint8_t m = p[pos++]; if ((m & 0xF0) != 0x10) return false;
        size_t sz = (size_t)1 << (m & 0x0F); if (sz > 8 || pos + sz > n) return false;
        len = (size_t)rd(pos, sz); pos += sz; return true;
    }
    bool object(size_t idx, Value& out) {
        if (idx >= numObj || ++depth > 32) return false;
        struct Guard { int& d; ~Guard() { --d; } } g{ depth };
        size_t pos = (size_t)rd(tableOff + idx * offSize, offSize);
        if (pos >= n) return false;
        uint8_t m = p[pos++]; uint8_t hi = m & 0xF0, lo = m & 0x0F;
        switch (hi) {
        case 0x00:
            if (m == 0x08 || m == 0x09) { out = Value::boolean(m == 0x09); return true; }
            out = Value(); return m == 0x00;
        case 0x10: { size_t sz = (size_t)1 << lo; if (sz > 8 || pos + sz > n) return false; out = Value::integer(rd(pos, sz)); return true; }
        case 0x20: {
            size_t sz = (size_t)1 << lo; if ((sz != 4 && sz != 8) || pos + sz > n) return false;
            if (sz == 8) { uint64_t b = rd(pos, 8); double d; std::memcpy(&d, &b, 8); out = Value::real(d); }
            else { uint32_t b = (uint32_t)rd(pos, 4); float f; std::memcpy(&f, &b, 4); out = Value::real(f); }
            return true; }
        case 0x40: { size_t len; if (!readLen(pos, lo, len) || pos + len > n) return false; out = Value::data(p + pos, len); return true; }
        case 0x50: { size_t len; if (!readLen(pos, lo, len) || pos + len > n) return false; out = Value::string(std::string((const char*)p + pos, len)); return true; }
        case 0x60: {
            size_t len; if (!readLen(pos, lo, len) || pos + len * 2 > n) return false;
            std::vector<uint16_t> u(len); for (size_t k = 0; k < len; ++k) u[k] = (uint16_t)rd(pos + k * 2, 2);
            std::string s; utf16ToUtf8(u, s); out = Value::string(s); return true; }
        case 0xA0: {
            size_t len; if (!readLen(pos, lo, len) || pos + len * refSize > n) return false;
            out = Value::array();
            for (size_t k = 0; k < len; ++k) { Value e; if (!object((size_t)rd(pos + k * refSize, refSize), e)) return false; out.a.push_back(std::move(e)); }
            return true; }
        case 0xD0: {
            size_t len; if (!readLen(pos, lo, len) || pos + len * 2 * refSize > n) return false;
            out = Value::dict();
            for (size_t k = 0; k < len; ++k) {
                Value key, val;
                if (!object((size_t)rd(pos + k * refSize, refSize), key) || key.type != Value::Str) return false;
                if (!object((size_t)rd(pos + (len + k) * refSize, refSize), val)) return false;
                out.m.emplace_back(key.s, std::move(val));
            }
            return true; }
        default: return false;
        }
    }
};
} // namespace detail

inline bool parse(const uint8_t* data, size_t n, Value& out) {
    if (n < 8 + 32 || std::memcmp(data, "bplist00", 8) != 0) return false;
    detail::Reader r; r.p = data; r.n = n;
    const uint8_t* t = data + n - 32;
    r.offSize = t[6]; r.refSize = t[7];
    if (r.offSize < 1 || r.offSize > 8 || r.refSize < 1 || r.refSize > 8) return false;
    auto be = [](const uint8_t* q) { uint64_t v = 0; for (int k = 0; k < 8; ++k) v = (v << 8) | q[k]; return v; };
    r.numObj = (size_t)be(t + 8); uint64_t top = be(t + 16); r.tableOff = (size_t)be(t + 24);
    if (r.tableOff + r.numObj * r.offSize > n - 32 || top >= r.numObj) return false;
    return r.object((size_t)top, out);
}

} // namespace bplist
