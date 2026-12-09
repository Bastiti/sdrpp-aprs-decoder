#include "ax25.h"
#include <cstdio>
#include <cstdlib>

namespace aprs {

static bool parseAddress(const uint8_t* p, Ax25Address& a) {
    a.call.clear();
    for (int i = 0; i < 6; i++) {
        if (p[i] & 1) { return false; }   // the extension bit is only allowed in the SSID byte
        char c = (char)(p[i] >> 1);
        if (c == ' ') { continue; }
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z'))) { return false; }
        a.call += c;
    }
    if (a.call.empty()) { return false; }
    a.ssid = (p[6] >> 1) & 0x0F;
    a.hbit = (p[6] & 0x80) != 0;
    return true;
}

bool parseAx25(const std::vector<uint8_t>& f, Ax25Frame& out) {
    out = Ax25Frame();
    size_t n = f.size(), pos = 0;
    if (n < 15) { return false; }
    if (!parseAddress(&f[0], out.dest) || !parseAddress(&f[7], out.src)) { return false; }
    pos = 14;
    bool last = f[13] & 1;
    while (!last) {
        if (pos + 7 > n || out.digis.size() >= 8) { return false; }
        Ax25Address d;
        if (!parseAddress(&f[pos], d)) { return false; }
        last = f[pos + 6] & 1;
        out.digis.push_back(d);
        pos += 7;
    }
    if (pos >= n) { return false; }
    out.control = f[pos++];
    // I frames and UI frames carry a PID
    if ((out.control & 1) == 0 || out.isUI()) {
        if (pos >= n) { return false; }
        out.pid = f[pos++];
        out.hasPid = true;
    }
    out.info.assign(f.begin() + pos, f.end());
    return true;
}

std::string Ax25Frame::path() const {
    std::string s = dest.str();
    int lastRep = -1;
    for (int i = 0; i < (int)digis.size(); i++) {
        if (digis[i].hbit) { lastRep = i; }
    }
    for (int i = 0; i < (int)digis.size(); i++) {
        s += "," + digis[i].str();
        if (i == lastRep) { s += "*"; }
    }
    return s;
}

std::string printable(const std::string& s) {
    std::string out;
    size_t end = s.size();
    while (end && (s[end - 1] == '\r' || s[end - 1] == '\n')) { end--; }
    for (size_t i = 0; i < end; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7F) {
            char b[8];
            snprintf(b, sizeof b, "<0x%02x>", c);
            out += b;
        }
        else { out += (char)c; }
    }
    return out;
}

std::string Ax25Frame::tnc2() const { return src.str() + ">" + path() + ":" + printable(info); }

static void putAddress(std::vector<uint8_t>& f, std::string s, bool last, bool hbit) {
    if (!s.empty() && s.back() == '*') {
        s.pop_back();
        hbit = true;
    }
    int ssid = 0;
    size_t dash = s.find('-');
    if (dash != std::string::npos) {
        ssid = atoi(s.c_str() + dash + 1) & 15;
        s.resize(dash);
    }
    for (int i = 0; i < 6; i++) { f.push_back((uint8_t)((i < (int)s.size() ? s[i] : ' ') << 1)); }
    f.push_back((uint8_t)(0x60 | (ssid << 1) | (hbit ? 0x80 : 0) | (last ? 1 : 0)));
}

std::vector<uint8_t> buildAx25(const std::string& src, const std::string& dest, const std::vector<std::string>& digis,
                               const std::string& info) {
    std::vector<uint8_t> f;
    putAddress(f, dest, false, true);   // command frame: C bit set on the destination
    putAddress(f, src, digis.empty(), false);
    for (size_t i = 0; i < digis.size(); i++) { putAddress(f, digis[i], i + 1 == digis.size(), false); }
    f.push_back(0x03);
    f.push_back(0xF0);
    f.insert(f.end(), info.begin(), info.end());
    return f;
}

std::vector<uint8_t> kissEncode(const std::vector<uint8_t>& frame) {
    std::vector<uint8_t> k = { 0xC0, 0x00 };
    for (uint8_t b : frame) {
        if (b == 0xC0) {
            k.push_back(0xDB);
            k.push_back(0xDC);
        }
        else if (b == 0xDB) {
            k.push_back(0xDB);
            k.push_back(0xDD);
        }
        else { k.push_back(b); }
    }
    k.push_back(0xC0);
    return k;
}

} // namespace aprs
