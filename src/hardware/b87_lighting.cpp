#include "hardware/b87_lighting.hpp"
#include <algorithm>
#include <cmath>

namespace checore::b87 {
namespace {
Rgb Scale(Rgb rgb, double gain) {
    for (auto& c : rgb) c = static_cast<uint8_t>(std::lround(c * gain));
    return rgb;
}

Rgb Spectrum(double phase, uint8_t peak) {
    const double x = (phase - std::floor(phase)) * 6.0;
    const int band = std::clamp(static_cast<int>(x), 0, 5);
    const double frac = std::clamp(x - band, 0.0, 1.0);
    const auto rise = static_cast<uint8_t>(std::lround(peak * frac));
    const auto fall = static_cast<uint8_t>(peak - rise);
    switch (band) {
    case 0: return {peak, rise, 0};
    case 1: return {fall, peak, 0};
    case 2: return {0, peak, rise};
    case 3: return {0, fall, peak};
    case 4: return {rise, 0, peak};
    default: return {peak, 0, fall};
    }
}

int Distance(const Rgb& a, const Rgb& b) {
    const int r = a[0] - b[0], g = a[1] - b[1], blue = a[2] - b[2];
    return r * r + g * g + blue * blue;
}
} // namespace

bool IsSpectrum(int effect) {
    return effect == 3 || effect == 11 || effect == 15 || effect == 16 || effect == 17;
}

bool IsDarkIdle(int effect) {
    return effect == 7 || effect == 12;
}

bool IsAnimated(int effect) {
    return effect == 2 || effect == 8 || IsSpectrum(effect);
}

bool SameOutput(const Scene& a, const Scene& b) {
    return a.effect == b.effect && a.color == b.color && (!IsAnimated(a.effect) || a.speed == b.speed);
}

bool NeedsWrite(const Scene& scene, bool explicitSave) {
    return explicitSave || IsDarkIdle(scene.effect);
}

uint32_t Pack(const Scene& scene) {
    return (uint32_t(scene.effect) << 24) | (uint32_t(scene.color[0]) << 16) |
           (uint32_t(scene.color[1]) << 8) | scene.color[2];
}

bool Unpack(uint64_t word, uint64_t speed, Scene& out) {
    if (word > UINT32_MAX || speed > 4) return false;
    const int effect = int(word >> 24);
    if (effect != 0 && effect != 1 && effect != 2 && effect != 3 && effect != 7 && effect != 8 &&
        effect != 11 && effect != 12) return false;
    Rgb col{uint8_t(word >> 16), uint8_t(word >> 8), uint8_t(word)};
    if (effect == 0) {
        col = {};
        speed = 0;
    }
    out = {effect, col, int(speed)};
    return true;
}

uint32_t FrameInterval(const Scene& scene, bool wired) {
    if (!IsAnimated(scene.effect)) return 850;
    if (wired) return 64;
    return scene.effect == 11 ? 88 : 80;
}

Scene MakeScene(int effect, Rgb color, int brightness, int speed) {
    if (effect <= 0 || brightness <= 0) return {};
    if (IsSpectrum(effect)) color = {255, 255, 255};
    return {effect, Scale(color, std::min(brightness, 4) * 0.25), std::clamp(speed, 0, 4)};
}

Frame Render(const Scene& scene, uint64_t elapsedMs) {
    Frame frame{};
    if (!scene.effect || IsDarkIdle(scene.effect)) return frame;
    // The controller doesn't expose its animation phase. Render from elapsed
    // time so changing frame rate or skipping a late frame never changes speed.
    const double phase = double(elapsedMs % 100000) * (0.00020 + 0.00010 * scene.speed);
    if (scene.effect == 8) {
        for (size_t i = 0; i < frame.size(); ++i) {
            const auto group = unsigned((i * 37 + (i / 6) * 7 + (i * i) / 13) % 16);
            const double star = std::max(0.0, std::cos(6.283185307179586 * (phase + group / 16.0)));
            frame[i] = Scale(scene.color, star * star * star);
        }
    } else if (IsSpectrum(scene.effect)) {
        const uint8_t peak = std::max({scene.color[0], scene.color[1], scene.color[2]});
        for (size_t col = 0; col < 21; ++col) {
            const double offset = scene.effect == 3 ? 0.0 : double(col % 16) / 16.0;
            std::fill_n(frame.begin() + col * 6, 6, Spectrum(offset + phase, peak));
        }
    } else if (scene.effect == 2) {
        frame.fill(Scale(scene.color, 0.54 + 0.46 * std::cos(6.283185307179586 * phase)));
    } else {
        frame.fill(scene.color);
    }
    return frame;
}

Frame Blend(const Frame& from, const Frame& to, double progress) {
    if (progress <= 0.0) return from;
    if (progress >= 1.0) return to;
    const double p = progress;
    const double t = p * p * p * (p * (p * 6.0 - 15.0) + 10.0);
    Frame out{};
    for (size_t i = 0; i < from.size(); ++i) {
        // Approximate gamma 2 for lit hues. Fades to/from off use the
        // unmodified easing curve so the dim end has no sudden first step.
        const bool cross = from[i] != Rgb{} && to[i] != Rgb{};
        for (size_t k = 0; k < 3; ++k) {
            const double a = from[i][k], b = to[i][k];
            const double v = cross ? std::sqrt(a * a * (1 - t) + b * b * t) : a + (b - a) * t;
            out[i][k] = static_cast<uint8_t>(std::lround(v));
        }
    }
    return out;
}

bool IsSolid(const Frame& frame) {
    return std::all_of(frame.begin() + 1, frame.end(), [&](const auto& c) { return c == frame[0]; });
}

GroupedFrame EncodeGroups(const Frame& frame, Frame* encoded) {
    // Farthest-first selection keeps distinct colours in mixed wave/star
    // frames. At most 16 colours, including interrupted transitions.
    std::array<int, Frame{}.size()> dist{};
    std::array<uint8_t, Frame{}.size()> index{};
    for (size_t i = 0; i < frame.size(); ++i) dist[i] = Distance(frame[i], {});
    GroupedFrame out;
    size_t groups = 0;
    std::array<Rgb, kMaxGroups> palette{};
    while (groups < palette.size()) {
        const auto next = std::max_element(dist.begin(), dist.end());
        if (*next == 0) break;
        const auto& selected = frame[static_cast<size_t>(next - dist.begin())];
        palette[groups] = selected;
        for (size_t i = 0; i < frame.size(); ++i) {
            if (frame[i] == Rgb{}) continue;
            const int d = Distance(frame[i], selected);
            if (groups == 0 || d < dist[i]) {
                dist[i] = d;
                index[i] = static_cast<uint8_t>(groups);
            }
        }
        ++groups;
    }
    if (encoded) {
        for (size_t i = 0; i < frame.size(); ++i)
            (*encoded)[i] = frame[i] == Rgb{} ? Rgb{} : palette[index[i]];
    }
    for (size_t g = 0; g < groups; ++g) {
        for (auto c : palette[g]) out.bytes[out.size++] = c;
        auto& count = out.bytes[out.size++];
        for (size_t i = 0; i < frame.size(); ++i) {
            if (index[i] != g || frame[i] == Rgb{}) continue;
            out.bytes[out.size++] = static_cast<uint8_t>(i);
            ++count;
        }
    }
    return out;
}
} // namespace checore::b87
