#pragma once
// Small DSP building blocks shared by the demodulator, the CLI and the tests. Plain C++17.
#include <cmath>
#include <complex>
#include <vector>

namespace aprs {

using cf = std::complex<float>;
constexpr double PI = 3.14159265358979323846;

// Windowed-sinc low-pass (Blackman), cutoff in Hz, odd tap count, unity DC gain
inline std::vector<float> lowpassTaps(double rate, double cutoff, int taps) {
    std::vector<float> h(taps);
    double sum = 0, fc = cutoff / rate;
    int m = taps - 1;
    for (int i = 0; i < taps; i++) {
        double x = i - m / 2.0;
        double s = x == 0 ? 2 * fc : std::sin(2 * PI * fc * x) / (PI * x);
        double w = 0.42 - 0.5 * std::cos(2 * PI * i / m) + 0.08 * std::cos(4 * PI * i / m);
        h[i] = (float)(s * w);
        sum += h[i];
    }
    for (auto& v : h) { v = (float)(v / sum); }
    return h;
}

// Band-pass = low-pass(f2) - low-pass(f1), normalised to unity gain at the centre frequency
inline std::vector<float> bandpassTaps(double rate, double f1, double f2, int taps) {
    auto a = lowpassTaps(rate, f2, taps), b = lowpassTaps(rate, f1, taps);
    std::vector<float> h(taps);
    for (int i = 0; i < taps; i++) { h[i] = a[i] - b[i]; }
    double fc = (f1 + f2) / 2, re = 0, im = 0;
    for (int i = 0; i < taps; i++) {
        re += h[i] * std::cos(2 * PI * fc / rate * i);
        im += h[i] * std::sin(2 * PI * fc / rate * i);
    }
    double g = std::sqrt(re * re + im * im);
    for (auto& v : h) { v = (float)(v / g); }
    return h;
}

// FIR filter with a doubled circular history so every output is one contiguous dot product
template <class T>
class Fir {
public:
    Fir() = default;
    explicit Fir(std::vector<float> taps) { setTaps(std::move(taps)); }
    void setTaps(std::vector<float> taps) {
        h.assign(taps.rbegin(), taps.rend());   // reversed, so the dot product runs forwards over both
        buf.assign(2 * h.size(), T{});
        pos = 0;
    }
    T process(T x) {
        push(x);
        return output();
    }
    // Decimation: push every input, compute only the outputs that are kept
    void push(T x) {
        size_t n = h.size();
        buf[pos] = buf[pos + n] = x;
        pos = pos + 1 == n ? 0 : pos + 1;
    }
    T output() const {
        size_t n = h.size();
        // buf[pos .. pos+n-1] holds the last n samples, oldest first
        const T* p = &buf[pos];
        // four partial sums: lets the compiler vectorise without reassociating one long chain
        T a0{}, a1{}, a2{}, a3{};
        size_t i = 0;
        for (; i + 4 <= n; i += 4) {
            a0 += p[i] * h[i];
            a1 += p[i + 1] * h[i + 1];
            a2 += p[i + 2] * h[i + 2];
            a3 += p[i + 3] * h[i + 3];
        }
        for (; i < n; i++) { a0 += p[i] * h[i]; }
        return (a0 + a1) + (a2 + a3);
    }

private:
    std::vector<float> h;
    std::vector<T> buf;
    size_t pos = 0;
};

// Quadrature FM discriminator: phase step between consecutive samples, in radians
class FmDiscriminator {
public:
    float process(cf x) {
        float d = std::arg(x * std::conj(prev));
        prev = x;
        return d;
    }

private:
    cf prev{ 1, 0 };
};

} // namespace aprs
