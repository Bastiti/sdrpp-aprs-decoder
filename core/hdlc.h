#pragma once
// AX.25 link layer framing: NRZI, HDLC flags, bit stuffing and the CRC-16/X.25 frame check sequence.
#include <cstdint>
#include <functional>
#include <vector>

namespace aprs {

// CRC-16/X.25 (reflected 0x1021, init and xorout 0xFFFF). The FCS goes out low byte first.
inline uint16_t crc16x25(const uint8_t* p, size_t n) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) { crc = (crc & 1) ? (crc >> 1) ^ 0x8408 : crc >> 1; }
    }
    return crc ^ 0xFFFF;
}

// Receives NRZI line bits (one per symbol) and hands out frames whose FCS checks, without the FCS
class HdlcDecoder {
public:
    static constexpr size_t MIN_FRAME = 15;   // two addresses + control, before the FCS
    static constexpr size_t MAX_FRAME = 400;

    std::function<void(const std::vector<uint8_t>&)> onFrame;

    void lineBit(int raw) {
        int b = raw == lastRaw;   // NRZI: no transition = 1
        lastRaw = raw;
        rx = (rx << 1) | b;
        if ((rx & 0xFF) == 0x7E) {   // flag: closes the frame before it and opens the next one
            if (nbits >= 7 && (nbits - 7) % 8 == 0) { finish((nbits - 7) / 8); }
            start();
            return;
        }
        if ((rx & 0x7F) == 0x7F) {   // seven ones: abort / idle
            active = false;
            return;
        }
        if (!active) { return; }
        if ((rx & 0x3F) == 0x3E) { return; }   // a zero stuffed after five ones
        if (nbits % 8 == 0) {
            if (buf.size() >= MAX_FRAME + 2) {
                active = false;
                return;
            }
            buf.push_back(0);
        }
        buf.back() |= b << (nbits % 8);
        nbits++;
    }

    // True between an opening flag and the end of a frame: the bit clock may then follow more slowly
    bool inFrame() const { return active && nbits > 0; }

private:
    void start() {
        active = true;
        nbits = 0;
        buf.clear();
    }

    void finish(size_t n) {
        if (n < MIN_FRAME + 2) { return; }
        buf.resize(n);
        uint16_t fcs = buf[n - 2] | (buf[n - 1] << 8);
        if (crc16x25(buf.data(), n - 2) != fcs) { return; }
        buf.resize(n - 2);
        if (onFrame) { onFrame(buf); }
    }

    uint32_t rx = 0;
    int lastRaw = 0;
    bool active = false;
    size_t nbits = 0;
    std::vector<uint8_t> buf;
};

// Builds the NRZI line bits of a frame: preamble flags, bit-stuffed frame + FCS, closing flags (test signals)
inline std::vector<int> hdlcEncode(const std::vector<uint8_t>& frame, int preFlags = 32, int postFlags = 4) {
    std::vector<int> bits;
    auto flag = [&]() {
        for (int i = 0; i < 8; i++) { bits.push_back((0x7E >> i) & 1); }
    };
    for (int i = 0; i < preFlags; i++) { flag(); }
    std::vector<uint8_t> f = frame;
    uint16_t fcs = crc16x25(frame.data(), frame.size());
    f.push_back(fcs & 0xFF);
    f.push_back(fcs >> 8);
    int ones = 0;
    for (uint8_t byte : f) {
        for (int i = 0; i < 8; i++) {
            int b = (byte >> i) & 1;
            bits.push_back(b);
            ones = b ? ones + 1 : 0;
            if (ones == 5) {
                bits.push_back(0);
                ones = 0;
            }
        }
    }
    for (int i = 0; i < postFlags; i++) { flag(); }
    std::vector<int> line(bits.size());
    int level = 0;
    for (size_t i = 0; i < bits.size(); i++) {
        if (!bits[i]) { level ^= 1; }   // a zero toggles the line
        line[i] = level;
    }
    return line;
}

} // namespace aprs
