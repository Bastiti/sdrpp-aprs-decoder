#pragma once
// Bell 202 AFSK demodulator (1200 bd, mark 1200 Hz, space 2200 Hz) for FM-demodulated audio.
//
// Band-pass prefilter, then mark and space tone detectors (quadrature mixing + low-pass, envelope).
// Received audio is rarely flat: pre-emphasis, de-emphasis and radio filters tilt one tone against
// the other by several dB. Several slicers therefore run side by side, each with its own bit clock
// and HDLC decoder: one compares the two envelopes after per-tone AGC, the others compare them with
// fixed weights spanning -3..+6 dB of twist. A frame counts once however many slicers decode it.
#include "dsp.h"
#include "hdlc.h"
#include <array>
#include <cstdint>
#include <functional>
#include <vector>

namespace aprs {

class AfskDemod {
public:
    static constexpr int SLICERS = 8;

    explicit AfskDemod(double sampleRate, double baud = 1200, double mark = 1200, double space = 2200);

    void process(const float* audio, int n);

    // Called once per distinct frame (FCS already checked and removed)
    std::function<void(const std::vector<uint8_t>& frame)> onFrame;

    // True while any slicer is inside a frame (data carrier detect)
    bool dcd() const;
    // Frames decoded per slicer, counting duplicates (shows which twist the channel prefers)
    const std::array<uint64_t, SLICERS>& slicerHits() const { return hits; }
    // Audio level after the prefilter (RMS, slow), for a level meter
    float level() const { return lvl; }

private:
    struct Slicer {
        HdlcDecoder hdlc;
        int32_t phase = 0;
        int last = 0;
    };
    struct Agc {
        float peak = 0, valley = 0;
        float run(float x, float attack, float decay);
    };

    void frameFrom(int slicer, const std::vector<uint8_t>& f);

    double rate;
    int32_t step;
    Fir<float> pre;
    Fir<float> lpMi, lpMq, lpSi, lpSq;
    cf oscM{ 1, 0 }, oscS{ 1, 0 }, rotM, rotS;
    Agc agcM, agcS;
    float attack, decay;
    std::array<float, SLICERS> gain;
    std::array<Slicer, SLICERS> sl;
    std::array<uint64_t, SLICERS> hits{};
    float lvl = 0;
    uint64_t t = 0;

    struct Recent {
        uint16_t crc;
        size_t len;
        uint64_t t;
    };
    std::vector<Recent> recent;
};

} // namespace aprs
