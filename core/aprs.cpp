#include "aprs.h"
#include "dsp.h"
#include <algorithm>
#include <vector>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace aprs {

static constexpr double KNOT = 1.852, MPH = 1.609344, FOOT = 0.3048;

const char* typeName(PacketType t) {
    switch (t) {
    case PacketType::Position: return "Position";
    case PacketType::MicE: return "Mic-E";
    case PacketType::Object: return "Object";
    case PacketType::Item: return "Item";
    case PacketType::Message: return "Message";
    case PacketType::Status: return "Status";
    case PacketType::Weather: return "Weather";
    case PacketType::Telemetry: return "Telemetry";
    case PacketType::Query: return "Query";
    case PacketType::Capabilities: return "Capabilities";
    case PacketType::Nmea: return "NMEA";
    default: return "Other";
    }
}

// ---- helpers ----

static bool digits(const std::string& s, size_t pos, size_t n) {
    if (pos + n > s.size()) { return false; }
    for (size_t i = pos; i < pos + n; i++) {
        if (!isdigit((unsigned char)s[i])) { return false; }
    }
    return true;
}

static std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\r' || s.back() == '\n' || s.back() == 0)) { s.pop_back(); }
    size_t i = 0;
    while (i < s.size() && s[i] == ' ') { i++; }
    return s.substr(i);
}

// Timestamp: DDHHMMz, DDHHMM/, HHMMSSh (7 characters)
static bool takeTimestamp(const std::string& s, size_t& pos, Packet& p) {
    if (pos + 7 > s.size() || !digits(s, pos, 6)) { return false; }
    char k = s[pos + 6];
    if (k != 'z' && k != '/' && k != 'h') { return false; }
    p.timestamp = s.substr(pos, 7);
    pos += 7;
    return true;
}

// Uncompressed position "DDMM.mmN/DDDMM.mmW$" (19 chars). Ambiguity: trailing digits replaced by spaces.
static bool parsePlainPos(const std::string& s, size_t pos, Packet& p) {
    if (pos + 19 > s.size()) { return false; }
    std::string la = s.substr(pos, 8), lo = s.substr(pos + 9, 9);
    if (la[4] != '.' || lo[5] != '.') { return false; }
    char ns = la[7], ew = lo[8];
    if ((ns != 'N' && ns != 'S' && ns != 'n' && ns != 's') || (ew != 'E' && ew != 'W' && ew != 'e' && ew != 'w')) { return false; }
    // Ambiguity: the sender blanks digits from the right (hundredths, tenths, minute units, minute tens);
    // the longitude follows the latitude. Read blanks as 0 and report the middle of the blanked range.
    int amb = 0;
    for (int i : { 6, 5, 3, 2 }) {
        if (la[i] != ' ') { break; }
        amb++;
    }
    for (int i = 0; i < 8; i++) {
        if (la[i] == ' ') { la[i] = '0'; }
    }
    for (int i = 0; i < 9; i++) {
        if (lo[i] == ' ') { lo[i] = '0'; }
    }
    for (int i : { 0, 1, 2, 3, 5, 6 }) {
        if (!isdigit((unsigned char)la[i])) { return false; }
    }
    for (int i : { 0, 1, 2, 3, 4, 6, 7 }) {
        if (!isdigit((unsigned char)lo[i])) { return false; }
    }
    static const double half[5] = { 0, 0.005, 0.05, 0.5, 5 };   // minutes
    double lat = atoi(la.substr(0, 2).c_str()) + (atof(la.substr(2, 5).c_str()) + half[amb]) / 60.0;
    double lon = atoi(lo.substr(0, 3).c_str()) + (atof(lo.substr(3, 5).c_str()) + half[amb]) / 60.0;
    if (lat > 90 || lon > 180) { return false; }
    p.lat = (ns == 'S' || ns == 's') ? -lat : lat;
    p.lon = (ew == 'W' || ew == 'w') ? -lon : lon;
    p.symTable = s[pos + 8];
    p.symCode = s[pos + 18];
    p.ambiguity = amb;
    p.hasPos = true;
    return true;
}

static int b91(const std::string& s, size_t pos, int n) {
    int v = 0;
    for (int i = 0; i < n; i++) {
        int c = (unsigned char)s[pos + i] - 33;
        if (c < 0 || c > 90) { return -1; }
        v = v * 91 + c;
    }
    return v;
}

// Compressed position "/YYYYXXXX$csT" (13 chars)
static bool parseCompressedPos(const std::string& s, size_t pos, Packet& p) {
    if (pos + 13 > s.size()) { return false; }
    char t = s[pos];
    if (!(t == '/' || t == '\\' || (t >= 'A' && t <= 'Z') || (t >= 'a' && t <= 'j'))) { return false; }
    int y = b91(s, pos + 1, 4), x = b91(s, pos + 5, 4);
    if (y < 0 || x < 0) { return false; }
    p.lat = 90.0 - y / 380926.0;
    p.lon = -180.0 + x / 190463.0;
    if (std::fabs(p.lat) > 90 || std::fabs(p.lon) > 180) { return false; }
    p.symTable = (t >= 'a' && t <= 'j') ? (char)('0' + t - 'a') : t;
    p.symCode = s[pos + 9];
    char c = s[pos + 10], sp = s[pos + 11], T = s[pos + 12];
    if (c != ' ') {
        int ci = c - 33, si = sp - 33, ti = T - 33;
        if (ti >= 0 && ((ti >> 3) & 3) == 2) {   // NMEA source GGA: cs is altitude
            if (ci >= 0 && si >= 0) { p.altitudeM = std::pow(1.002, ci * 91 + si) * FOOT; }
        }
        else if (ci >= 0 && ci <= 89) {
            p.course = ci * 4;
            if (p.course == 0) { p.course = 360; }
            if (si >= 0) { p.speedKmh = (std::pow(1.08, si) - 1) * KNOT; }
        }
        else if (c == '{' && si >= 0) {
            p.phg = "RNG " + std::to_string((int)(2 * std::pow(1.08, si))) + " mi";
        }
    }
    p.hasPos = true;
    return true;
}

// Position in either format; advances pos past it
static bool takePosition(const std::string& s, size_t& pos, Packet& p) {
    if (pos < s.size() && isdigit((unsigned char)s[pos])) {
        if (!parsePlainPos(s, pos, p)) { return false; }
        pos += 19;
        return true;
    }
    if (!parseCompressedPos(s, pos, p)) { return false; }
    pos += 13;
    return true;
}

static int numField(const std::string& s, size_t pos, int n, bool& ok) {
    ok = false;
    if (pos + n > s.size()) { return 0; }
    std::string f = s.substr(pos, n);
    bool neg = f[0] == '-';
    for (size_t i = neg ? 1 : 0; i < f.size(); i++) {
        if (!isdigit((unsigned char)f[i])) { return 0; }
    }
    ok = !(neg && f.size() == 1);
    return atoi(f.c_str());
}

// Weather fields after the wind (or the timestamp of a positionless report): gXXX tXXX rXXX ...
static void takeWeather(const std::string& s, size_t& pos, Weather& w) {
    w.valid = true;
    while (pos < s.size()) {
        char k = s[pos];
        int n = 0;
        switch (k) {
        case 'c': case 's': case 'g': case 't': case 'r': case 'p': case 'P': case 'L': case 'l': n = 3; break;
        case 'h': n = 2; break;
        case 'b': n = 5; break;
        default: return;
        }
        bool ok;
        int v = numField(s, pos + 1, n, ok);
        if (!ok) {
            // "..." or spaces mean unknown
            if (pos + 1 + n <= s.size() && (s[pos + 1] == '.' || s[pos + 1] == ' ')) {
                pos += 1 + n;
                continue;
            }
            return;
        }
        switch (k) {
        case 'c': w.windDir = v; break;
        case 's': w.windKmh = v * MPH; break;
        case 'g': w.gustKmh = v * MPH; break;
        case 't': w.tempC = (v - 32) * 5.0 / 9.0; break;
        case 'r': w.rain1hMm = v * 0.254; break;
        case 'p': w.rain24hMm = v * 0.254; break;
        case 'P': w.rainMidnightMm = v * 0.254; break;
        case 'h': w.humidity = v == 0 ? 100 : v; break;
        case 'b': w.pressureHpa = v / 10.0; break;
        case 'L': w.luminosity = v; break;
        case 'l': w.luminosity = v + 1000; break;
        }
        pos += 1 + n;
    }
}

// Course/speed, PHG, wind, altitude and the rest of the comment after a position
static void takeExtensions(const std::string& s, size_t pos, Packet& p) {
    bool wx = p.symCode == '_';
    if (pos + 7 <= s.size() && s[pos + 3] == '/' && (digits(s, pos, 3) || s.compare(pos, 3, "...") == 0 || s.compare(pos, 3, "   ") == 0)) {
        bool okA = digits(s, pos, 3), okB = digits(s, pos + 4, 3);
        int a = okA ? atoi(s.substr(pos, 3).c_str()) : -1, b = okB ? atoi(s.substr(pos + 4, 3).c_str()) : -1;
        if (wx) {
            p.wx.windDir = a;
            if (b >= 0) { p.wx.windKmh = b * MPH; }
            pos += 7;
            takeWeather(s, pos, p.wx);
        }
        else {
            if (a > 0 && a <= 360) { p.course = a; }
            if (b >= 0) { p.speedKmh = b * KNOT; }
            pos += 7;
        }
    }
    else if (wx && pos < s.size() && (s[pos] == 'c' || s[pos] == 'g' || s[pos] == 't')) {
        takeWeather(s, pos, p.wx);
    }
    else if (pos + 7 <= s.size() && s.compare(pos, 3, "PHG") == 0 && digits(s, pos + 3, 4)) {
        p.phg = s.substr(pos, 7);
        pos += 7;
    }
    else if (pos + 7 <= s.size() && s.compare(pos, 3, "RNG") == 0 && digits(s, pos + 3, 4)) {
        p.phg = s.substr(pos, 7);
        pos += 7;
    }
    std::string rest = pos < s.size() ? s.substr(pos) : "";
    // Altitude anywhere in the comment: "/A=001234" (feet)
    size_t a = rest.find("/A=");
    if (a != std::string::npos && digits(rest, a + 3, 6)) {
        p.altitudeM = atoi(rest.substr(a + 3, 6).c_str()) * FOOT;
        rest.erase(a, 9);
    }
    else if (a != std::string::npos && rest.size() >= a + 9 && rest[a + 3] == '-' && digits(rest, a + 4, 5)) {
        p.altitudeM = atoi(rest.substr(a + 3, 6).c_str()) * FOOT;
        rest.erase(a, 9);
    }
    // !DAO! precision extension: one more digit of latitude/longitude minutes
    size_t d = rest.find('!');
    if (d != std::string::npos && d + 4 < rest.size() + 0 && rest[d + 4] == '!') {
        char k = rest[d + 1], la = rest[d + 2], lo = rest[d + 3];
        double dla = NAN, dlo = NAN;
        if (k >= 'A' && k <= 'Z' && isdigit((unsigned char)la) && isdigit((unsigned char)lo)) {
            dla = (la - '0') * 0.001 / 60;
            dlo = (lo - '0') * 0.001 / 60;
        }
        else if (k >= 'a' && k <= 'z' && la >= 33 && la <= 123 && lo >= 33 && lo <= 123) {
            dla = (la - 33) / 91.0 * 0.01 / 60;
            dlo = (lo - 33) / 91.0 * 0.01 / 60;
        }
        if (!std::isnan(dla) && p.hasPos) {
            p.lat += p.lat >= 0 ? dla : -dla;
            p.lon += p.lon >= 0 ? dlo : -dlo;
            rest.erase(d, 5);
        }
    }
    p.comment = trim(rest);
}

// ---- Mic-E ----

static const char* micEDevice(const std::string& comment, std::string& stripped) {
    struct Dev {
        const char* pre;
        const char* suf;
        const char* name;
    };
    static const Dev devs[] = {
        { ">", "=", "Kenwood TH-D72" }, { ">", "^", "Kenwood TH-D74" }, { ">", "&", "Kenwood TH-D75" }, { ">", "", "Kenwood TH-D7A" },
        { "]", "=", "Kenwood TM-D710" }, { "]", "", "Kenwood TM-D700" },
        { "`", "_ ", "Yaesu VX-8" }, { "`", "_\"", "Yaesu FTM-350" }, { "`", "_#", "Yaesu VX-8G" }, { "`", "_$", "Yaesu FT1D" },
        { "`", "_%", "Yaesu FTM-400DR" }, { "`", "_)", "Yaesu FTM-100D" }, { "`", "_(", "Yaesu FT2D" }, { "`", "_0", "Yaesu FT3D" },
        { "`", "_3", "Yaesu FT5D" }, { "`", "_1", "Yaesu FTM-300D" }, { "`", "_5", "Yaesu FTM-500D" }, { "`", "_4", "Yaesu FTM-200D" },
        { "`", "_6", "Yaesu FTM-510D" }, { "`", "_7", "Yaesu FTM-310D" },
        { "'", "|3", "Byonics TinyTrak3" }, { "'", "|4", "Byonics TinyTrak4" },
        { "`", "(5", "Anytone D578UV" }, { "`", "(8", "Anytone D878UV" },
    };
    for (const Dev& d : devs) {
        size_t lp = strlen(d.pre), ls = strlen(d.suf);
        if (comment.size() < lp + ls || comment.compare(0, lp, d.pre) != 0) { continue; }
        if (ls && comment.compare(comment.size() - ls, ls, d.suf) != 0) { continue; }
        stripped = comment.substr(lp, comment.size() - lp - ls);
        return d.name;
    }
    stripped = comment;
    return nullptr;
}

static bool parseMicE(const Ax25Frame& f, const std::string& s, Packet& p) {
    const std::string& d = f.dest.call;
    if (d.size() != 6 || s.size() < 9) {
        p.error = "Mic-E: short destination or information field";
        return false;
    }
    int latDigits[6];
    int msgBits[3], msgCustom = 0, msgStd = 0;
    int amb = 0;
    for (int i = 0; i < 6; i++) {
        char c = d[i];
        if (c >= '0' && c <= '9') { latDigits[i] = c - '0'; if (i < 3) { msgBits[i] = 0; } }
        else if (c >= 'A' && c <= 'J') { latDigits[i] = c - 'A'; if (i < 3) { msgBits[i] = 1; msgCustom++; } }
        else if (c >= 'P' && c <= 'Y') { latDigits[i] = c - 'P'; if (i < 3) { msgBits[i] = 1; msgStd++; } }
        else if (c == 'K' || c == 'L' || c == 'Z') {
            latDigits[i] = -1;
            amb++;
            if (i < 3) {
                msgBits[i] = c == 'L' ? 0 : 1;
                if (c == 'K') { msgCustom++; }
                if (c == 'Z') { msgStd++; }
            }
        }
        else {
            p.error = "Mic-E: invalid destination";
            return false;
        }
    }
    // ambiguity blanks digits from the right; use the middle of the blanked range
    for (int i = 0; i < 6; i++) {
        if (latDigits[i] < 0) { latDigits[i] = i == 2 ? 3 : 5; }
    }
    double lat = latDigits[0] * 10 + latDigits[1] + (latDigits[2] * 10 + latDigits[3] + latDigits[4] / 10.0 + latDigits[5] / 100.0) / 60.0;
    bool north = d[3] >= 'P' && d[3] <= 'Z';
    bool lonOff = d[4] >= 'P' && d[4] <= 'Z';
    bool west = d[5] >= 'P' && d[5] <= 'Z';

    int lonDeg = (unsigned char)s[1] - 28;
    if (lonOff) { lonDeg += 100; }
    if (lonDeg >= 180 && lonDeg <= 189) { lonDeg -= 80; }
    else if (lonDeg >= 190 && lonDeg <= 199) { lonDeg -= 190; }
    int lonMin = (unsigned char)s[2] - 28;
    if (lonMin >= 60) { lonMin -= 60; }
    int lonHun = (unsigned char)s[3] - 28;
    if (lonDeg < 0 || lonDeg > 179 || lonMin < 0 || lonMin > 59 || lonHun < 0 || lonHun > 99 || lat > 90) {
        p.error = "Mic-E: invalid longitude";
        return false;
    }
    double lon = lonDeg + (lonMin + lonHun / 100.0) / 60.0;
    p.lat = north ? lat : -lat;
    p.lon = west ? -lon : lon;
    p.ambiguity = amb;
    p.hasPos = true;

    int sp = (unsigned char)s[4] - 28, dc = (unsigned char)s[5] - 28, se = (unsigned char)s[6] - 28;
    int speed = sp * 10 + dc / 10, course = (dc % 10) * 100 + se;
    if (speed >= 800) { speed -= 800; }
    if (course >= 400) { course -= 400; }
    if (speed >= 0 && speed < 800) { p.speedKmh = speed * KNOT; }
    if (course > 0 && course <= 360) { p.course = course; }
    p.symCode = s[7];
    p.symTable = s[8];

    static const char* stdMsg[8] = { "Emergency", "Priority", "Special", "Committed", "Returning", "In service", "En route", "Off duty" };
    int code = msgBits[0] * 4 + msgBits[1] * 2 + msgBits[2];
    if (code == 0) { p.micEStatus = "Emergency"; }
    else if (msgCustom && !msgStd) { p.micEStatus = "Custom-" + std::to_string(7 - code); }
    else if (msgStd && !msgCustom) { p.micEStatus = stdMsg[code]; }
    else { p.micEStatus = "Unknown"; }

    std::string rest = s.size() > 9 ? s.substr(9) : "";
    // Altitude: three base-91 digits followed by '}', metres above -10 km (may follow a type byte)
    for (size_t k = 0; k < 2 && k + 4 <= rest.size(); k++) {
        if (rest[k + 3] == '}') {
            int v = b91(rest, k, 3);
            if (v >= 0) {
                p.altitudeM = v - 10000;
                rest = rest.substr(0, k) + rest.substr(k + 4);
            }
            break;
        }
    }
    std::string stripped;
    if (const char* dev = micEDevice(rest, stripped)) { p.device = dev; }
    else if (!rest.empty() && (rest[0] == '`' || rest[0] == '\'')) { stripped = rest.substr(1); }
    // Strip a trailing Mic-E telemetry/manufacturer marker left in front
    p.comment = trim(stripped);
    return true;
}

// ---- top level ----

static void parseInfo(const Ax25Frame& f, const std::string& s, Packet& p, int depth);

static void parseMessage(const std::string& s, Packet& p) {
    p.type = PacketType::Message;
    if (s.size() < 11 || s[10] != ':') {
        p.error = "message: bad addressee field";
        p.text = s.substr(1);
        return;
    }
    p.addressee = trim(s.substr(1, 9));
    std::string t = s.substr(11);
    if (t.compare(0, 3, "ack") == 0 && t.size() <= 8) {
        p.isAck = true;
        p.msgId = trim(t.substr(3));
        return;
    }
    if (t.compare(0, 3, "rej") == 0 && t.size() <= 8) {
        p.isRej = true;
        p.msgId = trim(t.substr(3));
        return;
    }
    size_t b = t.rfind('{');
    if (b != std::string::npos && t.size() - b <= 7) {
        p.msgId = t.substr(b + 1);
        // reply-ack form "{MM}AA"
        size_t c = p.msgId.find('}');
        if (c != std::string::npos) { p.msgId.resize(c); }
        t.resize(b);
    }
    p.text = t;
    if (p.addressee.compare(0, 3, "BLN") == 0) { p.comment = "bulletin"; }
    if (t.compare(0, 5, "PARM.") == 0 || t.compare(0, 5, "UNIT.") == 0 || t.compare(0, 5, "EQNS.") == 0 ||
        t.compare(0, 5, "BITS.") == 0) {
        p.comment = "telemetry definition";
    }
}

static void parseObject(const std::string& s, Packet& p) {
    p.type = PacketType::Object;
    if (s.size() < 18) {
        p.error = "object: too short";
        return;
    }
    p.source = trim(s.substr(1, 9));
    p.killed = s[10] == '_';
    size_t pos = 11;
    if (!takeTimestamp(s, pos, p)) { p.error = "object: bad timestamp"; }
    if (!takePosition(s, pos, p)) {
        p.error = "object: bad position";
        return;
    }
    takeExtensions(s, pos, p);
}

static void parseItem(const std::string& s, Packet& p) {
    p.type = PacketType::Item;
    size_t e = s.find_first_of("!_", 1);
    if (e == std::string::npos || e < 4 || e > 10) {
        p.error = "item: bad name";
        return;
    }
    p.source = s.substr(1, e - 1);
    p.killed = s[e] == '_';
    size_t pos = e + 1;
    if (!takePosition(s, pos, p)) {
        p.error = "item: bad position";
        return;
    }
    takeExtensions(s, pos, p);
}

static void parseNmea(const std::string& s, Packet& p) {
    p.type = PacketType::Nmea;
    std::vector<std::string> fl;
    size_t a = 0;
    std::string body = s.substr(0, s.find('*'));
    for (;;) {
        size_t b = body.find(',', a);
        fl.push_back(body.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos) { break; }
        a = b + 1;
    }
    auto coord = [](const std::string& v, const std::string& h, int degDigits, double& out) {
        if (v.size() < (size_t)degDigits + 2 || h.empty()) { return false; }
        out = atoi(v.substr(0, degDigits).c_str()) + atof(v.substr(degDigits).c_str()) / 60.0;
        if (h[0] == 'S' || h[0] == 'W') { out = -out; }
        return true;
    };
    std::string id = fl[0].size() >= 6 ? fl[0].substr(3) : "";
    if (id == "RMC" && fl.size() >= 9 && fl[2] == "A") {
        if (coord(fl[3], fl[4], 2, p.lat) && coord(fl[5], fl[6], 3, p.lon)) { p.hasPos = true; }
        if (!fl[7].empty()) { p.speedKmh = atof(fl[7].c_str()) * KNOT; }
        if (!fl[8].empty()) { p.course = (int)atof(fl[8].c_str()); }
    }
    else if (id == "GGA" && fl.size() >= 10 && fl[6] != "0") {
        if (coord(fl[2], fl[3], 2, p.lat) && coord(fl[4], fl[5], 3, p.lon)) { p.hasPos = true; }
        if (!fl[9].empty()) { p.altitudeM = atof(fl[9].c_str()); }
    }
    else if (id == "GLL" && fl.size() >= 5) {
        if (coord(fl[1], fl[2], 2, p.lat) && coord(fl[3], fl[4], 3, p.lon)) { p.hasPos = true; }
    }
    if (p.hasPos) { p.symTable = '/', p.symCode = '>'; }   // NMEA has no symbol; most such senders are vehicles
    else { p.comment = s; }
}

static void parseInfo(const Ax25Frame& f, const std::string& s, Packet& p, int depth) {
    if (s.empty()) { return; }
    char dti = s[0];
    size_t pos = 1;
    switch (dti) {
    case '!': case '=': case '/': case '@': {
        p.type = PacketType::Position;
        p.messaging = dti == '=' || dti == '@';
        if (dti == '/' || dti == '@') {
            if (!takeTimestamp(s, pos, p)) {
                p.error = "position: bad timestamp";
                return;
            }
        }
        if (!takePosition(s, pos, p)) {
            p.error = "position: bad coordinates";
            p.comment = s.substr(1);
            return;
        }
        takeExtensions(s, pos, p);
        if (p.symCode == '_' && p.wx.valid) { p.type = PacketType::Weather; }
        return;
    }
    case '`': case '\'': case 0x1C: case 0x1D:
        p.type = PacketType::MicE;
        parseMicE(f, s, p);
        return;
    case ';': parseObject(s, p); return;
    case ')': parseItem(s, p); return;
    case ':': parseMessage(s, p); return;
    case '>': {
        p.type = PacketType::Status;
        takeTimestamp(s, pos, p);
        p.comment = trim(s.substr(pos));
        return;
    }
    case '_': {
        p.type = PacketType::Weather;
        if (s.size() >= 9 && digits(s, 1, 8)) {
            p.timestamp = s.substr(1, 8);
            pos = 9;
        }
        takeWeather(s, pos, p.wx);
        p.comment = trim(s.substr(std::min(pos, s.size())));
        return;
    }
    case 'T':
        if (s.size() > 1 && s[1] == '#') {
            p.type = PacketType::Telemetry;
            p.comment = s.substr(2);
            return;
        }
        break;
    case '$':
        if (s.compare(0, 3, "$GP") == 0 || s.compare(0, 3, "$GN") == 0 || s.compare(0, 3, "$GL") == 0) {
            parseNmea(s, p);
            return;
        }
        break;
    case '?': p.type = PacketType::Query; p.comment = s.substr(1); return;
    case '<': p.type = PacketType::Capabilities; p.comment = s.substr(1); return;
    case '}': {
        // Third-party traffic: an inner TNC2-format packet, typically gated from the internet
        if (depth > 2) { break; }
        std::string in = s.substr(1);
        size_t gt = in.find('>'), colon = in.find(':');
        if (gt == std::string::npos || colon == std::string::npos || gt > colon) { break; }
        Ax25Frame inner;
        inner.src.call = in.substr(0, gt);
        size_t comma = in.find(',', gt);
        size_t dEnd = comma != std::string::npos && comma < colon ? comma : colon;
        inner.dest.call = in.substr(gt + 1, dEnd - gt - 1);
        size_t dash = inner.dest.call.find('-');
        if (dash != std::string::npos) {
            inner.dest.ssid = atoi(inner.dest.call.c_str() + dash + 1);
            inner.dest.call.resize(dash);
        }
        p.thirdPartyPath = in.substr(0, colon);
        p.source = inner.src.call;
        parseInfo(inner, in.substr(colon + 1), p, depth + 1);
        return;
    }
    default: break;
    }
    // No recognised identifier: a position may still start up to 40 characters in ('!' only)
    size_t bang = s.find('!');
    if (bang != std::string::npos && bang < 40) {
        Packet q = p;
        size_t ppos = bang + 1;
        if (takePosition(s, ppos, q)) {
            q.type = PacketType::Position;
            takeExtensions(s, ppos, q);
            p = q;
            return;
        }
    }
    p.type = PacketType::Other;
    p.comment = trim(s);
}

// Destination "tocall" of non-Mic-E packets names the software/radio (APRS tocall registry, common entries)
static std::string tocallDevice(const std::string& dest) {
    struct T {
        const char* pre;
        const char* name;
    };
    static const T t[] = {
        { "APDW", "Dire Wolf" }, { "APDR", "APRSdroid" }, { "APX", "Xastir" }, { "APAGW", "AGWtracker" }, { "APK0", "Kenwood TH-D7" },
        { "APK1", "Kenwood TM-D700" }, { "APK003", "Kenwood TH-D72" }, { "APK004", "Kenwood TH-D74" }, { "APK005", "Kenwood TH-D75" },
        { "APY0", "Yaesu" }, { "APY", "Yaesu" }, { "APOT", "OpenTracker" }, { "APTT", "Byonics TinyTrak" }, { "APN3", "Kantronics KPC-3" },
        { "APNU", "UIdigi" }, { "APRX", "aprx" }, { "APMI", "SQ5EKU MicroAPRS" }, { "APLRG", "LoRa iGate" }, { "APLRT", "LoRa tracker" },
        { "APLG", "LoRa gateway" }, { "APLC", "APRSlib LoRa" }, { "APMG", "MiniGate" }, { "APOSB", "OpenSPOT" }, { "APBM", "BrandMeister" },
        { "APDST", "D-STAR gateway" }, { "APWW", "UI-View" }, { "APU2", "UI-View32" }, { "APJI", "jAPRSIgate" }, { "APJY", "YAAC" },
        { "APAT", "Anytone" }, { "APZMDR", "openMDR" }, { "APTW", "WXtrak" }, { "APSK", "SKGPS" }, { "APMT", "Micro-Trak" },
        { "APNW", "SQ3FYK WX" }, { "APHRM", "Hessu radio module" }, { "APTCHE", "TrackuinoESP" }, { "APP6", "APRSlib" },
        { "APIN", "PinPoint" }, { "APBPQ", "BPQ32" }, { "APGO", "APRS-Go" }, { "APE", "Telemetry beacon" }, { "APZ", "Experimental" },
    };
    for (const T& e : t) {
        if (dest.compare(0, strlen(e.pre), e.pre) == 0) { return e.name; }
    }
    return "";
}

bool parseAprs(const Ax25Frame& f, Packet& p) {
    p = Packet();
    p.frame = f;
    p.sender = f.src.str();
    p.source = p.sender;
    if (!f.isUI() || f.info.empty()) { return false; }
    parseInfo(f, f.info, p, 0);
    if (p.device.empty() && p.type != PacketType::MicE) { p.device = tocallDevice(f.dest.call); }
    return true;
}

// ---- presentation ----

std::string Weather::str() const {
    std::string s;
    char b[64];
    if (!std::isnan(tempC)) { snprintf(b, sizeof b, "%.1f °C ", tempC); s += b; }
    if (humidity >= 0) { snprintf(b, sizeof b, "%d %% ", humidity); s += b; }
    if (!std::isnan(pressureHpa)) { snprintf(b, sizeof b, "%.1f hPa ", pressureHpa); s += b; }
    if (!std::isnan(windKmh)) {
        snprintf(b, sizeof b, "wind %.0f km/h", windKmh);
        s += b;
        if (windDir >= 0) { snprintf(b, sizeof b, " from %d°", windDir); s += b; }
        if (!std::isnan(gustKmh)) { snprintf(b, sizeof b, " gust %.0f", gustKmh); s += b; }
        s += " ";
    }
    if (!std::isnan(rain1hMm) && rain1hMm > 0) { snprintf(b, sizeof b, "rain %.1f mm/h ", rain1hMm); s += b; }
    if (!std::isnan(rain24hMm) && rain24hMm > 0) { snprintf(b, sizeof b, "%.1f mm/24h ", rain24hMm); s += b; }
    if (luminosity >= 0) { snprintf(b, sizeof b, "%d W/m² ", luminosity); s += b; }
    return trim(s);
}

std::string Packet::summary() const {
    std::string s;
    char b[96];
    switch (type) {
    case PacketType::Message:
        if (isAck) { return "ack " + msgId + " to " + addressee; }
        if (isRej) { return "rej " + msgId + " to " + addressee; }
        s = "to " + addressee + ": " + text;
        if (!msgId.empty()) { s += "  {" + msgId + "}"; }
        return s;
    default: break;
    }
    if (hasPos) {
        snprintf(b, sizeof b, "%.4f %c %.4f %c", std::fabs(lat), lat >= 0 ? 'N' : 'S', std::fabs(lon), lon >= 0 ? 'E' : 'W');
        s += b;
        s += "  " + symbolName(symTable, symCode);
        if (!std::isnan(speedKmh) && speedKmh > 0) { snprintf(b, sizeof b, "  %.0f km/h", speedKmh); s += b; }
        if (course > 0) { snprintf(b, sizeof b, " %d°", course); s += b; }
        if (!std::isnan(altitudeM)) { snprintf(b, sizeof b, "  %.0f m", altitudeM); s += b; }
    }
    if (killed) { s += "  (killed)"; }
    if (!micEStatus.empty() && micEStatus != "Off duty") { s += "  [" + micEStatus + "]"; }
    if (wx.valid) {
        std::string w = wx.str();
        if (!w.empty()) { s += (s.empty() ? "" : "  ") + w; }
    }
    if (!comment.empty()) { s += (s.empty() ? "" : "  ") + comment; }
    if (s.empty() && !error.empty()) { s = "(" + error + ")"; }
    return s;
}

std::string symbolName(char table, char code) {
    static const char* primary[94] = {
        "Police", "Reserved", "Digipeater", "Phone", "DX cluster", "HF gateway", "Small aircraft", "Mobile satellite station",
        "Wheelchair", "Snowmobile", "Red Cross", "Boy Scouts", "House", "X", "Red dot", "Circle 0", "Circle 1", "Circle 2",
        "Circle 3", "Circle 4", "Circle 5", "Circle 6", "Circle 7", "Circle 8", "Circle 9", "Fire", "Campground", "Motorcycle",
        "Railroad engine", "Car", "File server", "Hurricane prediction", "Aid station", "BBS", "Canoe", "Symbol D", "Eyeball",
        "Farm vehicle", "Grid square", "Hotel", "TCP/IP", "Symbol J", "School", "PC user", "MacAPRS", "NTS station", "Balloon",
        "Police", "Symbol Q", "RV", "Space shuttle", "SSTV", "Bus", "ATV", "Weather service", "Helicopter", "Yacht", "WinAPRS",
        "Person", "DF station", "Post office", "Large aircraft", "Weather station", "Dish antenna", "Ambulance", "Bicycle",
        "Incident command post", "Fire department", "Horse", "Fire truck", "Glider", "Hospital", "IOTA", "Jeep", "Truck",
        "Laptop", "Mic-E repeater", "Node", "EOC", "Rover", "Grid square", "Repeater", "Ship", "Truck stop", "Truck", "Van",
        "Water station", "xAPRS", "Yagi at QTH", "Symbol z", "Symbol {", "TNC stream switch", "Symbol }", "TNC stream switch",
    };
    if (code < '!' || code > '~') { return "?"; }
    if (table == '/') { return primary[code - '!']; }
    std::string ov = table != '\\' ? std::string(" (") + table + ")" : "";
    switch (code) {
    case '!': return "Emergency" + ov;
    case '#': return "Digipeater" + ov;
    case '&': return (table == 'I' ? "iGate" : table == 'R' ? "RX iGate" : table == 'T' ? "TX iGate" : table == 'L' ? "LoRa gateway" : "Gateway") + ov;
    case '\'': return "Crash site" + ov;
    case '-': return "House (HF)" + ov;
    case '>': return "Car" + ov;
    case '^': return "Aircraft" + ov;
    case '_': return "Weather site" + ov;
    case 'a': return "ARES/RACES" + ov;
    case 'k': return "SUV" + ov;
    case 'n': return "Triangle" + ov;
    case 'O': return "Rocket" + ov;
    case 'P': return "Parking" + ov;
    case 'r': return "Restrooms" + ov;
    case 's': return "Ship" + ov;
    case 'u': return "Truck" + ov;
    case 'v': return "Van" + ov;
    case 'j': return "Work zone" + ov;
    case 'y': return "Skywarn" + ov;
    case 'm': return "Milepost" + ov;
    case 'A': return "Box" + ov;
    case 'D': return "Drizzle" + ov;
    case 'H': return "Haze" + ov;
    case '0': return "Circle" + ov;
    case 'i': return "Point of interest" + ov;
    default: return std::string("Symbol ") + table + code;
    }
}

bool locatorToLatLon(const std::string& in, double& lat, double& lon) {
    std::string l;
    for (char c : in) { l += (char)toupper((unsigned char)c); }
    if (l.size() < 4 || l.size() % 2) { return false; }
    if (l[0] < 'A' || l[0] > 'R' || l[1] < 'A' || l[1] > 'R' || !isdigit((unsigned char)l[2]) || !isdigit((unsigned char)l[3])) { return false; }
    lon = (l[0] - 'A') * 20 - 180 + (l[2] - '0') * 2;
    lat = (l[1] - 'A') * 10 - 90 + (l[3] - '0');
    double w = 2, h = 1;
    if (l.size() >= 6) {
        if (l[4] < 'A' || l[4] > 'X' || l[5] < 'A' || l[5] > 'X') { return false; }
        lon += (l[4] - 'A') * 2.0 / 24;
        lat += (l[5] - 'A') * 1.0 / 24;
        w = 2.0 / 24;
        h = 1.0 / 24;
    }
    if (l.size() >= 8) {
        if (!isdigit((unsigned char)l[6]) || !isdigit((unsigned char)l[7])) { return false; }
        lon += (l[6] - '0') * w / 10;
        lat += (l[7] - '0') * h / 10;
        w /= 10;
        h /= 10;
    }
    lon += w / 2;
    lat += h / 2;
    return true;
}

std::string latLonToLocator(double lat, double lon, int pairs) {
    double x = lon + 180, y = lat + 90;
    std::string s;
    s += (char)('A' + (int)(x / 20));
    s += (char)('A' + (int)(y / 10));
    s += (char)('0' + (int)std::fmod(x / 2, 10));
    s += (char)('0' + (int)std::fmod(y, 10));
    if (pairs >= 3) {
        s += (char)('a' + (int)std::fmod(x * 12, 24));
        s += (char)('a' + (int)std::fmod(y * 24, 24));
    }
    return s;
}

double distanceKm(double lat1, double lon1, double lat2, double lon2) {
    const double r = PI / 180;
    double dl = (lat2 - lat1) * r, dn = (lon2 - lon1) * r;
    double a = std::sin(dl / 2) * std::sin(dl / 2) + std::cos(lat1 * r) * std::cos(lat2 * r) * std::sin(dn / 2) * std::sin(dn / 2);
    return 6371.0 * 2 * std::atan2(std::sqrt(a), std::sqrt(1 - a));
}

double bearingDeg(double lat1, double lon1, double lat2, double lon2) {
    const double r = PI / 180;
    double y = std::sin((lon2 - lon1) * r) * std::cos(lat2 * r);
    double x = std::cos(lat1 * r) * std::sin(lat2 * r) - std::sin(lat1 * r) * std::cos(lat2 * r) * std::cos((lon2 - lon1) * r);
    double b = std::atan2(y, x) / r;
    return b < 0 ? b + 360 : b;
}

} // namespace aprs
