#include "afsk.h"
#include <algorithm>
#include <cmath>

namespace aprs {

AfskDemod::AfskDemod(double sampleRate, double baud, double mark, double space) : rate(sampleRate) {
    double sps = rate / baud;
    step = (int32_t)std::llround(4294967296.0 * baud / rate);
    int preTaps = ((int)(sps * 1.6)) | 1;
    pre.setTaps(bandpassTaps(rate, mark - 0.4 * baud, space + 0.4 * baud, preTaps));
    // Tone detector low-pass, three bits long with a cutoff at half the baud rate: it must reject the other
    // tone 1000 Hz away. Tuned on the WA8LMF TNC test CD (tracks 1 and 2).
    int lpTaps = ((int)(sps * 3.0)) | 1;
    auto lp = lowpassTaps(rate, baud * 0.5, lpTaps);
    lpMi.setTaps(lp);
    lpMq.setTaps(lp);
    lpSi.setTaps(lp);
    lpSq.setTaps(lp);
    rotM = std::polar(1.0f, (float)(2 * PI * mark / rate));
    rotS = std::polar(1.0f, (float)(2 * PI * space / rate));
    // AGC: grab peaks within a few samples, let go over about half a second
    attack = 0.70f;
    decay = (float)(1.0 - std::exp(-1.0 / (0.25 * rate)));
    // Slicer 0 uses the AGC; 1..7 weigh the space envelope by -3..+6 dB. Twist mostly favours the space tone
    // (pre-emphasised transmitters, receivers without de-emphasis on the data port).
    gain[0] = 1.0f;
    for (int i = 1; i < SLICERS; i++) { gain[i] = (float)std::pow(10.0, (-3.0 + 1.5 * (i - 1)) / 20.0); }
    for (int i = 0; i < SLICERS; i++) {
        sl[i].hdlc.onFrame = [this, i](const std::vector<uint8_t>& f) { frameFrom(i, f); };
    }
}

float AfskDemod::Agc::run(float x, float a, float d) {
    peak = x >= peak ? x * a + peak * (1 - a) : x * d + peak * (1 - d);
    valley = x <= valley ? x * a + valley * (1 - a) : x * d + valley * (1 - d);
    float span = peak - valley;
    return span > 1e-9f ? (x - 0.5f * (peak + valley)) / span : 0.0f;
}

bool AfskDemod::dcd() const {
    for (auto& s : sl) {
        if (s.hdlc.inFrame()) { return true; }
    }
    return false;
}

void AfskDemod::process(const float* audio, int n) {
    const float lvlA = (float)(1.0 - std::exp(-1.0 / (0.3 * rate)));
    for (int k = 0; k < n; k++, t++) {
        float x = pre.process(audio[k]);
        lvl += (std::fabs(x) - lvl) * lvlA;
        float cm = oscM.real(), sm = oscM.imag(), cs = oscS.real(), ss = oscS.imag();
        oscM *= rotM;
        oscS *= rotS;
        if ((t & 1023) == 0) {   // keep the oscillators on the unit circle
            oscM /= std::abs(oscM);
            oscS /= std::abs(oscS);
        }
        float mi = lpMi.process(x * cm), mq = lpMq.process(x * sm);
        float si = lpSi.process(x * cs), sq = lpSq.process(x * ss);
        float m = std::sqrt(mi * mi + mq * mq);
        float s = std::sqrt(si * si + sq * sq);
        float mn = agcM.run(m, attack, decay), sn = agcS.run(s, attack, decay);

        for (int i = 0; i < SLICERS; i++) {
            Slicer& c = sl[i];
            float d = i == 0 ? mn - sn : m - gain[i] * s;
            int bit = d > 0;
            int32_t prev = c.phase;
            c.phase = (int32_t)((uint32_t)c.phase + (uint32_t)step);
            if (prev > 0 && c.phase < 0) { c.hdlc.lineBit(bit); }   // mid-bit: sample
            if (bit != c.last) {
                // transitions belong at phase 0: pull the clock there, gently once inside a frame
                c.phase = (int32_t)(c.phase * (c.hdlc.inFrame() ? 0.74f : 0.5f));
                c.last = bit;
            }
        }
    }
}

void AfskDemod::frameFrom(int slicer, const std::vector<uint8_t>& f) {
    hits[slicer]++;
    uint16_t crc = crc16x25(f.data(), f.size());
    // Slicers finish the same frame within a few bits of each other
    const uint64_t window = (uint64_t)(rate / 1200.0 * 64);
    recent.erase(std::remove_if(recent.begin(), recent.end(), [&](const Recent& r) { return t - r.t > window; }), recent.end());
    for (auto& r : recent) {
        if (r.crc == crc && r.len == f.size()) { return; }
    }
    recent.push_back({ crc, f.size(), t });
    if (onFrame) { onFrame(f); }
}

} // namespace aprs
