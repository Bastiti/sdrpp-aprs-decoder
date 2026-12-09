// Offline APRS decoder: FM-demodulated audio (mono WAV) or complex baseband (stereo I/Q WAV, e.g. an SDR++
// baseband recording) in, one line per decoded packet out.
//
//   aprs_cli recording.wav [--offset HZ] [--raw] [--quiet]
//
// --offset shifts an I/Q recording so the APRS channel sits at 0 Hz (channel frequency minus centre frequency).
#include "../core/aprs.h"
#include "../core/decoder.h"
#include "wav.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

using namespace aprs;

static void usage() {
    fprintf(stderr, "usage: aprs_cli <file.wav> [--offset HZ] [--raw] [--quiet]\n"
                    "  mono WAV: FM-demodulated audio; stereo WAV: complex baseband (I/Q)\n");
}

int main(int argc, char** argv) {
    std::string path;
    double offset = 0;
    bool raw = false, quiet = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--offset") && i + 1 < argc) { offset = atof(argv[++i]); }
        else if (!strcmp(argv[i], "--raw")) { raw = true; }
        else if (!strcmp(argv[i], "--quiet")) { quiet = true; }
        else if (argv[i][0] == '-') {
            usage();
            return 2;
        }
        else { path = argv[i]; }
    }
    if (path.empty()) {
        usage();
        return 2;
    }
    Wav w;
    if (!readWav(path, w)) {
        fprintf(stderr, "cannot read %s\n", path.c_str());
        return 1;
    }

    int count = 0;
    double rate = w.rate;
    double t = 0;   // position in the recording, for the timestamps
    const double* tNow = &t;
    auto onFrame = [&](const std::vector<uint8_t>& f) {
        count++;
        if (quiet) { return; }
        Ax25Frame ax;
        int m = (int)(*tNow / 60), s = (int)std::fmod(*tNow, 60);
        if (!parseAx25(f, ax)) {
            printf("[%02d:%02d] (not AX.25, %zu bytes)\n", m, s, f.size());
            return;
        }
        printf("[%02d:%02d] %s\n", m, s, ax.tnc2().c_str());
        if (raw) { return; }
        Packet p;
        if (parseAprs(ax, p)) {
            std::string who = p.source != p.sender ? p.source + " (via " + p.sender + ")" : p.source;
            printf("        %-9s %s: %s%s%s\n", typeName(p.type), who.c_str(), p.summary().c_str(),
                   p.device.empty() ? "" : ("  <" + p.device + ">").c_str(), p.error.empty() ? "" : ("  !" + p.error).c_str());
        }
    };

    if (w.channels == 1) {
        Decoder dec(rate);
        dec.onFrame = onFrame;
        const size_t block = 4096;
        for (size_t i = 0; i < w.data.size(); i += block) {
            int n = (int)std::min(block, w.data.size() - i);
            t = (double)i / rate;
            dec.processAudio(&w.data[i], n);
        }
    }
    else {
        // I/Q: shift, then decimate by an integer factor to 40..96 kS/s
        int decim = std::max(1, (int)(rate / 40000));
        double outRate = rate / decim;
        Fir<cf> aa(lowpassTaps(rate, 9000, decim > 1 ? (((int)(rate / 1500)) | 1) : 1));
        Decoder dec(outRate);
        dec.onFrame = onFrame;
        cf rot = std::polar(1.0f, (float)(-2 * PI * offset / rate)), osc{ 1, 0 };
        std::vector<cf> out;
        size_t n = w.data.size() / w.channels;
        int phase = 0;
        for (size_t i = 0; i < n; i++) {
            cf x(w.data[i * w.channels], w.data[i * w.channels + 1]);
            x *= osc;
            osc *= rot;
            if ((i & 4095) == 0) { osc /= std::abs(osc); }
            aa.push(x);
            if (++phase == decim) {
                phase = 0;
                out.push_back(aa.output());
            }
            if (out.size() == 4096) {
                t = (double)i / rate;
                dec.processIq(out.data(), (int)out.size());
                out.clear();
            }
        }
        if (!out.empty()) { dec.processIq(out.data(), (int)out.size()); }
    }
    fprintf(stderr, "%d packets\n", count);
    return 0;
}
