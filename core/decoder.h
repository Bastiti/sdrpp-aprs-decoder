#pragma once
// Complex baseband (narrow FM channel) -> AFSK -> AX.25 frames. The SDR++ module feeds 48 kS/s from its VFO;
// the CLI feeds whatever rate a recording has, after decimating it to about that.
#include "afsk.h"
#include "dsp.h"
#include <functional>
#include <vector>

namespace aprs {

class Decoder {
public:
    static constexpr double SAMPLE_RATE = 48000;

    explicit Decoder(double rate = SAMPLE_RATE)
        : afsk(rate), chan(lowpassTaps(rate, 6500, ((int)(rate / 1000)) | 1)), audioLp(lowpassTaps(rate, 3500, ((int)(rate / 2000)) | 1)) {
        afsk.onFrame = [this](const std::vector<uint8_t>& f) {
            if (onFrame) { onFrame(f); }
        };
    }

    // Complex baseband centred on the channel
    void processIq(const cf* iq, int n) {
        audio.resize(n);
        for (int i = 0; i < n; i++) {
            float d = disc.process(chan.process(iq[i]));
            audio[i] = audioLp.process(d);
        }
        afsk.process(audio.data(), n);
    }

    // Already FM-demodulated audio (any scale)
    void processAudio(const float* a, int n) { afsk.process(a, n); }

    // Last block of discriminator audio (after processIq), e.g. for monitoring
    const std::vector<float>& lastAudio() const { return audio; }

    std::function<void(const std::vector<uint8_t>&)> onFrame;
    AfskDemod afsk;

private:
    Fir<cf> chan;
    Fir<float> audioLp;
    FmDiscriminator disc;
    std::vector<float> audio;
};

} // namespace aprs
