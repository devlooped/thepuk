// Run on a host with a C++17 compiler. One block is 40 ms at 24 kHz.
#include "../main/respeaker_speech.h"
#include <array>
#include <cassert>

using Block = std::array<int16_t, RespeakerSpeech::samples>;
static RespeakerSpeech speech;
static RespeakerSpeech::Reference ref;
constexpr int delay = RespeakerSpeech::delay;

// Two unrelated waveforms with equal amplitude. Include a little low-pass
// filtering to allow for a speaker-to-mic delay between decimated samples.
Block signal(uint32_t seed) {
    Block out;
    int x = 0;
    for (auto& sample : out) {
        seed = 1664525 * seed + 1013904223;
        x = (3 * x + int(seed >> 16) - 32768) / 4;
        sample = int16_t(x);
    }
    return out;
}

static void play(const Block& block) {
    ref.append(block.data());
    ref.append(block.data() + RespeakerSpeech::speaker_samples);
}

static Block capture(Block block) {
    speech.process(block.data(), ref);
    return block;
}

// A wireless speaker can play a syllable hundreds of milliseconds after the
// board sent it. Change the waveform every frame so a recent copy cannot match.
static void delayed_speaker(int lag) {
    speech.reset();
    ref = {};
    for (int i = 0; i < 60; ++i) {
        play(signal(100 + i));
        Block input = i < lag ? Block{} : signal(100 + i - lag);
        for (auto& sample : input) sample /= 4;
        if (i >= 30 && i < 44) input = signal(400 + i);
        const Block expected = i >= 30 + delay && i < 44 + delay ? signal(400 + i - delay) : Block{};
        assert(capture(input) == expected);
    }
}

static void delayed_volume() {
    RespeakerSpeech::Playback playback;
    Block full{};
    full.fill(16000);
    const auto ramp = [&](bool reduce, int previous) {
        for (int i = 0; i < 18; ++i) {
            Block block = full;
            playback.apply(block.data(), reduce);
            for (int j = 0; j < RespeakerSpeech::speaker_samples; ++j) {
                assert(std::abs(block[j] - previous) <= 3);
                assert(reduce ? block[j] <= previous : block[j] >= previous);
                previous = block[j];
            }
        }
        return previous;
    };
    assert(ramp(true, 16000) == 2000);
    assert(ramp(false, 2000) == 16000);

    for (int lag : {0, 2, 8}) {
        speech.reset();
        ref = {};
        for (int i = 0; i < 35; ++i) {
            play(signal(900 + i));
            const auto echo = signal(900 + i - lag);
            std::array<int16_t, 640> residual{};
            for (size_t j = 0; j < residual.size(); ++j)
                residual[j] = echo[j * 3 / 2] / (i < 20 ? 60 : 3);
            Block pcm{};
            speech.process(pcm.data(), ref, residual.data());
            assert(speech.strong_delayed_echo() == (lag == 8 && i >= 25));
        }
        speech.reset();
        assert(!speech.strong_delayed_echo());
    }
    ref = {};
}

int main() {
    delayed_volume();
    const Block silent{}, burst = signal(1), reply = signal(2);
    Block voice{};
    for (size_t i = 0; i < voice.size(); ++i)
        voice[i] = int16_t(3000 * std::sin(i * 210 * 6.2831853 / 24000));
    // The processed channel has lost the first word. Recover it from the
    // second AEC output only after several frames unlike the loudspeaker.
    std::array<int16_t, 640> residual{}, copy{};
    for (size_t i = 0; i < residual.size(); ++i) {
        residual[i] = burst[i] / 36;
        copy[i] = reply[3 * i / 2] / 36;
    }
    const auto suppressed = [&](const int16_t* r) {
        play(reply);
        Block pcm{};
        speech.process(pcm.data(), ref, r);
        return pcm;
    };
    for (int i = 0; i < 18; ++i) assert(suppressed(copy.data()) == silent);
    for (int i = 0; i < 10; ++i) assert(suppressed(residual.data()) == silent);
    for (int i = 0; i < 8; ++i) assert(suppressed(copy.data()) == silent);
    for (int i = 0; i < delay; ++i) assert(suppressed(residual.data()) == silent);
    assert(suppressed(residual.data()) != silent);
    // A missing route or mute must not release the rest of the word.
    for (int i = 0; i < delay; ++i) assert(suppressed(nullptr) == silent);
    for (int i = 0; i < delay; ++i) assert(suppressed(residual.data()) == silent);
    speech.reset();
    for (int i = 0; i < delay; ++i) assert(suppressed(copy.data()) == silent);
    // Quiet room noise during a silent prebuffer cannot confirm a word.
    ref = {};
    speech.reset();
    auto faint = residual;
    for (auto& x : faint) x /= 2;
    for (int i = 0; i < delay * 2; ++i) {
        ref.append(silent.data(), true);
        Block pcm{};
        speech.process(pcm.data(), ref, faint.data());
        assert(!speech.confirmed_frame() && pcm == silent);
    }
    // Four masked frames within a word leave fewer than 12 detections in
    // the first 14 frames. Preserve the initial syllable, never the echo.
    speech.reset();
    const auto masked = [](int i) { return i == 5 || i == 8 || i == 11 || i == 15; };
    for (int i = 0; i < delay + 10; ++i) {
        const auto out = suppressed(masked(i) ? copy.data() : residual.data());
        assert((out == silent) == (i < delay || masked(i - delay)));
    }
    // A partly masked consonant cannot open capture on its own, but a
    // following vowel should recover the consonant too.
    std::array<int16_t, 640> mixed{};
    // About 47% correlation with playback after resampling.
    for (size_t i = 0; i < mixed.size(); ++i) mixed[i] = residual[i] + 7 * copy[i] / 10;
    // Compare the same mixed onset with and without a known 320 ms path.
    // The ring sees the buffered audio first. Both signs of echo are possible.
    for (int sign : {-1, 1}) {
        ref = {};
        play(reply);
        for (int i = 0; i < 8; ++i) play(silent);
        const auto onset = [&](bool known, bool intermittent = false) {
            speech.reset();
            std::array<int16_t, 640> input{};
            for (size_t i = 0; i < input.size(); ++i)
                input[i] = residual[i] + sign * 7 * copy[i] / 10;
            Block preview{};
            for (int i = -1; i <= delay; ++i) {
                Block pcm = intermittent && i == 0 ? signal(101) : silent;
                const auto* r = i < 0 ? (known ? copy.data() : nullptr) : i == 0 ? input.data() : residual.data();
                speech.process(pcm.data(), ref, r);
                if (i < delay) assert(pcm == silent);
                else assert(pcm == preview);
                if (i < 11) assert(!speech.confirmed_frame());
                if (i == 13) {
                    assert(speech.confirmed_frame());
                    std::copy_n(speech.confirmed_frame(), preview.size(), preview.data());
                }
            }
            speech.reset();
            assert(!speech.confirmed_frame());
            return preview;
        };
        const auto projection = [](const Block& a, const Block& b) {
            double sum = 0;
            for (size_t i = 0; i < a.size(); ++i) sum += double(a[i]) * b[i];
            return std::abs(sum);
        };
        const auto before = onset(false), after = onset(true);
        assert(onset(true, true) == after);
        assert(projection(after, reply) < 0.75 * projection(before, reply));
        Block caller{};
        for (size_t i = 0; i < caller.size(); ++i) caller[i] = residual[i * 2 / 3];
        assert(projection(after, caller) > 0.85 * projection(before, caller));
        // Three frames of high-frequency speech with a stronger echo
        // precede the vowel. A matching path alone cannot open capture.
        auto consonant = residual;
        for (size_t i = 0; i < consonant.size(); ++i)
            consonant[i] += sign * 11 * copy[i] / 10;
        for (bool vowel : {false, true}) {
            speech.reset();
            for (int i = -1; i < delay + 3; ++i) {
                Block pcm{};
                const auto* r = i < 0 ? copy.data() : i < 3 || !vowel ? consonant.data() : residual.data();
                speech.process(pcm.data(), ref, r);
                if (i < delay || !vowel) assert(pcm == silent);
                else assert(pcm != silent);
            }
        }
        speech.reset();
    }
    // An isolated beam word cannot release an unconfirmed second channel.
    for (int i = -1; i <= delay; ++i) {
        Block pcm = i == 0 || i == 1 ? voice : silent;
        speech.process(pcm.data(), ref, i < 0 ? copy.data() : i < 2 ? residual.data() : copy.data());
        if (i == delay) assert(pcm == voice);
    }
    ref = {};
    // The same gaps with only two clear frames cannot confirm a word.
    speech.reset();
    for (int i = 0; i < 20; ++i) {
        const auto* input = i < 2 ? residual.data() : masked(i) ? copy.data() : mixed.data();
        assert(suppressed(input) == silent);
    }
    for (int i = 0; i < delay; ++i) assert(suppressed(copy.data()) == silent);
    speech.reset();
    for (int i = 0; i < 2 * delay; ++i) assert(suppressed(mixed.data()) == silent);
    // Even one clear frame on the beam corroborates the mixed word.
    Block clear = voice;
    speech.process(clear.data(), ref, mixed.data());
    assert(clear != silent);
    speech.reset();
    // The first 320 ms have already passed when clear speech begins.
    for (int i = 0; i < 8; ++i) assert(suppressed(mixed.data()) == silent);
    for (int i = 8; i < delay; ++i) assert(suppressed(residual.data()) == silent);
    assert(suppressed(residual.data()) != silent);
    speech.reset();
    ref = {};
    assert(capture(voice) == voice);
    // A gap in the reply must not switch to live capture. Even after the
    // delayed echo has ended the beam can amplify room noise during that gap.
    Block background = voice;
    for (auto& sample : background) sample /= 2;
    for (int i = 0; i < 30; ++i) {
        ref.append(silent.data(), true);
        ref.append(silent.data(), true);
        assert(capture(background) == silent);
    }
    speech.reset();
    ref = {};
    for (int i = 0; i < 6; ++i) play(reply);

    // A delayed, attenuated, inverted copy cannot open the mic, even when sustained.
    Block echo;
    for (size_t i = 0; i < echo.size(); ++i)
        echo[i] = -reply[(i + reply.size() - 121) % reply.size()] / 2;
    for (int i = 0; i < 25; ++i) assert(capture(echo) == silent);

    // Bluetooth playback can match by only 40-60% for several frames in a row.
    // A partial match alone must not open the mic, but it can contain the
    // beginning of a word if the next frames clearly differ from playback.
    Block partial;
    for (size_t i = 0; i < partial.size(); ++i)
        partial[i] = (reply[i] + 2 * burst[i]) / 4;
    Block check = partial;
    const int score = speech.process(check.data(), ref);
    assert(score >= 40 && score < 60);
    for (int i = 0; i < 12; ++i) assert(capture(partial) == silent);
    speech.reset();
    // Four consecutive weak matches (about 30%) occurred with the speaker alone.
    check = burst;
    const int weak = speech.process(check.data(), ref);
    assert(weak >= 25 && weak < 40);
    for (int i = 1; i < 4; ++i) assert(capture(burst) == silent);
    for (int i = 0; i < 8; ++i) assert(capture(silent) == silent);
    speech.reset();
    assert(capture(partial) == silent);
    assert(capture(voice) == silent);
    assert(capture(voice) == silent);
    for (int i = 3; i < delay; ++i) assert(capture(silent) == silent);
    assert(capture(silent) == partial);
    assert(capture(silent) == voice);
    assert(capture(silent) == voice);
    speech.reset();
    assert(capture(voice) == silent);
    for (int i = 0; i < 6; ++i) assert(capture(silent) == silent);

    // Two short independent sounds with an echo between them. Preserve both
    // ends and reject the echo even with the mic open.
    assert(capture(voice) == silent);
    assert(capture(echo) == silent);
    assert(capture(voice) == silent);
    for (int i = 3; i < delay; ++i) assert(capture(echo) == silent);
    assert(capture(echo) == voice);
    assert(capture(silent) == silent);
    assert(capture(silent) == voice);
    for (int i = 0; i < 6; ++i) assert(capture(silent) == silent);

    // Muting drops pending speech. After playback and the echo tail, listening is live.
    capture(voice);
    capture(voice);
    speech.reset();
    for (int i = 0; i < delay + 1; ++i) {
        play(silent);
        assert(capture(silent) == silent);
    }
    assert(capture(voice) == voice);

    for (int lag : {1, 3, 5, 6, 7, 8, 9, 10}) delayed_speaker(lag);
}
