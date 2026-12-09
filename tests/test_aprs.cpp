// Unit and loopback tests: HDLC/CRC, AX.25, the APRS parser (examples from the APRS 1.0.1 specification) and
// the full receive chain on synthetic FM signals with noise, frequency error and tone twist.
#include "../core/aprs.h"
#include "../core/decoder.h"
#include <cmath>
#include <cstdio>
#include <random>
#include <string>

using namespace aprs;

static int fails = 0, checks = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        checks++;                                                        \
        if (!(c)) {                                                      \
            fails++;                                                     \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);          \
        }                                                                \
    } while (0)
static bool near(double a, double b, double tol) { return std::fabs(a - b) <= tol; }

static Packet parse(const std::string& src, const std::string& dest, const std::string& info) {
    Ax25Frame f;
    CHECK(parseAx25(buildAx25(src, dest, { "WIDE1-1" }, info), f));
    Packet p;
    parseAprs(f, p);
    return p;
}

static void testFraming() {
    // CRC-16/X.25 check value
    const char* s = "123456789";
    CHECK(crc16x25((const uint8_t*)s, 9) == 0x906E);

    auto f = buildAx25("ON4BCY-9", "APRS", { "WIDE1-1", "WIDE2-1*" }, "!5051.00N/00420.00E>test");
    Ax25Frame ax;
    CHECK(parseAx25(f, ax));
    CHECK(ax.src.str() == "ON4BCY-9");
    CHECK(ax.tnc2() == "ON4BCY-9>APRS,WIDE1-1,WIDE2-1*:!5051.00N/00420.00E>test");

    // HDLC: decode the line bits of a frame with plenty of stuffing (0xFF bytes)
    std::vector<uint8_t> stuffed = buildAx25("N0CALL", "APRS", {}, std::string(20, '\x7f') + std::string(10, '\xff'));
    HdlcDecoder h;
    int got = 0;
    h.onFrame = [&](const std::vector<uint8_t>& out) { got += out == stuffed; };
    for (int b : hdlcEncode(stuffed)) { h.lineBit(b); }
    CHECK(got == 1);

    auto k = kissEncode({ 0xC0, 0x01, 0xDB });
    CHECK((k == std::vector<uint8_t>{ 0xC0, 0x00, 0xDB, 0xDC, 0x01, 0xDB, 0xDD, 0xC0 }));
}

static void testParser() {
    Packet p = parse("N0CALL", "APRS", "!4903.50N/07201.75W-Test 001234");
    CHECK(p.type == PacketType::Position && p.hasPos);
    CHECK(near(p.lat, 49.058333, 1e-5) && near(p.lon, -72.029167, 1e-5));
    CHECK(p.symTable == '/' && p.symCode == '-' && p.comment == "Test 001234");

    p = parse("N0CALL", "APRS", "=4903.50N/07201.75W>088/036/A=001234 moving");
    CHECK(p.messaging && p.course == 88 && near(p.speedKmh, 36 * 1.852, 1e-6) && near(p.altitudeM, 1234 * 0.3048, 1e-6));
    CHECK(p.comment == "moving");

    p = parse("N0CALL", "APRS", "@092345z4903.50N/07201.75W>");
    CHECK(p.timestamp == "092345z" && p.hasPos);

    // Ambiguity: two blanked digits (hundredths, tenths) -> middle of the blanked 0.1 minute
    p = parse("N0CALL", "APRS", "!4903.  N/07201.  W-");
    CHECK(p.ambiguity == 2 && near(p.lat, 49 + 3.05 / 60, 1e-6) && near(p.lon, -(72 + 1.05 / 60), 1e-6));

    // Compressed (spec chapter 9 example): 49°30' N 72°45' W, course 88, speed 36.2 kn
    p = parse("N0CALL", "APRS", "=/5L!!<*e7>7P[");
    CHECK(p.hasPos && near(p.lat, 49.5, 1e-4) && near(p.lon, -72.75, 1e-4));
    CHECK(p.symCode == '>' && p.course == 88 && near(p.speedKmh / 1.852, 36.2, 0.1));

    // Mic-E: latitude digits 3,8,1,5,3,6 from the destination (south, +100 longitude, east); 145°11.16' E
    p = parse("OH7LZB-13", "SX15S6", "'I',l \x1c>/]");
    CHECK(p.type == PacketType::MicE && p.hasPos);
    CHECK(near(p.lat, -(38 + 15.36 / 60), 1e-5) && near(p.lon, 145 + 11.16 / 60, 1e-5));
    CHECK(p.symCode == '>' && p.symTable == '/');

    p = parse("N0CALL", "APRS", ";LEADER   *092345z4903.50N/07201.75W>088/036");
    CHECK(p.type == PacketType::Object && p.source == "LEADER" && p.sender == "N0CALL" && !p.killed && p.course == 88);

    p = parse("N0CALL", "APRS", ")AID #2!4903.50N/07201.75WA");
    CHECK(p.type == PacketType::Item && p.source == "AID #2" && p.symCode == 'A');

    p = parse("N0CALL", "APRS", ":WU2Z     :Testing{003");
    CHECK(p.type == PacketType::Message && p.addressee == "WU2Z" && p.text == "Testing" && p.msgId == "003");
    p = parse("N0CALL", "APRS", ":KB2ICI-14:ack003");
    CHECK(p.isAck && p.msgId == "003" && p.addressee == "KB2ICI-14");

    p = parse("N0CALL", "APRS", "_10090556c220s004g005t077r000p000P000h50b09900wRSW");
    CHECK(p.type == PacketType::Weather && p.wx.windDir == 220 && near(p.wx.tempC, 25, 1e-6) && p.wx.humidity == 50);
    CHECK(near(p.wx.pressureHpa, 990.0, 1e-6) && near(p.wx.windKmh, 4 * 1.609344, 1e-6));

    p = parse("N0CALL", "APRS", "!4903.50N/07201.75W_220/004g005t-05r000p000P000h00b10132");
    CHECK(p.type == PacketType::Weather && near(p.wx.tempC, (-5 - 32) * 5.0 / 9, 1e-6) && p.wx.humidity == 100);

    p = parse("N0CALL", "APRS", ">092345zNet Control Center");
    CHECK(p.type == PacketType::Status && p.comment == "Net Control Center");

    p = parse("N0CALL", "APRS", "T#005,199,000,255,073,123,01101001");
    CHECK(p.type == PacketType::Telemetry);

    p = parse("N6EX-3", "APJI23", "}W6AHM>APRS,TCPIP,N6EX-3*:@230135z3350.28N/11818.85W_269/010g010t065r000P000p000h64b10155v6");
    CHECK(p.type == PacketType::Weather && p.source == "W6AHM" && p.sender == "N6EX-3" && near(p.wx.pressureHpa, 1015.5, 1e-6));

    p = parse("N6XQY-12", "GPSLJ", "$GPRMC,013641.06,A,3348.1607,N,11807.4631,W,34.0,090.5,231105,13.,E*73");
    CHECK(p.type == PacketType::Nmea && p.hasPos && near(p.lat, 33 + 48.1607 / 60, 1e-6) && near(p.lon, -(118 + 7.4631 / 60), 1e-6));

    // Position after free text (TNC beacons put up to 40 characters before the '!')
    p = parse("N0CALL", "APRS", "TheNet X1J4 (BFLD)!4903.50N/07201.75Wn");
    CHECK(p.type == PacketType::Position && p.hasPos && p.symCode == 'n');

    double la, lo;
    CHECK(locatorToLatLon("JO20ow", la, lo) && near(la, 50.9375, 0.03) && near(lo, 5.2, 0.05));
    CHECK(latLonToLocator(50.9375, 5.2) == "JO20ow");
    CHECK(near(distanceKm(50.85, 4.35, 51.22, 4.40), 41.3, 0.5));
}

// AFSK (phase-continuous) -> FM -> complex baseband at 48 kS/s, with noise, carrier offset and twist
static std::vector<cf> modulate(const std::vector<std::vector<uint8_t>>& frames, double snrDb, double offsetHz, double twistDb,
                                uint32_t seed) {
    const double rate = 48000, baud = 1200, dev = 3000;
    std::vector<float> audio;
    double ph = 0;
    double spaceAmp = std::pow(10, twistDb / 20);
    for (auto& f : frames) {
        for (int i = 0; i < 2400; i++) { audio.push_back(0); }   // gap
        for (int bit : hdlcEncode(f)) {
            double fr = bit ? 2200 : 1200;   // line level 1 = space here; NRZI makes the polarity irrelevant
            for (int k = 0; k < (int)(rate / baud); k++) {
                ph += 2 * PI * fr / rate;
                audio.push_back((float)((bit ? spaceAmp : 1.0) * std::sin(ph)));
            }
        }
    }
    for (int i = 0; i < 2400; i++) { audio.push_back(0); }
    std::vector<cf> iq(audio.size());
    double phase = 0;
    std::mt19937 rng(seed);
    double sigma = std::sqrt(std::pow(10, -snrDb / 10) / 2);
    std::normal_distribution<double> g(0, sigma);
    for (size_t i = 0; i < audio.size(); i++) {
        phase += 2 * PI * (offsetHz + dev * audio[i] / std::max(1.0, spaceAmp)) / rate;
        iq[i] = cf((float)(std::cos(phase) + g(rng)), (float)(std::sin(phase) + g(rng)));
    }
    return iq;
}

static int decodeCount(const std::vector<cf>& iq, const std::vector<std::vector<uint8_t>>& want) {
    Decoder d;
    int ok = 0;
    d.onFrame = [&](const std::vector<uint8_t>& f) {
        for (auto& w : want) { ok += f == w; }
    };
    for (size_t i = 0; i < iq.size(); i += 1000) { d.processIq(&iq[i], (int)std::min<size_t>(1000, iq.size() - i)); }
    return ok;
}

static void testLoopback() {
    std::vector<std::vector<uint8_t>> frames;
    for (int i = 0; i < 20; i++) {
        frames.push_back(buildAx25("ON4BCY-" + std::to_string(i % 16), "APZ001", { "WIDE1-1" },
                                   "!5051.00N/00420.00E>loopback packet " + std::to_string(i) + " with some comment text"));
    }
    struct Case {
        const char* name;
        double snr, off, twist;
        int minOk;
    };
    const Case cases[] = {
        { "clean", 40, 0, 0, 20 },        { "SNR 15 dB", 15, 0, 0, 20 },       { "SNR 10 dB", 10, 0, 0, 18 },
        { "+2 kHz offset", 30, 2000, 0, 20 }, { "-2 kHz offset", 30, -2000, 0, 20 }, { "twist +6 dB", 30, 0, 6, 20 },
        { "twist -6 dB", 30, 0, -6, 20 },
    };
    for (const Case& c : cases) {
        int ok = decodeCount(modulate(frames, c.snr, c.off, c.twist, 1), frames);
        printf("  loopback %-14s %2d/20\n", c.name, ok);
        CHECK(ok >= c.minOk);
    }
}

int main() {
    testFraming();
    testParser();
    testLoopback();
    printf("%d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
