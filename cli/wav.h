#pragma once
// Minimal WAV reader/writer: 8/16/24/32-bit PCM and 32-bit float, any channel count
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

struct Wav {
    int rate = 0;
    int channels = 0;
    std::vector<float> data;   // interleaved, -1..1
};

inline bool readWav(const std::string& path, Wav& w) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) { return false; }
    char hdr[12];
    if (fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) {
        fclose(f);
        return false;
    }
    int fmt = 0, bits = 0;
    bool ok = false;
    for (;;) {
        char id[4];
        uint32_t len;
        if (fread(id, 1, 4, f) != 4 || fread(&len, 4, 1, f) != 1) { break; }
        if (!memcmp(id, "fmt ", 4)) {
            std::vector<uint8_t> b(len);
            if (fread(b.data(), 1, len, f) != len) { break; }
            fmt = b[0] | (b[1] << 8);
            w.channels = b[2] | (b[3] << 8);
            memcpy(&w.rate, &b[4], 4);
            bits = b[14] | (b[15] << 8);
            if (fmt == 0xFFFE && len >= 26) { fmt = b[24] | (b[25] << 8); }   // WAVE_FORMAT_EXTENSIBLE
        }
        else if (!memcmp(id, "data", 4)) {
            if (len == 0 || len == 0xFFFFFFFF) {   // streamed: read to the end
                long here = ftell(f);
                fseek(f, 0, SEEK_END);
                len = (uint32_t)(ftell(f) - here);
                fseek(f, here, SEEK_SET);
            }
            std::vector<uint8_t> b(len);
            len = (uint32_t)fread(b.data(), 1, len, f);
            int bps = bits / 8;
            size_t n = bps ? len / bps : 0;
            w.data.resize(n);
            for (size_t i = 0; i < n; i++) {
                const uint8_t* p = &b[i * bps];
                if (fmt == 3 && bits == 32) { memcpy(&w.data[i], p, 4); }
                else if (bits == 8) { w.data[i] = (p[0] - 128) / 128.0f; }
                else if (bits == 16) { w.data[i] = (int16_t)(p[0] | (p[1] << 8)) / 32768.0f; }
                else if (bits == 24) { w.data[i] = (int32_t)((p[0] << 8) | (p[1] << 16) | (p[2] << 24)) / 2147483648.0f; }
                else if (bits == 32) { w.data[i] = (int32_t)(p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24)) / 2147483648.0f; }
            }
            ok = true;
            break;
        }
        else { fseek(f, len + (len & 1), SEEK_CUR); }
    }
    fclose(f);
    return ok && w.channels > 0 && w.rate > 0;
}

inline bool writeWav(const std::string& path, int rate, int channels, const std::vector<float>& d) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) { return false; }
    uint32_t dataLen = (uint32_t)(d.size() * 2), riffLen = 36 + dataLen, fmtLen = 16, byteRate = rate * channels * 2;
    uint16_t pcm = 1, ch = (uint16_t)channels, align = (uint16_t)(channels * 2), bits = 16;
    fwrite("RIFF", 1, 4, f);
    fwrite(&riffLen, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f);
    fwrite(&fmtLen, 4, 1, f);
    fwrite(&pcm, 2, 1, f);
    fwrite(&ch, 2, 1, f);
    fwrite(&rate, 4, 1, f);
    fwrite(&byteRate, 4, 1, f);
    fwrite(&align, 2, 1, f);
    fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f);
    fwrite(&dataLen, 4, 1, f);
    for (float v : d) {
        float c = v > 1 ? 1 : v < -1 ? -1 : v;
        int16_t s = (int16_t)(c * 32767);
        fwrite(&s, 2, 1, f);
    }
    fclose(f);
    return true;
}
