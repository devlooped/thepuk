#pragma once

// Sample-rate conversion between the puck's 24 kHz audio and the 16 / 8 kHz that speech services and the echo
// canceller take. Streaming: each object carries its state across calls.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace resample {

// From 24 kHz: a low-pass at FC_HZ, then OUT_OF_3 samples (2: 16 kHz, 1: 8 kHz) of every 3.
template <int TAPS, int FC_HZ, int OUT_OF_3>
class Down {
public:
    Down() {
        float sum = 0;
        for (int k = 0; k < TAPS; k++) {
            const float m = k - (TAPS - 1) / 2.0f, fc = FC_HZ / 24000.0f;
            const float sinc = m == 0 ? 2 * fc : std::sin(2 * 3.14159265f * fc * m) / (3.14159265f * m);
            h_[k] = sinc * (0.54f - 0.46f * std::cos(2 * 3.14159265f * k / (TAPS - 1)));
            sum += h_[k];
        }
        for (float& v : h_) v /= sum;
    }
    void reset() {
        for (float& v : buf_) v = 0;
        pos_ = phase_ = 0;
    }
    void run(const int16_t* in, size_t n, std::vector<int16_t>* out) {
        out->reserve(out->size() + n * 2 / 3 + 2);
        for (size_t i = 0; i < n; i++) {
            buf_[pos_] = in[i];
            pos_ = (pos_ + 1) % TAPS;
            float y = 0;
            for (int k = 0; k < TAPS; k++) y += h_[k] * buf_[(pos_ + k) % TAPS];
            if (phase_ == 0) out->push_back(clip(y));
            else if (OUT_OF_3 == 2 && phase_ == 1) mid_ = y;
            else if (OUT_OF_3 == 2) out->push_back(clip((mid_ + y) / 2));  // halfway between the 2nd and 3rd input
            phase_ = (phase_ + 1) % 3;
        }
    }

private:
    static int16_t clip(float v) { return (int16_t)std::clamp(v, -32768.0f, 32767.0f); }
    float h_[TAPS], buf_[TAPS] = {}, mid_ = 0;
    int pos_ = 0, phase_ = 0;
};

// 16 kHz to 24 kHz, on straight lines between samples: three out for every two in. What it leaves above 8 kHz is
// taken out again by whoever brings the audio back down (Down), which is where the mic goes next.
class Up16to24 {
public:
    void reset() { prev_ = 0, odd_ = started_ = false; }
    // Output m sits at input position m * 2/3: x0, (x0 + 2 x1)/3, (2 x1 + x2)/3, x2, ...
    void run(const int16_t* in, size_t n, std::vector<int16_t>* out) {
        out->reserve(out->size() + n * 3 / 2 + 2);
        for (size_t i = 0; i < n; i++) {
            const int x = in[i];
            if (odd_) {
                out->push_back((int16_t)((prev_ + 2 * x) / 3));
            } else {
                if (started_) out->push_back((int16_t)((2 * prev_ + x) / 3));
                out->push_back((int16_t)x);
            }
            prev_ = x;
            odd_ = !odd_;
            started_ = true;
        }
    }

private:
    int prev_ = 0;
    bool odd_ = false, started_ = false;
};

}  // namespace resample
