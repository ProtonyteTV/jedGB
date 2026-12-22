// Frame pacing: the display/wall clock decides when to emulate, and the audio is
// resampled by a hair to follow it (never the other way round).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace pacing {

struct FrameClock {
    double frame;            // seconds per emulated frame
    double accum;
    bool snap{true};          // off when the game is meant to run faster than the display
    explicit FrameClock(double f) : frame(f), accum(f * 0.5) {}

    // Feed the time since the last pass; returns how many frames to emulate now.
    int advance(double dt) {
        // A ~60 or ~120 Hz display: treat timer jitter as noise, and keep the
        // phase mid-way between steps so it can't cause a skipped or doubled frame.
        for (int n = 1; snap && n <= 2; ++n) {
            const double step = frame / n;
            if (std::fabs(dt - step) < (n == 1 ? 0.001 : 0.0006)) {
                accum = (std::floor(accum / step) + 0.5) * step;
                dt = step;
                break;
            }
        }
        accum += dt;
        int frames = 0;
        while (accum >= frame && frames < 5) { accum -= frame; ++frames; }
        if (accum >= frame) accum = frame * 0.5;   // long stall: don't try to catch up
        return frames;
    }
};

// Stretch or shrink interleaved stereo samples by at most 1% so that the audio
// queue hovers near 'target' (both sizes in the same unit).
inline std::vector<int16_t> match_rate(const int16_t* in, size_t samples, double queued, double target) {
    const size_t frames = samples / 2;
    if (frames == 0) return {};
    const double error = std::max(-1.0, std::min(1.0, (queued - target) / target));
    const size_t out_frames = (size_t)std::lround(frames * (1.0 - 0.01 * error));
    std::vector<int16_t> out(out_frames * 2);
    for (size_t i = 0; i < out_frames; ++i) {
        const double pos = (double)i * frames / out_frames;
        const size_t a = (size_t)pos, b = std::min(a + 1, frames - 1);
        const double t = pos - (double)a;
        for (size_t ch = 0; ch < 2; ++ch)
            out[i * 2 + ch] = (int16_t)std::lround(in[a * 2 + ch] * (1.0 - t) + in[b * 2 + ch] * t);
    }
    return out;
}

} // namespace pacing
