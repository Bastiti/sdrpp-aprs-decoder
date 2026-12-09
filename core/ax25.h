#pragma once
// AX.25 frame parsing and building, TNC2 text form ("SRC>DEST,DIGI*,...:info") and KISS framing
#include <cstdint>
#include <string>
#include <vector>

namespace aprs {

struct Ax25Address {
    std::string call;
    int ssid = 0;
    bool hbit = false;   // digipeaters: "has been repeated"; source/destination: command/response bit
    std::string str() const { return ssid ? call + "-" + std::to_string(ssid) : call; }
};

struct Ax25Frame {
    Ax25Address dest, src;
    std::vector<Ax25Address> digis;
    uint8_t control = 0;
    uint8_t pid = 0;
    bool hasPid = false;
    std::string info;   // raw bytes

    bool isUI() const { return (control & 0xEF) == 0x03; }
    // "SRC>DEST,DIGI1,DIGI2*:info" - the last repeated digipeater carries the '*'
    std::string tnc2() const;
    std::string path() const;   // "DEST,DIGI1,DIGI2*" without the source
};

// Control characters as <0xNN>, trailing CR/LF dropped (for display; the info field keeps the raw bytes)
std::string printable(const std::string& s);

bool parseAx25(const std::vector<uint8_t>& f, Ax25Frame& out);

// Builds the frame bytes (without FCS) for a UI frame with PID 0xF0. Path entries ending in '*' are marked repeated.
std::vector<uint8_t> buildAx25(const std::string& src, const std::string& dest, const std::vector<std::string>& digis,
                               const std::string& info);

// KISS data frame for port 0 (FEND, command 0, escaped payload, FEND)
std::vector<uint8_t> kissEncode(const std::vector<uint8_t>& frame);

} // namespace aprs
