#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

// Check the XVF3800's processed mic against the actual playback. A burst can be
// speech or residual echo at the same level and duration. Only use the speaker
// copy for matching, never mix it or the unprocessed mic into a call.
class RespeakerSpeech {
public:
    static constexpr int samples = 960;  // 40 ms at 24 kHz
    static constexpr int delay = 21;     // 840 ms of lookahead for a partly masked first word
    static constexpr int speaker_samples = samples / 2;
    static constexpr int stride = 6;     // compare at 4 kHz
    static constexpr int n = samples / stride;

    struct Reference {
        // A Bluetooth speaker measured 320 ms behind the board. Allow up to
        // 400 ms of lag plus the complete 40 ms frame being compared.
        static constexpr int size = 11 * n;
        int16_t data[size] = {};
        int active = 0;

        void append(const int16_t* pcm, bool playing = false) {
            constexpr int step = speaker_samples / stride;
            std::memmove(data, data + step, (size - step) * sizeof(*data));
            // A pause between words is still part of playback. Otherwise the
            // microphone's gain control can open the gate on room noise.
            if (playing) active = size / step;
            else if (active) --active;
            for (int i = 0; i < step; ++i) {
                const int value = average(pcm + stride * i);
                data[size - step + i] = value;
                if (value > 10 || value < -10) active = size / step;
            }
        }
    };

    // The wireless speaker can drown out the caller before either mic
    // channel reaches us. Require six strong delayed matches within 560 ms.
    bool strong_delayed_echo() const { return __builtin_popcount(delayed) >= 6; }

    // The ring can show a confirmed syllable while its audio is still
    // queued. Keep the full lookahead for deciding what goes on the wire.
    const int16_t* confirmed_frame() const {
        constexpr int age = 13;  // 520 ms ago, the start of the 14-frame test
        static_assert(age < delay);
        const int slot = (next + delay - 1 - age) % delay;
        return filled > age ? released(age, slot) : nullptr;
    }

    struct Playback {
        // Ramp over 300 ms so the level change doesn't click. At -18 dB
        // the first syllable survived on both channels in the room test.
        float gain = 1;
        void apply(int16_t* pcm, bool reduce) {
            const float target = reduce ? 0.125f : 1.0f;
            if (gain == 1 && !reduce) return;
            constexpr float step = 0.875f / 15;
            const float end = gain + std::clamp(target - gain, -step, step);
            const float slope = (end - gain) / speaker_samples;
            for (int i = 0; i < speaker_samples; ++i)
                pcm[i] = int16_t(pcm[i] * (gain + (i + 1) * slope));
            gain = end;
        }
    };

    void reset() {
        delayed = 0;
        matched_at = -1;
        voiced = distinct = remaining = filled = next = 0;
        near_frames = clear_frames = recover = span = gap = 0;
        echo_level = 0;
    }

    // Returns the strongest playback match (percent), or -1 when no comparison was needed.
    int process(int16_t* pcm, const Reference& ref, const int16_t* residual = nullptr) {
        if (!ref.active && !voiced && !remaining && !recover && !near_frames) {
            reset();
            return -1;  // live listening
        }
        float energy = 0;
        for (int i = 0; i < samples; ++i) energy += float(pcm[i]) * pcm[i];
        // The beam's automatic gain can raise background noise to 1000 RMS
        // between words. Require a clear onset, then keep quieter syllables.
        const float onset = (remaining & 63) || recover ? 250.0f : 1200.0f;
        const bool loud = energy > samples * onset * onset;
        const int match = loud && ref.active ? similarity(pcm, ref) : -1;
        const bool echo = match >= 60;
        if (echo) std::fill_n(pcm, samples, 0);

        // Wireless playback alone produced up to four weak matches in a row.
        // Accept a short word if one of two frames in 160 ms clearly differs
        // from playback. Otherwise require 200 ms of voice within 240 ms.
        voiced = ((voiced << 1) | (loud && match < 40)) & 63;
        distinct = ((distinct << 1) | (loud && match < 25)) & 15;
        const bool word = distinct && __builtin_popcount(voiced & 15) >= 2;
        // Release only the 200 ms leading up to a confirmed beam onset.
        // An older isolated burst can still be in the longer residual buffer.
        constexpr int history = (1 << (delay + 1)) - 1;
        remaining = (remaining << 1) & history;
        if ((voiced & 1) && (word || __builtin_popcount(voiced) >= 5)) remaining |= 63;
        // The communications beam sometimes suppresses the whole first word.
        // Mic 0 after AEC, before suppression, can still contain that word.
        // Keep it separate until it independently passes the playback check.
        if (!residual) {
            near_frames = clear_frames = recover = span = gap = delayed = 0;
            matched_at = -1;
        }
        delayed = (delayed << 1) & ((1 << 14) - 1);
        const auto quality = residual && ref.active ? check_residual(residual, ref) : Quality::Reject;
        // Room noise and speaker echo can pass for several frames. Let a
        // clear beam syllable corroborate a softer word on the second mic.
        // A longer word can have several brief gaps from matching echo.
        // Use the extra history only with three independent clear frames.
        constexpr int window = (1 << 20) - 1;
        constexpr int recent = (1 << 14) - 1;
        const bool eligible = quality >= Quality::Mixed;
        near_frames = ((near_frames << 1) | eligible) & window;
        clear_frames = ((clear_frames << 1) | (quality == Quality::Clear)) & window;
        const int count = __builtin_popcount(near_frames & recent);
        const bool sustained = __builtin_popcount(near_frames) >= 16 && __builtin_popcount(clear_frames) >= 3;
        // Never reach back across 160 ms of silence or matching echo to
        // retrieve an unrelated burst. Already confirmed frames still drain.
        gap = quality == Quality::Reject ? std::min(gap + 1, 4) : 0;
        span = gap == 4 ? 0 : ((span << 1) | 1) & history;
        recover = (recover << 1) & history;
        if ((eligible && (sustained || ((clear_frames & recent) && count >= 12))) || (distinct && count >= 10))
            recover |= span;
        const auto* ready = filled == delay ? released(delay, next) : nullptr;
        if (ready == pending[next])
            std::swap_ranges(pcm, pcm + samples, pending[next]);
        else {
            std::copy_n(pcm, samples, pending[next]);
            if (ready) std::copy_n(ready, samples, pcm);
            else std::fill_n(pcm, samples, 0);
        }
        // The beam can pop in and out several times in a single syllable.
        // On a delayed path keep the continuous second channel available
        // until the word is confirmed. A beam-only decision still uses the beam.
        allow_beam[next] = quality == Quality::Reject || (loud && match < 40);
        use_mic[next] = !allow_beam[next] || (matched_at >= 800 && eligible);
        if (use_mic[next]) std::copy_n(candidate, samples, mic[next]);
        if (filled < delay) ++filled;
        next = (next + 1) % delay;
        return match;
    }

private:
    const int16_t* released(int age, int slot) const {
        const int bit = 1 << age;
        if ((recover & bit) && use_mic[slot]) return mic[slot];
        if (allow_beam[slot] && ((remaining | recover) & bit)) return pending[slot];
        return nullptr;
    }

    int16_t candidate[samples];
    int delayed = 0;
    int matched_at = -1;
    int near_frames = 0, clear_frames = 0, recover = 0, span = 0, gap = 0;
    float echo_level = 0;

    enum class Quality { Reject, Soft, Mixed, Clear };
    Quality check_residual(const int16_t* r, const Reference& ref) {
        // 40 ms at 16 kHz. Reject the room noise floor and low rumble.
        constexpr int count = samples * 2 / 3;
        float power = 0, change = 0;
        for (int i = 0; i < count; ++i) {
            power += float(r[i]) * r[i];
            if (i) change += float(r[i] - r[i - 1]) * (r[i] - r[i - 1]);
        }
        if (power < count * 40 * 40 || change < count * 12 * 12) return Quality::Reject;
        const float rms = std::sqrt(power / count);
        const float gain = std::min(24.0f, 3000.0f / rms);
        for (int i = 0; i < samples; ++i) {
            const int j = 2 * i / 3, k = (2 * i) % 3;
            const float x = ((3 - k) * r[j] + k * r[std::min(j + 1, count - 1)]) / 3.0f;
            candidate[i] = int16_t(std::clamp(x * gain, -32767.0f, 32767.0f));
        }
        Match match{};
        const int score = similarity(candidate, ref, &match);
        const int lag = match.lag;
        const bool on_path = lag >= 800 && std::abs(lag - matched_at) <= 48;
        // Ignore short paths such as a wired speaker. Lag is in 4 kHz samples.
        if (score >= 65) {
            matched_at = lag;
            if (lag >= 800 && rms >= 400) delayed |= 1;
        }
        if (score >= 55) echo_level += (rms - echo_level) * 0.1f;
        // A consonant can be audible above an otherwise matching vowel.
        // Keep its high-frequency onset only on a known path. Such a frame
        // never counts towards confirming speech, even after subtraction.
        if (score >= 60 && (!on_path || score >= 75 || change < count * 40 * 40 || change < power * 0.16f))
            return Quality::Reject;
        // During double-talk the first syllable can still contain a softer
        // copy of the speaker. Subtract its projection only near a previously
        // confirmed wireless delay (within 12 ms). Keep the original score
        // for classification so subtraction cannot open the mic by itself.
        if (score >= 40 && on_path) {
            const int16_t* p = ref.data + Reference::size - n - lag;
            for (int j = 0; j < n; ++j) {
                // Interpolate between the centres of the 4 kHz averages.
                const float centre = match.scale * p[j];
                const float left = match.scale * p[std::max(0, j - 1)];
                const float right = match.scale * p[std::min(n - 1, j + 1)];
                for (int k = 0; k < stride; ++k) {
                    const float t = (k + 0.5f) / stride - 0.5f;
                    const float echo = centre + std::abs(t) * ((t < 0 ? left : right) - centre);
                    auto& sample = candidate[j * stride + k];
                    sample = int16_t(std::clamp(sample - echo, -32767.0f, 32767.0f));
                }
            }
        }
        // While the speaker queue contains silence a zero match tells us
        // nothing about the source of faint room sounds.
        if (score >= 60 || (match.scale == 0 && rms < 125) ||
            rms < 50 || rms < 0.7f * echo_level || change < count * 20 * 20) return Quality::Soft;
        if (score < 40 && change >= count * 40 * 40) return Quality::Clear;
        return Quality::Mixed;
    }

    // Four bits of headroom keep a 160-sample dot product within int32.
    static int average(const int16_t* pcm) {
        int sum = 0;
        for (int i = 0; i < stride; ++i) sum += pcm[i];
        return sum / (stride * 16);
    }

    // Normalized cross-correlation over plausible speaker-to-mic delays.
    // An inverted or amplified copy still matches.
    struct Match { int lag; float scale; };
    static int similarity(const int16_t* pcm, const Reference& ref, Match* match = nullptr) {
        int16_t mic[n];
        int energy = 0, power = 0;
        for (int i = 0; i < n; ++i) {
            mic[i] = average(pcm + stride * i);
            energy += mic[i] * mic[i];
            power += ref.data[i] * ref.data[i];
        }
        if (!energy) return 0;
        float best = 0;
        for (int at = 0; at <= Reference::size - n; ++at) {
            const int16_t* p = ref.data + at;
            if (at) power += p[n - 1] * p[n - 1] - p[-1] * p[-1];
            if (power < n * 4) continue;
            int dot = 0;
            for (int i = 0; i < n; ++i) dot += mic[i] * p[i];
            const float value = float(dot) * dot / power;
            if (value > best) {
                best = value;
                if (match) *match = {Reference::size - n - at, 16.0f * dot / power};
            }
        }
        return int(100 * std::sqrt(best / energy));
    }

    bool allow_beam[delay] = {}, use_mic[delay] = {};
    int16_t mic[delay][samples];
    int16_t pending[delay][samples];
    int voiced = 0, distinct = 0, remaining = 0, filled = 0, next = 0;
};
